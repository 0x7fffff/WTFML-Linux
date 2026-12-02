/**
 * @file AgentApprovalMatrixTests.cpp
 * @brief #261 B1：用纯决策矩阵钉死统一审批入口的现行行为。
 */

#include "Support.hpp"

#include "agent/AgentApprovalPolicy.hpp"
#include "agent/AgentSkill.hpp"

#include <QStringList>

namespace {

using AgentApprovalPolicy::Action;
using AgentApprovalPolicy::BlockKind;
using AgentApprovalPolicy::Context;
using AgentApprovalPolicy::Verdict;

Agent::ToolCall callFor(const QString &name, const QJsonObject &arguments = {}) {
    Agent::ToolCall call;
    call.id = QStringLiteral("approval-matrix");
    call.name = name;
    call.arguments = arguments;
    return call;
}

Context baseContext() {
    Context context;
    context.sessionId = QStringLiteral("session-1");
    context.instanceId = QStringLiteral("inst-1");
    context.modHostAvailable = true;
    context.diagnoseCommandsEnabled = true;
    return context;
}

Context generalContext() {
    Context context = baseContext();
    context.skill = AgentSkillRegistry::find(QStringLiteral("general"));
    context.checkWorkflowGate = true;
    return context;
}

Context directContext() {
    Context context = baseContext();
    context.checkWorkflowGate = false;
    return context;
}

Context planContext(const QString &tool, bool approved = true, bool inStep = true) {
    Context context = baseContext();
    context.skill = AgentSkillRegistry::find(QStringLiteral("crash-rescue"));
    context.checkWorkflowGate = true;
    context.workflowActive = true;
    context.workflowStage = AgentWorkflowStage::Execute;
    context.planApproved = approved;
    context.inPlanStep = inStep;
    context.expectedPlanTool = tool;
    context.nextStepIndex = 0;
    return context;
}

Context autoSafeContext() {
    Context context = planContext(QString(), false, false);
    context.workflowActive = false;
    context.autoSafeEnabled = true;
    context.autoSafeWorkspaceId = QStringLiteral("ws-1");
    context.checkPreconditions = false;
    return context;
}

void expectVerdict(const QString &label, const Agent::ToolCall &call, const Context &context,
                   Action action, BlockKind blockKind = BlockKind::None) {
    const Verdict verdict = AgentApprovalPolicy::decide(call, context);
    check(verdict.action == action && verdict.blockKind == blockKind, label,
          QStringLiteral("action=%1 block=%2 reason=%3")
              .arg(int(verdict.action))
              .arg(int(verdict.blockKind))
              .arg(verdict.reason));
}

void expectAllow(const QString &label, const Agent::ToolCall &call, const Context &context) {
    expectVerdict(label, call, context, Action::Allow);
}

void expectAsk(const QString &label, const Agent::ToolCall &call, const Context &context) {
    expectVerdict(label, call, context, Action::AskUser);
}

void expectBlock(const QString &label, const Agent::ToolCall &call, const Context &context,
                 BlockKind blockKind) {
    expectVerdict(label, call, context, Action::Block, blockKind);
}

}  // namespace

void runAgentApprovalMatrixTests() {
    // 本地只读：标准外发自动，严格外发逐次；无外发闸的只读工具严格模式也自动。
    const QStringList localReads{
        QStringLiteral("fs.list"), QStringLiteral("fs.read"), QStringLiteral("artifact.read"),
        QStringLiteral("instance.list"), QStringLiteral("instance.context"),
        QStringLiteral("diagnostics.startup"), QStringLiteral("logs.tail"),
        QStringLiteral("crash.list"), QStringLiteral("crash.readFull"),
        QStringLiteral("instance.integrity"), QStringLiteral("mods.list"),
        QStringLiteral("mods.dependencyGraph"), QStringLiteral("mods.listIssues"),
        QStringLiteral("repair.diff"), QStringLiteral("settings.get"), QStringLiteral("java.list"),
        QStringLiteral("memory.suggest"), QStringLiteral("backup.list"),
        QStringLiteral("upgrade.inspect"), QStringLiteral("loader.listVersions"),
        QStringLiteral("loader.inspect"), QStringLiteral("loader.verify")};
    for (const QString &name : localReads) {
        Context context = directContext();
        context.hasEgressDecision = true;
        context.egressDecision = AgentEgressPolicy::Decision::Auto;
        expectAllow(QStringLiteral("审批矩阵：%1 标准外发自动").arg(name), callFor(name), context);
        context.strictEgress = true;
        context.egressDecision = AgentEgressPolicy::Decision::Confirm;
        expectAsk(QStringLiteral("审批矩阵：%1 严格外发逐次").arg(name), callFor(name), context);
        expectAllow(QStringLiteral("审批矩阵：%1 计划内只读自动").arg(name), callFor(name),
                    planContext(name));
    }

    const QStringList noEgressReads{QStringLiteral("repair.status"),
                                    QStringLiteral("launcher.openPage"),
                                    QStringLiteral("upgrade.openWizard"),
                                    QStringLiteral("workflow.finish"),
                                    QStringLiteral("workflow.requestBudget"),
                                    QStringLiteral("workflow.reportBlocked")};
    for (const QString &name : noEgressReads) {
        Context context = directContext();
        context.strictEgress = true;
        expectAllow(QStringLiteral("审批矩阵：%1 无外发闸严格模式自动").arg(name), callFor(name),
                    context);
    }

    const QStringList confirmedReads{QStringLiteral("fs.read"), QStringLiteral("fs.listNames"),
                                     QStringLiteral("instance.list"), QStringLiteral("crash.list"),
                                     QStringLiteral("mods.list")};
    for (const QString &name : confirmedReads) {
        Context context = directContext();
        context.hasEgressDecision = true;
        context.egressDecision = AgentEgressPolicy::Decision::Confirm;
        expectAsk(QStringLiteral("审批矩阵：%1 需外发确认").arg(name), callFor(name), context);
    }

    {
        Context context = generalContext();
        context.hasEgressDecision = true;
        context.egressDecision = AgentEgressPolicy::Decision::Block;
        context.egressReason = QStringLiteral("凭据或二进制");
        expectBlock("审批矩阵：凭据/二进制读取硬阻断",
                    callFor(QStringLiteral("fs.read"), {{QStringLiteral("path"), QStringLiteral(".env")}}),
                    context, BlockKind::Egress);
        expectBlock("审批矩阵：非白名单写路径硬阻断",
                    callFor(QStringLiteral("fs.write"),
                            {{QStringLiteral("path"), QStringLiteral("saves/level.dat")},
                             {QStringLiteral("workspaceId"), QStringLiteral("ws-1")}}),
                    context, BlockKind::Egress);
        Context planOut = planContext(QStringLiteral("fs.write"), false, false);
        planOut.hasEgressDecision = true;
        planOut.egressDecision = AgentEgressPolicy::Decision::Block;
        expectBlock("审批矩阵：计划外写先被工作流闸拒绝", callFor(QStringLiteral("fs.write")),
                    planOut, BlockKind::WorkflowGate);
    }

    // 写工具与 noop。
    const QJsonObject writeArgs{{QStringLiteral("path"), QStringLiteral("config/a.toml")},
                                {QStringLiteral("content"), QStringLiteral("{}")},
                                {QStringLiteral("workspaceId"), QStringLiteral("ws-1")}};
    const QJsonObject modArgs{{QStringLiteral("fileName"), QStringLiteral("a.jar")},
                              {QStringLiteral("enabled"), false},
                              {QStringLiteral("workspaceId"), QStringLiteral("ws-1")}};
    const QJsonObject settingsArgs{{QStringLiteral("key"), QStringLiteral("memory.xmx")},
                                   {QStringLiteral("value"), QStringLiteral("4096")}};
    expectAsk("审批矩阵：general 配置写逐次", callFor(QStringLiteral("fs.write"), writeArgs),
              generalContext());
    expectAsk("审批矩阵：计划内配置写逐次", callFor(QStringLiteral("fs.write"), writeArgs),
              planContext(QStringLiteral("fs.write")));
    expectBlock("审批矩阵：计划外配置写被工作流闸拒绝",
                callFor(QStringLiteral("fs.write"), writeArgs),
                planContext(QStringLiteral("fs.write"), false, false), BlockKind::WorkflowGate);
    expectAllow("审批矩阵：Auto-safe 同工作区配置写自动",
                callFor(QStringLiteral("fs.write"), writeArgs), autoSafeContext());
    expectBlock("审批矩阵：Auto-safe 异工作区配置写拒绝",
                callFor(QStringLiteral("fs.write"),
                        {{QStringLiteral("path"), QStringLiteral("config/a.toml")},
                         {QStringLiteral("workspaceId"), QStringLiteral("ws-2")}}),
                autoSafeContext(), BlockKind::AutoSafeDeny);
    {
        Context context = directContext();
        context.hasActiveTransaction = true;
        expectBlock("审批矩阵：活动事务缺 workspaceId 拒绝直写",
                    callFor(QStringLiteral("fs.write"),
                            {{QStringLiteral("path"), QStringLiteral("config/a.toml")}}),
                    context, BlockKind::Precondition);
    }

    expectAsk("审批矩阵：模组启停逐次", callFor(QStringLiteral("mods.setEnabled"), modArgs),
              generalContext());
    expectAllow("审批矩阵：Auto-safe 模组启停自动",
                callFor(QStringLiteral("mods.setEnabled"), modArgs), autoSafeContext());
    {
        Context noop = directContext();
        noop.operationNoop = true;
        expectAllow("审批矩阵：模组已是目标状态 noop 自动",
                    callFor(QStringLiteral("mods.setEnabled"), modArgs), noop);
        Context planOut = planContext(QStringLiteral("mods.setEnabled"), false, false);
        planOut.operationNoop = true;
        expectBlock("审批矩阵：计划外 noop 仍被工作流闸拒绝",
                    callFor(QStringLiteral("mods.setEnabled"), modArgs), planOut,
                    BlockKind::WorkflowGate);
    }

    const QJsonObject installFixArgs{{QStringLiteral("projectId"), QStringLiteral("proj-1")},
                                     {QStringLiteral("workspaceId"), QStringLiteral("ws-1")}};
    {
        Context context = directContext();
        context.hasActiveTransaction = true;
        expectAsk("审批矩阵：事务内模组修复逐次",
                  callFor(QStringLiteral("mods.installFix"), installFixArgs), context);
        expectAllow("审批矩阵：Auto-safe 模组修复自动",
                    callFor(QStringLiteral("mods.installFix"), installFixArgs), autoSafeContext());
        context.hasActiveTransaction = false;
        expectBlock("审批矩阵：无事务模组修复前置拒绝",
                    callFor(QStringLiteral("mods.installFix"), installFixArgs), context,
                    BlockKind::Precondition);
    }

    expectAsk("审批矩阵：普通设置写逐次", callFor(QStringLiteral("settings.set"), settingsArgs),
              generalContext());
    expectAllow("审批矩阵：Auto-safe 普通设置写自动",
                callFor(QStringLiteral("settings.set"), settingsArgs), autoSafeContext());
    expectBlock("审批矩阵：Auto-safe 禁止改 Java 路径",
                callFor(QStringLiteral("settings.set"),
                        {{QStringLiteral("key"), QStringLiteral("java.path")},
                         {QStringLiteral("value"), QStringLiteral("java.exe")}}),
                autoSafeContext(), BlockKind::AutoSafeDeny);
    expectBlock("审批矩阵：Auto-safe 禁止改 extraJvm",
                callFor(QStringLiteral("settings.set"),
                        {{QStringLiteral("key"), QStringLiteral("args.extraJvm")},
                         {QStringLiteral("value"), QStringLiteral("-Xmx1G")}}),
                autoSafeContext(), BlockKind::AutoSafeDeny);
    {
        Context context = directContext();
        context.hasActiveTransaction = true;
        expectBlock("审批矩阵：活动事务缺 workspaceId 拒绝直写设置",
                    callFor(QStringLiteral("settings.set"), settingsArgs), context,
                    BlockKind::Precondition);
    }

    expectAsk("审批矩阵：创建备份逐次", callFor(QStringLiteral("backup.create")), generalContext());
    expectAllow("审批矩阵：Auto-safe 创建备份自动", callFor(QStringLiteral("backup.create")),
                autoSafeContext());
    expectAsk("审批矩阵：恢复备份逐次", callFor(QStringLiteral("backup.restore")), directContext());
    expectBlock("审批矩阵：Auto-safe 拒绝恢复备份", callFor(QStringLiteral("backup.restore")),
                autoSafeContext(), BlockKind::AutoSafeDeny);
    expectAsk("审批矩阵：核心文件修复逐次", callFor(QStringLiteral("instance.repairCore")),
              directContext());
    expectBlock("审批矩阵：Auto-safe 拒绝核心文件修复",
                callFor(QStringLiteral("instance.repairCore")), autoSafeContext(),
                BlockKind::AutoSafeDeny);

    expectAsk("审批矩阵：加载器安装逐次", callFor(QStringLiteral("loader.install")), directContext());
    expectBlock("审批矩阵：Auto-safe 拒绝加载器安装", callFor(QStringLiteral("loader.install")),
                autoSafeContext(), BlockKind::AutoSafeDeny);
    {
        Context noop = directContext();
        noop.operationNoop = true;
        expectAllow("审批矩阵：加载器已挂载 noop 自动",
                    callFor(QStringLiteral("loader.attach")), noop);
    }

    expectAsk("审批矩阵：开始事务逐次", callFor(QStringLiteral("repair.begin")), directContext());
    expectAllow("审批矩阵：Auto-safe 开始事务自动", callFor(QStringLiteral("repair.begin")),
                autoSafeContext());
    expectAllow("审批矩阵：事务验证直接执行", callFor(QStringLiteral("repair.verify")),
                directContext());
    {
        Context context = autoSafeContext();
        const Agent::ToolCall verify = callFor(QStringLiteral("repair.verify"),
                                               {{QStringLiteral("repeat"), 2}});
        const Verdict verdict = AgentApprovalPolicy::decide(verify, context);
        check(verdict.action == Action::Allow && verdict.autoSafeApplied &&
                  verdict.autoSafeLaunches == 2,
              "审批矩阵：Auto-safe 验证自动并记启动次数");
    }
    expectAsk("审批矩阵：提交事务逐次",
              callFor(QStringLiteral("repair.finish"), {{QStringLiteral("action"), QStringLiteral("commit")}}),
              directContext());
    expectAllow("审批矩阵：回滚事务直接执行",
                callFor(QStringLiteral("repair.finish"), {{QStringLiteral("action"), QStringLiteral("rollback")}}),
                directContext());
    expectAllow("审批矩阵：Auto-safe 提交事务自动",
                callFor(QStringLiteral("repair.finish"), {{QStringLiteral("action"), QStringLiteral("commit")}}),
                autoSafeContext());
    expectAsk("审批矩阵：测试启动逐次", callFor(QStringLiteral("instance.testLaunch")),
              directContext());
    expectAllow("审批矩阵：Auto-safe 测试启动自动",
                callFor(QStringLiteral("instance.testLaunch")), autoSafeContext());
    {
        Context context = directContext();
        context.hasActiveTransaction = true;
        expectAsk("审批矩阵：事务内二分逐次", callFor(QStringLiteral("mods.bisect")), context);
        expectAllow("审批矩阵：Auto-safe 二分自动", callFor(QStringLiteral("mods.bisect")),
                    autoSafeContext());
        context.hasActiveTransaction = false;
        expectBlock("审批矩阵：无事务二分前置拒绝", callFor(QStringLiteral("mods.bisect")), context,
                    BlockKind::Precondition);
    }

    // 计划外写工具统一走工作流闸；repair.finish 的收尾豁免单独验证。
    const QStringList planWrites{QStringLiteral("fs.write"), QStringLiteral("mods.setEnabled"),
                                 QStringLiteral("mods.installFix"), QStringLiteral("settings.set"),
                                 QStringLiteral("backup.create"), QStringLiteral("backup.restore"),
                                 QStringLiteral("instance.repairCore"), QStringLiteral("loader.install"),
                                 QStringLiteral("loader.attach"), QStringLiteral("loader.rollback"),
                                 QStringLiteral("repair.begin"), QStringLiteral("repair.verify"),
                                 QStringLiteral("instance.testLaunch"), QStringLiteral("mods.bisect")};
    for (const QString &name : planWrites) {
        QJsonObject arguments;
        if (name == QStringLiteral("fs.write")) arguments = writeArgs;
        if (name == QStringLiteral("mods.setEnabled")) arguments = modArgs;
        if (name == QStringLiteral("mods.installFix") || name == QStringLiteral("mods.bisect")) {
            arguments = installFixArgs;
        }
        if (name == QStringLiteral("settings.set")) arguments = settingsArgs;
        expectBlock(QStringLiteral("审批矩阵：计划外 %1 被工作流闸拒绝").arg(name),
                    callFor(name, arguments), planContext(name, false, false),
                    BlockKind::WorkflowGate);
    }
    expectBlock("审批矩阵：Auto-safe 模组启停缺工作区拒绝",
                callFor(QStringLiteral("mods.setEnabled"),
                        {{QStringLiteral("fileName"), QStringLiteral("a.jar")},
                         {QStringLiteral("enabled"), false}}),
                autoSafeContext(), BlockKind::AutoSafeDeny);
    {
        Context context = directContext();
        context.hasActiveTransaction = true;
        expectBlock("审批矩阵：活动事务拒绝恢复备份", callFor(QStringLiteral("backup.restore")),
                    context, BlockKind::Precondition);
        expectBlock("审批矩阵：活动事务拒绝核心文件修复",
                    callFor(QStringLiteral("instance.repairCore")), context,
                    BlockKind::Precondition);
        Context noop = autoSafeContext();
        noop.operationNoop = true;
        expectAllow("审批矩阵：Auto-safe 下加载器 noop 仍自动",
                    callFor(QStringLiteral("loader.attach")), noop);
    }

    // 模组平台查询：只 analyze/verify 共享会话内批准，list/resolve 仍逐次。
    expectAllow("审批矩阵：模组离线分析自动",
                callFor(QStringLiteral("mods.analyzeCompatibility"), {{QStringLiteral("offline"), true}}),
                directContext());
    expectAsk("审批矩阵：模组平台分析首次逐次",
              callFor(QStringLiteral("mods.analyzeCompatibility"), {{QStringLiteral("offline"), false}}),
              directContext());
    {
        Context context = directContext();
        context.modPlatformSessionApproved = true;
        expectAllow("审批矩阵：同会话同实例平台分析自动",
                    callFor(QStringLiteral("mods.analyzeCompatibility"), {{QStringLiteral("offline"), false}}),
                    context);
        expectAsk("审批矩阵：listVersions 不消费平台批准",
                  callFor(QStringLiteral("mods.listVersions")), context);
        expectAsk("审批矩阵：resolveProject 不消费平台批准",
                  callFor(QStringLiteral("mods.resolveProject")), context);
        context.strictEgress = true;
        expectAsk("审批矩阵：严格外发忽略平台批准",
                  callFor(QStringLiteral("mods.analyzeCompatibility"), {{QStringLiteral("offline"), false}}),
                  context);
    }
    expectAllow("审批矩阵：本地模组校验自动",
                callFor(QStringLiteral("mods.verifyFiles"), {{QStringLiteral("platform"), false}}),
                directContext());
    expectAsk("审批矩阵：平台模组校验逐次",
              callFor(QStringLiteral("mods.verifyFiles"), {{QStringLiteral("platform"), true}}),
              directContext());

    // 联网、诊断命令、MCP 与 play。
    expectAsk("审批矩阵：联网抓取逐次", callFor(QStringLiteral("web.fetch")), generalContext());
    {
        const Verdict verdict = AgentApprovalPolicy::decide(callFor(QStringLiteral("web.fetch")),
                                                            generalContext());
        check(verdict.sessionAllowAvailable, "审批矩阵：联网卡提供本会话放行");
        Context strict = generalContext();
        strict.strictEgress = true;
        const Verdict strictVerdict = AgentApprovalPolicy::decide(callFor(QStringLiteral("web.fetch")),
                                                                  strict);
        check(!strictVerdict.sessionAllowAvailable, "审批矩阵：严格外发隐藏本会话放行");
        Context allowed = directContext();
        allowed.webHostSessionAllowed = true;
        expectAllow("审批矩阵：同会话同 host 联网自动", callFor(QStringLiteral("web.fetch")),
                    allowed);
        allowed.strictEgress = true;
        expectAsk("审批矩阵：严格外发不消费会话放行", callFor(QStringLiteral("web.fetch")),
                  allowed);
    }
    expectBlock("审批矩阵：plan 模式联网被白名单拒绝", callFor(QStringLiteral("web.fetch")),
                planContext(QStringLiteral("web.fetch")), BlockKind::WorkflowGate);
    {
        Context context = generalContext();
        context.diagnoseCommandsEnabled = false;
        expectBlock("审批矩阵：诊断命令关闭前置拒绝", callFor(QStringLiteral("command.diagnose")),
                    context, BlockKind::Precondition);
        context.diagnoseCommandsEnabled = true;
        expectAsk("审批矩阵：诊断命令开启后逐次", callFor(QStringLiteral("command.diagnose")),
                  context);
    }
    expectBlock("审批矩阵：plan 模式诊断命令被白名单拒绝",
                callFor(QStringLiteral("command.diagnose")),
                planContext(QStringLiteral("command.diagnose")), BlockKind::WorkflowGate);
    expectAsk("审批矩阵：MCP 工具逐次", callFor(QStringLiteral("mcp__demo__read")), directContext());
    expectBlock("审批矩阵：plan 模式 MCP 被白名单拒绝",
                callFor(QStringLiteral("mcp__demo__read")),
                planContext(QStringLiteral("mcp__demo__read")), BlockKind::WorkflowGate);
    {
        const Verdict verdict = AgentApprovalPolicy::decide(callFor(QStringLiteral("mcp__demo__read")),
                                                            directContext());
        check(verdict.batchForbidden, "审批矩阵：MCP 不可批量放行");
    }
    const QStringList playTools{QStringLiteral("play.instances"), QStringLiteral("play.launch"),
                                QStringLiteral("play.gameVersions"), QStringLiteral("play.loaderVersions"),
                                QStringLiteral("play.searchModpacks"),
                                QStringLiteral("play.modpackVersions")};
    for (const QString &name : playTools) {
        expectAllow(QStringLiteral("审批矩阵：%1 自动").arg(name), callFor(name), directContext());
    }
    expectAsk("审批矩阵：play.install 异步校验后逐次", callFor(QStringLiteral("play.install")),
              directContext());
    {
        Context context = directContext();
        context.strictEgress = true;
        context.hasEgressDecision = true;
        context.egressDecision = AgentEgressPolicy::Decision::Confirm;
        expectAllow("审批矩阵：play.instances 严格外发仍自动",
                    callFor(QStringLiteral("play.instances")), context);
    }

    // 计划工具与工作流失败收尾。
    expectBlock("审批矩阵：general 模式提交计划被白名单拒绝",
                callFor(QStringLiteral("workflow.submitPlan")), generalContext(),
                BlockKind::WorkflowGate);
    expectAsk("审批矩阵：新计划逐次", callFor(QStringLiteral("workflow.submitPlan")), directContext());
    {
        Context reused = directContext();
        reused.planReused = true;
        expectAllow("审批矩阵：重复已批准计划复用", callFor(QStringLiteral("workflow.submitPlan")),
                    reused);
        Context inspection = generalContext();
        inspection.skill = AgentSkillRegistry::find(QStringLiteral("inspection"));
        inspection.planSubmissionAllowed = false;
        expectBlock("审批矩阵：只读模式不能提交计划",
                    callFor(QStringLiteral("workflow.submitPlan")), inspection,
                    BlockKind::Precondition);
        Context failed = planContext(QStringLiteral("repair.finish"), true, false);
        failed.workflowStage = AgentWorkflowStage::Failed;
        expectAllow("审批矩阵：失败后仍可回滚事务",
                    callFor(QStringLiteral("repair.finish"),
                            {{QStringLiteral("action"), QStringLiteral("rollback")}}),
                    failed);
        expectAllow("审批矩阵：失败后仍可提交报告", callFor(QStringLiteral("workflow.finish")),
                    failed);
    }
}
