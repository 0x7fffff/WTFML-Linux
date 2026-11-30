// T47. HUD 的非交互安装入口（#444 / 方案 §5.3、§9 B4 行）：
// `InstallPageController::enqueueInstall()` / `resolveInstallerJava()` /
// `ResourceInstallController::installModpackConfirmed()`。
//
// 这三处是给「模型问完、用户批准一次 → 自动安装并启动」那条路用的，所以它们的判据只有两条：
// ① 该做的检查一条不少（名字、未完成的导入、重名、Fabric API、安装器 Java、label、入队）；
// ② **一个框都不弹** —— 有问题只写进 `problem`，由调用方决定怎么给用户看。
//
// 弹窗怎么量：这一节每次调那三个函数前后各数一遍 `currentPrompt()`（进程里还没收掉的
// 提示框），两次必须一样。这是 mw_check 那一套现成的判据（`PromptProbe.cpp`），不另写一套。
//
// 整段只碰本机：`enqueueInstall()` 那几条失败路（名字非法 / 重名 / 未完成的导入 / 没给
// 原版号）在盘上就拦下来了，一字节都不下；`installModpackConfirmed()` 那两条失败路
// （同名 Taken、同一个 label 排了第二单）也一样。下载器一律先标成忙，排进去的任务停在
// 队列里、验完就取消，一个文件都不下。
//
// 一处**不该拦**的判据（T47.10）：覆盖层上开着一条看得见的提示时，整合包入口照样入队。
// 它入队前什么都不问，提示关不关不影响；下载完进导入阶段后，那边 `ImportController`
// 自己拿 `queueImportPrompt()` 排队等提示关闭。
#include "Support.hpp"
#include "controllers/DownloadQueueController.hpp"
#include "controllers/ImportController.hpp"
#include "controllers/InstallPageController.hpp"
#include "controllers/ResourceInstallController.hpp"
#include "manage/InstanceFiles.hpp"
#include "util/AppPaths.hpp"

#include <QDir>
#include <QFile>

namespace {

/// 那几个控制器没有 Q_OBJECT（findChild 的静态断言过不去），按现有写法走 dynamic_cast 找。
template <typename T> T *childOf(QObject &root) {
    for (QObject *child : root.findChildren<QObject *>())
        if (auto *typed = dynamic_cast<T *>(child)) return typed;
    return nullptr;
}

/// 一条「能下载」的整合包版本（地址指向一个不会被真正打到的本机端口）。
ResourceCatalog::VersionEntry modpackVersion(const QString &id, const QString &filename) {
    ResourceCatalog::VersionEntry version;
    version.id = id;
    version.versionNumber = QStringLiteral("1.0");
    ResourceCatalog::FileEntry file;
    file.url = QStringLiteral("http://127.0.0.1:9/") + filename;
    file.filename = filename;
    file.size = 128;
    file.primary = true;
    version.files.append(file);
    return version;
}

}  // namespace

int MwNonInteractiveInstallCheck(QApplication &app) {
    Q_UNUSED(app);
    const QString originalDir = AppPaths::minecraftDir();
    QTemporaryDir sandboxRoot;
    check(sandboxRoot.isValid(), "T47.0 临时数据根目录建出来了");
    if (!sandboxRoot.isValid()) return 2;
    const QString root = sandboxRoot.path();

    QSettings sandbox;
    const QVariant foldersBefore = sandbox.value(QStringLiteral("Launcher/Folders"));
    const QVariant currentBefore = sandbox.value(QStringLiteral("Launcher/CurrentFolder"));
    sandbox.setValue(QStringLiteral("Launcher/Folders"), QStringList({root}));
    sandbox.setValue(QStringLiteral("Launcher/CurrentFolder"), root);
    sandbox.sync();
    AppPaths::setMinecraftDir(root);
    QDir().mkpath(AppPaths::versionsDir());

    {
        MainWindow window;
        window.show();
        QApplication::processEvents();
        auto *installPage = childOf<InstallPageController>(window);
        auto *installer = childOf<ResourceInstallController>(window);
        auto *imports = window.findChild<ImportController *>();
        auto *queue = childOf<DownloadQueueController>(window);
        const bool wired = installPage != nullptr && installer != nullptr && imports != nullptr &&
                           queue != nullptr;
        check(wired, "T47.0 安装页、资源安装、导入、下载队列都找得到");
        if (wired) {
            // 收掉开场可能残留的那些提示：这一节数的是"我这几发弹了什么"。
            pumpUntil([] { return currentPrompt() == nullptr; }, 3000);
            // 那一刻屏幕上摆着几条提示（0 / 1）。前后相同 = 这一发没弹窗。
            const auto promptsNow = [] { return currentPrompt() != nullptr ? 1 : 0; };

            // ---- T47.1 InstallRequest 的默认值：不带预设、allowExisting 为假、installerJava 空 ----
            {
                const InstallPageController::InstallRequest defaults;
                check(defaults.pendingPresets.isEmpty() && defaults.presetFingerprints.isEmpty(),
                      "★ T47.1 InstallRequest 默认不带预设");
                check(!defaults.allowExisting, "★ T47.1 InstallRequest 默认不放过已存在的实例");
                check(defaults.installerJava.isEmpty(),
                      "★ T47.1 InstallRequest 默认的安装器 Java 是空（由 enqueueInstall 自己静默选）");
                check(!defaults.fabricApi.has_value(), "★ T47.1 InstallRequest 默认不带 Fabric API");
                check(defaults.loaderIndex == MainWindowUI::modLoaderNoneIndex(),
                      "★ T47.1 InstallRequest 默认的加载器下标是「不安装（纯原版）」",
                      QString::number(defaults.loaderIndex));
            }

            // ---- T47.2 名字非法：回 invalid、problem 非空、一个框都不弹 ----
            {
                const int promptsBefore = promptsNow();
                g_modalTitle.clear();
                InstallPageController::InstallRequest request;
                request.name = QStringLiteral("bad/name");
                request.gameVersion = QStringLiteral("1.21.4");
                QString problem;
                InstallPageController::InstallFailure failure =
                    InstallPageController::InstallFailure::None;
                const Tasks::TaskId task =
                    installPage->enqueueInstall(request, &problem, nullptr, &failure);
                QApplication::processEvents();
                check(task == Tasks::invalidTaskId() && !problem.isEmpty() &&
                          failure == InstallPageController::InstallFailure::Name,
                      "★ T47.2 名字非法：enqueueInstall 回 invalid，种类是「名称」", problem);
                check(problem == InstanceFiles::validateDirName(QStringLiteral("bad/name")),
                      "★ T47.2 名字类失败用的就是盘上那条判据的原话", problem);
                check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                      "★ T47.2 名字非法时一个框都没有弹", g_modalTitle);
                check(queue->pendingCount() == 0, "T47.2 名字非法时没有排进任务队列");
            }

            // ---- T47.3 同名实例已存在且 allowExisting == false：invalid + problem、不弹窗 ----
            {
                const QString name = QStringLiteral("t47-exists");
                writeFileAt(AppPaths::versionJsonPath(name),
                            QByteArrayLiteral("{\"id\":\"t47-exists\"}"));
                const int promptsBefore = promptsNow();
                g_modalTitle.clear();
                InstallPageController::InstallRequest request;
                request.name = name;
                request.gameVersion = QStringLiteral("1.21.4");
                QString problem;
                InstallPageController::InstallFailure failure =
                    InstallPageController::InstallFailure::None;
                const Tasks::TaskId task =
                    installPage->enqueueInstall(request, &problem, nullptr, &failure);
                QApplication::processEvents();
                check(task == Tasks::invalidTaskId() && !problem.isEmpty() &&
                          failure == InstallPageController::InstallFailure::AlreadyExists,
                      "★ T47.3 已存在且没确认过：enqueueInstall 回 invalid", problem);
                check(problem == QStringLiteral("实例「%1」已存在。").arg(name),
                      "★ T47.3 那一句就是安装页原来那句「实例「%1」已存在。」", problem);
                check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                      "★ T47.3 已存在那一路不弹「实例已存在」那一问，也不弹别的", g_modalTitle);
                check(queue->pendingCount() == 0, "T47.3 已存在那一路没有排进任务队列");
                QDir(AppPaths::versionDir(name)).removeRecursively();
            }

            // ---- T47.4 未完成的整合包导入记录：也是 invalid，problem 是原来那一句 ----
            {
                const QString name = QStringLiteral("t47-unfinished-import");
                QDir().mkpath(AppPaths::versionDir(name));
                writeFileAt(InstanceFiles::importMarkerPath(name),
                            QByteArrayLiteral("{\"kind\":\"modpack\"}"));
                const int promptsBefore = promptsNow();
                g_modalTitle.clear();
                InstallPageController::InstallRequest request;
                request.name = name;
                request.gameVersion = QStringLiteral("1.21.4");
                QString problem;
                InstallPageController::InstallFailure failure =
                    InstallPageController::InstallFailure::None;
                const Tasks::TaskId task =
                    installPage->enqueueInstall(request, &problem, nullptr, &failure);
                QApplication::processEvents();
                check(task == Tasks::invalidTaskId() &&
                          failure == InstallPageController::InstallFailure::UnfinishedImport &&
                          problem.contains(QStringLiteral("未完成的整合包导入记录")),
                      "★ T47.4 未完成的整合包导入：回 invalid 并说明原因", problem);
                check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                      "★ T47.4 未完成的整合包导入那一路一个框都没有弹", g_modalTitle);
                QDir(AppPaths::versionDir(name)).removeRecursively();
            }

            // ---- T47.5 原版号为空：problem 是原来那句「未指定原版依赖…」 ----
            {
                const int promptsBefore = promptsNow();
                g_modalTitle.clear();
                InstallPageController::InstallRequest request;
                request.name = QStringLiteral("t47-no-version");
                QString problem;
                const Tasks::TaskId task = installPage->enqueueInstall(request, &problem, nullptr);
                QApplication::processEvents();
                check(task == Tasks::invalidTaskId() &&
                          problem == QStringLiteral("未指定原版依赖，请返回版本列表重新选择。"),
                      "★ T47.5 没给原版号：回 invalid，problem 是原来那一句", problem);
                check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                      "★ T47.5 没给原版号那一路一个框都没有弹", g_modalTitle);
            }

            // ---- T47.6 入队成功那一路：回任务号、waiting 为真、不弹窗、不收页 ----
            //
            // 走的是真入队：下载器先标成忙，排进去的那一单停在队列里，验完就取消。
            {
                window.seedDownloadInFlightForTest(true);
                const QString name = QStringLiteral("t47-queued");
                // Fabric / 纯原版这一档没有外部安装器，`enqueueInstall()` 不会去挑 Java。
                InstallPageController::InstallRequest request;
                request.name = name;
                request.gameVersion = QStringLiteral("1.21.4");
                request.installerJava = QStringLiteral("C:/t47-not-a-real-java.exe");
                QString problem;
                bool waiting = false;
                const int promptsBefore = promptsNow();
                g_modalTitle.clear();
                const Tasks::TaskId first = installPage->enqueueInstall(request, &problem, &waiting);
                QApplication::processEvents();
                check(first != Tasks::invalidTaskId() && problem.isEmpty() && waiting,
                      "★ T47.6 下载器忙时 enqueueInstall 照常排进队列：回任务号、waiting 为真",
                      problem);
                check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                      "★ T47.6 入队成功那一路一个框都没有弹（收页与提示留给 installClicked）",
                      g_modalTitle);
                // 同一个名字再来一次：被排队中那一单占着 ⇒ 名字类失败，也不弹窗。
                InstallPageController::InstallRequest duplicate = request;
                QString duplicateProblem;
                InstallPageController::InstallFailure duplicateFailure =
                    InstallPageController::InstallFailure::None;
                const Tasks::TaskId second =
                    installPage->enqueueInstall(duplicate, &duplicateProblem, nullptr,
                                                &duplicateFailure);
                QApplication::processEvents();
                check(second == Tasks::invalidTaskId() && !duplicateProblem.isEmpty() &&
                          duplicateFailure == InstallPageController::InstallFailure::Name,
                      "★ T47.6 排队中的同名任务算占用：第二次回 invalid、种类是「名称」",
                      duplicateProblem);
                check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                      "★ T47.6 名字被排队任务占着时也不弹窗", g_modalTitle);
                if (first != Tasks::invalidTaskId()) queue->cancelQueued(first);
                window.seedDownloadInFlightForTest(false);
                QApplication::processEvents();
            }

            // ---- T47.7 resolveInstallerJava 在 Fabric / Quilt / 「不安装」下直接回 true ----
            {
                const int promptsBefore = promptsNow();
                const struct {
                    int index;
                    const char *what;
                } cases[] = {
                    {VersionManager::loaderIndexForKind(VersionManager::LoaderKind::Fabric), "Fabric"},
                    {VersionManager::loaderIndexForKind(VersionManager::LoaderKind::Quilt), "Quilt"},
                    {MainWindowUI::modLoaderNoneIndex(), "不安装加载器"},
                };
                for (const auto &one : cases) {
                    QString out = QStringLiteral("kept");
                    QString problem = QStringLiteral("kept");
                    const bool ok = installPage->resolveInstallerJava(
                        QStringLiteral("1.21.4"), one.index, &out, &problem);
                    check(ok, QStringLiteral("★ T47.7 resolveInstallerJava（%1）：直接回 true")
                                  .arg(QString::fromUtf8(one.what)));
                    check(problem.isEmpty(),
                          QStringLiteral("★ T47.7 resolveInstallerJava（%1）：problem 清空")
                              .arg(QString::fromUtf8(one.what)),
                          problem);
                }
                check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                      "★ T47.7 resolveInstallerJava 那条路一个框都不弹", g_modalTitle);
            }

            // ---- T47.8 installModpackConfirmed：同名 Taken ⇒ invalid + problem + 不弹窗 ----
            {
                const QString name = QStringLiteral("t47-pack-taken");
                // 一个已经落成的普通实例：`checkImportTargetName()` 判 Taken。
                QDir().mkpath(AppPaths::versionDir(name));
                writeFileAt(AppPaths::versionMetaPath(name), QByteArrayLiteral("{}"));
                const int promptsBefore = promptsNow();
                g_modalTitle.clear();
                QString problem;
                const Tasks::TaskId task = installer->installModpackConfirmed(
                    QStringLiteral("T47 Pack"),
                    modpackVersion(QStringLiteral("t47-v1"), QStringLiteral("t47-pack.mrpack")), name,
                    QString(), &problem);
                QApplication::processEvents();
                check(task == Tasks::invalidTaskId() && !problem.isEmpty(),
                      "★ T47.8 installModpackConfirmed 撞上同名 Taken：回 invalid、problem 非空",
                      problem);
                check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                      "★ T47.8 失败那一路一个框都没有弹", g_modalTitle);
                check(queue->pendingCount() == 0, "T47.8 失败那一路没有排进任务队列");
                QDir(AppPaths::versionDir(name)).removeRecursively();
            }

            // ---- T47.9 installModpackConfirmed：入队成功真排进队列，同一个 label 第二单被拒 ----
            {
                window.seedDownloadInFlightForTest(true);
                const QString name = QStringLiteral("t47-pack-ok");
                const ResourceCatalog::VersionEntry version =
                    modpackVersion(QStringLiteral("t47-v2"), QStringLiteral("t47-pack-ok.mrpack"));
                const int promptsBefore = promptsNow();
                g_modalTitle.clear();
                QString problem;
                const Tasks::TaskId first = installer->installModpackConfirmed(
                    QStringLiteral("T47 Ok"), version, name, QString(), &problem);
                QApplication::processEvents();
                check(first != Tasks::invalidTaskId() && problem.isEmpty(),
                      "★ T47.9 下载器忙时 installModpackConfirmed 照常排进队列", problem);
                check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                      "★ T47.9 入队成功那一路一个框都没有弹", g_modalTitle);
                QString secondProblem;
                const int promptsBeforeSecond = promptsNow();
                const Tasks::TaskId second = installer->installModpackConfirmed(
                    QStringLiteral("T47 Ok"), version, QStringLiteral("t47-pack-ok-2"), QString(),
                    &secondProblem);
                QApplication::processEvents();
                check(second == Tasks::invalidTaskId() && !secondProblem.isEmpty(),
                      "★ T47.9 同一个整合包 label 只能有一单：第二单回 invalid 并说明原因",
                      secondProblem);
                check(promptsNow() == promptsBeforeSecond && g_modalTitle.isEmpty(),
                      "★ T47.9 第二单被拒时一个框都没有弹（抽取之前这里弹「无法加入任务队列」）",
                      g_modalTitle);
                if (first != Tasks::invalidTaskId()) queue->cancelQueued(first);
                window.seedDownloadInFlightForTest(false);
                QApplication::processEvents();
            }

            // ---- T47.10 覆盖层上开着一个看得见的提示，installModpackConfirmed 照常入队 ----
            //
            // 提示不挡这条路：它入队前什么都不问，下载完进导入阶段之后由 `ImportController`
            // 自己 `queueImportPrompt()` 排队等提示关闭。拿一张**空提示**当那个"看得见、
            // 但不该拦"的样本（`overlay->openPrompt()`，T25.9 / AA14 那几节都是这么摆的：
            // 它不卡调用方、也不产生 `InlineMessageBox`，所以 `currentPrompt()` 仍为空）。
            {
                auto *overlay = window.ui()->overlay();
                const bool opened = overlay != nullptr && overlay->openPrompt(false) != nullptr;
                QApplication::processEvents();
                const bool visible =
                    pumpUntil([overlay] { return overlay != nullptr && overlay->promptVisible(); },
                              2000);
                check(opened && visible, "T47.10 前提：覆盖层上摆着一张看得见的提示");
                if (opened && visible) {
                    window.seedDownloadInFlightForTest(true);
                    const int promptsBefore = promptsNow();
                    g_modalTitle.clear();
                    QString problem;
                    const Tasks::TaskId task = installer->installModpackConfirmed(
                        QStringLiteral("T47 Prompt"),
                        modpackVersion(QStringLiteral("t47-v3"),
                                       QStringLiteral("t47-pack-prompted.mrpack")),
                        QStringLiteral("t47-pack-prompted"), QString(), &problem);
                    QApplication::processEvents();
                    check(task != Tasks::invalidTaskId() && problem.isEmpty(),
                          "★ T47.10 提示开着时 installModpackConfirmed 照常入队：回有效任务号",
                          problem);
                    check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                          "★ T47.10 提示开着也不弹新的框（也没去等它关掉）", g_modalTitle);
                    check(overlay->promptVisible(), "T47.10 原来那张提示没被动过");
                    if (task != Tasks::invalidTaskId()) queue->cancelQueued(task);
                    window.seedDownloadInFlightForTest(false);
                    QApplication::processEvents();
                }
                if (overlay != nullptr && overlay->isOpen()) overlay->closeOverlay();
                QApplication::processEvents();
            }

            pumpUntil([] { return currentPrompt() == nullptr; }, 2000);
            if (window.ui()->overlay()->isOpen()) window.ui()->overlay()->closeOverlay();
            QApplication::processEvents();
        }
    }

    sandbox.setValue(QStringLiteral("Launcher/Folders"), foldersBefore);
    sandbox.setValue(QStringLiteral("Launcher/CurrentFolder"), currentBefore);
    sandbox.sync();
    AppPaths::setMinecraftDir(originalDir);
    check(AppPaths::minecraftDir() == originalDir, "T47 收尾：数据根目录换回来了");
    return 0;
}
