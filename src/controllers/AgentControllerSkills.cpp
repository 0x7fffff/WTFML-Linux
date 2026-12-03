/**
 * @file AgentControllerSkills.cpp
 * @brief `AgentController` 的技能切换、Auto-safe 与执行状态投影（见 .hpp）。
 *
 * 技能决定系统提示与工具白名单；Auto-safe 只在崩溃急救与模组维护里可用，开启后
 * 计划内的写盘与测试启动不再逐步确认，事务结束即关闭。
 */

#include "AgentController.hpp"

#include "AgentPage.hpp"

#include "AgentControllerInternals.hpp"

#include "agent/AgentContextCompactor.hpp"
#include "agent/AgentRepairToolEngine.hpp"
#include "agent/AgentSessionLog.hpp"
#include "agent/AgentSkill.hpp"

#include "AgentViewTypes.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QPair>

using namespace AgentControllerInternals;

void AgentController::updateLongConversationHint() {
    if (m_page == nullptr) return;
    const bool compacted = AgentContextCompactor::State::fromJson(m_session.summary).valid();
    m_page->setLongConversationHint(compacted || m_lastContextPercent >= kLongConversationPercent);
}

void AgentController::applySkillToLoop() {
    if (m_execution != nullptr) m_execution->ensureIncident();
    AgentLoop::Config config = m_loop->config();
    config.profile = m_profile;
    config.sessionId = m_session.meta.id;
    config.apiKey = currentApiKey();
    config.systemPrompt = m_workflow.skill().systemPrompt;
    config.commonPromptLength = m_workflow.skill().commonPromptLength;
    config.fullToolInventory = qEnvironmentVariableIntValue("WTFML_AGENT_FULL_TOOL_INVENTORY") == 1;
    m_loop->setConfig(config);
    m_loop->setCompaction(AgentContextCompactor::State::fromJson(m_session.summary));
}

void AgentController::refreshSkillUi() {
    if (m_page == nullptr) return;
    QList<AgentView::SkillOption> options;
    for (const QString &id : AgentSkillRegistry::orderedIds()) {
        const AgentSkill skill = AgentSkillRegistry::find(id);
        if (skill.id.isEmpty() || !skill.promptAvailable()) continue;
        options.append(AgentView::SkillOption{skill.id, skill.name, skill.description});
    }
    m_page->setSkills(options, m_workflow.skill().id);
    refreshReasoningUi();
    refreshAutoSafeUi();
    refreshExecutionUi();
}

void AgentController::refreshReasoningUi() {
    if (m_page == nullptr) return;
    QList<QPair<QString, QString>> levels;
    levels.append({QString(), QCoreApplication::translate("AgentController", "不发送")});
    // 只有当前模型支持推理时才给那三档 —— 别的模型发了会被服务端拒。
    AgentCatalogModel entry = AgentProviderCatalog::findModel(m_profile.providerId, m_profile.model);
    if (entry.id.isEmpty()) entry = AgentProviderCatalog::findModelAnywhere(m_profile.model);
    if (entry.supportsReasoning) {
        levels.append({QStringLiteral("low"), QCoreApplication::translate("AgentController", "低")});
        levels.append({QStringLiteral("medium"), QCoreApplication::translate("AgentController", "中")});
        levels.append({QStringLiteral("high"), QCoreApplication::translate("AgentController", "高")});
    }
    m_page->setReasoningLevels(levels, m_profile.reasoningEffort);
}

void AgentController::onSkillChosen(const QString &skillId) {
    const AgentSkill skill = AgentSkillRegistry::find(skillId);
    if (skill.id.isEmpty()) return;
    if (!skill.promptAvailable()) {
        logPromptProblem(skill);
        if (m_page != nullptr) {
            m_page->showNotice(QCoreApplication::translate("AgentController", "模式「%1」不可用，请重启启动器后再试。")
                                   .arg(skill.name));
        }
        return;
    }
    if (m_loop->busy()) {
        if (m_page != nullptr) m_page->showNotice(QCoreApplication::translate("AgentController", "先停止当前回复再切换模式。"));
        return;
    }
    if (m_workflow.skill().id == skill.id) return;
    m_workflow.setSkill(skill);
    // 换模式 = 新的一次处置：Auto-safe、旧计划与旧证据都不带过去。
    startIncident(AgentRepairState::Reason::kModeSwitch);
    if (!m_session.meta.id.isEmpty()) {
        m_session.meta.skill = skill.id;
        flushSave(false);
        refreshSessions();
    }
    applySkillToLoop();
    refreshSkillUi();
    if (m_page != nullptr) {
        m_page->showNotice(skill.id == QStringLiteral("general")
                               ? QCoreApplication::translate("AgentController", "已切换至自由对话。")
                               : QCoreApplication::translate("AgentController", "已切换至「%1」：%2").arg(skill.name, skill.description));
    }
}

void AgentController::onAutoSafeToggled(bool enabled) {
    if (m_page == nullptr) return;
    if (!enabled) {
        disableAutoSafe(QStringLiteral("用户关闭"));  // i18n-ignore
        return;
    }
    enableAutoSafeForCurrentSession();
}

bool AgentController::enableAutoSafeForCurrentSession() {
    if (m_page == nullptr) return false;
    const QString skill = m_workflow.skill().id;
    if (skill != QStringLiteral("crash-rescue") && skill != QStringLiteral("mods")) {
        m_page->setAutoSafeEnabled(false);
        m_page->showNotice(QCoreApplication::translate(
            "AgentController", "Auto-safe 只在崩溃急救与模组维护里可用。"));  // i18n-ignore
        return false;
    }
    // 用会话已锁定的实例。**锁不到也允许开**：崩溃转发里那个实例可能已经不在当前游戏
    // 目录（换了目录打开启动器、或者实例被删了），这时还拦着不放就等于"弹了但没反应"。
    // 没有实例 id 时授权只绑会话，第一次实例工具调用锁定哪台就跟哪台。
    const QString instanceId = m_session.meta.instanceLock.id;
    m_autoSafe.enable(instanceId, m_session.meta.id, QDateTime::currentDateTimeUtc());
    // 事务可能在本开关之前就开了（repair.begin 早于打开 Auto-safe）：按同一个来源马上绑一次，
    // 状态行立刻能显示事务，第一发写也不用等下一次工具调用才刷新。
    const QPair<QString, QString> transaction = incidentTransaction();
    m_autoSafe.bindTransaction(transaction.first, transaction.second);
    if (m_workflow.planApproved()) m_autoSafe.bindPlan(m_workflow.planSteps());
    m_autoSafeUserOn = true;
    m_repairTools->setAutoSafe(true);
    syncAutoSafeContext();
    AgentSessionLog::append(m_session.meta.id, QStringLiteral("autosafe"),
                            QStringLiteral("enabled instance=%1 planApproved=%2 steps=%3")
                                .arg(instanceId)
                                .arg(m_workflow.planApproved() ? 1 : 0)
                                .arg(m_workflow.planSteps().size()));
    m_page->setAutoSafeEnabled(true);
    refreshAutoSafeUi();
    m_page->showNotice(
        QCoreApplication::translate("AgentController",
                                    "Auto-safe 已打开：写入、启停、测试启动与提交都不再逐步确认"  // i18n-ignore
                                    "（计划外也一样）。开着就一直有效，事务结束写审计。"));  // i18n-ignore
    return true;
}

void AgentController::syncAutoSafeContext() {
    if (m_compositeEngine == nullptr) return;
    m_compositeEngine->setAutoSafeContext(m_session.meta.id, m_session.meta.instanceLock.id);
}

QPair<QString, QString> AgentController::incidentTransaction() const {
    if (m_execution == nullptr) return {};
    const QString ws =
        AgentRepairState::transactionWorkspace(m_execution->repairState(), m_transactions,
                                              lockedInstance().id);
    if (ws.isEmpty()) return {};
    return {m_execution->repairState().transactionId, ws};
}

void AgentController::disableAutoSafe(const QString &reason) {
    if (!m_autoSafe.enabled() && !m_autoSafeUserOn) return;
    AgentSessionLog::append(m_session.meta.id, QStringLiteral("autosafe"),
                            QStringLiteral("disabled reason=%1").arg(reason));
    m_autoSafe.disable(QDateTime::currentDateTimeUtc(), reason);
    m_autoSafeUserOn = false;
    if (m_repairTools != nullptr) m_repairTools->setAutoSafe(false);
    syncAutoSafeContext();
    if (m_page != nullptr) m_page->setAutoSafeEnabled(false);
}

void AgentController::startIncident(const char *reason, bool keepAutoSafe) {
    // 上一次处置留在内存里的授权、计划与账本都不带过来：边界上只有这一条路。
    // Auto-safe 的审计理由就用这次处置的起因，换模式/换会话/崩溃转发分得开。
    // `keepAutoSafe`：会话都还没建出来，用户先开的开关属于这一次处置，不能关。
    if (!keepAutoSafe) disableAutoSafe(QString::fromLatin1(reason));
    m_workflow.reset();
    m_taskLedger->onWorkflowReset();
    if (m_execution != nullptr) m_execution->beginIncident();
    // 盘上也要有一份新的：没有它，读回来的是上一次处置的证据与事务引用。
    saveRepairState(AgentRepairState::fresh(m_session.meta.id, lockedInstance().id,
                                           m_workflow.skill().id, QString::fromLatin1(reason)));
    loadRepairState();
}

void AgentController::resumeIncident() {
    // 切回已有会话：内存里属于上一次处置的东西照样清掉，盘上那份按会话归属续上。
    disableAutoSafe(QStringLiteral("切换会话"));  // i18n-ignore
    m_workflow.setSkill(usableSkill(m_session.meta.skill));
    m_taskLedger->onWorkflowReset();
    if (m_execution != nullptr) m_execution->beginIncident();  // 换会话 = 新的一次故障处置
    loadRepairState();
}

void AgentController::refreshAutoSafeUi() {
    if (m_page == nullptr) return;
    const QString skill = m_workflow.skill().id;
    const bool available = skill == QStringLiteral("crash-rescue") ||
                           skill == QStringLiteral("mods");
    m_page->setAutoSafeVisible(available);
    if (!available) {
        disableAutoSafe(QStringLiteral("当前模式不支持"));  // i18n-ignore
        return;
    }
    if (!m_autoSafe.enabled()) return;
    const QString tx = m_autoSafe.transactionId();
    m_page->setWorkflowStatus(
        QCoreApplication::translate("AgentController", "Auto-safe：%1，已启动 %2 次")  // i18n-ignore
            .arg(tx.isEmpty() ? QCoreApplication::translate("AgentController", "等待事务")
                              : tx,
                 QString::number(m_autoSafe.launchesUsed())));
}

void AgentController::refreshExecutionUi() {
    if (m_page == nullptr) return;
    const QString workflow = m_workflow.statusLine();
    m_page->setWorkflowStatus(m_execution != nullptr ? m_execution->statusLine(workflow) : workflow);
}
