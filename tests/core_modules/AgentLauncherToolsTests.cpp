/**
 * @file AgentLauncherToolsTests.cpp
 * @brief 启动器工具：只读自动、完整清单/写操作审批、拒绝不改状态、诊断结果经投影、
 *        `settings.get` 不外发路径、备份创建/恢复走审批。
 */

#include "Support.hpp"

#include "AgentLauncherTestHost.hpp"

#include "agent/AgentArtifactStore.hpp"
#include "agent/AgentRepairCases.hpp"
#include "agent/AgentSettings.hpp"
#include "agent/AgentLauncherTools.hpp"
#include "agent/AgentWorkspaceStore.hpp"
#include "agent/AgentTool.hpp"
#include "settings/GlobalJavaSettings.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

namespace {

Agent::ToolCall callFor(const QString &name, const QJsonObject &arguments = {}) {
    Agent::ToolCall call;
    call.id = QStringLiteral("call-1");
    call.name = name;
    call.arguments = arguments;
    return call;
}

AgentToolContext contextFor() {
    AgentToolContext context;
    context.sessionId = QStringLiteral("session-1");
    context.instanceId = QStringLiteral("1.20.1-Fabric");
    context.instanceName = QStringLiteral("我的整合包");
    context.gameRootId = QStringLiteral("root-1");
    context.rootPath = QStringLiteral("C:/game/versions/1.20.1-Fabric");
    context.providerHost = QStringLiteral("api.example.com");
    return context;
}

QString approvalIdOf(const AgentToolResult &result) {
    return result.approval.value(QStringLiteral("approvalId")).toString();
}

}  // namespace

void runAgentLauncherToolsTests() {
    AgentLauncherTestHost host;
    AgentDiagnosticProjection::InstanceFacts facts;
    facts.instanceId = QStringLiteral("1.20.1-Fabric");
    facts.instanceName = QStringLiteral("我的整合包");
    facts.minecraftVersion = QStringLiteral("1.20.1");
    facts.loaderName = QStringLiteral("Fabric");
    facts.modCount = 2;
    host.instances.append(facts);

    StartupDiagnosis::Finding finding;
    finding.severity = StartupDiagnosis::Severity::Problem;
    finding.title = QStringLiteral("没有指定 Java");
    finding.detail = QStringLiteral("读的是 D:\\mc\\java\\bin\\java.exe");
    host.startupReport.findings.append(finding);
    host.startupReport.problems = 1;

    AgentHostModEntry mod;
    mod.fileName = QStringLiteral("sodium.jar");
    mod.enabled = true;
    mod.bytes = 1024;
    host.modEntries.append(mod);
    AgentHostModEntry disabled;
    disabled.fileName = QStringLiteral("old.jar.disabled");
    disabled.enabled = false;
    host.modEntries.append(disabled);

    AgentHostBackupRef backup;
    backup.backupId = QStringLiteral("backup-1");
    backup.owner = QStringLiteral("agent");
    backup.label = QStringLiteral("backup.create：config");
    backup.instanceId = QStringLiteral("1.20.1-Fabric");
    host.backupEntries.append(backup);
    AgentHostBackupRef foreign = backup;
    foreign.backupId = QStringLiteral("backup-other");
    foreign.instanceId = QStringLiteral("1.21-Vanilla");
    host.backupEntries.append(foreign);
    AgentHostBackupRef launcherZip = backup;
    launcherZip.backupId = QStringLiteral("launcher-zip");
    launcherZip.owner = QStringLiteral("launcher");
    launcherZip.restorable = false;
    host.backupEntries.append(launcherZip);

    host.settingsValues = QJsonObject{{QStringLiteral("memory.xmx"), 4096},
                                      {QStringLiteral("java.path"),
                                       QStringLiteral("C:/Java/bin/java.exe")}};

    AgentLauncherTools tools(&host, [](QString *) { return contextFor(); });

    // ---------- 只读：实例清单 ----------
    AgentToolResult result = tools.invoke(callFor(QStringLiteral("instance.list")));
    check(result.status == AgentToolResult::Status::Ok, "启动器工具：instance.list 默认自动执行");
    check(result.data.value(QStringLiteral("count")).toInt() == 1, "启动器工具：instance.list 给总数");
    check(!result.data.contains(QStringLiteral("instances")),
          "启动器工具：instance.list 默认不带名称清单");

    result = tools.invoke(callFor(QStringLiteral("instance.list"),
                                 QJsonObject{{QStringLiteral("detail"), QStringLiteral("full")}}));
    check(result.status == AgentToolResult::Status::ApprovalRequired,
          "启动器工具：完整实例清单要逐次确认");
    {
        const QString approvalId = approvalIdOf(result);
        const AgentToolResult resolved = tools.resolveApproval(approvalId, false);
        check(resolved.error.kind == Agent::ErrorKind::ApprovalDenied,
              "启动器工具：拒绝完整清单后不交付数据");
    }
    result = tools.invoke(callFor(QStringLiteral("instance.list"),
                                 QJsonObject{{QStringLiteral("detail"), QStringLiteral("full")}}));
    {
        const QString approvalId = approvalIdOf(result);
        const AgentToolResult resolved = tools.resolveApproval(approvalId, true);
        check(resolved.status == AgentToolResult::Status::Ok,
              "启动器工具：批准后才交付完整清单");
        check(resolved.data.value(QStringLiteral("instances")).toArray().size() == 1,
              "启动器工具：批准后清单里有那一项");
    }

    // ---------- 未锁定实例 ----------
    AgentLauncherTools noLock(&host, [](QString *) { return AgentToolContext{}; });
    result = noLock.invoke(callFor(QStringLiteral("instance.context")));
    check(result.status == AgentToolResult::Status::Error, "启动器工具：未锁定实例时拒绝");
    check(result.data.value(QStringLiteral("needsInstanceLock")).toBool(),
          "启动器工具：回 NeedsInstanceLock 标记");

    // ---------- 诊断投影 ----------
    result = tools.invoke(callFor(QStringLiteral("diagnostics.startup")));
    check(result.status == AgentToolResult::Status::Ok, "启动器工具：启动诊断自动执行");
    const QString startupText = QString::fromUtf8(
        QJsonDocument(result.data).toJson(QJsonDocument::Compact));
    check(!startupText.contains(QStringLiteral("D:\\mc")), "启动器工具：诊断结果不含本机路径");
    check(result.data.value(QStringLiteral("evidence")).toArray().size() == 1,
          "启动器工具：诊断带一条证据");

    // ---------- 日志：自动执行 + 凭据遮挡 ----------
    result = tools.invoke(callFor(QStringLiteral("logs.tail"), QJsonObject{{QStringLiteral("lines"), 20}}));
    check(result.status == AgentToolResult::Status::Ok, "启动器工具：日志结尾自动执行");
    const QString logContent = result.data.value(QStringLiteral("content")).toString();
    check(!logContent.contains(QStringLiteral("hunter2")), "启动器工具：日志里的口令被遮挡");
    check(result.data.value(QStringLiteral("autoReadNotice")).toBool(),
          "启动器工具：自动读取带“可能发送给模型服务”的告知");

    // ---------- 崩溃报告清单 ----------
    result = tools.invoke(callFor(QStringLiteral("crash.list")));
    check(result.status == AgentToolResult::Status::Ok, "启动器工具：崩溃报告概况自动执行");
    result = tools.invoke(callFor(QStringLiteral("crash.list"),
                                  QJsonObject{{QStringLiteral("detail"), QStringLiteral("full")}}));
    check(result.status == AgentToolResult::Status::ApprovalRequired,
          "启动器工具：崩溃报告文件名清单要确认");
    tools.cancelPending();

    // ---------- 模组：概况自动、清单确认 ----------
    result = tools.invoke(callFor(QStringLiteral("mods.list")));
    check(result.status == AgentToolResult::Status::Ok, "启动器工具：模组概况自动执行");
    check(result.data.value(QStringLiteral("enabled")).toInt() == 1,
          "启动器工具：模组启用数正确");
    check(result.data.value(QStringLiteral("disabled")).toInt() == 1,
          "启动器工具：模组停用数正确");
    check(!result.data.contains(QStringLiteral("names")), "启动器工具：概况不带文件名");
    result = tools.invoke(callFor(QStringLiteral("mods.list"),
                                  QJsonObject{{QStringLiteral("detail"), QStringLiteral("full")}}));
    check(result.status == AgentToolResult::Status::ApprovalRequired,
          "启动器工具：完整模组文件名要确认");
    tools.cancelPending();

    // ---------- 模组启停：必须审批，拒绝不改盘 ----------
    host.renamed = false;
    result = tools.invoke(callFor(QStringLiteral("mods.setEnabled"),
                                  QJsonObject{{QStringLiteral("fileName"), QStringLiteral("sodium.jar")},
                                              {QStringLiteral("enabled"), false}}));
    check(result.status == AgentToolResult::Status::ApprovalRequired,
          "启动器工具：启停模组要审批");
    {
        const AgentToolResult denied = tools.resolveApproval(approvalIdOf(result), false);
        check(denied.error.kind == Agent::ErrorKind::ApprovalDenied, "启动器工具：拒绝启停");
        check(!host.renamed, "启动器工具：拒绝后没有改任何文件");
    }
    result = tools.invoke(callFor(QStringLiteral("mods.setEnabled"),
                                  QJsonObject{{QStringLiteral("fileName"), QStringLiteral("sodium.jar")},
                                              {QStringLiteral("enabled"), false}}));
    {
        const AgentToolResult approved = tools.resolveApproval(approvalIdOf(result), true);
        check(approved.status == AgentToolResult::Status::Ok, "启动器工具：批准后执行启停");
        check(host.renamed, "启动器工具：批准后宿主被调用");
    }
    result = tools.invoke(callFor(QStringLiteral("mods.setEnabled"),
                                  QJsonObject{{QStringLiteral("fileName"), QStringLiteral("sodium.jar")},
                                              {QStringLiteral("enabled"), true}}));
    // 已经是目标状态：回 Ok + noop，不再当错误。重复启停（计划里的重复步骤、
    // 失败后重试）不应该让模型以为“没改成功”而去换写法重试。
    check(result.status == AgentToolResult::Status::Ok &&
              result.data.value(QStringLiteral("noop")).toBool(),
          "启动器工具：状态没变时回 Ok + noop（已经是启用）", result.summary);

    // ---------- 回归：工作区里重新启用模组必须回到 `.jar`（r138 的 `.jar.dis` 事故） ----------
    {
        AgentWorkspaceStore workspaces;
        AgentWorkspaceRecord workspace;
        workspace.id = AgentWorkspaceStore::newId();
        workspace.sourceInstanceId = contextFor().instanceId;
        workspace.versionId = AgentWorkspaceStore::newVersionId(workspace.id);
        workspace.rootPath = workspaces.workspaceRoot(workspace.id);
        workspace.status = QStringLiteral("ready");
        const QString modsInWorkspace = workspace.rootPath + QStringLiteral("/versions/") +
                                        workspace.versionId + QStringLiteral("/mods");
        QDir().mkpath(modsInWorkspace);
        const QString disabledPath = modsInWorkspace + QStringLiteral("/sodium.jar.disabled");
        QFile disabled(disabledPath);
        const bool made = disabled.open(QIODevice::WriteOnly);
        if (made) disabled.write("jar");
        disabled.close();
        QString problem;
        const bool created = made && workspaces.create(workspace, &problem);
        check(created, "启动器工具：建一个带 `.jar.disabled` 的工作区", problem);
        if (created) {
            AgentToolResult toggle = tools.invoke(callFor(
                QStringLiteral("mods.setEnabled"),
                QJsonObject{{QStringLiteral("fileName"), QStringLiteral("sodium.jar.disabled")},
                            {QStringLiteral("enabled"), true},
                            {QStringLiteral("workspaceId"), workspace.id}}));
            check(toggle.status == AgentToolResult::Status::ApprovalRequired,
                  "启动器工具：工作区启停也要审批", toggle.summary);
            toggle = tools.resolveApproval(approvalIdOf(toggle), true);
            check(toggle.status == AgentToolResult::Status::Ok,
                  "启动器工具：工作区里重新启用模组", toggle.summary);
            check(QFileInfo::exists(modsInWorkspace + QStringLiteral("/sodium.jar")),
                  "★★★★ 启用之后文件名回到 `.jar`（不是 `.jar.dis`）");
            check(!QFileInfo::exists(modsInWorkspace + QStringLiteral("/sodium.jar.dis")),
                  "★★★★ 不会留下 `.jar.dis` 这种残缺文件名");
            check(toggle.data.value(QStringLiteral("fileName")).toString() ==
                      QStringLiteral("sodium.jar"),
                  "启动器工具：结果里写的是新文件名",
                  toggle.data.value(QStringLiteral("fileName")).toString());
            workspaces.cleanup(workspace.id, nullptr);
        }
    }

    // ---------- 加载器：列版本 / 检查升级（只读、不装） ----------
    {
        AgentToolResult listed = tools.invoke(callFor(QStringLiteral("loader.listVersions"),
                                                      QJsonObject{{QStringLiteral("loader"),
                                                                   QStringLiteral("fabric")}}));
        check(listed.status == AgentToolResult::Status::Ok, "启动器工具：loader.listVersions 可读",
              listed.summary);
        check(listed.data.value(QStringLiteral("count")).toInt() == 3,
              "启动器工具：列出 3 个加载器版本",
              QString::number(listed.data.value(QStringLiteral("count")).toInt()));
        check(listed.data.value(QStringLiteral("newest")).toString() == QStringLiteral("0.20.1"),
              "启动器工具：最新版本是新到旧的第一条",
              listed.data.value(QStringLiteral("newest")).toString());

        AgentToolResult inspected = tools.invoke(callFor(
            QStringLiteral("loader.inspect"),
            QJsonObject{{QStringLiteral("targetVersion"), QStringLiteral("0.20.1")}}));
        check(inspected.status == AgentToolResult::Status::Ok, "启动器工具：loader.inspect 可读",
              inspected.summary);
        check(inspected.data.value(QStringLiteral("available")).toBool(),
              "启动器工具：0.20.1 在可用列表里");
        check(!inspected.data.value(QStringLiteral("canInstall")).toBool() &&
                  inspected.data.value(QStringLiteral("requiredCapability")).toString() ==
                      QStringLiteral("loader.install"),
              "启动器工具：只读模式如实说装不了、缺哪个能力");

        AgentToolResult missing = tools.invoke(callFor(
            QStringLiteral("loader.inspect"),
            QJsonObject{{QStringLiteral("targetVersion"), QStringLiteral("9.9.9")}}));
        check(missing.status == AgentToolResult::Status::Ok &&
                  !missing.data.value(QStringLiteral("available")).toBool(),
              "启动器工具：不存在的版本如实报不可用");
    }

    // ---------- 设置：读不外发路径、写要审批 ----------
    result = tools.invoke(callFor(QStringLiteral("settings.get")));
    check(result.status == AgentToolResult::Status::Ok, "启动器工具：settings.get 自动执行");
    const QJsonObject values = result.data.value(QStringLiteral("values")).toObject();
    check(!values.contains(QStringLiteral("java.path")), "启动器工具：settings.get 不返回 java.path");
    check(values.value(QStringLiteral("memory.xmx")).toInt() == 4096,
          "启动器工具：settings.get 返回非路径字段");

    host.lastSettingKey.clear();
    result = tools.invoke(callFor(QStringLiteral("settings.set"),
                                  QJsonObject{{QStringLiteral("key"), QStringLiteral("memory.xmx")},
                                              {QStringLiteral("value"), QStringLiteral("6144")}}));
    check(result.status == AgentToolResult::Status::ApprovalRequired,
          "启动器工具：settings.set 要审批");
    check(result.approval.value(QStringLiteral("summary")).toString().contains(QStringLiteral("6144")),
          "启动器工具：审批卡写出新值");
    {
        const AgentToolResult approved = tools.resolveApproval(approvalIdOf(result), true);
        check(approved.status == AgentToolResult::Status::Ok, "启动器工具：批准后写入设置");
        check(host.lastSettingKey == QStringLiteral("memory.xmx"), "启动器工具：写入的是那个键");
        check(host.lastSettingValue.toInt() == 6144, "启动器工具：写入的是新值");
    }
    result = tools.invoke(callFor(QStringLiteral("settings.set"),
                                  QJsonObject{{QStringLiteral("key"), QStringLiteral("world.root")},
                                              {QStringLiteral("value"), QStringLiteral("x")}}));
    check(result.status == AgentToolResult::Status::Error, "启动器工具：白名单外的设置键被拒");
    result = tools.invoke(callFor(QStringLiteral("settings.set"),
                                  QJsonObject{{QStringLiteral("key"), QStringLiteral("memory.xmx")},
                                              {QStringLiteral("value"), QStringLiteral("12")}}));
    check(result.status == AgentToolResult::Status::Error, "启动器工具：不合理的内存值被拒");
    check(result.data.value(QStringLiteral("errorCode")).toString() ==
              QStringLiteral("invalid_arguments"),
          "启动器工具：settings.set 非法值的错误码是 invalid_arguments",
          result.data.value(QStringLiteral("errorCode")).toString());
    result = tools.invoke(callFor(QStringLiteral("settings.set"),
                                  QJsonObject{{QStringLiteral("key"), QStringLiteral("memory.xmx")},
                                              {QStringLiteral("value"), QStringLiteral("not-a-number")}}));
    check(result.status == AgentToolResult::Status::Error &&
              result.data.value(QStringLiteral("errorCode")).toString() ==
                  QStringLiteral("invalid_arguments"),
          "启动器工具：settings.set 非数字同样是 invalid_arguments",
          result.data.value(QStringLiteral("errorCode")).toString());

    // 事务里改一个宿主读不到当前值的键（生产上 `java.path` 只写不读）：没有旧值可回放，
    // 当场拒，连审批卡都不该出现 —— 否则用户批了也只会得到「已提交但没生效」。
    host.lastSettingKey.clear();
    result = tools.invoke(callFor(QStringLiteral("settings.set"),
                                  QJsonObject{{QStringLiteral("key"), QStringLiteral("launch.showGameLog")},
                                              {QStringLiteral("value"), QStringLiteral("true")},
                                              {QStringLiteral("workspaceId"), QStringLiteral("ws-unreadable")}}));
    check(result.status == AgentToolResult::Status::Error &&
              result.data.value(QStringLiteral("errorCode")).toString() ==
                  QStringLiteral("unsupported_operation"),
          "启动器工具：事务里读不到原值的设置键被拒（unsupported_operation）",
          result.data.value(QStringLiteral("errorCode")).toString());
    check(approvalIdOf(result).isEmpty() && host.lastSettingKey.isEmpty(),
          "启动器工具：这种拒绝不产生待审批卡，也没写任何设置");

    // 找不到模组：盘上确实没有这个文件，换参数才可能成功，不是参数写错。
    result = tools.invoke(callFor(QStringLiteral("mods.setEnabled"),
                                  QJsonObject{{QStringLiteral("fileName"),
                                               QStringLiteral("missing.jar")},
                                              {QStringLiteral("enabled"), false}}));
    check(result.status == AgentToolResult::Status::Error &&
              result.data.value(QStringLiteral("errorCode")).toString() ==
                  QStringLiteral("not_found"),
          "启动器工具：mods.setEnabled 找不到模组的错误码是 not_found",
          result.data.value(QStringLiteral("errorCode")).toString());

    // ---------- 备份 ----------
    result = tools.invoke(callFor(QStringLiteral("backup.list")));
    check(result.status == AgentToolResult::Status::Ok, "启动器工具：backup.list 自动执行");
    check(result.data.value(QStringLiteral("count")).toInt() == 3, "启动器工具：列出备份条数");
    check(result.data.value(QStringLiteral("backups")).toArray().at(0).toObject()
                  .value(QStringLiteral("instanceId")).toString() == QStringLiteral("1.20.1-Fabric"),
          "启动器工具：备份列表带来源实例");

    host.created = false;
    result = tools.invoke(callFor(QStringLiteral("backup.create"),
                                  QJsonObject{{QStringLiteral("reason"), QStringLiteral("改配置前")}}));
    check(result.status == AgentToolResult::Status::ApprovalRequired,
          "启动器工具：backup.create 必须审批");
    {
        const AgentToolResult denied = tools.resolveApproval(approvalIdOf(result), false);
        check(denied.error.kind == Agent::ErrorKind::ApprovalDenied, "启动器工具：拒绝备份");
        check(!host.created, "启动器工具：拒绝后没有创建备份");
    }
    result = tools.invoke(callFor(QStringLiteral("backup.create"),
                                  QJsonObject{{QStringLiteral("reason"), QStringLiteral("改配置前")}}));
    {
        const AgentToolResult approved = tools.resolveApproval(approvalIdOf(result), true);
        check(approved.status == AgentToolResult::Status::Ok, "启动器工具：批准后创建备份");
        check(host.created, "启动器工具：宿主被要求创建备份");
        check(approved.data.value(QStringLiteral("owner")).toString() == QStringLiteral("agent"),
              "启动器工具：备份 owner=agent");
    }

    host.restored = false;
    result = tools.invoke(callFor(QStringLiteral("backup.restore"),
                                  QJsonObject{{QStringLiteral("backupId"), QStringLiteral("backup-1")}}));
    check(result.status == AgentToolResult::Status::ApprovalRequired,
          "启动器工具：backup.restore 必须审批");
    {
        const AgentToolResult approved = tools.resolveApproval(approvalIdOf(result), true);
        check(approved.status == AgentToolResult::Status::Ok, "启动器工具：批准后恢复");
        check(host.restored, "启动器工具：宿主被要求恢复");
        check(approved.data.value(QStringLiteral("preRestoreBackupId")).toString() ==
                  QStringLiteral("snapshot-1"),
              "启动器工具：恢复前留了快照");
    }
    // C2-3：修复备份里「修复后被改过」的设置不覆盖，结果里如实列出（「撤销刚才的修复」走这条）。
    {
        host.restoreSkippedSettings = QStringList{QStringLiteral("memory.xmx")};
        const AgentToolResult restore = tools.invoke(
            callFor(QStringLiteral("backup.restore"),
                    QJsonObject{{QStringLiteral("backupId"), QStringLiteral("backup-1")}}));
        const AgentToolResult approved = tools.resolveApproval(approvalIdOf(restore), true);
        check(approved.status == AgentToolResult::Status::Ok &&
                  approved.summary.contains(QStringLiteral("未还原")) &&
                  approved.data.value(QStringLiteral("settingsSkipped")).toArray() ==
                      QJsonArray{QStringLiteral("memory.xmx")},
              "★★ C2-3 还原修复备份：被改过的设置列进「未还原」", approved.summary);
        host.restoreSkippedSettings.clear();
    }
    // D2-1：安装/修复后又被改过、因此留着没删的文件，结果里要说出来（三种备份通用）。
    {
        host.restoreKeptModified = QStringList{QStringLiteral("mods/jei.jar")};
        const AgentToolResult restore = tools.invoke(
            callFor(QStringLiteral("backup.restore"),
                    QJsonObject{{QStringLiteral("backupId"), QStringLiteral("backup-1")}}));
        const AgentToolResult approved = tools.resolveApproval(approvalIdOf(restore), true);
        check(approved.status == AgentToolResult::Status::Ok &&
                  approved.summary.contains(
                      QStringLiteral("以下文件在安装或修复后被改动过，已保留：mods/jei.jar")) &&
                  approved.data.value(QStringLiteral("keptModified")).toArray() ==
                      QJsonArray{QStringLiteral("mods/jei.jar")},
              "★★ D2-1 backup.restore 结果里列出保留的文件", approved.summary);
        host.restoreKeptModified.clear();
    }
    result = tools.invoke(callFor(QStringLiteral("backup.restore"),
                                  QJsonObject{{QStringLiteral("backupId"), QStringLiteral("nope")}}));
    check(result.status == AgentToolResult::Status::Error, "启动器工具：未知备份 id 被拒");
    check(result.data.value(QStringLiteral("errorCode")).toString() == QStringLiteral("not_found"),
          "启动器工具：backup.restore 备份不存在的错误码是 not_found",
          result.data.value(QStringLiteral("errorCode")).toString());
    host.restored = false;
    result = tools.invoke(callFor(QStringLiteral("backup.restore"),
                                  QJsonObject{{QStringLiteral("backupId"), QStringLiteral("backup-other")}}));
    check(result.status == AgentToolResult::Status::Error && !host.restored,
          "启动器工具：别的实例的备份不审批、直接拒绝", result.summary);
    result = tools.invoke(callFor(QStringLiteral("backup.restore"),
                                  QJsonObject{{QStringLiteral("backupId"), QStringLiteral("launcher-zip")}}));
    check(result.status == AgentToolResult::Status::Error && !host.restored,
          "启动器工具：启动器自己的 zip 备份不由智能体恢复", result.summary);

    // ---------- 只读检查与打开页面 ----------
    result = tools.invoke(callFor(QStringLiteral("upgrade.inspect")));
    check(result.status == AgentToolResult::Status::Ok, "启动器工具：upgrade.inspect 只读自动");
    result = tools.invoke(callFor(QStringLiteral("launcher.openPage"),
                                  QJsonObject{{QStringLiteral("page"), QStringLiteral("logs")}}));
    check(result.status == AgentToolResult::Status::Ok, "启动器工具：openPage 打开页面");
    check(host.lastPage == QStringLiteral("logs"), "启动器工具：页面名传到宿主");
    result = tools.invoke(callFor(QStringLiteral("launcher.openPage"),
                                  QJsonObject{{QStringLiteral("page"), QStringLiteral("settings")}}));
    check(result.status == AgentToolResult::Status::Error,
          "启动器工具：未知页面被 schema 拒绝");
    result = tools.invoke(callFor(QStringLiteral("upgrade.openWizard")));
    check(result.status == AgentToolResult::Status::Ok &&
              result.data.value(QStringLiteral("page")).toString() == QStringLiteral("upgrade"),
          "启动器工具：upgrade.openWizard 打开升级向导", result.summary);
    check(host.lastPage == QStringLiteral("upgrade"),
          "启动器工具：upgrade.openWizard 传给宿主 upgrade");

    // ---------- S5.3: 崩溃快照 / 日志检索 ----------
    QTemporaryDir snapshotDir;
    check(snapshotDir.isValid(), "启动器工具：S5.3 临时目录可用");
    if (snapshotDir.isValid()) {
        const QString logPath = snapshotDir.filePath(QStringLiteral("latest.log"));
        {
            QFile file(logPath);
            check(file.open(QIODevice::WriteOnly), "启动器工具：写日志夹具");
            file.write(QStringLiteral("[12:00:00] [main/INFO]: Loading 3 mods:\n"
                                      "[12:00:00] [main/INFO]: - examplemod 1.2.0\n"
                                      "[12:00:01] [main/INFO]: password = hunter2\n"
                                      "[12:00:02] [main/ERROR]: Mixin apply for mod examplemod failed "
                                      "examplemod.mixins.json:ExampleMixin\n")
                           .toUtf8());
            file.close();
        }
        host.logPath = logPath;
        const QString reportId = QStringLiteral("crash-2026-01-01_12.00.00-client.txt");
        const QString crashPath = snapshotDir.filePath(reportId);
        {
            QFile file(crashPath);
            check(file.open(QIODevice::WriteOnly), "启动器工具：写崩溃报告夹具");
            file.write(QStringLiteral("---- Minecraft Crash Report ----\n"
                                      "// Oops.\n"
                                      "\n"
                                      "Time: 2026-01-01 12:00:00\n"
                                      "Description: Mod loading failed\n"
                                      "\n"
                                      "java.lang.RuntimeException: Failed to load mod file examplemod-1.2.0.jar\n"
                                      "\tat cpw.mods.modlauncher.LaunchServiceHandlerDecorator.launch(LaunchServiceHandlerDecorator.java:39)\n"
                                      "Caused by: org.spongepowered.asm.mixin.throwables.MixinApplyError: "
                                      "Error applying mixin examplemod.mixins.json:ExampleMixin from mod examplemod\n"
                                      "\tat org.spongepowered.asm.mixin.transformer.MixinProcessor.applyMixins(MixinProcessor.java:392)\n"
                                      "\n"
                                      "-- System Details --\n"
                                      "Details:\n"
                                      "\tMinecraft Version: 1.20.1\n"
                                      "\tJava Version: 17.0.8, Microsoft\n"
                                      "\tMemory: 2147483648 bytes (2048 MiB) up to 4294967296 bytes (4096 MiB)\n"
                                      "\tSuspected Mods: examplemod (Example Mod 1.2.0)\n"
                                      "\tMod List: \n"
                                      "\t\texamplemod-1.2.0.jar |Example Mod |examplemod |1.2.0 |DONE |Manifest: NOSIGNATURE\n"
                                      "\tLevel spawn location: World: (0,64,0) in C:\\\\Users\\\\player\\\\saves\\\\world\n")
                           .toUtf8());
            file.close();
        }
        AgentHostCrashReport hostReport;
        hostReport.fileName = reportId;
        hostReport.path = crashPath;
        hostReport.label = QStringLiteral("versions/1.20.1-Fabric/crash-reports");
        hostReport.modifiedAt = QDateTime::currentDateTimeUtc();
        hostReport.bytes = QFileInfo(crashPath).size();
        host.crashEntries.append(hostReport);

        // 日志检索：自动执行、带行号、遮凭据。
        result = tools.invoke(callFor(QStringLiteral("logs.search"),
                                      QJsonObject{{QStringLiteral("query"), QStringLiteral("mixin")}}));
        check(result.status == AgentToolResult::Status::Ok, "启动器工具：logs.search 自动执行",
              result.summary);
        check(result.data.value(QStringLiteral("totalMatches")).toInt() == 1,
              "启动器工具：logs.search 命中 1 处");
        check(result.data.value(QStringLiteral("resolvedSource")).toString() ==
                  QStringLiteral("instance"),
              "启动器工具：logs.search 返回 resolvedSource（续读要原样传回 source）",
              result.data.value(QStringLiteral("resolvedSource")).toString());
        const QJsonArray searchMatches = result.data.value(QStringLiteral("matches")).toArray();
        check(searchMatches.size() == 1 &&
                  searchMatches.first().toObject().value(QStringLiteral("line")).toInt() == 4,
              "启动器工具：logs.search 带行号");
        result = tools.invoke(callFor(QStringLiteral("logs.search"),
                                      QJsonObject{{QStringLiteral("query"), QStringLiteral("password")},
                                                  {QStringLiteral("before"), 1}}));
        const QString searchText =
            QString::fromUtf8(QJsonDocument(result.data).toJson(QJsonDocument::Compact));
        check(!searchText.contains(QStringLiteral("hunter2")),
              "启动器工具：日志搜索里的口令被遮挡");
        result = tools.invoke(callFor(QStringLiteral("logs.search")));
        check(result.status == AgentToolResult::Status::Error,
              "启动器工具：logs.search 缺 query 被 schema 拒");
        result = tools.invoke(callFor(QStringLiteral("logs.search"),
                                      QJsonObject{{QStringLiteral("query"), QStringLiteral("x")},
                                                  {QStringLiteral("source"), QStringLiteral("nope")}}));
        check(result.status == AgentToolResult::Status::Error,
              "启动器工具：logs.search 的 source 只认枚举值");
        check(result.summary.contains(QStringLiteral("auto")) &&
                  result.summary.contains(QStringLiteral("launcher")),
              "启动器工具：source 枚举报错列出可选键", result.summary);
        // 别把日志来源标签当键传回来：硬造一个合法枚举但实例没有的来源，报错要说可用哪些键。
        result = tools.invoke(callFor(QStringLiteral("logs.search"),
                                      QJsonObject{{QStringLiteral("query"), QStringLiteral("x")},
                                                  {QStringLiteral("source"), QStringLiteral("launcher")}}));
        check(result.status == AgentToolResult::Status::Error &&
                  result.data.value(QStringLiteral("errorCode")).toString() ==
                      QStringLiteral("not_found") &&
                  result.summary.contains(QStringLiteral("instance")),
              "启动器工具：没有的日志来源报 not_found 并列出可用键", result.summary);

        // 严格模式下日志读取要逐次确认，拒绝后不给内容。
        tools.setStrictEgress(true);
        result = tools.invoke(callFor(QStringLiteral("logs.search"),
                                      QJsonObject{{QStringLiteral("query"), QStringLiteral("mixin")}}));
        check(result.status == AgentToolResult::Status::ApprovalRequired,
              "启动器工具：严格模式下日志搜索要确认");
        {
            const AgentToolResult denied = tools.resolveApproval(approvalIdOf(result), false);
            check(denied.error.kind == Agent::ErrorKind::ApprovalDenied,
                  "启动器工具：拒绝后不给搜索结果");
        }
        tools.setStrictEgress(false);

        // 按行读取。
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 2},
                                                  {QStringLiteral("lineCount"), 2}}));
        check(result.status == AgentToolResult::Status::Ok, "启动器工具：logs.readRange 自动执行",
              result.summary);
        check(result.data.value(QStringLiteral("firstLine")).toInt() == 2 &&
                  result.data.value(QStringLiteral("lastLine")).toInt() == 3,
              "启动器工具：logs.readRange 回行号范围");
        check(result.data.value(QStringLiteral("totalLines")).toInt() == 4,
              "启动器工具：logs.readRange 回总行数");
        check(result.data.value(QStringLiteral("nextStartLine")).toInt() == 4 &&
                  result.data.value(QStringLiteral("resolvedSource")).toString() ==
                      QStringLiteral("instance") &&
                  result.data.value(QStringLiteral("source")).toString() ==
                      QStringLiteral("versions/1.20.1-Fabric/logs/latest.log"),
              "启动器工具：logs.readRange 返回续读行号、来源键与相对标签");
        check(!result.data.value(QStringLiteral("evidence")).toArray().isEmpty() &&
                  !QJsonDocument(result.data).toJson(QJsonDocument::Compact).contains("hunter2"),
              "启动器工具：日志分页保留脱敏证据");

        tools.setStrictEgress(true);
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 2},
                                                  {QStringLiteral("lineCount"), 2}}));
        check(result.status == AgentToolResult::Status::ApprovalRequired && result.data.isEmpty(),
              "启动器工具：严格模式首读需确认");
        const AgentToolResult approvedPage = tools.resolveApproval(approvalIdOf(result), true);
        check(approvedPage.status == AgentToolResult::Status::Ok &&
                  approvedPage.data.value(QStringLiteral("nextStartLine")).toInt() == 4,
              "启动器工具：确认后收到日志续读行号");
        const QJsonObject continuation{
            {QStringLiteral("startLine"), approvedPage.data.value(QStringLiteral("nextStartLine"))},
            {QStringLiteral("source"), approvedPage.data.value(QStringLiteral("resolvedSource"))}};
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"), continuation));
        check(result.status == AgentToolResult::Status::ApprovalRequired && result.data.isEmpty(),
              "启动器工具：严格模式续读仍需确认");
        const AgentToolResult deniedPage = tools.resolveApproval(approvalIdOf(result), false);
        check(deniedPage.error.kind == Agent::ErrorKind::ApprovalDenied &&
                  deniedPage.data == QJsonObject{{QStringLiteral("denied"), true}},
              "启动器工具：拒绝后只返回拒绝标记");
        tools.setStrictEgress(false);

        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 0}}));
        check(result.status == AgentToolResult::Status::Error,
              "启动器工具：logs.readRange 拒绝 startLine=0");
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 40}}));
        check(result.status == AgentToolResult::Status::Ok &&
                  result.data.value(QStringLiteral("truncated")).toBool() &&
                  result.data.value(QStringLiteral("nextStartLine")).isNull(),
              "启动器工具：越界读取标截断与末尾");

        const QString pagedLogPath = snapshotDir.filePath(QStringLiteral("paged.log"));
        host.logPath = pagedLogPath;
        {
            QFile file(host.logPath);
            check(file.open(QIODevice::WriteOnly), "启动器工具：写分页日志夹具");
            file.write(QByteArrayLiteral("tick\n").repeated(501));
            const QByteArray wideLine = QByteArray(4000, 'x') + '\n';
            file.write(wideLine.repeated(66));
        }
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 1}}));
        check(result.status == AgentToolResult::Status::Ok &&
                  result.data.value(QStringLiteral("lines")).toArray().size() == 50 &&
                  result.data.value(QStringLiteral("nextStartLine")).toInt() == 51,
              "启动器工具：日志默认读 50 行");
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 1},
                                                  {QStringLiteral("lineCount"), 500}}));
        check(result.status == AgentToolResult::Status::Ok &&
                  result.data.value(QStringLiteral("lines")).toArray().size() == 500 &&
                  result.data.value(QStringLiteral("nextStartLine")).toInt() == 501,
              "启动器工具：日志可显式读 500 行");
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 1},
                                                  {QStringLiteral("lineCount"), 501}}));
        check(result.status == AgentToolResult::Status::Error,
              "启动器工具：日志读取拒绝超过 500 行");
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 502},
                                                  {QStringLiteral("lineCount"), 66}}));
        const int nextLine = result.data.value(QStringLiteral("nextStartLine")).toInt();
        check(result.status == AgentToolResult::Status::Ok &&
                  result.data.value(QStringLiteral("truncated")).toBool() &&
                  result.data.value(QStringLiteral("lastLine")).toInt() == 502 && nextLine == 503,
              "启动器工具：字符预算截断后从实际末行的下一行继续");
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), nextLine},
                                                  {QStringLiteral("maxChars"), 100}}));
        // 首行超出 maxChars 时返回截断前缀、标 truncatedLine，且 nextStartLine 前进到下一行（不原地打转）。
        const QString firstPrefix = result.data.value(QStringLiteral("lines"))
                                        .toArray()
                                        .first()
                                        .toObject()
                                        .value(QStringLiteral("text"))
                                        .toString();
        check(result.status == AgentToolResult::Status::Ok &&
                  result.data.value(QStringLiteral("truncatedLine")).toBool() &&
                  result.data.value(QStringLiteral("nextStartLine")).toInt() == nextLine + 1 &&
                  firstPrefix.size() == 100,
              "启动器工具：首行超 maxChars 时返回截断前缀、标 truncatedLine 且 nextStartLine 前进到下一行",
              QStringLiteral("next=%1")
                  .arg(result.data.value(QStringLiteral("nextStartLine")).toInt()));

        // #213：首行 10000 字符（超过 maxChars 上限 4096）时，续读前进到第 2 行。
        host.logPath = snapshotDir.filePath(QStringLiteral("ten-k-first.log"));
        {
            QFile file(host.logPath);
            check(file.open(QIODevice::WriteOnly), "启动器工具：写首行 10000 字符日志夹具");
            file.write(QByteArray(10000, 'a'));
            file.write("\n");
            file.write(QByteArray("[12:00:01] [main/INFO]: second line after 10000 chars ") +
                       QByteArray(120, 'b') + "\n");
        }
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 1}}));
        check(result.status == AgentToolResult::Status::Ok &&
                  result.data.value(QStringLiteral("truncatedLine")).toBool() &&
                  result.data.value(QStringLiteral("lines")).toArray().size() == 1 &&
                  result.data.value(QStringLiteral("nextStartLine")).toInt() == 2,
              "#213 启动器工具：首行 10000 字符被截断后标 truncatedLine 并给出 nextStartLine=2",
              QStringLiteral("next=%1")
                  .arg(result.data.value(QStringLiteral("nextStartLine")).toInt()));
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"),
                                                   result.data.value(QStringLiteral("nextStartLine")).toInt()}}));
        check(result.status == AgentToolResult::Status::Ok &&
                  result.data.value(QStringLiteral("firstLine")).toInt() == 2 &&
                  result.data.value(QStringLiteral("lines"))
                      .toArray()
                      .first()
                      .toObject()
                      .value(QStringLiteral("text"))
                      .toString()
                      .startsWith(QStringLiteral("[12:00:01] [main/INFO]: second line after 10000 chars")) &&
                  result.data.value(QStringLiteral("nextStartLine")).isNull(),
              "#213 启动器工具：首行 10000 字符时续读能前进到第 2 行");

        // maxChars=1 且首个字符是代理对：不能返回空行、也不能跳过这一行。
        host.logPath = snapshotDir.filePath(QStringLiteral("surrogate.log"));
        {
            QFile file(host.logPath);
            check(file.open(QIODevice::WriteOnly), "启动器工具：写代理对日志夹具");
            // 首个字符是 4 字节 UTF-8（一个代理对），后面还有内容。
            QByteArray bytes = QByteArray::fromHex("F09F9880");  // 一个 4 字节 UTF-8 字符
            bytes += "tail\nsecond\n";
            file.write(bytes);
        }
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 1},
                                                  {QStringLiteral("maxChars"), 1}}));
        check(result.status == AgentToolResult::Status::Ok &&
                  result.data.value(QStringLiteral("truncatedLine")).toBool() &&
                  result.data.value(QStringLiteral("nextStartLine")).toInt() == 1,
              "启动器工具：maxChars=1 遇代理对时停在第 1 行等续页，不跳行",
              QStringLiteral("next=%1 lines=%2")
                  .arg(result.data.value(QStringLiteral("nextStartLine")).toInt())
                  .arg(result.data.value(QStringLiteral("lines")).toArray().size()));
        host.logPath = pagedLogPath;
        result = tools.invoke(callFor(QStringLiteral("logs.readRange"),
                                      QJsonObject{{QStringLiteral("startLine"), 567}}));
        check(result.status == AgentToolResult::Status::Ok &&
                  result.data.value(QStringLiteral("lastLine")).toInt() == 567 &&
                  result.data.value(QStringLiteral("indexComplete")).toBool() &&
                  result.data.value(QStringLiteral("nextStartLine")).isNull(),
              "启动器工具：读到末行后续读行号为空",
              QStringLiteral("last=%1 complete=%2 next=%3 total=%4")
                  .arg(result.data.value(QStringLiteral("lastLine")).toInt())
                  .arg(result.data.value(QStringLiteral("indexComplete")).toBool())
                  .arg(result.data.value(QStringLiteral("nextStartLine")).toInt(-1))
                  .arg(result.data.value(QStringLiteral("totalLines")).toInt()));
        host.logPath = logPath;

        // 崩溃快照：默认最新一份报告。
        result = tools.invoke(callFor(QStringLiteral("diagnostics.crashSnapshot")));
        check(result.status == AgentToolResult::Status::Ok, "启动器工具：crashSnapshot 自动执行",
              result.summary);
        const QJsonObject crash = result.data.value(QStringLiteral("crash")).toObject();
        check(crash.value(QStringLiteral("phase")).toString() == QStringLiteral("mod_initialization"),
              "启动器工具：crashSnapshot 给出崩溃阶段",
              crash.value(QStringLiteral("phase")).toString());
        check(crash.value(QStringLiteral("exception")).toString() ==
                  QStringLiteral("java.lang.RuntimeException"),
              "启动器工具：crashSnapshot 给出顶层异常",
              crash.value(QStringLiteral("exception")).toString());
        bool sawMixinRule = false;
        for (const QJsonValue &value : result.data.value(QStringLiteral("matchedRules")).toArray()) {
            if (value.toString() == QStringLiteral("MIXIN_APPLY_FAILED")) sawMixinRule = true;
        }
        check(sawMixinRule, "启动器工具：crashSnapshot 命中 Mixin 规则");
        const QJsonArray snapshotSuspects = result.data.value(QStringLiteral("suspects")).toArray();
        check(!snapshotSuspects.isEmpty(), "启动器工具：crashSnapshot 给出嫌疑模组");
        const QString environmentLoader = result.data.value(QStringLiteral("environment"))
                                              .toObject()
                                              .value(QStringLiteral("loader"))
                                              .toString();
        check(environmentLoader == QStringLiteral("forge"),
              "启动器工具：crashSnapshot 的环境来自报告", environmentLoader);
        check(result.data.value(QStringLiteral("evidence")).toArray().size() >= 1,
              "启动器工具：crashSnapshot 带证据");
        const QString snapshotText =
            QString::fromUtf8(QJsonDocument(result.data).toJson(QJsonDocument::Compact));
        check(!snapshotText.contains(QStringLiteral("C:\\\\Users")),
              "启动器工具：crashSnapshot 不含本机路径");
        const QString snapshotSignature =
            result.data.value(QStringLiteral("signature")).toString();
        check(!snapshotSignature.isEmpty() && snapshotSignature.startsWith(QStringLiteral("crash:")),
              "启动器工具：crashSnapshot 给出症状键", snapshotSignature);
        check(!result.data.contains(QStringLiteral("priorCases")),
              "启动器工具：病例库关闭时不给历史病例");
        result = tools.invoke(callFor(QStringLiteral("diagnostics.crashSnapshot"),
                                      QJsonObject{{QStringLiteral("reportId"),
                                                   QStringLiteral("nope.txt")}}));
        check(result.status == AgentToolResult::Status::Error,
              "启动器工具：未知 reportId 被拒");

        // 病例库打开：同签名的历史病例按本地排序回来，只有动作标签与结果，没有路径明细。
        AgentSettings::setRepairCasesEnabled(true);
        {
            AgentRepairCase::Store cases;
            AgentRepairCase::Case item;
            item.signature = snapshotSignature;
            item.actions = {QStringLiteral("file:disabled:mods")};
            item.files = {QStringLiteral("mods/example-1.0.jar.disabled")};
            item.outcome = QStringLiteral("verified");
            item.verified = true;
            QString caseProblem;
            check(cases.record(item, &caseProblem), "启动器工具：病例落进沙盒", caseProblem);
        }
        result = tools.invoke(callFor(QStringLiteral("diagnostics.crashSnapshot")));
        const QJsonArray prior = result.data.value(QStringLiteral("priorCases")).toArray();
        check(prior.size() == 1, "启动器工具：同签名的历史病例回来了",
              QString::number(prior.size()));
        const QJsonObject priorCase = prior.isEmpty() ? QJsonObject() : prior.first().toObject();
        check(priorCase.value(QStringLiteral("actions")).toArray().size() == 1 &&
                  priorCase.value(QStringLiteral("successes")).toInt() == 1,
              "启动器工具：历史病例带动作和成功次数");
        const QString priorText =
            QString::fromUtf8(QJsonDocument(priorCase).toJson(QJsonDocument::Compact));
        check(!priorCase.contains(QStringLiteral("files")) &&
                  !priorText.contains(QStringLiteral("example-1.0")),
              "启动器工具：历史病例不带相对路径明细", priorText);
        AgentSettings::setRepairCasesEnabled(false);
        AgentRepairCase::Store().clear(nullptr);

        // 崩溃报告全文：只回分段摘要，原文进 artifact 且已脱敏。
        result = tools.invoke(callFor(QStringLiteral("crash.readFull"),
                                      QJsonObject{{QStringLiteral("reportId"), reportId}}));
        check(result.status == AgentToolResult::Status::Ok, "启动器工具：crash.readFull 自动执行",
              result.summary);
        const QString artifactId = result.data.value(QStringLiteral("artifactId")).toString();
        check(!artifactId.isEmpty(), "启动器工具：crash.readFull 存了 artifact");
        check(!result.data.value(QStringLiteral("segments")).toArray().isEmpty(),
              "启动器工具：crash.readFull 给分段目录");
        check(result.data.value(QStringLiteral("totalLines")).toInt() > 5,
              "启动器工具：crash.readFull 回总行数");
        const QString fullText =
            QString::fromUtf8(QJsonDocument(result.data).toJson(QJsonDocument::Compact));
        check(!fullText.contains(QStringLiteral("C:\\\\Users")),
              "启动器工具：crash.readFull 的输出不含本机路径");
        if (!artifactId.isEmpty()) {
            AgentArtifactStore store;
            QString stored;
            QString storeProblem;
            check(store.readModel(QStringLiteral("session-1"), artifactId, 0, 100000, &stored,
                                  &storeProblem),
                  "启动器工具：crash.readFull 的 artifact 读得回来", storeProblem);
            check(stored.contains(QStringLiteral("MixinApplyError")),
                  "启动器工具：artifact 里有报告原文");
            check(!stored.contains(QStringLiteral("C:\\\\Users")),
                  "启动器工具：artifact 里的本机路径已换掉");
        }
        result = tools.invoke(callFor(QStringLiteral("crash.readFull")));
        check(result.status == AgentToolResult::Status::Error,
              "启动器工具：crash.readFull 必须给 reportId");
        host.crashEntries.clear();
    }

    // ---------- memory.suggest：系统内存经宿主取，建议值按注入的内存量算 ----------
    {
        // 以前这里直接读真机内存，同一个用例换台机器就换一个建议值。改成经宿主取之后，
        // 夹具注入什么就算什么；这个假宿主只覆盖 systemMemory()，其余照旧。
        class MemoryHost final : public AgentLauncherTestHost {
        public:
            SystemMemory::Usage usage{16384, 12288};
            SystemMemory::Usage systemMemory() const override { return usage; }
        };
        MemoryHost memoryHost;
        AgentDiagnosticProjection::InstanceFacts memoryFacts;
        memoryFacts.instanceId = contextFor().instanceId;
        memoryFacts.modCount = 0;
        memoryHost.instances.append(memoryFacts);
        AgentLauncherTools memoryTools(&memoryHost, [](QString *) { return contextFor(); });

        const AgentToolResult suggested =
            memoryTools.invoke(callFor(QStringLiteral("memory.suggest")));
        check(suggested.status == AgentToolResult::Status::Ok,
              "启动器工具：memory.suggest 自动执行", suggested.summary);
        check(suggested.data.value(QStringLiteral("totalMb")).toInteger() == 16384 &&
                  suggested.data.value(QStringLiteral("availableMb")).toInteger() == 12288,
              "启动器工具：memory.suggest 的内存读数来自宿主，不是真机",
              QString::fromUtf8(QJsonDocument(suggested.data).toJson(QJsonDocument::Compact)));
        const int expectedXmx = GlobalJavaSettings::suggestXmxMb(16384, 12288, 0);
        check(suggested.data.value(QStringLiteral("suggestedXmxMb")).toInt() == expectedXmx,
              "启动器工具：memory.suggest 按注入的内存算建议值",
              QStringLiteral("got %1 want %2")
                  .arg(suggested.data.value(QStringLiteral("suggestedXmxMb")).toInt())
                  .arg(expectedXmx));

        // 换一个注入值，建议值跟着变：证明这条路上没有偷偷读真机。
        memoryHost.usage = SystemMemory::Usage{32768, 24576};
        const AgentToolResult bigger =
            memoryTools.invoke(callFor(QStringLiteral("memory.suggest")));
        check(bigger.data.value(QStringLiteral("suggestedXmxMb")).toInt() ==
                  GlobalJavaSettings::suggestXmxMb(32768, 24576, 0) &&
                  bigger.data.value(QStringLiteral("suggestedXmxMb")).toInt() > expectedXmx,
              "启动器工具：宿主内存变了建议值跟着变",
              QStringLiteral("%1 -> %2")
                  .arg(expectedXmx)
                  .arg(bigger.data.value(QStringLiteral("suggestedXmxMb")).toInt()));
    }

    // ---------- schema / 未知参数 ----------
    result = tools.invoke(callFor(QStringLiteral("diagnostics.startup"),
                                  QJsonObject{{QStringLiteral("instanceId"), QStringLiteral("other")}}));
    check(result.status == AgentToolResult::Status::Error,
          "启动器工具：模型传入 instanceId 被拒（只认会话锁定）");
    result = tools.invoke(callFor(QStringLiteral("no.such.tool")));
    check(result.status == AgentToolResult::Status::Error, "启动器工具：未知工具被拒");
}
