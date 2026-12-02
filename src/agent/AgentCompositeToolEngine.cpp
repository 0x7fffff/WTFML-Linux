/**
 * @file AgentCompositeToolEngine.cpp
 * @brief 子引擎分派、技能闸与结果记账（见 .hpp）。
 */

#include "AgentCompositeToolEngine.hpp"

#include "AgentApprovalPolicy.hpp"

#include <QCoreApplication>
#include <QDateTime>

void AgentCompositeToolEngine::addEngine(AgentToolEngine *engine) {
    if (engine != nullptr && !m_engines.contains(engine)) m_engines.append(engine);
}

AgentToolEngine *AgentCompositeToolEngine::findEngine(const QString &internalName) const {
    for (AgentToolEngine *engine : m_engines) {
        if (engine->handles(internalName)) return engine;
    }
    return nullptr;
}

void AgentCompositeToolEngine::setCompletionSink(AgentToolSink sink) {
    m_sink = std::move(sink);
    for (AgentToolEngine *engine : m_engines) {
        engine->setCompletionSink([this, engine](const Agent::ToolCall &call,
                                                 AgentToolResult result) {
            // 异步工具也能在结果里要一次审批（`play.install` 先查在线列表再弹卡就是这一种）。
            // 这一段与 `invoke()` 里那一趟同义：Auto-safe 授权内替用户点「允许」，范围外交回
            // UI，并记住这一发是哪个引擎在处理。
            if (result.status == AgentToolResult::Status::ApprovalRequired) {
                result = applyAutoSafe(call, result, engine);
                if (result.status == AgentToolResult::Status::ApprovalRequired) {
                    const QString approvalId =
                        result.approval.value(QStringLiteral("approvalId")).toString();
                    if (!approvalId.isEmpty()) {
                        m_approvalOwner.insert(approvalId, engine);
                        m_approvalCalls.insert(approvalId, call);
                    }
                    if (m_sink) m_sink(call, result);
                    return;
                }
                // 放行之后又是一发异步（`resolveApproval()` 回 Pending）：结果还会从 sink
                // 回来，这一发不往 UI 交。
                if (result.status == AgentToolResult::Status::Pending) return;
            }
            observeResult(call, &result);
            if (m_workflow != nullptr) m_workflow->recordResult(call, result);
            if (m_sink) m_sink(call, result);
        });
    }
}

void AgentCompositeToolEngine::observeResult(const Agent::ToolCall &call,
                                             AgentToolResult *result) {
    if (m_autoSafe == nullptr || result == nullptr) return;
    if (!m_autoSafe->enabled() && m_autoSafe->audit().value(QStringLiteral("state")).toString() !=
                                      QStringLiteral("active")) {
        return;
    }
    const QString tool = AgentToolRegistry::internalName(call.name);
    if (tool == QStringLiteral("repair.begin") &&
        result->status == AgentToolResult::Status::Ok) {
        const QString transactionId = result->data.value(QStringLiteral("transactionId")).toString();
        const QString workspaceId = result->data.value(QStringLiteral("workspaceId")).toString();
        if (!transactionId.isEmpty()) m_autoSafe->bindTransaction(transactionId, workspaceId);
        return;
    }
    if (tool == QStringLiteral("repair.verify")) {
        const QJsonObject verification = result->data.value(QStringLiteral("verification")).toObject();
        if (!verification.isEmpty()) m_autoSafe->noteVerification(verification);
        return;
    }
    if (tool == QStringLiteral("repair.finish")) {
        const bool committed = result->data.value(QStringLiteral("committed")).toBool();
        const QString state = committed ? QStringLiteral("committed")
                             : result->status == AgentToolResult::Status::Ok
                                 ? QStringLiteral("rolled_back")
                                 : QStringLiteral("failed");
        const QJsonObject audit =
            m_autoSafe->finish(state, QString(), QDateTime::currentDateTimeUtc());
        result->data.insert(QStringLiteral("autoSafeAudit"), audit);
        result->data.insert(QStringLiteral("autoSafe"),
                            QJsonObject{{QStringLiteral("state"), state},
                                        {QStringLiteral("launches"), m_autoSafe->launchesUsed()}});
    }
}

AgentToolResult AgentCompositeToolEngine::applyAutoSafe(const Agent::ToolCall &call,
                                                        const AgentToolResult &result,
                                                        AgentToolEngine *engine) {
    if (m_autoSafe == nullptr || engine == nullptr || !m_autoSafe->enabled()) return result;
    const AgentToolSpec spec = AgentToolRegistry::find(call.name);
    const bool approvable = spec.risk == AgentRisk::Write || spec.risk == AgentRisk::Destructive ||
                            spec.risk == AgentRisk::Command;
    if (!approvable) return result;  // 外发确认（NetworkRead）不归 Auto-safe 管
    AgentApprovalPolicy::Context context;
    context.sessionId = m_autoSafeSessionId;
    context.instanceId = m_autoSafeInstanceId;
    context.autoSafeEnabled = true;
    context.autoSafeWorkspaceId = m_autoSafe->workspaceId();
    context.checkPreconditions = false;
    const AgentApprovalPolicy::Verdict verdict = AgentApprovalPolicy::decide(call, context);
    const QDateTime now = QDateTime::currentDateTimeUtc();
    if (verdict.action == AgentApprovalPolicy::Action::AskUser) {
        AgentToolResult pending = result;
        pending.approval.insert(QStringLiteral("autoSafeReason"), verdict.reason);
        return pending;
    }
    if (verdict.action == AgentApprovalPolicy::Action::Block) {
        const QString approvalId = result.approval.value(QStringLiteral("approvalId")).toString();
        if (!approvalId.isEmpty()) engine->discardApproval(approvalId);
        AgentToolResult denied;
        denied.status = AgentToolResult::Status::Error;
        denied.summary = QCoreApplication::translate("AgentCompositeToolEngine",
                                                     "Auto-safe 拒绝：%1")  // i18n-ignore
                             .arg(verdict.reason);
        denied.error.kind = Agent::ErrorKind::ToolError;
        denied.error.message = denied.summary;
        denied.data = QJsonObject{{QStringLiteral("autoSafeDenied"), true},
                                  {QStringLiteral("autoSafeReason"), verdict.reason}};
        m_autoSafe->record(call, denied, 0, now);
        return denied;
    }
    const QString approvalId = result.approval.value(QStringLiteral("approvalId")).toString();
    AgentToolResult resolved = engine->resolveApproval(approvalId, true);
    m_autoSafe->record(call, resolved, verdict.autoSafeLaunches, now);
    observeResult(call, &resolved);
    return resolved;
}

bool AgentCompositeToolEngine::handles(const QString &internalName) const {
    return findEngine(internalName) != nullptr;
}

bool AgentCompositeToolEngine::allowsResultReuse(const Agent::ToolCall &call) const {
    return m_workflow == nullptr || !m_workflow->requiresPlan() ||
           !m_workflow->stepAllows(AgentToolRegistry::internalName(call.name));
}

QJsonArray AgentCompositeToolEngine::inventorySchemas() const {
    QJsonArray result;
    for (const AgentToolEngine *engine : m_engines) {
        for (const QJsonValue &value : engine->inventorySchemas()) result.append(value);
    }
    return result;
}

QJsonArray AgentCompositeToolEngine::schemas() const {
    QJsonArray result;
    const AgentSkill skill = m_workflow != nullptr ? m_workflow->skill() : AgentSkill{};
    for (const QJsonValue &value : inventorySchemas()) {
        const QString wire = value.toObject().value(QStringLiteral("function")).toObject()
                                 .value(QStringLiteral("name")).toString();
        if (skill.allows(AgentToolRegistry::internalName(wire))) result.append(value);
    }
    return result;
}

QString AgentCompositeToolEngine::gate(const QString &internalName) const {
    // 白名单、只读模式、失败阶段与计划/步序闸都由统一入口判断；这里只保留结果映射。
    const AgentSkill skill = m_workflow != nullptr ? m_workflow->skill() : AgentSkill{};
    Agent::ToolCall call;
    call.name = internalName;
    AgentApprovalPolicy::Context context;
    context.skill = skill;
    context.checkWorkflowGate = true;
    context.workflowActive = m_workflow != nullptr && m_workflow->active();
    context.workflowStage = m_workflow != nullptr ? m_workflow->stage() : AgentWorkflowStage::Collect;
    context.planApproved = m_workflow != nullptr && m_workflow->planApproved();
    context.inPlanStep = m_workflow != nullptr && m_workflow->stepAllows(internalName);
    context.autoSafeEnabled = m_autoSafe != nullptr && m_autoSafe->enabled();
    context.checkPreconditions = false;
    if (m_workflow != nullptr) {
        const QList<AgentPlanStep> steps = m_workflow->planSteps();
        const int index = m_workflow->nextStepIndex();
        context.nextStepIndex = index;
        context.planExhausted = index >= steps.size();
        if (index >= 0 && index < steps.size()) {
            context.expectedPlanTool = AgentToolRegistry::internalName(steps.at(index).tool);
        }
    }
    const AgentApprovalPolicy::Verdict verdict = AgentApprovalPolicy::decide(call, context);
    if (verdict.action == AgentApprovalPolicy::Action::Block &&
        verdict.blockKind == AgentApprovalPolicy::BlockKind::WorkflowGate) {
        return verdict.reason;
    }
    return QString();
}

AgentToolResult AgentCompositeToolEngine::invoke(const Agent::ToolCall &call) {
    // Auto-safe 实时复核：每次工具调用前先确认这面授权还落在同一条会话、同一个实例上。
    // 换会话 / 换实例当场失效，下一次写工具照旧要逐次审批 —— 不再只在开关那一刻判一次。
    if (m_autoSafe != nullptr && m_autoSafe->enabled()) {
        m_autoSafe->revalidate(m_autoSafeSessionId, m_autoSafeInstanceId);
    }
    Agent::ToolCall routed = call;
    routed.name = AgentToolRegistry::internalName(call.name);
    AgentToolEngine *engine = findEngine(routed.name);
    if (engine == nullptr) {
        AgentToolResult result;
        result.status = AgentToolResult::Status::Error;
        result.summary = QCoreApplication::translate("AgentCompositeToolEngine", "未知工具。");
        result.error.kind = Agent::ErrorKind::ToolError;
        result.error.message = result.summary;
        return result;
    }
    const QString blocked = gate(routed.name);
    if (!blocked.isEmpty()) {
        AgentToolResult result;
        result.status = AgentToolResult::Status::Error;
        result.summary = blocked;
        result.error.kind = Agent::ErrorKind::ToolError;
        result.error.message = blocked;
        result.data = QJsonObject{{QStringLiteral("blockedByWorkflow"), true}};
        if (m_workflow != nullptr) m_workflow->recordResult(routed, result);
        return result;
    }
    const AgentToolResult raw = engine->invoke(routed);
    if (raw.status == AgentToolResult::Status::Pending) return raw;  // 结果从 sink 回来
    if (raw.status == AgentToolResult::Status::ApprovalRequired) {
        // Auto-safe 授权的写/启动工具在这里替用户点"允许"；范围外的仍旧交给 UI。
        const AgentToolResult result = applyAutoSafe(routed, raw, engine);
        if (result.status == AgentToolResult::Status::ApprovalRequired) {
            const QString approvalId = result.approval.value(QStringLiteral("approvalId")).toString();
            if (!approvalId.isEmpty()) {
                m_approvalOwner.insert(approvalId, engine);
                m_approvalCalls.insert(approvalId, routed);
            }
            return result;
        }
        if (result.status == AgentToolResult::Status::Pending ||
            result.data.value(QStringLiteral("autoSafeDenied")).toBool()) return result;
        if (m_workflow != nullptr && !routed.name.startsWith(QStringLiteral("workflow."))) {
            m_workflow->recordResult(routed, result);
        }
        return result;
    }
    AgentToolResult result = raw;
    observeResult(routed, &result);
    if (m_workflow != nullptr) m_workflow->recordResult(routed, result);
    return result;
}

AgentToolResult AgentCompositeToolEngine::resolveApproval(const QString &approvalId,
                                                          bool approved) {
    return resolveApprovalInternal(approvalId, approved, false);
}

AgentToolResult AgentCompositeToolEngine::resolveSessionApproval(const QString &approvalId) {
    return resolveApprovalInternal(approvalId, true, true);
}

AgentToolResult AgentCompositeToolEngine::resolveApprovalInternal(const QString &approvalId,
                                                                 bool approved,
                                                                 bool sessionScope) {
    AgentToolEngine *engine = m_approvalOwner.take(approvalId);
    if (engine == nullptr) {
        AgentToolResult result;
        result.status = AgentToolResult::Status::Error;
        result.summary = QCoreApplication::translate("AgentCompositeToolEngine", "审批请求已失效。");
        result.error.kind = Agent::ErrorKind::ToolError;
        result.error.message = result.summary;
        return result;
    }
    const Agent::ToolCall call = m_approvalCalls.take(approvalId);
    AgentToolResult result = sessionScope ? engine->resolveSessionApproval(approvalId)
                                          : engine->resolveApproval(approvalId, approved);
    if (result.status == AgentToolResult::Status::Pending) return result;
    // 计划批准 = Auto-safe 的授权范围（写哪些文件/键/模组）。
    if (m_autoSafe != nullptr && m_autoSafe->enabled() && m_workflow != nullptr &&
        AgentToolRegistry::internalName(call.name) == QStringLiteral("workflow.submitPlan") &&
        result.status == AgentToolResult::Status::Ok) {
        m_autoSafe->bindPlan(m_workflow->planSteps());
    }
    observeResult(call, &result);
    // 审批通过后的只读结果也带证据：照样记账，否则完成闸会漏掉这一条。
    if (m_workflow != nullptr && !call.name.isEmpty() && !call.name.startsWith(QStringLiteral("workflow."))) {
        m_workflow->recordResult(call, result);
    }
    return result;
}

void AgentCompositeToolEngine::cancelPending() {
    m_approvalOwner.clear();
    m_approvalCalls.clear();
    for (AgentToolEngine *engine : m_engines) engine->cancelPending();
}

bool AgentCompositeToolEngine::committing() const {
    for (const AgentToolEngine *engine : m_engines) {
        if (engine->committing()) return true;
    }
    return false;
}
