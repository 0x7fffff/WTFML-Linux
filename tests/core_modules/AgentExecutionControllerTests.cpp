/**
 * @file AgentExecutionControllerTests.cpp
 * @brief 执行控制器：状态机、参数校验、预算、去重、硬错误封口、写操作工作区闸、阻塞上报。
 *
 * 这些规则以前散在提示词里靠模型自觉，现在都写成了代码 —— 用例逐条钉行为。
 */

#include "Support.hpp"

#include "agent/AgentExecutionController.hpp"
#include "agent/AgentTool.hpp"
#include "agent/AgentWorkflow.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>

namespace {

Agent::ToolCall callFor(const QString &name, const QJsonObject &arguments = {}) {
    Agent::ToolCall call;
    call.id = QStringLiteral("call-exec");
    call.name = name;
    call.arguments = arguments;
    return call;
}

/// 一个假引擎：每次都回 Ok，并带一条证据；用来观察控制器放不放行。
class FakeInnerEngine final : public AgentToolEngine {
public:
    QStringList tools{QStringLiteral("diagnostics.crashSnapshot"),
                      QStringLiteral("logs.search"),
                      QStringLiteral("mods.analyzeCompatibility"),
                      QStringLiteral("fs.write"),
                      QStringLiteral("mods.setEnabled"),
                      QStringLiteral("repair.begin"),
                      QStringLiteral("repair.verify"),
                      QStringLiteral("repair.finish"),
                      QStringLiteral("workflow.submitPlan"),
                      QStringLiteral("workflow.finish")};

    QJsonArray schemas() const override {
        QJsonArray result;
        for (const AgentToolSpec &spec : AgentToolRegistry::builtins()) {
            if (!tools.contains(spec.name)) continue;
            result.append(QJsonObject{
                {QStringLiteral("type"), QStringLiteral("function")},
                {QStringLiteral("function"),
                 QJsonObject{{QStringLiteral("name"), AgentToolRegistry::wireName(spec.name)},
                             {QStringLiteral("description"), spec.description},
                             {QStringLiteral("parameters"), spec.schema}}}});
        }
        return result;
    }
    bool handles(const QString &internalName) const override {
        return tools.contains(internalName);
    }
    AgentToolResult invoke(const Agent::ToolCall &call) override {
        ++invokes;
        lastCall = call;
        if (hardFailure) {
            AgentToolResult failed;
            failed.status = AgentToolResult::Status::Error;
            failed.summary = QStringLiteral("硬错误");
            failed.error.kind = Agent::ErrorKind::ToolError;
            failed.error.message = failed.summary;
            failed.error.retryable = false;
            return failed;
        }
        AgentToolResult result;
        result.status = AgentToolResult::Status::Ok;
        result.summary = QStringLiteral("ok");
        result.data = QJsonObject{
            {QStringLiteral("evidence"),
             QJsonArray{QJsonObject{{QStringLiteral("id"), QStringLiteral("E%1").arg(invokes)},
                                    {QStringLiteral("kind"), QStringLiteral("tool")},
                                    {QStringLiteral("source"),
                                     AgentToolRegistry::internalName(call.name)}}}}};
        return result;
    }
    AgentToolResult resolveApproval(const QString &, bool) override { return {}; }
    void cancelPending() override {}

    int invokes = 0;
    bool hardFailure = false;
    Agent::ToolCall lastCall;
};

}  // namespace

void runAgentExecutionControllerTests() {
    // ---------------------------------------------------------------- 去重与状态失效
    {
        FakeInnerEngine inner;
        AgentExecutionController controller;
        controller.setEngine(&inner);
        controller.beginIncident();

        const Agent::ToolCall read =
            callFor(QStringLiteral("logs.search"), {{QStringLiteral("query"), QStringLiteral("ERROR")}});
        const AgentToolResult first = controller.invoke(read);
        check(first.status == AgentToolResult::Status::Ok && inner.invokes == 1,
              "执行控制器：第一次读照常执行");
        const AgentToolResult again = controller.invoke(read);
        check(inner.invokes == 1, "执行控制器：同参数同状态第二次不派发",
              QString::number(inner.invokes));
        check(again.data.value(QStringLiteral("reusedRepeat")).toBool(),
              "执行控制器：复用结果标 reusedRepeat");
        check(again.summary.contains(QStringLiteral("复用")),
              "执行控制器：复用结果写清没有重新执行", again.summary);

        // 参数换一个：照常执行。
        controller.invoke(callFor(QStringLiteral("logs.search"),
                                  {{QStringLiteral("query"), QStringLiteral("OutOfMemory")}}));
        check(inner.invokes == 2, "执行控制器：参数变了就重新执行", QString::number(inner.invokes));

        // 状态变了（写盘成功）：旧缓存作废，同参数再读一次真的会执行。
        controller.invoke(callFor(QStringLiteral("fs.write"),
                                  {{QStringLiteral("path"), QStringLiteral("config/a.toml")},
                                   {QStringLiteral("content"), QStringLiteral("body")},
                                   {QStringLiteral("workspaceId"), QStringLiteral("ws-1")}}));
        const int afterWrite = inner.invokes;
        controller.invoke(read);
        check(inner.invokes == afterWrite + 1,
              "执行控制器：写盘之后状态变了，原来的读可以重跑",
              QString::number(inner.invokes));
    }

    // ---------------------------------------------------------------- 写操作必须有工作区
    {
        FakeInnerEngine inner;
        AgentExecutionController controller;
        controller.setEngine(&inner);
        AgentWorkflow workflow;
        workflow.setSkill(AgentSkillRegistry::find(QStringLiteral("crash-rescue")));
        controller.setWorkflow(&workflow);
        controller.beginIncident();

        const AgentToolResult noWorkspace = controller.invoke(
            callFor(QStringLiteral("fs.write"),
                    {{QStringLiteral("path"), QStringLiteral("config/a.toml")},
                     {QStringLiteral("content"), QStringLiteral("body")}}));
        check(noWorkspace.status == AgentToolResult::Status::Error &&
                  noWorkspace.summary.contains(QStringLiteral("workspaceId")),
              "执行控制器：不带 workspaceId 的写被拒", noWorkspace.summary);
        check(inner.invokes == 0, "执行控制器：被拒的写在引擎那一层没执行");

        const AgentToolResult withWorkspace = controller.invoke(
            callFor(QStringLiteral("fs.write"),
                    {{QStringLiteral("path"), QStringLiteral("config/a.toml")},
                     {QStringLiteral("content"), QStringLiteral("body")},
                     {QStringLiteral("workspaceId"), QStringLiteral("ws-1")}}));
        check(withWorkspace.status == AgentToolResult::Status::Ok && inner.invokes == 1,
              "执行控制器：带 workspaceId 的写放行", withWorkspace.summary);
    }

    // ---------------------------------------------------------------- 预算与追加
    {
        FakeInnerEngine inner;
        AgentExecutionController controller;
        controller.setEngine(&inner);
        controller.beginIncident();

        // 崩溃快照：每个故障事件一次。
        controller.invoke(callFor(QStringLiteral("diagnostics.crashSnapshot")));
        // 快照没有可区分参数，所以第二次会先被"重复检测"拦住 —— 那也算没执行；
        // 这里要看的是预算，所以先让状态变一下清掉缓存，再撞预算。
        controller.noteStateChange(QStringLiteral("test"));
        const AgentToolResult second =
            controller.invoke(callFor(QStringLiteral("diagnostics.crashSnapshot")));
        check(second.status == AgentToolResult::Status::Error &&
                  second.summary.contains(QStringLiteral("预算")),
              "执行控制器：快照预算用完就拒", second.summary);
        check(second.data.value(QStringLiteral("hint")).toString().contains(
                  QStringLiteral("workflow.requestBudget")),
              "执行控制器：拒绝时告诉模型怎么申请");

        const AgentToolResult granted = controller.invoke(
            callFor(QStringLiteral("workflow.requestBudget"),
                    {{QStringLiteral("tool"), QStringLiteral("diagnostics.crashSnapshot")},
                     {QStringLiteral("reason"), QStringLiteral("换了测试启动之后又崩了一次")},
                     {QStringLiteral("extraCalls"), 1}}));
        check(granted.status == AgentToolResult::Status::Ok &&
                  granted.data.value(QStringLiteral("granted")).toBool(),
              "执行控制器：申请追加预算通过", granted.summary);
        controller.noteStateChange(QStringLiteral("test-2"));
        const AgentToolResult afterGrant =
            controller.invoke(callFor(QStringLiteral("diagnostics.crashSnapshot")));
        check(afterGrant.status == AgentToolResult::Status::Ok,
              "执行控制器：追加之后能再跑一次", afterGrant.summary);

        // 崩溃快照按**故障事件**计：状态变了也不回额度（一次事故只看一份现场）。
        controller.noteStateChange(QStringLiteral("test"));
        const AgentToolResult afterChange =
            controller.invoke(callFor(QStringLiteral("diagnostics.crashSnapshot")));
        check(afterChange.status == AgentToolResult::Status::Error,
              "执行控制器：快照按故障事件计，状态变了也不回额度", afterChange.summary);
        // 而按**状态**计的工具（兼容分析）在状态变化之后会回额度。
        controller.invoke(callFor(QStringLiteral("mods.analyzeCompatibility"),
                                  {{QStringLiteral("offline"), true}}));
        const AgentToolResult compatAgain = controller.invoke(
            callFor(QStringLiteral("mods.analyzeCompatibility"),
                    {{QStringLiteral("offline"), true}}));
        check(compatAgain.data.value(QStringLiteral("reusedRepeat")).toBool(),
              "执行控制器：兼容分析同状态同参数直接复用");
        controller.noteStateChange(QStringLiteral("repair"));
        const AgentToolResult compatAfter = controller.invoke(
            callFor(QStringLiteral("mods.analyzeCompatibility"),
                    {{QStringLiteral("offline"), true}}));
        check(compatAfter.status == AgentToolResult::Status::Ok &&
                  !compatAfter.data.value(QStringLiteral("reusedRepeat")).toBool(),
              "执行控制器：状态变了之后兼容分析重新跑", compatAfter.summary);
    }

    // ---------------------------------------------------------------- 参数校验与计划纠错
    {
        FakeInnerEngine inner;
        AgentExecutionController controller;
        controller.setEngine(&inner);
        AgentWorkflow workflow;
        workflow.setSkill(AgentSkillRegistry::find(QStringLiteral("crash-rescue")));
        controller.setWorkflow(&workflow);
        controller.beginIncident();

        // 少字段：直接拒，并说是哪个字段。
        const AgentToolResult missing = controller.invoke(callFor(
            QStringLiteral("workflow.submitPlan"),
            {{QStringLiteral("steps"), QJsonArray{}}}));
        check(missing.status == AgentToolResult::Status::Error &&
                  missing.summary.contains(QStringLiteral("goal")),
              "执行控制器：计划缺 goal 被本地拒并指出字段", missing.summary);
        check(inner.invokes == 0, "执行控制器：不合法的计划没有派发到引擎");

        // 自动纠错只给一次：第二次不合法就封口。
        const AgentToolResult secondTry = controller.invoke(callFor(
            QStringLiteral("workflow.submitPlan"),
            {{QStringLiteral("goal"), QStringLiteral("修一下")},
             {QStringLiteral("steps"), QJsonArray{}}}));
        check(secondTry.status == AgentToolResult::Status::Error,
              "执行控制器：第二次不合法的计划仍被拒", secondTry.summary);
        // 第三次（含第一次）再提交：预算只剩一次纠错，这里已经用完 —— 换一个
        // 仍然不合法的形状，验证拒绝理由变成"不再接受"。
        QJsonObject badStep{{QStringLiteral("tool"), QStringLiteral("logs.search")}};
        const AgentToolResult thirdTry = controller.invoke(callFor(
            QStringLiteral("workflow.submitPlan"),
            {{QStringLiteral("goal"), QStringLiteral("再修一下")},
             {QStringLiteral("steps"), QJsonArray{badStep}}}));
        check(thirdTry.status == AgentToolResult::Status::Error &&
                  thirdTry.summary.contains(QStringLiteral("不再接受")),
              "执行控制器：自动纠错用完就拒绝继续提交", thirdTry.summary);
    }

    // ---------------------------------------------------------------- 硬错误封口
    {
        FakeInnerEngine inner;
        inner.hardFailure = true;
        AgentExecutionController controller;
        controller.setEngine(&inner);
        controller.beginIncident();

        const Agent::ToolCall call =
            callFor(QStringLiteral("mods.analyzeCompatibility"), {{QStringLiteral("offline"), true}});
        const AgentToolResult first = controller.invoke(call);
        check(first.status == AgentToolResult::Status::Error && inner.invokes == 1,
              "执行控制器：第一次硬错误照常派发");
        const AgentToolResult again = controller.invoke(call);
        check(inner.invokes == 1, "执行控制器：硬错误之后同样的调用不再执行",
              QString::number(inner.invokes));
        check(again.summary.contains(QStringLiteral("不再执行")),
              "执行控制器：封口时说清原因", again.summary);

        // 状态变化之后允许再试一次（可能环境已经不同）。
        controller.noteStateChange(QStringLiteral("repair"));
        controller.invoke(call);
        check(inner.invokes == 2, "执行控制器：状态变化之后硬错误封口解除",
              QString::number(inner.invokes));
    }

    // ---------------------------------------------------------------- 阻塞上报与状态机
    {
        FakeInnerEngine inner;
        AgentExecutionController controller;
        controller.setEngine(&inner);
        AgentWorkflow workflow;
        workflow.setSkill(AgentSkillRegistry::find(QStringLiteral("crash-rescue")));
        controller.setWorkflow(&workflow);
        controller.beginIncident();

        check(controller.phase() == AgentExecutionController::Phase::Collecting,
              "执行控制器：一开始是 collecting");
        controller.invoke(callFor(QStringLiteral("diagnostics.crashSnapshot")));
        check(controller.phase() == AgentExecutionController::Phase::Diagnosing,
              "执行控制器：跑过诊断就是 diagnosing");
        check(controller.evidenceIds() == QStringList{QStringLiteral("E1")},
              "执行控制器：证据 id 记进了账", controller.evidenceIds().join(QStringLiteral(",")));

        // 计划提交成功 → solution_ready。
        QString problem;
        QList<AgentPlanStep> steps;
        AgentPlanStep verifyStep;
        verifyStep.tool = QStringLiteral("logs.search");
        verifyStep.arguments = QJsonObject{{QStringLiteral("query"), QStringLiteral("ERROR")}};
        verifyStep.reason = QStringLiteral("验证");
        verifyStep.verify = true;
        steps.append(verifyStep);
        AgentPlanStep repairStep;
        repairStep.tool = QStringLiteral("mods.setEnabled");
        repairStep.arguments = QJsonObject{{QStringLiteral("fileName"), QStringLiteral("x.jar")},
                                           {QStringLiteral("enabled"), false}};
        repairStep.reason = QStringLiteral("停用");
        steps.append(repairStep);
        check(workflow.submitPlan(QStringLiteral("修一下"), steps, &problem),
              "执行控制器夹具：计划可提交", problem);
        // 用一份**参数合法**的计划调用推进阶段（假引擎回 Ok）。
        QJsonObject legalStep{
            {QStringLiteral("tool"), QStringLiteral("logs.search")},
            {QStringLiteral("arguments"),
             QJsonObject{{QStringLiteral("query"), QStringLiteral("ERROR")}}},
            {QStringLiteral("reason"), QStringLiteral("验证")},
            {QStringLiteral("verify"), true}};
        const AgentToolResult planOk = controller.invoke(callFor(
            QStringLiteral("workflow.submitPlan"),
            {{QStringLiteral("goal"), QStringLiteral("修一下")},
             {QStringLiteral("steps"), QJsonArray{legalStep}}}));
        check(planOk.status == AgentToolResult::Status::Ok,
              "执行控制器：合法计划派发到引擎", planOk.summary);

        check(controller.phase() == AgentExecutionController::Phase::SolutionReady,
              "执行控制器：计划提交后是 solution_ready",
              controller.phaseName());

        // 缺能力：上报阻塞，阶段转 Blocked，并记下要什么能力。
        const AgentToolResult blocked = controller.invoke(callFor(
            QStringLiteral("workflow.reportBlocked"),
            {{QStringLiteral("task"), QStringLiteral("upgrade_fabric_loader")},
             {QStringLiteral("reason"), QStringLiteral("missing_capability")},
             {QStringLiteral("requiredCapability"), QStringLiteral("loader.install")},
             {QStringLiteral("detail"), QStringLiteral("需要 Loader >= 0.20.1")}}));
        check(blocked.status == AgentToolResult::Status::Ok &&
                  controller.phase() == AgentExecutionController::Phase::Blocked,
              "执行控制器：上报阻塞后阶段是 blocked", controller.phaseName());
        check(controller.blockedReport().value(QStringLiteral("requiredCapability")).toString() ==
                  QStringLiteral("loader.install"),
              "执行控制器：阻塞里记下缺的能力");
        check(controller.statusLine().contains(QStringLiteral("缺少能力")),
              "执行控制器：状态行写清缺能力", controller.statusLine());
        // 428：工作流进行中时整行只有一个「阶段：」，且不露内部名。
        const QString shown = controller.statusLine(workflow.statusLine());
        check(shown.count(QStringLiteral("阶段：")) == 1 && shown.contains(QStringLiteral("缺少能力")),
              "执行控制器：工作流进行中状态行只有一个「阶段：」", shown);
        check(!shown.contains(QStringLiteral("collect")) && !shown.contains(QStringLiteral("blocked")),
              "执行控制器：状态行不露英文阶段名", shown);
        const AgentExecutionController idle;
        check(idle.statusLine() == QStringLiteral("阶段：收集信息"),
              "执行控制器：没有工作流时阶段用显示名", idle.statusLine());

        // 阻塞之后再跑诊断也不会把阶段拉回 diagnosing。
        const int before = inner.invokes;
        controller.invoke(callFor(QStringLiteral("logs.search"),
                                  {{QStringLiteral("query"), QStringLiteral("OTHER")}}));
        check(inner.invokes == before + 1 &&
                  controller.phase() == AgentExecutionController::Phase::Blocked,
              "执行控制器：阻塞期间仍能查，但阶段不回到 diagnosing",
              controller.phaseName());
    }

    // ---------------------------------------------------------------- 白名单与未知工具
    {
        FakeInnerEngine inner;
        AgentExecutionController controller;
        controller.setEngine(&inner);
        AgentWorkflow workflow;
        workflow.setSkill(AgentSkillRegistry::find(QStringLiteral("inspection")));
        controller.setWorkflow(&workflow);
        controller.beginIncident();

        const AgentToolResult write = controller.invoke(
            callFor(QStringLiteral("fs.write"),
                    {{QStringLiteral("path"), QStringLiteral("config/a.toml")},
                     {QStringLiteral("content"), QStringLiteral("body")},
                     {QStringLiteral("workspaceId"), QStringLiteral("ws-1")}}));
        check(write.status == AgentToolResult::Status::Error &&
                  write.summary.contains(QStringLiteral("不允许")),
              "执行控制器：只读模式的写调用在控制器这层就拒", write.summary);
        check(inner.invokes == 0, "执行控制器：白名单拒掉的没派发");

        const AgentToolResult unknown = controller.invoke(callFor(QStringLiteral("command.run")));
        check(unknown.status == AgentToolResult::Status::Error &&
                  unknown.summary.contains(QStringLiteral("未知工具")),
              "执行控制器：未知工具给出明确答复", unknown.summary);
    }
}
