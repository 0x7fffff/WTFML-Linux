/**
 * @file AgentExecutionController.cpp
 * @brief 执行控制器（见 .hpp）：状态机、参数校验、预算、去重、事务与证据。
 */

#include "AgentExecutionController.hpp"

#include "AgentToolError.hpp"

#include <QDateTime>

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>

namespace {

QJsonObject objectSchema(const QStringList &required,
                         const QJsonObject &properties) {
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
                       {QStringLiteral("required"), QJsonArray::fromStringList(required)},
                       {QStringLiteral("properties"), properties},
                       {QStringLiteral("additionalProperties"), false}};
}

QJsonObject stringField(int maxLength) {
    return QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                       {QStringLiteral("maxLength"), maxLength}};
}

QJsonObject toolSchemaShape(const AgentToolSpec &spec) {
    return QJsonObject{
        {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"),
         QJsonObject{{QStringLiteral("name"), AgentToolRegistry::wireName(spec.name)},
                     {QStringLiteral("description"), spec.description},
                     {QStringLiteral("parameters"), spec.schema}}}};
}

bool isWriteRisk(AgentRisk risk) {
    return risk == AgentRisk::Write || risk == AgentRisk::Destructive ||
           risk == AgentRisk::Command || risk == AgentRisk::ExternalMcp;
}

/// 这些工具成功之后，实例状态就变了：旧证据可能失效，按状态计的预算与去重缓存都要重来。
bool isStateChangingTool(const QString &internal) {
    return internal == QStringLiteral("fs.write") ||
           internal == QStringLiteral("settings.set") ||
           internal == QStringLiteral("mods.setEnabled") ||
           internal == QStringLiteral("mods.installFix") ||
           internal == QStringLiteral("instance.repairCore") ||
           internal == QStringLiteral("instance.testLaunch") ||
           internal == QStringLiteral("mods.bisect") ||
           internal == QStringLiteral("repair.begin") ||
           internal == QStringLiteral("repair.verify") ||
           internal == QStringLiteral("repair.finish") ||
           internal == QStringLiteral("backup.restore");
}

void splitCitedEvidence(const QJsonArray &requested, const QStringList &known,
                        QStringList *cited, QStringList *unknown) {
    for (const QJsonValue &item : requested) {
        const QString id = item.toString();
        if (known.contains(id)) {
            if (!cited->contains(id)) cited->append(id);
        } else {
            if (!unknown->contains(id)) unknown->append(id);
        }
    }
}

}  // namespace

AgentExecutionController::Limits AgentExecutionController::Limits::defaults() {
    Limits limits;
    // 一次故障处置里，"同一状态只值得做一次"的那几件。用完要用 workflow.requestBudget
    // 申请追加并说明理由 —— 这是省钱，不是禁用。
    limits.perTool.insert(QStringLiteral("diagnostics.crashSnapshot"), 1);
    limits.perTool.insert(QStringLiteral("diagnostics.crash"), 1);
    limits.perTool.insert(QStringLiteral("diagnostics.startup"), 1);
    limits.perTool.insert(QStringLiteral("crash.readFull"), 1);
    limits.perTool.insert(QStringLiteral("instance.context"), 2);
    limits.perTool.insert(QStringLiteral("mods.analyzeCompatibility"), 1);
    limits.perTool.insert(QStringLiteral("mods.verifyFiles"), 2);
    limits.perTool.insert(QStringLiteral("mods.bisect"), 1);
    limits.perTool.insert(QStringLiteral("logs.search"), 6);
    limits.perTool.insert(QStringLiteral("logs.readRange"), 6);
    limits.perTool.insert(QStringLiteral("logs.tail"), 3);
    limits.perTool.insert(QStringLiteral("instance.testLaunch"), 6);
    limits.perTool.insert(QStringLiteral("repair.finish"), 4);
    limits.planCorrections = 1;
    return limits;
}

AgentExecutionController::AgentExecutionController() : m_limits(Limits::defaults()) {
    // 一次事故只看一份现场：这几个不随"状态变了"回额度。
    m_perIncident = {QStringLiteral("diagnostics.crashSnapshot"),
                     QStringLiteral("diagnostics.crash"),
                     QStringLiteral("crash.readFull")};
}

void AgentExecutionController::setRepairState(const QString &sessionId,
                                            AgentRepairState::State state,
                                            std::function<QString()> fingerprint) {
    // 换会话 = 另一次处置（#221 第 4 项）：状态上记着它属于哪个会话，对不上就把证据与已完成
    // 任务丢掉。调用方本该给 fresh()，这里再兜一层 —— 传进来一份旧状态也不会让本会话复用
    // 上一个会话的证据。旧文件没有这个字段，按"归属不明"处理，不清。
    if (!state.sessionId.isEmpty() && !sessionId.isEmpty() && state.sessionId != sessionId) {
        state.evidence.clear();
        state.completedTasks.clear();
        state.sessionId = sessionId;
    }
    m_repairState = state;
    m_fingerprint = std::move(fingerprint);
    if (m_repairState.requiredMilestone.isEmpty() && !m_repairState.diagnosis.isEmpty()) {
        // 有诊断结论但还没定验证目标：按故障类型补上（重启之后也能算回来）。
        m_repairState.requiredMilestone = AgentRepairState::milestoneForFault(
            AgentRepairState::faultTypeOf(m_repairState.diagnosis),
            m_repairState.diagnosis.value(QStringLiteral("stage")).toString());
    }
}

void AgentExecutionController::setStage(const QString &stage) {
    if (m_repairState.stage == stage) return;
    m_repairState.stage = stage;
    if (onRepairStateChanged) onRepairStateChanged(m_repairState);
}

void AgentExecutionController::noteTransaction(const QString &transactionId,
                                              const QString &workspaceId) {
    bool changed = false;
    if (!transactionId.isEmpty() && m_repairState.transactionId != transactionId) {
        m_repairState.transactionId = transactionId;
        changed = true;
    }
    if (!workspaceId.isEmpty() && m_repairState.workspaceId != workspaceId) {
        m_repairState.workspaceId = workspaceId;
        changed = true;
    }
    if (changed && onRepairStateChanged) onRepairStateChanged(m_repairState);
}

void AgentExecutionController::setRequiredMilestone(const QString &milestone) {
    if (m_repairState.requiredMilestone == milestone) return;
    m_repairState.requiredMilestone = milestone;
    if (onRepairStateChanged) onRepairStateChanged(m_repairState);
}

bool AgentExecutionController::milestoneReached() const {
    if (m_repairState.requiredMilestone.isEmpty()) return false;
    // 只有"达到或超过"才算：进程起来 < 主菜单 < 进入世界。`instance.testLaunch` 只认这三档；
    // 资源加载完成 / 持续运行 / 渲染就绪没有观测手段，验证目标不会落在它们上面。
    static const QStringList order{QStringLiteral("process_started"), QStringLiteral("main_menu"),
                                   QStringLiteral("world_loaded")};
    const int required = order.indexOf(m_repairState.requiredMilestone);
    const int reached = order.indexOf(m_repairState.reachedMilestone);
    if (m_repairState.reachedMilestone.isEmpty()) return false;
    if (required < 0 || reached < 0) return m_repairState.reachedMilestone == m_repairState.requiredMilestone;
    return reached >= required;
}

QJsonObject AgentExecutionController::verificationJson() const {
    return QJsonObject{{QStringLiteral("requiredMilestone"), m_repairState.requiredMilestone},
                       {QStringLiteral("reachedMilestone"), m_repairState.reachedMilestone},
                       {QStringLiteral("satisfied"), milestoneReached()},
                       {QStringLiteral("incidentId"), m_repairState.incidentId}};
}

void AgentExecutionController::recordEvidence(const Agent::ToolCall &call,
                                             const AgentToolResult &result,
                                             const QString &internal) {
    if (!AgentRepairState::isCollectTool(internal)) return;
    if (result.status != AgentToolResult::Status::Ok) return;
    AgentRepairState::Evidence evidence;
    evidence.key = signatureOf(call);
    evidence.tool = internal;
    evidence.fingerprint = m_fingerprint ? m_fingerprint() : QString();
    evidence.summary = result.summary.left(300);
    evidence.capturedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    evidence.data = result.data;  // 只在内存里：`$from` 引用复用的步骤时要用完整 data
    for (const QJsonValue &value : result.data.value(QStringLiteral("evidence")).toArray()) {
        const QString id = value.toObject().value(QStringLiteral("id")).toString();
        if (!id.isEmpty() && !evidence.evidenceIds.contains(id)) evidence.evidenceIds.append(id);
    }
    for (const QJsonValue &value : result.data.value(QStringLiteral("evidenceIds")).toArray()) {
        const QString id = value.toString();
        if (!id.isEmpty() && !evidence.evidenceIds.contains(id)) evidence.evidenceIds.append(id);
    }
    m_repairState.evidence.insert(evidence.key, evidence);

    // 采集类工具顺手把阶段与诊断摘要记下来：这就是"继续"时先读的那一份。
    if (internal == QStringLiteral("diagnostics.crashSnapshot") ||
        internal == QStringLiteral("diagnostics.crash") ||
        internal == QStringLiteral("diagnostics.startup")) {
        QJsonObject diagnosis;
        for (const QString &key : {QStringLiteral("phase"), QStringLiteral("stage"),
                                   QStringLiteral("matchedRules"), QStringLiteral("signature")}) {
            if (!result.data.contains(key)) continue;
            diagnosis.insert(key, result.data.value(key));
        }
        if (!diagnosis.isEmpty()) {
            m_repairState.diagnosis = diagnosis;
            const QString faultType = AgentRepairState::faultTypeOf(diagnosis);
            m_repairState.requiredMilestone = AgentRepairState::milestoneForFault(
                faultType, diagnosis.value(QStringLiteral("stage")).toString());
        }
    }
    if (onRepairStateChanged) onRepairStateChanged(m_repairState);
}

bool AgentExecutionController::reuseValidEvidence(const Agent::ToolCall &call,
                                                  const QString &internal,
                                                  const QString &signature,
                                                  AgentToolResult *out,
                                                  QJsonObject *fullData) {
    Q_UNUSED(call);
    // 只对采集类成立，且必须"指纹算得出来 + 存过同签名的证据 + 指纹没变"。
    if (!AgentRepairState::isCollectTool(internal)) return false;
    if (out == nullptr || !m_fingerprint) return false;
    const auto it = m_repairState.evidence.constFind(signature);
    if (it == m_repairState.evidence.constEnd()) return false;
    const QString current = m_fingerprint();
    if (current.isEmpty() || it->fingerprint.isEmpty() || current != it->fingerprint) return false;

    AgentToolResult result;
    result.status = AgentToolResult::Status::Ok;
    result.summary = QCoreApplication::translate(
                         "AgentExecutionController",
                         "现场未变（%1 当时采的），直接沿用那份证据，没有重新采集。")
                         .arg(internal);
    result.data = QJsonObject{{QStringLiteral("reusedEvidence"), true},
                              {QStringLiteral("tool"), internal},
                              {QStringLiteral("capturedAt"), it->capturedAt},
                              {QStringLiteral("previousSummary"), it->summary},
                              {QStringLiteral("evidenceIds"),
                               QJsonArray::fromStringList(it->evidenceIds)}};
    *out = result;
    if (fullData != nullptr) *fullData = it->data;
    return true;
}

void AgentExecutionController::beginIncident() {
    m_started = true;
    ++m_epoch;
    m_phase = Phase::Collecting;
    m_used.clear();
    m_usedIncident.clear();
    m_cache.clear();
    m_hardFailures.clear();
    m_planRejects = 0;
    m_operations = QJsonArray{};
    m_blocked = QJsonObject{};
    m_stepResults.clear();
    m_approvalCalls.clear();
    m_approvalPlanIndex.clear();
    m_pendingPlanIndex.clear();
    m_lastStateChange.clear();
    // 证据不在这里清：跨回合的旧证据仍是事实（和 `AgentWorkflow` 的口径一致）。
}

void AgentExecutionController::ensureIncident() {
    if (!m_started) beginIncident();
}

QString AgentExecutionController::phaseName() const {
    switch (m_phase) {
    case Phase::Collecting: return QStringLiteral("collecting");
    case Phase::Diagnosing: return QStringLiteral("diagnosing");
    case Phase::SolutionReady: return QStringLiteral("solution_ready");
    case Phase::Blocked: return QStringLiteral("blocked");
    case Phase::Verifying: return QStringLiteral("verifying");
    case Phase::Completed: return QStringLiteral("completed");
    case Phase::Failed: return QStringLiteral("failed");
    }
    return QStringLiteral("collecting");
}

QString AgentExecutionController::phaseLabel() const {
    switch (m_phase) {
    case Phase::Collecting: return QCoreApplication::translate("AgentExecutionController", "收集信息");
    case Phase::Diagnosing: return QCoreApplication::translate("AgentExecutionController", "诊断问题");
    case Phase::SolutionReady: return QCoreApplication::translate("AgentExecutionController", "方案就绪");
    case Phase::Blocked: return QCoreApplication::translate("AgentExecutionController", "受阻");
    case Phase::Verifying: return QCoreApplication::translate("AgentExecutionController", "验证结果");
    case Phase::Completed: return QCoreApplication::translate("AgentExecutionController", "已完成");
    case Phase::Failed: return QCoreApplication::translate("AgentExecutionController", "已失败");
    }
    return {};
}

void AgentExecutionController::noteStateChange(const QString &reason) {
    ++m_epoch;
    m_used.clear();  // 按故障事件计的那一份留着（`m_usedIncident`）
    m_cache.clear();
    m_hardFailures.clear();
    m_lastStateChange = reason;
}

QStringList AgentExecutionController::evidenceIds() const { return m_evidence; }

int AgentExecutionController::budgetFor(const QString &internal) const {
    const auto it = m_limits.perTool.constFind(internal);
    const int base = it == m_limits.perTool.cend() ? 0 : it.value();
    if (base <= 0) return 0;  // 0 = 不限
    return base + m_bonus.value(internal, 0);
}

int AgentExecutionController::usedFor(const QString &internal) const {
    return m_perIncident.contains(internal) ? m_usedIncident.value(internal, 0)
                                            : m_used.value(internal, 0);
}

void AgentExecutionController::countUse(const QString &internal) {
    if (m_perIncident.contains(internal)) {
        m_usedIncident[internal] = m_usedIncident.value(internal, 0) + 1;
        return;
    }
    m_used[internal] = m_used.value(internal, 0) + 1;
}

QStringList AgentExecutionController::knownEvidenceIds() const {
    QStringList known = m_evidence;
    if (m_workflow != nullptr) {
        for (const QString &id : m_workflow->evidenceIds()) {
            if (!known.contains(id)) known.append(id);
        }
    }
    for (auto it = m_repairState.evidence.cbegin(); it != m_repairState.evidence.cend(); ++it) {
        for (const QString &id : it.value().evidenceIds) {
            if (!known.contains(id)) known.append(id);
        }
    }
    return known;
}

QJsonObject AgentExecutionController::statusJson() const {
    QJsonObject budgets;
    for (auto it = m_used.cbegin(); it != m_used.cend(); ++it) {
        budgets.insert(it.key(), QJsonObject{{QStringLiteral("used"), it.value()},
                                             {QStringLiteral("limit"), budgetFor(it.key())}});
    }
    return QJsonObject{
        {QStringLiteral("phase"), phaseName()},
        {QStringLiteral("epoch"), m_epoch},
        {QStringLiteral("budgets"), budgets},
        {QStringLiteral("evidenceIds"), QJsonArray::fromStringList(m_evidence)},
        {QStringLiteral("planRejects"), m_planRejects},
        {QStringLiteral("blocked"), m_blocked},
        {QStringLiteral("lastStateChange"), m_lastStateChange}};
}

QString AgentExecutionController::statusLine(const QString &workflowLine) const {
    QString line = workflowLine;
    if (line.isEmpty()) {
        line = QCoreApplication::translate("AgentExecutionController", "阶段：%1").arg(phaseLabel());
        if (!m_evidence.isEmpty()) {
            line += QStringLiteral(" · ") + QCoreApplication::translate("AgentExecutionController",
                                                                        "证据 %1 条")
                                                .arg(m_evidence.size());
        }
    }
    if (!m_blocked.isEmpty()) {
        line += QStringLiteral(" · ") +
                QCoreApplication::translate("AgentExecutionController", "缺少能力");
    }
    return line;
}

QJsonObject AgentExecutionController::budgetSchema() {
    return objectSchema(
        {QStringLiteral("tool"), QStringLiteral("reason")},
        {{QStringLiteral("tool"), stringField(64)},
         {QStringLiteral("reason"), stringField(300)},
         {QStringLiteral("extraCalls"),
          QJsonObject{{QStringLiteral("type"), QStringLiteral("integer")},
                      {QStringLiteral("minimum"), 1},
                      {QStringLiteral("maximum"), 20}}}});
}

QJsonObject AgentExecutionController::blockedSchema() {
    return objectSchema(
        {QStringLiteral("task"), QStringLiteral("reason"), QStringLiteral("detail")},
        {{QStringLiteral("task"), stringField(200)},
         {QStringLiteral("reason"),
          QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                      {QStringLiteral("enum"),
                       QJsonArray::fromStringList(
                           {QStringLiteral("missing_capability"),
                            QStringLiteral("missing_permission"),
                            QStringLiteral("missing_information"),
                            QStringLiteral("not_retryable")})}}},
         {QStringLiteral("requiredCapability"), stringField(120)},
         {QStringLiteral("detail"), stringField(500)},
         {QStringLiteral("rootCause"),
          QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                      {QStringLiteral("maxLength"), 64},
                      {QStringLiteral("description"),
                       QStringLiteral("Crash rule id in UPPER_SNAKE_CASE, or unknown.")}}},
         {QStringLiteral("status"),
          QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                      {QStringLiteral("enum"),
                       QJsonArray::fromStringList({QStringLiteral("needs_user")})},
                      {QStringLiteral("description"),
                       QStringLiteral("Repair outcome status (only needs_user is allowed when blocked).")}}},
         {QStringLiteral("evidenceIds"),
          QJsonObject{{QStringLiteral("type"), QStringLiteral("array")},
                      {QStringLiteral("maxItems"), 64},
                      {QStringLiteral("items"),
                       QJsonObject{{QStringLiteral("type"), QStringLiteral("string")},
                                   {QStringLiteral("maxLength"), 64}}},
                      {QStringLiteral("description"),
                       QStringLiteral("Evidence ids supporting the diagnosis.")}}}});
}

QJsonArray AgentExecutionController::schemas() const { return collectSchemas(false); }

QJsonArray AgentExecutionController::inventorySchemas() const { return collectSchemas(true); }

QJsonArray AgentExecutionController::collectSchemas(bool fullInventory) const {
    QJsonArray result;
    if (m_inner != nullptr) result = fullInventory ? m_inner->inventorySchemas() : m_inner->schemas();
    const AgentSkill skill = m_workflow != nullptr ? m_workflow->skill() : AgentSkill{};
    const auto append = [&result, &skill, fullInventory](const QString &name, const QString &description,
                                                         const QJsonObject &schema) {
        if (!fullInventory && !skill.allowedTools.isEmpty() && !skill.allows(name)) return;
        AgentToolSpec spec;
        spec.name = name;
        spec.description = description;
        spec.schema = schema;
        result.append(toolSchemaShape(spec));
    };
    append(budgetToolName(),
           QStringLiteral("Request extra calls for a tool's call budget and state the reason. "
                          "Use it only when you really need to look up the same thing again."),
           budgetSchema());
    append(blockedToolName(),
           QStringLiteral("Mark the current subtask as blocked: a missing tool capability, missing permission, "
                          "missing information, or a hard error on the last attempt. "
                          "After marking it, do not keep retrying the same approach."),
           blockedSchema());
    return result;
}

bool AgentExecutionController::handles(const QString &internalName) const {
    if (internalName == budgetToolName() || internalName == blockedToolName()) return true;
    return m_inner != nullptr && m_inner->handles(internalName);
}

QString AgentExecutionController::signatureOf(const Agent::ToolCall &call) {
    QJsonObject sorted;
    QStringList keys = call.arguments.keys();
    keys.sort();
    for (const QString &key : std::as_const(keys)) sorted.insert(key, call.arguments.value(key));
    return AgentToolRegistry::internalName(call.name) + QLatin1Char('\n') +
           QString::fromUtf8(QJsonDocument(sorted).toJson(QJsonDocument::Compact));
}

bool AgentExecutionController::changesState(const QString &internal, AgentRisk risk,
                                            const AgentToolResult &result) {
    if (result.status != AgentToolResult::Status::Ok) return false;
    return isStateChangingTool(internal) || isWriteRisk(risk);
}

void AgentExecutionController::recordOperation(const Agent::ToolCall &call,
                                               const AgentToolResult &result,
                                               const QString &extra) {
    const QString internal = AgentToolRegistry::internalName(call.name);
    QJsonArray ids;
    for (const QJsonValue &value : result.data.value(QStringLiteral("evidence")).toArray()) {
        const QString id = value.toObject().value(QStringLiteral("id")).toString();
        if (id.isEmpty()) continue;
        ids.append(id);
        if (!m_evidence.contains(id)) m_evidence.append(id);
    }
    for (const QJsonValue &value : result.data.value(QStringLiteral("evidenceIds")).toArray()) {
        const QString id = value.toString();
        if (id.isEmpty()) continue;
        ids.append(id);
        if (!m_evidence.contains(id)) m_evidence.append(id);
    }
    QJsonObject operation{
        {QStringLiteral("at"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {QStringLiteral("tool"), internal},
        {QStringLiteral("status"), result.status == AgentToolResult::Status::Ok
                                       ? QStringLiteral("ok")
                                       : QStringLiteral("error")},
        {QStringLiteral("summary"), result.summary.left(300)},
        {QStringLiteral("evidence"), ids}};
    if (!extra.isEmpty()) operation.insert(QStringLiteral("note"), extra);
    m_operations.append(operation);
    while (m_operations.size() > 200) m_operations.removeFirst();
}

void AgentExecutionController::advancePhase(const QString &internal,
                                            const AgentToolResult &result) {
    if (m_phase == Phase::Blocked) return;  // 已经上报阻塞就不再回到"看着在干活"
    if (result.status == AgentToolResult::Status::Error) {
        if (internal == QStringLiteral("repair.finish") ||
            internal == QStringLiteral("workflow.submitPlan")) {
            // 计划被拒/事务收尾失败：不是"诊断失败"，阶段仍由工作流自己说。
        }
        return;
    }
    if (internal == QStringLiteral("workflow.submitPlan")) {
        m_phase = Phase::SolutionReady;
        m_planRejects = 0;
        return;
    }
    if (internal == QStringLiteral("repair.verify") ||
        internal == QStringLiteral("instance.testLaunch")) {
        m_phase = Phase::Verifying;
        return;
    }
    if (internal == QStringLiteral("workflow.finish")) {
        m_phase = Phase::Completed;
        return;
    }
    if (m_phase == Phase::Collecting) {
        if (internal.startsWith(QStringLiteral("diagnostics.")) ||
            internal.startsWith(QStringLiteral("logs.")) ||
            internal == QStringLiteral("crash.readFull")) {
            m_phase = Phase::Diagnosing;
        }
    }
}

AgentToolResult AgentExecutionController::invokeOwnTool(const Agent::ToolCall &call, bool *handled) {
    const QString internal = AgentToolRegistry::internalName(call.name);
    if (handled != nullptr) *handled = false;
    if (internal != budgetToolName() && internal != blockedToolName()) return {};

    AgentToolResult result;
    if (handled != nullptr) *handled = true;
    QString problem;
    const AgentToolSpec spec = internal == budgetToolName()
                                   ? AgentToolSpec{budgetToolName(), QString(),
                                                   QString(), AgentRisk::ReadOnly, budgetSchema()}
                                   : AgentToolSpec{blockedToolName(), QString(),
                                                   QString(), AgentRisk::ReadOnly, blockedSchema()};
    if (!AgentToolRegistry::validateArguments(spec.schema, call.arguments, &problem)) {
        result.status = AgentToolResult::Status::Error;
        result.summary = problem;
        result.error.kind = Agent::ErrorKind::ToolError;
        result.error.message = problem;
        return result;
    }

    if (internal == budgetToolName()) {
        const QString tool = AgentToolRegistry::internalName(
            call.arguments.value(QStringLiteral("tool")).toString());
        const QString reason = call.arguments.value(QStringLiteral("reason")).toString().trimmed();
        const int extra = qBound(1, call.arguments.value(QStringLiteral("extraCalls")).toInt(1), 20);
        const auto it = m_limits.perTool.constFind(tool);
        if (it == m_limits.perTool.cend() || it.value() <= 0) {
            result.status = AgentToolResult::Status::Ok;
            result.summary = QCoreApplication::translate(
                                 "AgentExecutionController", "%1 本来就不限次，不需要申请。")
                                 .arg(tool);
            result.data = QJsonObject{{QStringLiteral("granted"), false}};
            return result;
        }
        m_bonus[tool] = m_bonus.value(tool, 0) + extra;
        result.status = AgentToolResult::Status::Ok;
        result.summary = QCoreApplication::translate(
                             "AgentExecutionController", "已为 %1 追加 %2 次（理由：%3）。")
                             .arg(tool)
                             .arg(extra)
                             .arg(reason);
        result.data = QJsonObject{{QStringLiteral("granted"), true},
                                  {QStringLiteral("tool"), tool},
                                  {QStringLiteral("extraCalls"), extra},
                                  {QStringLiteral("reason"), reason}};
        return result;
    }

    // reportBlocked：记下来，阶段转 Blocked，让后面的重复尝试直接吃闭门羹。
    // 同时告诉工作流“这一路走不通”：否则 `canFinish()` 还要求已批准的计划、步骤全执行、
    // 验证过，于是“受阻后提交报告”必然失败，模型只能反复重提计划（P0 那一条的根因）。
    m_blocked = QJsonObject{
        {QStringLiteral("task"), call.arguments.value(QStringLiteral("task")).toString().left(200)},
        {QStringLiteral("reason"), call.arguments.value(QStringLiteral("reason")).toString()},
        {QStringLiteral("requiredCapability"),
         call.arguments.value(QStringLiteral("requiredCapability")).toString().left(120)},
        {QStringLiteral("detail"),
         call.arguments.value(QStringLiteral("detail")).toString().left(500)}};
    const bool hasRootCause = call.arguments.contains(QStringLiteral("rootCause"));
    const bool hasStatus = call.arguments.contains(QStringLiteral("status"));
    const bool hasEvidenceIds = call.arguments.contains(QStringLiteral("evidenceIds"));
    const QStringList knownEvidence = knownEvidenceIds();
    QStringList citedEvidence;
    QStringList unknownEvidence;
    if (hasEvidenceIds) {
        splitCitedEvidence(call.arguments.value(QStringLiteral("evidenceIds")).toArray(),
                           knownEvidence, &citedEvidence, &unknownEvidence);
    }
    if (hasRootCause) {
        m_blocked.insert(QStringLiteral("rootCause"),
                         call.arguments.value(QStringLiteral("rootCause")).toString());
    }
    if (hasStatus) {
        m_blocked.insert(QStringLiteral("status"),
                         call.arguments.value(QStringLiteral("status")).toString());
    }
    if (hasEvidenceIds) {
        m_blocked.insert(QStringLiteral("citedEvidenceIds"),
                         QJsonArray::fromStringList(citedEvidence));
        m_blocked.insert(QStringLiteral("unknownEvidenceIds"),
                         QJsonArray::fromStringList(unknownEvidence));
    }
    m_phase = Phase::Blocked;
    if (m_workflow != nullptr) {
        m_workflow->markBlocked(call.arguments.value(QStringLiteral("task")).toString().left(200));
    }
    result.status = AgentToolResult::Status::Ok;
    result.summary = QCoreApplication::translate(
                         "AgentExecutionController", "已记为阻塞（%1）；不要再重复尝试同一条路。")
                         .arg(m_blocked.value(QStringLiteral("reason")).toString());
    QJsonObject data{{QStringLiteral("blocked"), m_blocked},
                     {QStringLiteral("evidenceIds"), QJsonArray::fromStringList(knownEvidence)}};
    if (hasRootCause) data.insert(QStringLiteral("rootCause"), m_blocked.value(QStringLiteral("rootCause")));
    if (hasStatus) data.insert(QStringLiteral("status"), m_blocked.value(QStringLiteral("status")));
    if (hasEvidenceIds) {
        data.insert(QStringLiteral("citedEvidenceIds"), QJsonArray::fromStringList(citedEvidence));
        data.insert(QStringLiteral("unknownEvidenceIds"), QJsonArray::fromStringList(unknownEvidence));
    }
    result.data = data;
    return result;
}

AgentToolResult AgentExecutionController::invoke(const Agent::ToolCall &call) {
    ensureIncident();
    const QString internal = AgentToolRegistry::internalName(call.name);

    // 0a. 工具根本不存在：这一条比"模式不允许"更准确，先判。
    const bool ownTool = internal == budgetToolName() || internal == blockedToolName();
    if (!ownTool && (m_inner == nullptr || !m_inner->handles(internal))) {
        AgentToolResult unknown;
        unknown.status = AgentToolResult::Status::Error;
        unknown.summary = QCoreApplication::translate("AgentExecutionController",
                                                     "未知工具：%1。").arg(internal);
        unknown.error.kind = Agent::ErrorKind::ToolError;
        unknown.error.message = unknown.summary;
        recordOperation(call, unknown);
        return unknown;
    }

    // 0b. 白名单对**所有**调用生效，包括这一层自己的两个工具。
    if (m_workflow != nullptr) {
        const AgentSkill skill = m_workflow->skill();
        if (!skill.allowedTools.isEmpty() && !skill.allows(internal)) {
            AgentToolResult denied;
            denied.status = AgentToolResult::Status::Error;
            denied.summary = QCoreApplication::translate(
                                 "AgentExecutionController", "当前模式（%1）不允许调用 %2。")
                                 .arg(skill.name, internal);
            denied.error.kind = Agent::ErrorKind::ToolError;
            denied.error.message = denied.summary;
            recordOperation(call, denied);
            return denied;
        }
    }

    bool ownHandled = false;
    const AgentToolResult ownResult = invokeOwnTool(call, &ownHandled);
    if (ownHandled) {
        recordOperation(call, ownResult);
        return ownResult;
    }

    const auto fail = [&call, this](const QString &message, const QString &hint,
                                    bool hard) {
        AgentToolResult result;
        result.status = AgentToolResult::Status::Error;
        result.summary = message;
        result.error.kind = Agent::ErrorKind::ToolError;
        result.error.message = message;
        result.data = QJsonObject{{QStringLiteral("rejectedBy"), QStringLiteral("executionController")},
                                  {QStringLiteral("hint"), hint},
                                  {QStringLiteral("hardFailure"), hard}};
        if (hard) m_hardFailures.insert(signatureOf(call));
        recordOperation(call, result, hint);
        return result;
    };

    // 2a. 计划参数纠错次数：用完就一律拒绝（不再看具体错在哪）。
    if (internal == QStringLiteral("workflow.submitPlan") &&
        m_planRejects > m_limits.planCorrections) {
        return fail(QCoreApplication::translate(
                        "AgentExecutionController",
                        "计划已经连续 %1 次没通过本地校验，不再接受重新提交。"
                        "请用 workflow.finish 说明缺什么，或先用只读工具补齐信息。")
                        .arg(m_planRejects),
                    QString(), true);
    }

    // 2b. 参数校验：不合法直接回，不派发。错误里带具体字段，模型照着改一次就够了。
    const AgentToolSpec spec = AgentToolRegistry::find(internal);
    if (!spec.name.isEmpty()) {
        QString problem;
        if (!AgentToolRegistry::validateArguments(spec.schema, call.arguments, &problem)) {
            if (internal == QStringLiteral("workflow.submitPlan")) ++m_planRejects;
            return fail(QCoreApplication::translate("AgentExecutionController", "参数无效：%1")
                            .arg(problem),
                        QCoreApplication::translate("AgentExecutionController",
                                                    "按这条错误改正参数后重新提交；"
                                                    "不要原样重试。"),
                        false);
        }
    }

    // 3b. 计划里带执行期引用（`$from`）：现在就把它们换成真值，换不出来就不派发。
    //     典型场景：`workspaceId` 由 `repair.begin` 生成，提交计划时它还不存在。
    Agent::ToolCall routed = call;
    const int planIndex = m_workflow != nullptr ? m_workflow->nextStepIndex() : -1;
    if (m_workflow != nullptr && planIndex >= 0 &&
        planIndex < m_workflow->planSteps().size()) {
        const AgentPlanStep planned = m_workflow->planSteps().at(planIndex);
        if (!planned.deferredArguments.isEmpty() &&
            AgentToolRegistry::internalName(planned.tool) == internal) {
            const AgentPlanArguments::Resolved resolved = AgentPlanArguments::resolve(
                planned.arguments, planned.deferredArguments, m_stepResults);
            if (!resolved.ok) {
                return fail(resolved.problem,
                            QCoreApplication::translate(
                                "AgentExecutionController",
                                "无法填写第 %1 步的参数：%2。请确认被引用的步骤已成功，或将该字段"
                                "改为具体值。")
                                .arg(planIndex + 1)
                                .arg(resolved.failedReference),
                            false);
            }
            routed.arguments = resolved.arguments;
        }
    }

    // 4. 硬错误封口：同一次调用（含参数）上次回的是不可重试的错，就不再执行。
    const QString signature = signatureOf(routed);
    if (m_hardFailures.contains(signature)) {
        return fail(QCoreApplication::translate(
                        "AgentExecutionController",
                        "这次调用上次已经失败且不可重试，不再执行。请换参数或换一条路。"),
                    QString(), false);
    }

    // 4b. 证据仍有效（R12）：采集类工具 + 现场指纹没变 → 回一条短结果，不重跑。
    //     这一条跨回合、跨重启都成立（去重缓存只看进程内的 epoch），所以放在它前面判。
    if (AgentRepairState::isCollectTool(internal)) {
        AgentToolResult reusedEvidence;
        QJsonObject reusedStepData;
        if (reuseValidEvidence(call, internal, signature, &reusedEvidence, &reusedStepData)) {
            // 给模型看的是短结果（不重塞整份旧数据）；`$from` 要的是那一步当时的完整 data，
            // 所以按步号另外记一份，复用过的步骤照样能被后面的步骤引用。
            recordStepResult(routed, reusedStepData, planIndex);
            // 复用这一发没有派发到复合引擎，计划步数得在这里推进：否则计划卡在原地，
            // 后面的步骤会被"须按顺序执行"挡住。
            if (m_workflow != nullptr) m_workflow->recordResult(routed, reusedEvidence);
            recordOperation(routed, reusedEvidence, QStringLiteral("evidence-reused"));
            return reusedEvidence;
        }
    }

    // 5. 重复检测：同一状态、同参数、上次成功过 → 直接回上次结果。
    //    只对读类（只读/联网读）成立 —— 写与启动每次都真执行，去重会让用户以为动过而其实没动。
    const bool dedupeEligible = spec.risk == AgentRisk::ReadOnly || spec.risk == AgentRisk::NetworkRead;
    if (auto cached = m_cache.find(signature);
        dedupeEligible && cached != m_cache.end()) {
        AgentToolResult reused = cached.value();
        reused.summary = QCoreApplication::translate(
                             "AgentExecutionController",
                             "与上次调用完全相同且状态未变，已直接复用上次结果（没有重新执行）。") +
                         (reused.summary.isEmpty() ? QString()
                                                   : QLatin1Char('\n') + reused.summary);
        reused.data.insert(QStringLiteral("reusedRepeat"), true);
        recordOperation(routed, reused, QStringLiteral("reused"));
        // 复用的结果也是“这一步的结果”：后面的 `$from` 可能指向它。
        recordStepResult(routed, reused.data, planIndex);
        // 同证据复用：没有派发到复合引擎，计划步数在这里推进。
        if (m_workflow != nullptr) m_workflow->recordResult(routed, reused);
        return reused;
    }

    // 6. 预算：同一状态下做过的次数用完就要申请，不是硬上限。
    const int limit = budgetFor(internal);
    if (limit > 0 && usedFor(internal) >= limit) {
        return fail(QCoreApplication::translate(
                        "AgentExecutionController",
                        "%1 在当前状态下已经调用 %2 次（预算 %3）。")
                        .arg(internal)
                        .arg(usedFor(internal))
                        .arg(limit),
                    QCoreApplication::translate("AgentExecutionController",
                                                "确实还需要再查，就用 %1 申请追加并写明理由；"
                                                "否则请换一条诊断路径。")
                        .arg(budgetToolName()),
                    false);
    }

    // 7. 写操作必须落到一个明确的工作区（事务开着的时候尤其如此）。
    //    这里看的是**解析后**的参数：`workspaceId` 可能来自上一步的 `$from` 引用。
    if (isWriteRisk(spec.risk) && m_workflow != nullptr && m_workflow->active()) {
        const QString workspaceId = routed.arguments.value(QStringLiteral("workspaceId")).toString();
        // 加载器三兄弟是**受控的真实写入**（有自己的快照与回滚），不属于工作区那一类，
        // 所以不要求 workspaceId；它们的审批与 Auto-safe 拒绝在别处（见 AgentAutoSafe）。
        const bool workspaceBound = internal == QStringLiteral("fs.write") ||
                                    internal == QStringLiteral("mods.setEnabled") ||
                                    internal == QStringLiteral("mods.installFix");
        if (workspaceBound) {
            if (workspaceId.trimmed().isEmpty()) {
                return fail(QCoreApplication::translate(
                                "AgentExecutionController",
                                "%1 必须带 workspaceId（写操作只能落到事务工作区）。").arg(internal),
                            QCoreApplication::translate("AgentExecutionController",
                                                        "先 repair.begin 拿 workspaceId，"
                                                        "再把每一步都带上它。"),
                            false);
            }
        }
    }

    // 8. 派发。内层（复合引擎）还会判白名单、只读、已批准计划与 Auto-safe。
    AgentToolResult result = m_inner->invoke(routed);
    countUse(internal);
    if (result.status == AgentToolResult::Status::Pending) {
        // 异步工具：结果从 sink 回来时再记账；步号先记下，回来时才知道记到哪一步。
        if (planIndex >= 0) m_pendingPlanIndex.insert(signature, planIndex);
        return result;
    }
    if (result.status == AgentToolResult::Status::ApprovalRequired) {
        // 审批卡出去之后这一发就挂起了：调用与步号挂在 approvalId 上，放行时才知道记到哪一步。
        const QString approvalId = result.approval.value(QStringLiteral("approvalId")).toString();
        if (!approvalId.isEmpty()) {
            m_approvalCalls.insert(approvalId, routed);
            m_approvalPlanIndex.insert(approvalId, planIndex);
        }
    }
    onResult(routed, result, planIndex);
    return result;
}

void AgentExecutionController::recordStepResult(const Agent::ToolCall &call,
                                               const QJsonObject &data, int planIndex) {
    if (planIndex < 0 || m_workflow == nullptr) return;
    const QList<AgentPlanStep> steps = m_workflow->planSteps();
    if (planIndex >= steps.size()) return;
    // 只记计划里这一格自己的工具：计划进行中顺手查的别的工具不能占这个步号，
    // 否则后面的 `$from` 会取到不相干的数据。
    if (AgentToolRegistry::internalName(steps.at(planIndex).tool) !=
        AgentToolRegistry::internalName(call.name)) {
        return;
    }
    m_stepResults.append(AgentPlanArguments::StepResult{planIndex, data});
}

void AgentExecutionController::onResult(const Agent::ToolCall &call, AgentToolResult &result,
                                        int planIndex) {
    const QString internal = AgentToolRegistry::internalName(call.name);
    const AgentToolSpec spec = AgentToolRegistry::find(internal);
    const bool wasBlocked = m_phase == Phase::Blocked;

    if (result.status == AgentToolResult::Status::Ok) {
        if (spec.risk == AgentRisk::ReadOnly || spec.risk == AgentRisk::NetworkRead) {
            m_cache.insert(signatureOf(call), result);
        }
        // 只读结果（含审批放行的平台查询）不改现场：不清去重缓存，也不回按状态计的预算。
        if (changesState(internal, spec.risk, result)) noteStateChange(internal);
        // 计划步骤的结果按步号存一份：后面步骤的 `$from` 从这里取值。
        recordStepResult(call, result.data, planIndex);
        recordEvidence(call, result, internal);
        if (internal == QStringLiteral("repair.begin")) {
            noteTransaction(result.data.value(QStringLiteral("transactionId")).toString(),
                            result.data.value(QStringLiteral("workspaceId")).toString());
        }
        if (internal == QStringLiteral("repair.verify") ||
            internal == QStringLiteral("instance.testLaunch")) {
            const QString milestone = result.data.value(QStringLiteral("milestone")).toString();
            if (!milestone.isEmpty() && m_repairState.reachedMilestone != milestone) {
                m_repairState.reachedMilestone = milestone;
                if (onRepairStateChanged) onRepairStateChanged(m_repairState);
            }
        }
        if (internal == QStringLiteral("repair.finish")) {
            // 事务收尾：不管提交还是回滚，先把 id 清掉——留着会把"还有活动事务"说成现状。
            if (!m_repairState.transactionId.isEmpty() || !m_repairState.workspaceId.isEmpty()) {
                m_repairState.transactionId.clear();
                m_repairState.workspaceId.clear();
                if (onRepairStateChanged) onRepairStateChanged(m_repairState);
            }
        }
        if (internal == QStringLiteral("workflow.finish")) {
            const QStringList known = knownEvidenceIds();
            result.data.insert(QStringLiteral("evidenceIds"), QJsonArray::fromStringList(known));
            if (call.arguments.contains(QStringLiteral("evidenceIds"))) {
                QStringList cited;
                QStringList unknown;
                splitCitedEvidence(call.arguments.value(QStringLiteral("evidenceIds")).toArray(),
                                   known, &cited, &unknown);
                result.data.insert(QStringLiteral("citedEvidenceIds"),
                                   QJsonArray::fromStringList(cited));
                result.data.insert(QStringLiteral("unknownEvidenceIds"),
                                   QJsonArray::fromStringList(unknown));
            }
            if (!m_repairState.requiredMilestone.isEmpty()) {
                // 报告结论要带验证结果：没打到原来那个失败上，结论只能是"已修复未验证"。
                result.data.insert(QStringLiteral("verification"), verificationJson());
                if (result.data.value(QStringLiteral("status")).toString() ==
                        QStringLiteral("fixed") &&
                    !milestoneReached()) {
                    result.data.insert(QStringLiteral("status"), QStringLiteral("fixed_unverified"));
                }
            }
        }
    } else if (result.status != AgentToolResult::Status::Pending &&
               result.status != AgentToolResult::Status::ApprovalRequired) {
        // 统一分类（R11）：把"能不能重试/要不要补证据/是不是到此为止"挂到结果上，
        // 封口判据按码走，而不是按 ErrorKind 一个抽屉。
        AgentToolError::annotate(&result);
        const AgentToolError::Info info = AgentToolError::describe(result);
        if (internal == QStringLiteral("workflow.submitPlan") &&
            AgentToolError::classify(result) == AgentToolError::Code::InvalidArguments) {
            ++m_planRejects;
        }
        if (AgentToolError::isTerminal(result) || !info.retryable) {
            m_hardFailures.insert(signatureOf(call));
        }
    }
    if (wasBlocked) m_phase = Phase::Blocked;
    else advancePhase(internal, result);
    // 阶段同步到跨重启的那一份：重启后"继续"要看到上次停在哪。
    setStage(phaseName());
    // 流水在最后记：审批与异步两个出口也要留下这一条。
    recordOperation(call, result);
}

AgentToolResult AgentExecutionController::resolveApproval(const QString &approvalId,
                                                          bool approved) {
    if (m_inner == nullptr) return {};
    const Agent::ToolCall call = m_approvalCalls.take(approvalId);
    const auto pending = m_approvalPlanIndex.constFind(approvalId);
    const int planIndex = pending == m_approvalPlanIndex.cend() ? -1 : pending.value();
    m_approvalPlanIndex.remove(approvalId);
    AgentToolResult result = m_inner->resolveApproval(approvalId, approved);
    if (result.status == AgentToolResult::Status::Pending) {
        // 放行之后又是一发异步：最终结果从 sink 回来，步号先记下。
        if (planIndex >= 0 && !call.name.isEmpty()) {
            m_pendingPlanIndex.insert(signatureOf(call), planIndex);
        }
        return result;
    }
    if (call.name.isEmpty()) return result;  // 不是这一层发起的审批（例如工作流计划卡）
    // 审批放行 / 拒绝的结果照样走统一记账：证据、事务、里程碑、阶段都不断档。
    onResult(call, result, planIndex);
    return result;
}

AgentToolResult AgentExecutionController::resolveSessionApproval(const QString &approvalId) {
    if (m_inner == nullptr) return {};
    const Agent::ToolCall call = m_approvalCalls.take(approvalId);
    const auto pending = m_approvalPlanIndex.constFind(approvalId);
    const int planIndex = pending == m_approvalPlanIndex.cend() ? -1 : pending.value();
    m_approvalPlanIndex.remove(approvalId);
    AgentToolResult result = m_inner->resolveSessionApproval(approvalId);
    if (result.status == AgentToolResult::Status::Pending) {
        if (planIndex >= 0 && !call.name.isEmpty()) {
            m_pendingPlanIndex.insert(signatureOf(call), planIndex);
        }
        return result;
    }
    if (call.name.isEmpty()) return result;
    onResult(call, result, planIndex);
    return result;
}

void AgentExecutionController::cancelPending() {
    m_approvalCalls.clear();
    m_approvalPlanIndex.clear();
    m_pendingPlanIndex.clear();
    if (m_inner != nullptr) m_inner->cancelPending();
}

bool AgentExecutionController::committing() const {
    return m_inner != nullptr && m_inner->committing();
}

void AgentExecutionController::setCompletionSink(AgentToolSink sink) {
    if (m_inner == nullptr) return;
    m_inner->setCompletionSink([this, sink](const Agent::ToolCall &call,
                                            const AgentToolResult &result) {
        AgentToolResult copy = result;
        const QString signature = signatureOf(call);
        const auto pending = m_pendingPlanIndex.constFind(signature);
        const int planIndex = pending == m_pendingPlanIndex.cend() ? -1 : pending.value();
        if (copy.status == AgentToolResult::Status::ApprovalRequired) {
            // 异步工具中途又要审批：这一发从"挂起"转到审批卡，步号跟着走。
            const QString approvalId =
                copy.approval.value(QStringLiteral("approvalId")).toString();
            if (!approvalId.isEmpty()) {
                m_approvalCalls.insert(approvalId, call);
                m_approvalPlanIndex.insert(approvalId, planIndex);
            }
            recordOperation(call, copy);
        } else if (copy.status == AgentToolResult::Status::Pending) {
            recordOperation(call, copy);
        } else {
            m_pendingPlanIndex.remove(signature);
            onResult(call, copy, planIndex);
        }
        if (sink) sink(call, copy);
    });
}
