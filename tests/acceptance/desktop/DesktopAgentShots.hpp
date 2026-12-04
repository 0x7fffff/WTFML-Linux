#pragma once
// 智能体页真窗口样张（--agent-shots，#280 C1-2）：无会话空状态、急救进行中且 Auto-safe 已开、
// 崩溃转发后的「是否开启 Auto-safe」确认框、计划审批卡（带「执行时单独确认」）、
// 「从快照恢复…」里智能体修复前备份一行与点开后的还原确认框。
// 会话、计划与备份都是写进隔离目录的演示数据，模型是不收尾的假客户端，不发请求。开发工具，不进启动器。
// 环境变量 WTFML_SHOT_FILTER 只拍文件名含这段的；WTFML_SHOT_LANG=en 时文件名带 -en。
#include "DesktopDesignShots.hpp"
#include "AgentApprovalCard.hpp"
#include "AgentPage.hpp"
#include "InlineMessage.hpp"
#include "OverlayHost.hpp"
#include "agent/AgentApprovalPolicy.hpp"
#include "agent/AgentBackupIndex.hpp"
#include "controllers/AgentController.hpp"
#include "controllers/BackupController.hpp"

#include <QJsonArray>
#include <QLocale>
#include <QPointer>
#include <QPushButton>
#include <QTimer>

namespace AgentShots {

struct Shot {
    QString file;
    QString theme;
    std::function<QWidget *(MainWindow &)> setup;
};

inline void prepareController(MainWindow &w, bool streaming) {
    AgentController *controller = w.agentController();
    if (streaming) controller->setModelClientForTest(new DesignShots::StreamingAgentClient(&w));
    AgentProviderProfile profile;
    profile.id = QStringLiteral("shot");
    profile.name = QStringLiteral("示例服务");
    profile.baseUrl = QStringLiteral("https://api.example.com/v1");
    profile.model = QStringLiteral("example-model");
    controller->applyProfileForTest(profile, QStringLiteral("sk-example"));
}

/// 空状态与计划卡走页面直灌（和设计稿对照同一路），再把两颗胶囊按主界面的样子摆出来。
inline AgentPage *seededPage(MainWindow &w, const QString &state) {
    w.ui()->getTabWidget()->setCurrentIndex(MainWindowUI::agentTabIndex());
    w.ui()->overlay()->evict();
    auto *page = w.findChild<AgentPage *>();
    if (page == nullptr) return nullptr;
    DesignShots::seedAgent(*page, state);
    page->setWorkflowStatus(QString());
    page->setAutoSafeVisible(true);
    page->setReasoningLevels({{QString(), QCoreApplication::translate("AgentController", "不发送")},
                              {QStringLiteral("low"), QCoreApplication::translate("AgentController", "低")}},
                             QString());
    return page;
}

inline QWidget *emptyState(MainWindow &w) {
    seededPage(w, QStringLiteral("empty"));
    return &w;
}

/// 急救进行中：走真控制器（askAboutCrash 另起急救会话），再点开 Auto-safe。
inline QWidget *rescueRunning(MainWindow &w) {
    w.ui()->getTabWidget()->setCurrentIndex(MainWindowUI::agentTabIndex());
    w.ui()->overlay()->evict();
    prepareController(w, true);
    const QVariant suppressed = qApp->property("wtfml.suppressAgentPrompt");
    qApp->setProperty("wtfml.suppressAgentPrompt", true);
    w.agentController()->askAboutCrash(QStringLiteral("实例：机械动力 Create\n退出码：0xC0000005（内存访问冲突）"),
                                       QStringLiteral("create"));
    qApp->setProperty("wtfml.suppressAgentPrompt", suppressed);
    auto *page = w.findChild<AgentPage *>();
    auto *button = page != nullptr ? page->findChild<QPushButton *>(QStringLiteral("agentAutoSafeButton")) : nullptr;
    if (button != nullptr && !button->isChecked()) button->click();
    return &w;
}

/// 崩溃转发后的确认框：askAboutCrash 卡在询问框的嵌套事件循环里，排到下一拍调（同 i141）。
inline QWidget *crashPrompt(MainWindow &w) {
    w.ui()->getTabWidget()->setCurrentIndex(MainWindowUI::agentTabIndex());
    w.ui()->overlay()->evict();
    QTimer::singleShot(0, &w, [&w] {
        prepareController(w, true);
        const QVariant suppressed = qApp->property("wtfml.suppressAgentPrompt");
        qunsetenv("WTFML_SUPPRESS_AGENT_PROMPT");
        qApp->setProperty("wtfml.suppressAgentPrompt", false);
        w.agentController()->askAboutCrash(QStringLiteral("实例：机械动力 Create\n退出码：0xC0000005（内存访问冲突）"),
                                           QStringLiteral("create"));
        qApp->setProperty("wtfml.suppressAgentPrompt", suppressed);
    });
    return &w;
}

/// 计划审批卡：步骤是演示数据，逐次确认标记走真的 alwaysConfirm。
inline QWidget *planCard(MainWindow &w) {
    AgentPage *page = seededPage(w, QStringLiteral("chat"));
    if (page == nullptr) return &w;
    struct Step {
        const char *tool;
        const char *reason;
        QJsonObject arguments;
    };
    // 步骤说明是模型写的文字；英文样张里换成英文演示句。
    const bool en = qgetenv("WTFML_SHOT_LANG") == "en";
    const auto pick = [en](const char *zh, const char *english) { return en ? english : zh; };
    const QList<Step> steps{
        {"repair.begin", pick("复制实例到隔离工作区", "Copy the instance into an isolated workspace"), {}},
        {"fs.write", pick("把光影配置里的分辨率调回默认", "Reset the shader resolution to default"),
         {{"path", "config/iris.properties"}}},
        {"settings.set", pick("去掉导致崩溃的 JVM 参数", "Remove the JVM argument that causes the crash"),
         {{"key", "args.extraJvm"}, {"value", "-Xmx4G"}}},
        {"loader.install", pick("补装缺失的 Fabric Loader", "Install the missing Fabric Loader"), {{"loader", "fabric"}}},
        {"repair.verify", pick("测试启动并检查日志", "Test launch and check the log"), {}},
    };
    const QString goal = en ? QStringLiteral("Fix the startup crash caused by the shader pack")
                            : QStringLiteral("修复光影包导致的启动崩溃");
    QString preview = (en ? QStringLiteral("Goal: ") : QStringLiteral("目标：")) + goal + QLatin1Char(10);
    QJsonArray confirm;
    QJsonArray planSteps;
    int index = 1;
    for (const Step &step : steps) {
        preview += QStringLiteral("%1. %2 — %3\n").arg(index++).arg(QString::fromLatin1(step.tool),
                                                                    QString::fromUtf8(step.reason));
        if (!step.arguments.isEmpty())
            preview += QString::fromUtf8(QJsonDocument(step.arguments).toJson(QJsonDocument::Compact)) + QLatin1Char('\n');
        Agent::ToolCall call;
        call.name = QString::fromLatin1(step.tool);
        call.arguments = step.arguments;
        confirm.append(AgentApprovalPolicy::alwaysConfirm(call));
        planSteps.append(
            QJsonObject{{QStringLiteral("tool"), call.name},
                        {QStringLiteral("arguments"), step.arguments},
                        {QStringLiteral("reason"), QString::fromUtf8(step.reason)},
                        {QStringLiteral("verify"), call.name == QLatin1String("repair.verify")}});
    }
    const QJsonObject plan{{QStringLiteral("goal"), goal}, {QStringLiteral("steps"), planSteps}};
    page->showApproval(QJsonObject{
        {QStringLiteral("approvalId"), QStringLiteral("plan-demo")},
        {QStringLiteral("displayName"),
         QCoreApplication::translate("AgentWorkflowEngine", "修复计划")},
        {QStringLiteral("target"), QStringLiteral("机械动力 Create")},
        {QStringLiteral("summary"), goal},
        {QStringLiteral("preview"), preview.trimmed()},
        {QStringLiteral("backupHint"),
         QCoreApplication::translate(
             "AgentWorkflowEngine",
             "开启 Auto-safe 后，授权范围内的步骤自动执行。其他操作仍受权限和审批限制。")},
        {QStringLiteral("egress"),
         QJsonObject{{QStringLiteral("kind"), QStringLiteral("workflow-plan")},
                     {QStringLiteral("reason"),
                      QCoreApplication::translate("AgentWorkflowEngine", "计划不含文件内容")}}},
        {QStringLiteral("confirmEachTime"), confirm},
        {QStringLiteral("plan"), plan}});
    return &w;
}

/// 审批卡六种样子（#209）：单步写入、修复计划、平台查询首次确认、联网来源、play「安装并启动」、
/// 安装资源（带前置行）。
/// 请求走真的 AgentApprovalPolicy::request（档位字段与真卡一致），文字是演示数据。
inline QWidget *approvalCard(MainWindow &w, const QString &kind) {
    if (kind == QLatin1String("plan")) return planCard(w);
    AgentPage *page = seededPage(w, QStringLiteral("chat"));
    if (page == nullptr) return &w;
    const auto egress = [](const char *kindKey, const QString &reason) {
        return QJsonObject{{QStringLiteral("kind"), QString::fromLatin1(kindKey)},
                           {QStringLiteral("decision"), QStringLiteral("confirm")},
                           {QStringLiteral("reason"), reason}};
    };
    QJsonObject request;
    if (kind == QLatin1String("write")) {
        request = AgentApprovalPolicy::request(
            QStringLiteral("fs.write"), QStringLiteral("写入文件"),
            QStringLiteral("config/iris.properties"),
            QStringLiteral("写入 config/iris.properties（58 → 51 字节）"), QString(),
            QStringLiteral("--- 当前内容\n+++ 写入内容\n- shaderPack=Complementary\n- "
                           "maxShadowRenderDistance=32\n"
                           "+ shaderPack=\n+ maxShadowRenderDistance=12"),
            QCoreApplication::translate(
                "AgentFileToolEngine",
                "写入前会先备份，可在实例设置「备份与操作」页的「从快照恢复…」中还原。"),
            egress("config-file", QCoreApplication::translate(
                                      "AgentEgressPolicy", "需逐次确认；确认后仅发送脱敏片段。")));
    } else if (kind == QLatin1String("platform")) {
        request = AgentApprovalPolicy::request(
            QStringLiteral("mods.analyzeCompatibility"), QStringLiteral("模组兼容性分析"),
            QStringLiteral("机械动力 Create"),
            QStringLiteral("分析模组兼容性：212 个文件（1.20.1 Forge）"),
            QStringLiteral("本地先读每个 JAR 的声明（不联网）；平台查询只发 "
                           "SHA-1，不发文件名，结果按哈希缓存。"
                           "加 offline=true / platform=false "
                           "可只做本地分析。确认后，本会话内的平台查询不再询问。"),
            QString(), QStringLiteral("平台查询只发 SHA-1；本地分析不写盘。"),
            egress("platform-query",
                   QStringLiteral("把 212 个模组文件的 SHA-1 发给 Modrinth，不发文件名")));
    } else if (kind == QLatin1String("web")) {
        request = AgentApprovalPolicy::request(
            QStringLiteral("web.fetch"), QStringLiteral("抓取网页"),
            QStringLiteral("www.curseforge.com"),
            QStringLiteral(
                "抓取网页：https://www.curseforge.com/minecraft/mc-mods/iris-shaders/files"),
            QStringLiteral("https://www.curseforge.com/minecraft/mc-mods/iris-shaders/files"),
            QString(), QStringLiteral("仅连接公网地址，不跟随至内网；结果按不可信内容处理。"),
            egress("web", QStringLiteral("请求将发送至第三方站点 www.curseforge.com")));
    } else if (kind == QLatin1String("install")) {
        const auto tr = [](const char *text) {
            return QCoreApplication::translate("AgentLauncherTools", text);
        };
        const auto row = [](const char *key, const QString &label, const QString &value) {
            return QJsonObject{{QStringLiteral("key"), QString::fromLatin1(key)},
                               {QStringLiteral("label"), label},
                               {QStringLiteral("value"), value}};
        };
        request = AgentApprovalPolicy::request(
            QStringLiteral("resources.install"), tr("安装资源"), QString(),
            tr("将「%1」%2 安装到「%3」。")
                .arg(QStringLiteral("Iris Shaders"), QStringLiteral("1.7.2+1.20.1"),
                     QStringLiteral("机械动力 Create")),
            QString(), QString(), tr("只新增文件，不覆盖已有文件；安装后可撤销。"),
            QJsonObject{{QStringLiteral("kind"), QStringLiteral("local")},
                        {QStringLiteral("decision"), QStringLiteral("auto")},
                        {QStringLiteral("reason"), tr("安装只写本机目录")}});
        request.insert(QStringLiteral("approveText"), tr("安装"));
        request.insert(QStringLiteral("denyText"), tr("取消"));
        request.insert(
            QStringLiteral("rows"),
            QJsonArray{row("kind", tr("类型"), QStringLiteral("模组")),
                       row("version", tr("版本"), QStringLiteral("1.7.2+1.20.1")),
                       row("dependencies", tr("前置"),
                           QStringLiteral("Sodium 0.5.8、Fabric API 0.92.2")),
                       row("size", tr("下载大小"), QLocale().formattedDataSize(4830000)),
                       row("source", tr("来源"), QStringLiteral("Modrinth"))});
    } else {
        request = QJsonObject{
            {QStringLiteral("play"),
             QJsonObject{
                 {QStringLiteral("instanceName"), QStringLiteral("机械动力：飞升之上")},
                 {QStringLiteral("minecraftVersion"), QStringLiteral("1.18.2")},
                 {QStringLiteral("loader"),
                  QJsonObject{{QStringLiteral("type"), QStringLiteral("Forge")},
                              {QStringLiteral("version"), QStringLiteral("40.2.4")}}},
                 {QStringLiteral("modpack"), QStringLiteral("Create: Above and Beyond 1.3")},
                 {QStringLiteral("source"), QStringLiteral("CurseForge")},
                 {QStringLiteral("downloadSize"), 412000000.0}}}};
    }
    request.insert(QStringLiteral("approvalId"), QStringLiteral("approval-") + kind);
    page->showApproval(request);
    return &w;
}

inline void seedRepairBackup() {
    static bool done = false;
    if (done) return;
    done = true;
    QString id, problem;
    const QList<BackupFiles::FilePayload> files{
        {QStringLiteral("config/iris.properties"), QByteArray("shaderPack=Complementary\n")},
        {QStringLiteral("options.txt"), QByteArray("renderDistance:12\n")}};
    const QJsonArray settings{QJsonObject{{QStringLiteral("key"), QStringLiteral("args.extraJvm")},
                                          {QStringLiteral("old"), QStringLiteral("-Xmx4G")},
                                          {QStringLiteral("new"), QStringLiteral("-Xmx1G")}}};
    AgentBackups::write(QString(AgentBackups::kTriggerRepair), QStringLiteral("create"), QStringLiteral("demo"),
                        QStringLiteral("光影包开了就闪退"), QString(), files, &id, nullptr, &problem,
                        {QStringLiteral("mods/fix.jar")}, settings, QStringLiteral("tx-demo"));
}

inline void seedInstallBackup() {
    static bool done = false;
    if (done) return;
    done = true;
    QString id, problem;
    AgentBackups::writeResourceInstall(
        QStringLiteral("spring"), QStringLiteral("demo-install"), QStringLiteral("装钠模组"),
        QStringLiteral("Sodium"),
        {QStringLiteral("mods/sodium-fabric-0.6.5.jar"), QStringLiteral("mods/fabric-api-0.114.0.jar")},
        {{QStringLiteral("mods/sodium-fabric-0.6.5.jar"), QStringLiteral("0123456789abcdef0123456789abcdef01234567")},
         {QStringLiteral("mods/fabric-api-0.114.0.jar"), QStringLiteral("fedcba9876543210fedcba9876543210fedcba98")}},
        &id, &problem);
}

/// 点掉当前提示框的默认（没有默认就第一颗）按钮。
inline void clickPrompt(MainWindow &w) {
    for (auto *box : w.ui()->overlay()->findChildren<InlineMessageBox *>()) {
        if (box->isHidden()) continue;
        const auto buttons = box->findChildren<QPushButton *>();
        QPushButton *pick = buttons.isEmpty() ? nullptr : buttons.first();
        for (QPushButton *b : buttons) if (b->isDefault()) pick = b;
        if (pick != nullptr) pick->click();
        return;
    }
}

/// 「从快照恢复…」：@p confirm 为假拍选择框；为真先点掉选择框，再拍点开后的还原确认框。
inline QWidget *restorePicker(MainWindow &w, bool confirm) {
    w.ui()->getTabWidget()->setCurrentIndex(MainWindowUI::homeTabIndex());
    DesignShots::seedHome(w);
    seedRepairBackup();
    QTimer::singleShot(0, &w, [&w, confirm] {
        if (confirm) QTimer::singleShot(500, &w, [&w] { clickPrompt(w); });
        if (auto *backup = w.findChild<BackupController *>()) backup->restoreInstance(QStringLiteral("create"));
    });
    return &w;
}

/// 「从快照恢复…」：撤销智能体安装（D2-4a）。
inline QWidget *installUndoPicker(MainWindow &w, bool confirm) {
    w.ui()->getTabWidget()->setCurrentIndex(MainWindowUI::homeTabIndex());
    DesignShots::seedHome(w);
    seedInstallBackup();
    QTimer::singleShot(0, &w, [&w, confirm] {
        if (confirm) QTimer::singleShot(500, &w, [&w] { clickPrompt(w); });
        if (auto *backup = w.findChild<BackupController *>()) backup->restoreInstance(QStringLiteral("spring"));
    });
    return &w;
}

inline QList<Shot> shots() {
    QList<Shot> list;
    const QString lang = qgetenv("WTFML_SHOT_LANG") == "en" ? QStringLiteral("-en") : QString();
    const bool en = !lang.isEmpty();
    const auto suffix = [&lang](const QString &theme) {
        return QLatin1Char('-') + (theme == QLatin1String("dark") ? QStringLiteral("dark") : QStringLiteral("light")) + lang +
               QStringLiteral(".png");
    };
    // 英文只拍浅色。走真控制器的两张（急救进行中、崩溃确认框）留到最后：假模型一直在往页面里吐字，
    // 不能让它污染前面直灌页面的几张。
    for (const QString theme : {QStringLiteral("emerald"), QStringLiteral("dark")}) {
        if (en && theme == QLatin1String("dark")) continue;
        if (!en) list.append({"1-empty" + suffix(theme), theme, emptyState});
        list.append({"4-plan-card" + suffix(theme), theme, planCard});
        list.append({"5a-restore-picker" + suffix(theme), theme, [](MainWindow &w) { return restorePicker(w, false); }});
        list.append({"5b-restore-confirm" + suffix(theme), theme, [](MainWindow &w) { return restorePicker(w, true); }});
        list.append({"6a-install-undo-picker" + suffix(theme), theme, [](MainWindow &w) { return installUndoPicker(w, false); }});
        list.append({"6b-install-undo-confirm" + suffix(theme), theme, [](MainWindow &w) { return installUndoPicker(w, true); }});
    }
    // 审批卡六种（#209）：浅、深各一张；单步写入另拍落日海崖，三套主题齐。
    if (!en) {
        for (const QString theme :
             {QStringLiteral("emerald"), QStringLiteral("dark"), QStringLiteral("ocean")}) {
            for (const QString kind :
                 {QStringLiteral("write"), QStringLiteral("plan"), QStringLiteral("platform"),
                  QStringLiteral("web"), QStringLiteral("play"), QStringLiteral("install")}) {
                if (theme == QLatin1String("ocean") && kind != QLatin1String("write")) continue;
                list.append(
                    {"6-approval-" + kind + QLatin1Char('-') + theme + QStringLiteral(".png"),
                     theme, [kind](MainWindow &w) { return approvalCard(w, kind); }});
            }
        }
    }
    for (const QString theme : {QStringLiteral("emerald"), QStringLiteral("dark")}) {
        if (en && theme == QLatin1String("dark")) continue;
        list.append({"2-rescue-autosafe" + suffix(theme), theme, rescueRunning});
        if (!en) list.append({"3-crash-prompt" + suffix(theme), theme, crashPrompt});
    }
    return list;
}

inline void run(QApplication &app, MainWindow &window, const QString &root) {
    static const QList<Shot> list = [] {
        QList<Shot> all = shots();
        const QString filter = qEnvironmentVariable("WTFML_SHOT_FILTER");
        if (!filter.isEmpty()) all.removeIf([&](const Shot &shot) { return !shot.file.contains(filter); });
        return all;
    }();
    static int index = 0;
    static QJsonArray report;
    static std::function<void()> step;
    step = [&app, &window, root]() {
        if (index >= list.size()) {
            QFile out(root + QStringLiteral("/agent-shots.json"));
            const bool ok = out.open(QIODevice::WriteOnly) &&
                            out.write(QJsonDocument(QJsonObject{{"shots", report}}).toJson()) > 0;
            app.exit(ok ? 0 : 1);
            return;
        }
        const Shot shot = list.at(index++);
        Theme::setSpec(Theme::presetSpec(shot.theme));
        Theme::apply(app);
        window.showNormal();
        window.resize(1280, 800);
        QPointer<QWidget> target = shot.setup(window);
        QTimer::singleShot(300, &window, [&window]() { window.resize(1280, 800); });
        QTimer::singleShot(1400, &window, [&window, root, shot, target]() {
            QImage image = target ? target->grab().toImage() : QImage();
            const bool saved = !image.isNull() && image.save(root + QLatin1Char('/') + shot.file);
            report.append(QJsonObject{{"file", shot.file}, {"saved", saved}});
            window.ui()->overlay()->evict();
            QTimer::singleShot(300, &window, [&window]() {
                window.ui()->overlay()->evict();
                QTimer::singleShot(200, &window, step);
            });
        });
    };
    QTimer::singleShot(1200, &window, step);
}

}  // namespace AgentShots
