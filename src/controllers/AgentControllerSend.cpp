/**
 * @file AgentControllerSend.cpp
 * @brief `AgentController` 的发送、HUD 发送、停止与重试（见 .hpp）。
 *
 * 发送前先脱敏、补齐空会话与续接提示；发送后把用户消息、标题与工具调用记进会话与日志。
 */

#include "AgentController.hpp"

#include "AgentPage.hpp"

#include "AgentControllerInternals.hpp"

#include "agent/AgentContextBuilder.hpp"
#include "agent/AgentRedaction.hpp"
#include "agent/AgentSessionLog.hpp"
#include "agent/AgentSettings.hpp"
#include "agent/AgentSkill.hpp"
#include "agent/AgentTerms.hpp"

#include "AgentComposer.hpp"
#include "AgentProviderCatalog.hpp"
#include "AgentViewTypes.hpp"
#include "InlineMessage.hpp"
#include "OverlayHost.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonDocument>
#include <QTimer>
#include <QUuid>

#include <utility>

using namespace AgentControllerInternals;

void AgentController::sendFromHud(const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() || m_loop->busy()) return;
    // #389：HUD 不弹条款（主窗口收着时提示会开在看不见的覆盖层上）。
    if (AgentSettings::userTermsAcceptedVersion() < AgentTerms::currentVersion()) {
        emit hudFailed(QCoreApplication::translate("AgentController", "请先在智能体页阅读并同意使用条款。"));
        return;
    }
    // #317 E6：HUD 跟随智能体页当前会话。无会话时新建一条；当前会话不可用（加密未解锁、
    // 已归档、损坏等）时另建空会话并切过去，在 HUD 出一行「已新建对话。」。
    if (m_session.meta.id.isEmpty()) {
        if (!ensureBlankSession(/*resetHud=*/false)) return;
        updateHeader();
        refreshSessions();
    } else if (!isCurrentSessionUsable()) {
        m_session = {};
        if (!ensureBlankSession(/*resetHud=*/false)) return;
        updateHeader();
        refreshSessions();
        emit hudNotice(QCoreApplication::translate("AgentController", "已新建对话。"));
    }
    // 去模式之后 HUD 不再切技能：同一套工具、同一份系统提示。常驻提示词不可用时照旧报错。
    if (!m_workflow.skill().promptAvailable()) {
        logPromptProblem(m_workflow.skill());
        const QString notice = QCoreApplication::translate(
            "AgentController", "智能体提示词不可用，请重启启动器后再试。");
        if (m_page != nullptr) m_page->showNotice(notice);
        emit hudFailed(notice);  // 否则 HUD 停在「正在想」
        return;
    }
    // HUD 的每条消息都带 Surface 提示；play 手册只在没加载过时附一次（#317 E3）。
    m_pendingHudMessage = true;
    m_pendingAttachSkills.append(QStringLiteral("play"));
    refreshChipBar();
    onSend(trimmed, {});
}

bool AgentController::ensureTermsAccepted() {
    if (AgentSettings::userTermsAcceptedVersion() >= AgentTerms::currentVersion()) return true;
    const QString body = AgentTerms::text();
    if (m_overlay == nullptr || body.isEmpty()) {
        if (m_page != nullptr) m_page->showNotice(QCoreApplication::translate("AgentController", "无法显示使用条款，未发送。"));
        return false;
    }
    InlineMessageBox box(MessageKind::Question, QCoreApplication::translate("AgentController", "使用条款"), body,
                         {QCoreApplication::translate("AgentController", "我已阅读并同意"), QCoreApplication::translate("AgentController", "不同意")}, /*defaultIndex=*/1, -1);
    box.setNote(QCoreApplication::translate("AgentController", "同意后可在设置 → 智能体里重读。"));
    m_overlay->execPrompt(&box);
    if (!box.wasShown()) {
        if (m_page != nullptr) {
            m_page->showNotice(QCoreApplication::translate("AgentController", "无法显示使用条款，未发送。请先关闭当前提示再试。"));
        }
        return false;
    }
    if (box.clickedIndex() != 0) {
        if (m_page != nullptr) m_page->showNotice(QCoreApplication::translate("AgentController", "未同意使用条款，未发送。"));
        return false;
    }
    AgentSettings::setUserTermsAcceptedVersion(AgentTerms::currentVersion());
    return true;
}

void AgentController::onSend(const QString &text,
                             const QList<AgentView::PendingAttachment> &attachments) {
    if (m_loop->busy()) return;
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty() && attachments.isEmpty()) return;
    // 这两个标记只对**这一条**消息有效：HUD 的 Surface 行与待附带的 skill（#317 E3）。
    const bool fromHud = std::exchange(m_pendingHudMessage, false);
    QStringList attachSkills = std::exchange(m_pendingAttachSkills, QStringList{});

    refreshApiState();
    // #389：条款闸门在配置检查之前 —— 没同意就不发请求，输入框与待发附件一个都不清。
    if (!ensureTermsAccepted()) return;
    const QString problem = configurationProblem();
    if (!problem.isEmpty()) {
        if (m_page != nullptr) m_page->showNotice(problem);
        emit hudFailed(problem);
        openSettings();
        return;
    }
    if (!m_workflow.skill().promptAvailable()) {
        logPromptProblem(m_workflow.skill());
        const QString notice = QCoreApplication::translate(
            "AgentController", "智能体提示词不可用，请重启启动器后再试。");
        if (m_page != nullptr) m_page->showNotice(notice);
        emit hudFailed(notice);
        return;
    }

    // #389：先编码再预检 —— 弹窗里列的数字就是真要发出去的数字。预检在建会话之前。
    const QList<EncodedAttachment> encoded = encodePending(attachments);
    if (!encoded.isEmpty()) {
        AgentAttachmentPolicy::Request request;
        request.imageInput = m_profile.imageInput;
        request.catalogSupportsImages = catalogSupportsImages();
        request.cloudDeployment = m_profile.deployment != QLatin1String("local") &&
                                  !AgentProviderCatalog::isLocalBaseUrl(m_profile.baseUrl);
        request.imageEgressAcknowledged = m_profile.imageEgressAcknowledged;
        request.strictEgress = AgentSettings::strictEgress();
        request.items = encoded;
        request.sessionBytes = m_attachments.sessionBytes(m_session.meta.id);
        request.sessionQuota = m_attachments.sessionQuotaBytes();
        const AgentAttachmentPolicy::Result result = AgentAttachmentPolicy::evaluate(request);
        if (result.hasBlock()) {
            showAttachmentsBlocked(result, int(encoded.size()));
            return;
        }
        if (result.needsConfirm() && !confirmImageEgress(result, encoded)) return;
    }

    if (m_session.meta.id.isEmpty()) {
        AgentSession created;
        QString createProblem;
        if (!m_store.create(&created, &createProblem)) {
            if (m_page != nullptr) m_page->showNotice(createProblem);
            return;
        }
        m_session = created;
        // 新会话从一次新的处置开始，并按当前权限档同步 Auto-safe 认领新会话。
        startIncident(AgentRepairState::Reason::kNewSession);
        if (m_autoSafe.adoptSession(m_session.meta.id)) syncAutoSafeContext();
    }

    QString textForSend = trimmed;
    QList<Agent::Attachment> storedAttachments;
    removeTrailingFailedAssistant();
    const AgentRedaction::Result redacted = AgentRedaction::redact(textForSend);
    if (redacted.containsCredentials()) {
        if (m_page != nullptr) {
            m_page->showNotice(QCoreApplication::translate("AgentController", "检测到疑似凭据（%1），已在本机遮挡后再发送。")
                                   .arg(redacted.kinds.join(QCoreApplication::translate("AgentController", "、"))));
        }
    }
    const QString content = redacted.text;
    // #389：只带附件发送是合法的 —— 正文与附件都空才取消。
    if (content.trimmed().isEmpty() && encoded.isEmpty()) {
        if (m_page != nullptr) m_page->showNotice(QCoreApplication::translate("AgentController", "消息只包含凭据，已取消发送。"));
        return;
    }

    // #389：附件落盘（配额复核、加密）。落不成就不发请求、输入框与待发附件一个都不清。
    int imageCount = 0;
    int fileCount = 0;
    for (const EncodedAttachment &item : encoded) {
        Agent::Attachment attachment;
        QString putProblem;
        if (!m_attachments.put(m_session.meta.id, m_session.meta.encrypted, item, &attachment,
                               &putProblem)) {
            if (m_page != nullptr) m_page->showNotice(putProblem);
            return;
        }
        if (attachment.isText()) {
            ++fileCount;
        } else {
            ++imageCount;
        }
        storedAttachments.append(attachment);
    }

    Agent::Message user;
    user.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    user.role = Agent::Role::User;
    user.content = content;
    user.attachments = storedAttachments;
    user.modelContext = AgentContextBuilder::runtimeContextLine();
    if (m_workflow.active()) {
        user.modelContext += QStringLiteral("\nWorkflow state at the start of this turn (launcher metadata): %1")
                                .arg(QString::fromUtf8(QJsonDocument(m_workflow.statusJson())
                                                           .toJson(QJsonDocument::Compact)));
    }
    // 上一次处置还没收尾（重启过、或者用户隔了一会儿又说"继续"）：把已知状态带给模型，
    // 它就不必靠聊天记忆猜下一步，也不会把同一份证据重采一遍。这段只进 `modelContext`，
    // 用户气泡里看到的还是他自己写的那句话；发一次就清，之后的消息不再重复带（#221 第 4 项）。
    if (resumeHasProgress()) {
        const QPair<QString, QString> transaction = liveTransaction();
        AgentRepairState::attachResumeNotice(&user, m_pendingResume, transaction.first,
                                             transaction.second);
        m_pendingResume = AgentRepairState::State{};
    }
    // HUD 的固定提示：只进 `modelContext`，不动系统提示，对前缀缓存无影响（#317 A.2）。
    if (fromHud) {
        user.modelContext += QStringLiteral(
            "\nSurface: HUD (small window). Keep replies to at most two short sentences.");
    }
    // 旧会话：处置有 crashKey、但 crash-rescue 还没加载过（卡片转发前建的会话、或旧版本写下的
    // 会话）。附一次就记进 loadedSkills，之后不再重复（#317 E3）。
    const AgentRepairState::State repairState =
        m_execution != nullptr ? m_execution->repairState() : AgentRepairState::State{};
    if (!m_session.meta.instanceLock.server && !repairState.crashKey.isEmpty() &&
        !repairState.loadedSkills.contains(QStringLiteral("crash-rescue"))) {
        attachSkills << QStringLiteral("crash-rescue") << QStringLiteral("repair-plan");
    }
    if (m_execution != nullptr && !attachSkills.isEmpty()) {
        m_execution->attachSkillsToUserMessage(&user, attachSkills);
    }
    user.status = Agent::MessageStatus::Complete;
    user.createdAt = QDateTime::currentDateTimeUtc();
    m_session.messages.append(user);
    if (m_session.meta.title.isEmpty() || m_session.meta.title == QCoreApplication::translate("AgentController", "新对话")) {
        // 只带附件发送时标题取第一个附件名，否则永远停在「新对话」。
        m_session.meta.title = AgentSessionTitle::fromMessage(
            content.trimmed().isEmpty() && !storedAttachments.isEmpty()
                ? storedAttachments.constFirst().fileName
                : content);
    }
    m_session.meta.provider = QJsonObject{{QStringLiteral("profileId"), m_profile.id},
                                          {QStringLiteral("model"), m_profile.model},
                                          {QStringLiteral("deployment"), m_profile.deployment}};
    if (m_page != nullptr) {
        upsertPageMessage(viewMessageOf(user));
        m_page->setTitle(m_session.meta.title);
        m_page->composer()->clear();
        m_page->clearPendingAttachments();
        m_page->showNotice(QString());
    }
    // 加密会话的日志留不了原文：用户消息只写指纹（和工具参数同一个写法）。
    // #389：附件只记计数，不记文件名。
    {
        const bool encrypted = m_session.meta.encrypted;
        AgentSessionLog::append(
            m_session.meta.id, QStringLiteral("send"),
            QStringLiteral("user chars=%1 skill=%2 autosafe=%3 images=%4 files=%5 terms=v%6 %7=%8")
                .arg(content.size())
                .arg(m_workflow.skill().id,
                     m_autoSafe.enabled() ? QStringLiteral("on") : QStringLiteral("off"))
                .arg(imageCount)
                .arg(fileCount)
                .arg(AgentTerms::currentVersion())
                .arg(encrypted ? QStringLiteral("textHash") : QStringLiteral("text"),
                     AgentSessionLog::protectSensitiveText(content.simplified().left(120),
                                                           encrypted)));
    }
    flushSave(true);
    refreshSessions();

    applySkillToLoop();
    m_loop->setSessionToolCalls(m_session.meta.toolCalls);
    m_loop->setHistory(m_session.messages);
    m_loop->start();
}

void AgentController::onStop() {
    if (!m_loop->busy()) return;
    m_loop->cancel();
    m_saveTimer->stop();
    flushSave(true);
    setPageStreaming(false);
    const QString notice = QCoreApplication::translate("AgentController", "已停止生成，已保留收到的部分。");
    if (m_page != nullptr) m_page->showNotice(notice);
    emit hudNotice(notice);
    refreshSessions();
}

void AgentController::notePlayOutcome(const QString &sessionId, const QString &text) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty()) return;
    const QString target = sessionId.trimmed();
    if (target.isEmpty()) return;
    // 一条本地助手消息（#1）：装完就启动那一段没有模型参与，但下一轮它要读得到发生了什么
    // ——所以落盘、随 `m_session.messages` 一起进历史。
    Agent::Message note;
    note.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    note.role = Agent::Role::Assistant;
    note.status = Agent::MessageStatus::Complete;
    note.createdAt = QDateTime::currentDateTimeUtc();
    note.content = trimmed;
    if (target != m_session.meta.id) {
        // 装的时候在另一条会话里（用户中途换了对话）：只改盘上那一份，屏上这一段不动。
        // NOTE: `keepUpdatedAt` 留着 —— 十分钟前那条会话不该因为一句结果重排到列表最上面。
        AgentSession session;
        QString problem;
        if (!m_store.load(target, &session, &problem)) return;
        session.messages.append(note);
        m_store.save(session, true, &problem, /*keepUpdatedAt=*/true);
        refreshSessions();
        return;
    }
    upsertAssistant(note);
    flushSave(true);
}

void AgentController::onRetry(const QString &messageId) {
    if (m_loop->busy()) return;
    if (m_session.messages.isEmpty()) return;
    qsizetype assistantIndex = m_session.messages.size() - 1;
    while (assistantIndex >= 0) {
        const auto &message = m_session.messages.at(assistantIndex);
        if (message.role != Agent::Role::Tool) break;
        const auto result = QJsonDocument::fromJson(message.content.toUtf8()).object();
        if (message.errorKind != Agent::ErrorKind::Cancelled ||
            !result.value(QStringLiteral("data")).toObject().value(QStringLiteral("notExecuted")).toBool()) return;
        --assistantIndex;
    }
    if (assistantIndex < 0) return;
    const Agent::Message last = m_session.messages.at(assistantIndex);
    if (last.id != messageId || last.role != Agent::Role::Assistant ||
        (last.status != Agent::MessageStatus::Interrupted && last.status != Agent::MessageStatus::Error)) return;
    m_session.messages.resize(assistantIndex + 1);
    removeTrailingFailedAssistant();
    flushSave(false);
    applySkillToLoop();
    m_loop->setSessionToolCalls(m_session.meta.toolCalls);
    m_loop->setHistory(m_session.messages);
    m_loop->start();
}
