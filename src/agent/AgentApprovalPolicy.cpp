/**
 * @file AgentApprovalPolicy.cpp
 * @brief 审批矩阵（见 .hpp）。
 */

#include "AgentApprovalPolicy.hpp"

#include "AgentTool.hpp"

#include <QCoreApplication>

namespace AgentApprovalPolicy {

namespace {

bool isWriteRisk(AgentRisk risk) {
    return risk == AgentRisk::Write || risk == AgentRisk::Destructive ||
           risk == AgentRisk::Command || risk == AgentRisk::ExternalMcp;
}

bool isAutoSafeRisk(AgentRisk risk) {
    return risk == AgentRisk::Write || risk == AgentRisk::Destructive ||
           risk == AgentRisk::Command;
}

QString argumentText(const Agent::ToolCall &call, const char *key) {
    return call.arguments.value(QLatin1String(key)).toString().trimmed();
}

bool isWorldPath(const QString &path) {
    const QString normalized = path.trimmed().toLower();
    return normalized == QStringLiteral("saves") || normalized.startsWith(QStringLiteral("saves/")) ||
           normalized.startsWith(QStringLiteral("saves\\"));
}

int launchCountOf(const Agent::ToolCall &call) {
    const QString name = AgentToolRegistry::internalName(call.name);
    if (name == QStringLiteral("mods.bisect")) {
        int value = call.arguments.value(QStringLiteral("maxLaunches")).toInt(8);
        if (value <= 0) value = 8;
        return qBound(1, value, 20);
    }
    if (name == QStringLiteral("instance.testLaunch") || name == QStringLiteral("repair.verify")) {
        int value = call.arguments.value(QStringLiteral("repeat")).toInt(1);
        if (value <= 0) value = 1;
        return qBound(1, value, 3);
    }
    return 0;
}

QString translate(const char *text) {
    return QCoreApplication::translate("AgentApprovalPolicy", text);
}

}  // namespace

bool isWorkspaceBoundTool(const QString &name) {
    return name == QStringLiteral("fs.write") || name == QStringLiteral("mods.setEnabled") ||
           name == QStringLiteral("mods.installFix");
}

Tier tierOf(const QString &toolName, AgentRisk risk, const QString &workspaceId) {
    // 六档按"它会动到哪一层盘"分，不是按风险等级分。风险等级只用来兜底。
    //
    // 为什么单独分"真实 versions/ 写入"与"共享 libraries/ 写入"：两者都动盘，
    // 但后者修的是所有实例共用的一份库，一个实例修坏就一起坏，不能让一次会话放行批量生效。
    if (toolName.startsWith(QStringLiteral("loader."))) return Tier::RealVersionWrite;
    if (toolName == QStringLiteral("instance.repairCore")) return Tier::SharedLibraryWrite;
    // 联网工具单独一档：它是唯一实现了"本会话允许此来源"的一档（`AgentWebTools`）。
    // 平台查询与外部 MCP 的卡上不给这个按钮，点了也没有对应的实现。
    if (toolName == QStringLiteral("web.search") || toolName == QStringLiteral("web.fetch")) {
        return Tier::WebSource;
    }
    if (risk == AgentRisk::ReadOnly) return Tier::LocalRead;
    // 外部 MCP 单列：工具由第三方服务器声明，不能按"平台查询"给会话级放行。
    if (risk == AgentRisk::ExternalMcp) return Tier::ExternalMcp;
    if (risk == AgentRisk::NetworkRead) return Tier::PlatformQuery;
    if (toolName == QStringLiteral("command.diagnose")) return Tier::LocalRead;
    // 写类：**只有带工作区的**才算工作区修改（改的是副本）。不带 workspaceId 的写
    // 直接落到真实实例上，比工作区那一档重，按真实写入处理 —— 这一条不能放宽，
    // 放宽一次就等于给"跨工作区/原实例写入"开了会话级放行的口子。
    if (risk == AgentRisk::Write || risk == AgentRisk::Destructive || risk == AgentRisk::Command) {
        if (!workspaceId.isEmpty()) return Tier::WorkspaceWrite;
        return Tier::RealVersionWrite;
    }
    return Tier::LocalRead;
}

TierInfo infoFor(Tier tier, bool strictEgress) {
    TierInfo info;
    info.tier = tier;
    switch (tier) {
    case Tier::LocalRead:
        info.key = QStringLiteral("local_read");
        info.autoApprove = true;
        info.sessionScoped = false;
        info.batchForbidden = false;
        break;
    case Tier::PlatformQuery:
        info.key = QStringLiteral("platform_query");
        info.autoApprove = false;
        info.sessionScoped = false;
        info.batchForbidden = false;
        break;
    case Tier::WebSource:
        info.key = QStringLiteral("web_source");
        info.autoApprove = false;
        info.sessionScoped = true;
        info.batchForbidden = false;
        break;
    case Tier::WorkspaceWrite:
        info.key = QStringLiteral("workspace_write");
        info.autoApprove = false;
        info.sessionScoped = false;
        info.batchForbidden = false;
        break;
    case Tier::ExternalMcp:
        info.key = QStringLiteral("external_mcp");
        info.autoApprove = false;
        info.sessionScoped = false;
        info.batchForbidden = true;
        break;
    case Tier::RealVersionWrite:
        info.key = QStringLiteral("real_version_write");
        info.autoApprove = false;
        info.sessionScoped = false;
        info.batchForbidden = true;
        break;
    case Tier::SharedLibraryWrite:
        info.key = QStringLiteral("shared_library_write");
        info.autoApprove = false;
        info.sessionScoped = false;
        info.batchForbidden = true;
        break;
    }
    // 严格外发模式（D11）：连元数据都要逐次确认，会话放行一律不给。
    if (strictEgress) info.sessionScoped = false;
    return info;
}

bool allowsSessionApproval(const QString &toolName, const QString &workspaceId) {
    const TierInfo info = infoFor(tierOf(toolName, AgentToolRegistry::find(toolName).risk, workspaceId));
    return info.sessionScoped;
}

bool allowsSessionApproval(const QString &toolName) {
    return allowsSessionApproval(toolName, QString());
}

Verdict decide(const Agent::ToolCall &call, const Context &context) {
    Verdict verdict;
    const QString name = AgentToolRegistry::internalName(call.name);
    const AgentToolSpec spec = AgentToolRegistry::find(name);
    AgentRisk risk = spec.risk;
    // 不在注册表里的工具也要先走技能白名单：否则自定义工具会绕过计划/只读闸。
    bool unregistered = false;
    if (spec.name.isEmpty()) {
        if (name.startsWith(QStringLiteral("mcp__"))) {
            risk = AgentRisk::ExternalMcp;
        } else if (name == QStringLiteral("workflow.requestBudget") ||
                   name == QStringLiteral("workflow.reportBlocked")) {
            risk = AgentRisk::ReadOnly;
        } else {
            unregistered = true;
        }
    }

    const QString workspaceId = argumentText(call, "workspaceId");
    const TierInfo tier = infoFor(tierOf(name, risk, workspaceId), context.strictEgress);
    verdict.tier = tier.tier;
    verdict.sessionAllowAvailable = tier.sessionScoped;
    verdict.batchForbidden = tier.batchForbidden;

    const auto block = [&verdict](BlockKind kind, const QString &reason) {
        verdict.action = Action::Block;
        verdict.blockKind = kind;
        verdict.reason = reason;
        return verdict;
    };
    const auto allow = [&verdict]() {
        verdict.action = Action::Allow;
        verdict.blockKind = BlockKind::None;
        verdict.reason.clear();
        return verdict;
    };
    const auto ask = [&verdict](const QString &reason = QString()) {
        verdict.action = Action::AskUser;
        verdict.blockKind = BlockKind::None;
        verdict.reason = reason;
        return verdict;
    };

    // 1. 技能白名单、只读模式、失败阶段与计划/步序闸。顺序与复合层原实现一致。
    if (context.checkWorkflowGate) {
        if (!context.skill.allows(name)) {
            return block(BlockKind::WorkflowGate,
                         QCoreApplication::translate("AgentCompositeToolEngine", "当前模式（%1）不允许调用 %2。")
                             .arg(context.skill.name, name));
        }
        if (context.workflowActive) {
            if (context.skill.readOnly && isWriteRisk(risk)) {
                return block(BlockKind::WorkflowGate,
                             QCoreApplication::translate("AgentCompositeToolEngine", "当前模式（%1）为只读，不能执行写操作。")
                                 .arg(context.skill.name));
            }
            // rollback 是失败后的收尾动作；commit 仍由工具自己要求和验证证据与逐次审批。
            if (name != QStringLiteral("repair.finish")) {
                if (context.workflowStage == AgentWorkflowStage::Failed &&
                    name != QStringLiteral("workflow.finish") && isWriteRisk(risk)) {
                    return block(BlockKind::WorkflowGate,
                                 QCoreApplication::translate("AgentCompositeToolEngine", "工作流已失败，不能继续写入。请说明失败原因并重新提交计划。"));
                }
                if (context.skill.requiresPlan && isWriteRisk(risk)) {
                    if (context.autoSafeEnabled) {
                        // Auto-safe 开着 = 全自动：计划审批与按步执行这两道闸不再拦。
                    } else if (!context.planApproved) {
                        return block(BlockKind::WorkflowGate,
                                     QCoreApplication::translate("AgentCompositeToolEngine", "修复计划尚未批准。请先用 workflow.submitPlan 提交计划。"));
                    } else if (!context.inPlanStep) {
                        if (context.planExhausted) {
                            return block(BlockKind::WorkflowGate,
                                         QCoreApplication::translate("AgentCompositeToolEngine", "计划中的步骤已全部执行，不能继续写入。请先验证并提交报告。"));
                        }
                        return block(BlockKind::WorkflowGate,
                                     QCoreApplication::translate("AgentCompositeToolEngine", "计划须按顺序执行：当前第 %1 步为 %2，不是 %3。")
                                         .arg(context.nextStepIndex + 1)
                                         .arg(context.expectedPlanTool, name));
                    }
                }
            }
        }
    }

    // 1b. 不在注册表里的工具：白名单（上面那一关）放行之后才按未知工具拒绝。
    if (unregistered) return block(BlockKind::Precondition, translate("未知工具。"));

    // 2. D11 的硬阻断由策略表达原因，检测仍留在文件/外发策略里。
    if (context.hasEgressDecision && context.egressDecision == AgentEgressPolicy::Decision::Block) {
        return block(BlockKind::Egress, context.egressReason);
    }

    // 3. 工作区与事务前置条件。控制器只传 workflowActive，子引擎再补活动事务事实。
    if (context.workflowActive && isWorkspaceBoundTool(name) && workspaceId.isEmpty()) {
        return block(BlockKind::Precondition,
                     QCoreApplication::translate("AgentExecutionController", "%1 必须带 workspaceId（写操作只能落到事务工作区）。").arg(name));
    }
    if (context.checkPreconditions) {
        if (name == QStringLiteral("command.diagnose") && !context.diagnoseCommandsEnabled) {
            return block(BlockKind::Precondition,
                         QCoreApplication::translate("AgentCommandTools", "诊断命令默认关闭，需先在智能体设置中开启「允许诊断命令」。"));
        }
        if (context.hasActiveTransaction) {
            if (isWorkspaceBoundTool(name) && workspaceId.isEmpty()) {
                const QString reason = name == QStringLiteral("fs.write")
                                           ? QCoreApplication::translate("AgentFileToolEngine", "修复事务进行中，不能直接写入原实例。请带 workspaceId 写入工作区。")
                                           : name == QStringLiteral("mods.setEnabled")
                                               ? QCoreApplication::translate("AgentLauncherTools", "修复事务进行中，不能直接修改原实例。请带 workspaceId 调用。")
                                               : QCoreApplication::translate("AgentModToolEngine", "模组修复只写事务工作区：先 repair.begin，再带 workspaceId 调这里。");
                return block(BlockKind::Precondition, reason);
            }
            if (name == QStringLiteral("settings.set") && workspaceId.isEmpty()) {
                return block(BlockKind::Precondition,
                             QCoreApplication::translate("AgentLauncherTools", "修复事务进行中，不能直接修改启动器设置。请带 workspaceId 调用。"));
            }
            if (name == QStringLiteral("backup.restore")) {
                return block(BlockKind::Precondition,
                             QCoreApplication::translate("AgentLauncherTools", "修复事务进行中，不能直接恢复备份。请先提交或回滚事务。"));
            }
            if (name == QStringLiteral("instance.repairCore")) {
                return block(BlockKind::Precondition,
                             QCoreApplication::translate("AgentModToolEngine", "事务活动期间不能改共享库/资源；先提交或回滚事务。"));
            }
        }
        // 模组修复与二分只写事务工作区：没有活动事务时在这里拒绝，不能落到 Auto-safe。
        if ((name == QStringLiteral("mods.installFix") || name == QStringLiteral("mods.bisect")) &&
            !context.hasActiveTransaction) {
            return block(BlockKind::Precondition,
                         QCoreApplication::translate("AgentModToolEngine", "模组修复与二分只写事务工作区：先 repair.begin，再带 workspaceId 调用。"));
        }
    }

    // 4. 文件/状态已经是目标态：noop 不是一次写，不弹卡，也不受 Auto-safe 硬禁止影响。
    if (context.operationNoop &&
        (name == QStringLiteral("mods.setEnabled") || name == QStringLiteral("loader.attach"))) {
        return allow();
    }

    // 5. play 模式只有安装要卡；启动已有实例与平台查询都自动。
    if (name.startsWith(QStringLiteral("play.")) && name != QStringLiteral("play.install")) {
        return allow();
    }

    // 6. Auto-safe 只担保写/启动类工具；NetworkRead 与外部 MCP 仍走各自的审批。
    if (context.autoSafeEnabled && isAutoSafeRisk(risk)) {
        if (name == QStringLiteral("settings.set")) {
            const QString key = argumentText(call, "key");
            if (key == QStringLiteral("java.path") || key == QStringLiteral("args.extraJvm")) {
                return block(BlockKind::AutoSafeDeny,
                             QCoreApplication::translate("AgentAutoSafe", "这个设置键能改变游戏用哪段代码，Auto-safe 不放行：%1").arg(key));
            }
            verdict.autoSafeApplied = true;
            return allow();
        }
        if (name == QStringLiteral("fs.write")) {
            const QString path = argumentText(call, "path");
            if (isWorldPath(path)) return block(BlockKind::AutoSafeDeny, QCoreApplication::translate("AgentAutoSafe", "世界/存档不在事务授权范围"));
            if (path.contains(QStringLiteral(".."))) {
                return block(BlockKind::AutoSafeDeny, QCoreApplication::translate("AgentAutoSafe", "路径里带 .. 不在授权范围"));
            }
            if (context.autoSafeWorkspaceId.isEmpty()) {
                return block(BlockKind::AutoSafeDeny,
                             QCoreApplication::translate("AgentAutoSafe", "Auto-safe 下的写入必须先 repair.begin 打开事务工作区"));
            }
            if (workspaceId != context.autoSafeWorkspaceId) {
                return block(BlockKind::AutoSafeDeny, QCoreApplication::translate("AgentAutoSafe", "写入必须落在本事务的工作区里"));
            }
            verdict.autoSafeApplied = true;
            return allow();
        }
        if (name == QStringLiteral("mods.setEnabled") || name == QStringLiteral("mods.installFix")) {
            if (context.autoSafeWorkspaceId.isEmpty()) {
                return block(BlockKind::AutoSafeDeny,
                             QCoreApplication::translate("AgentAutoSafe", "Auto-safe 下的模组改动必须先 repair.begin 打开事务工作区"));
            }
            if (workspaceId != context.autoSafeWorkspaceId) {
                return block(BlockKind::AutoSafeDeny, QCoreApplication::translate("AgentAutoSafe", "模组改动必须落在本事务的工作区里"));
            }
            verdict.autoSafeApplied = true;
            return allow();
        }
        if (name == QStringLiteral("backup.create")) {
            verdict.autoSafeApplied = true;
            return allow();
        }
        if (name == QStringLiteral("backup.restore") || name == QStringLiteral("instance.repairCore") ||
            name.startsWith(QStringLiteral("loader."))) {
            return block(BlockKind::AutoSafeDeny,
                         QCoreApplication::translate("AgentAutoSafe", "这个操作不在 Auto-safe 范围（会动原实例或共享库）"));
        }
        if (name == QStringLiteral("instance.testLaunch") || name == QStringLiteral("repair.verify") ||
            name == QStringLiteral("mods.bisect")) {
            verdict.autoSafeApplied = true;
            verdict.autoSafeLaunches = launchCountOf(call);
            return allow();
        }
        if (name.startsWith(QStringLiteral("repair."))) {
            verdict.autoSafeApplied = true;
            return allow();
        }
        return ask(QCoreApplication::translate("AgentAutoSafe", "工具 %1 不在 Auto-safe 的授权类型里").arg(name));
    }

    if (name == QStringLiteral("play.install")) return ask();

    // 7. 其余工具前置条件与现行特例。
    if (name == QStringLiteral("workflow.submitPlan") && !context.planSubmissionAllowed) {
        return block(BlockKind::Precondition, QCoreApplication::translate("AgentWorkflow", "当前模式仅限只读，不能提交修复计划。"));
    }
    if (name == QStringLiteral("repair.verify")) return allow();
    if (name == QStringLiteral("repair.finish")) {
        return argumentText(call, "action") == QStringLiteral("rollback") ? allow() : ask();
    }
    if (name == QStringLiteral("workflow.submitPlan")) return context.planReused ? allow() : ask();
    if (name == QStringLiteral("web.search") || name == QStringLiteral("web.fetch")) {
        if (!context.strictEgress && context.webHostSessionAllowed) return allow();
        return ask();
    }
    if (name == QStringLiteral("mods.analyzeCompatibility") ||
        name == QStringLiteral("mods.verifyFiles")) {
        const bool platformQuery =
            name == QStringLiteral("mods.analyzeCompatibility")
                ? !call.arguments.value(QStringLiteral("offline")).toBool(false)
                : call.arguments.value(QStringLiteral("platform")).toBool(false);
        if (!platformQuery || !context.modHostAvailable) return allow();
        if (!context.strictEgress && context.modPlatformSessionApproved) return allow();
        return ask();
    }
    if (name == QStringLiteral("mods.listVersions") ||
        name == QStringLiteral("mods.resolveProject") ||
        name == QStringLiteral("mods.resolveCompatibleSet")) {
        return ask();
    }
    if (name == QStringLiteral("fs.listNames")) return ask();
    if (isWriteRisk(risk)) return ask();
    if (context.hasEgressDecision &&
        context.egressDecision == AgentEgressPolicy::Decision::Confirm) {
        return ask();
    }
    return allow();
}

Decision decide(const QString &toolName, AgentRisk risk, bool egressNeedsConfirmation) {
    // 方案 P9/P10：`play.*` 只出现在 `play` 技能的白名单里，按工具名特判就等于按模式限定。
    // 启动已有实例与启动器自家的平台查询都自动；新建实例是「确认一次」，逐次审批。
    if (toolName.startsWith(QStringLiteral("play."))) {
        return toolName == QStringLiteral("play.install") ? Decision::PerAction : Decision::Auto;
    }
    if (risk == AgentRisk::Write || risk == AgentRisk::Destructive ||
        risk == AgentRisk::Command || risk == AgentRisk::ExternalMcp) {
        return Decision::PerAction;
    }
    if (egressNeedsConfirmation) return Decision::PerAction;
    if (toolName == QStringLiteral("fs.listNames")) return Decision::PerAction;
    return Decision::Auto;
}

QJsonObject request(const QString &toolName, const QString &displayName, const QString &target,
                    const QString &summary, const QString &preview, const QString &diff,
                    const QString &backupHint, const QJsonObject &egress, bool strictEgress) {
    return requestForTool(toolName, QString(), displayName, target, summary, preview, diff,
                          backupHint, egress, strictEgress);
}

QJsonObject requestForTool(const QString &toolName, const QString &workspaceId,
                          const QString &displayName, const QString &target,
                          const QString &summary, const QString &preview, const QString &diff,
                          const QString &backupHint, const QJsonObject &egress,
                          bool strictEgress) {
    // 审批卡上把档位摆出来：同一句"允许"在不同档上的后果不一样，用户有权知道。
    const TierInfo tier = infoFor(tierOf(toolName, AgentToolRegistry::find(toolName).risk, workspaceId),
                                  strictEgress);
    return QJsonObject{
        {QStringLiteral("schema"), 1},
        {QStringLiteral("tool"), toolName},
        {QStringLiteral("displayName"), displayName},
        {QStringLiteral("target"), target},
        {QStringLiteral("summary"), summary},
        {QStringLiteral("preview"), preview},
        {QStringLiteral("diff"), diff},
        {QStringLiteral("backupHint"), backupHint},
        {QStringLiteral("egress"), egress},
        {QStringLiteral("approvalTier"), tier.key},
        {QStringLiteral("batchForbidden"), tier.batchForbidden},
        {QStringLiteral("sessionAllowAvailable"), tier.sessionScoped},
    };
}

bool approvalRequestLooksPersisted(const QJsonObject &object) {
    return object.value(QStringLiteral("schema")).toInt() > 0 &&
           !object.value(QStringLiteral("tool")).toString().isEmpty() &&
           !object.contains(QStringLiteral("approved"));
}

}  // namespace AgentApprovalPolicy
