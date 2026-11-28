// T46. 安装页「Fabric API」那一行（#167）：方案第 7.2 节用例 9–15 的真窗口验证。
//
// 整段只用本机夹具：Modrinth 那一侧（`/project/P7dR8mSH/version` 与 `POST /version_files`）由
// `FabricApiFixtureServer` 回，`ResourceStore` 的 Modrinth 根地址指到它（覆盖非空时不改走 MCIM）。
// 安装只验点击那一刻（带不带、日志、排不排队）：下载器标成忙，点完的任务停在队列里，验完就取消，
// 一个文件都不下。
//
// 用例 13（预设模组去重）不需要窗口：直接拿 `PresetModInstaller` 对着同一个夹具跑一趟。
#include "Support.hpp"
#include "controllers/DownloadQueueController.hpp"
#include "controllers/InstallPageController.hpp"
#include "download/FabricApi.hpp"
#include "download/ResourceStore.hpp"
#include "fakejar.hpp"
#include "OverlayHost.hpp"
#include "presets/ModInstallPlan.hpp"
#include "presets/PresetModInstaller.hpp"
#include "VersionTreeDelegate.hpp"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPointer>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

namespace {

/// 那几个控制器没有 Q_OBJECT（findChild 的静态断言过不去），按现有写法走 dynamic_cast 找。
template <typename T> T *childOf(QObject &root) {
    for (QObject *child : root.findChildren<QObject *>())
        if (auto *typed = dynamic_cast<T *>(child)) return typed;
    return nullptr;
}

QString sha1Of(const QByteArray &bytes) {
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

/// 一条 Modrinth 版本（字段照真回复的形状，只留解析要用的那几个）。
QJsonObject modrinthVersion(const QString &id, const QString &number, const QString &type, const QString &url,
                            const QString &filename, const QString &sha1, qint64 size) {
    return QJsonObject{
        {"id", id}, {"project_id", FabricApi::modrinthProjectId()}, {"name", number},
        {"version_number", number}, {"version_type", type},
        {"game_versions", QJsonArray{"1.21.4"}}, {"loaders", QJsonArray{"fabric"}},
        {"date_published", "2025-01-01T00:00:00Z"}, {"dependencies", QJsonArray{}},
        {"files", QJsonArray{QJsonObject{{"url", url}, {"filename", filename}, {"primary", true}, {"size", size},
                                         {"hashes", QJsonObject{{"sha1", sha1}}}}}}};
}

/// 本机 Modrinth。版本列表按 `mode` 回：正常 / 500 / 空表 / 挂着不回。
class FabricApiFixtureServer {
public:
    enum class Mode { Serve, Error, Empty, Hold };
    bool start() {
        QObject::connect(&m_server, &QTcpServer::newConnection, &m_server, [this] { acceptPending(); });
        return m_server.listen(QHostAddress::LocalHost, 0);
    }
    QString base() const { return QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()); }
    void setMode(Mode mode) { m_mode = mode; }
    void setVersionsBody(const QByteArray &body) { m_versions = body; }
    void setHashAnswer(const QByteArray &body) { m_hashAnswer = body; }
    int hits(const QString &path) const { return m_hits.value(path); }

private:
    void acceptPending() {
        while (QTcpSocket *socket = m_server.nextPendingConnection()) {
            QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket] { respond(socket); });
            QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
        }
    }
    void respond(QTcpSocket *socket) {
        const QByteArray input = socket->property("input").toByteArray() + socket->readAll();
        socket->setProperty("input", input);
        const int headerEnd = input.indexOf("\r\n\r\n");
        if (headerEnd < 0 || socket->property("sent").toBool()) return;
        qint64 contentLength = 0;
        for (const QByteArray &line : input.left(headerEnd).split('\n'))
            if (line.toLower().startsWith("content-length:")) contentLength = line.mid(15).trimmed().toLongLong();
        if (input.size() < headerEnd + 4 + contentLength) return;
        socket->setProperty("sent", true);
        const QString path = QString::fromLatin1(input.split(' ').value(1)).section(QLatin1Char('?'), 0, 0);
        m_hits[path] += 1;
        int status = 404;
        QByteArray body;
        if (path == QStringLiteral("/project/%1/version").arg(FabricApi::modrinthProjectId())) {
            if (m_mode == Mode::Hold) return;  // 连接挂着不放：列表停在「正在获取…」
            status = m_mode == Mode::Error ? 500 : 200;
            body = m_mode == Mode::Serve ? m_versions : (m_mode == Mode::Empty ? QByteArray("[]") : QByteArray());
        } else if (input.startsWith("POST /version_files ")) {
            status = 200;
            body = m_hashAnswer.isEmpty() ? QByteArray("{}") : m_hashAnswer;
        }
        socket->write("HTTP/1.1 " + QByteArray::number(status) + " Fixture\r\nContent-Length: " +
                      QByteArray::number(body.size()) +
                      "\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n" + body);
        socket->disconnectFromHost();
    }

    QTcpServer m_server;
    Mode m_mode = Mode::Serve;
    QByteArray m_versions;
    QByteArray m_hashAnswer;
    QHash<QString, int> m_hits;
};

/// 一直开着的答题器：标题在 `answers` 里就点那一颗，其余不选直接收掉。每一条都记下来。
class FabricApiPromptWatcher {
public:
    explicit FabricApiPromptWatcher(QObject *context) {
        QObject::connect(&m_timer, &QTimer::timeout, context, [this] {
            InlineMessageBox *box = currentPrompt();
            if (box == nullptr) return;
            recordPrompt(box);
            const QString title = g_modalTitle;
            m_shown.append(title);
            clickPromptButton(answers.value(title, 99));
        });
        m_timer.start(20);
    }
    QHash<QString, int> answers;
    qsizetype count() const { return m_shown.size(); }
    QStringList since(qsizetype from) const { return m_shown.mid(from); }

private:
    QStringList m_shown;
    QTimer m_timer;
};

/// 用例 13：预设模组里也有 Fabric API，而实例 mods/ 里已经有安装页带下来的那一份 ⇒ 判为已装，不下第二份。
void runPresetDedupeCase(FabricApiFixtureServer &server) {
    QTemporaryDir scratch;
    check(scratch.isValid(), "T46.13 前提：临时实例目录建出来了");
    if (!scratch.isValid()) return;
    const QString root = scratch.filePath(QStringLiteral("preset-dedupe"));
    const QString mods = root + QStringLiteral("/mods");
    QDir().mkpath(mods);
    const QString filename = QStringLiteral("fabric-api-0.119.4+1.21.4.jar");
    const bool made = makeFakeJar(mods + QLatin1Char('/') + filename,
        {{QStringLiteral("fabric.mod.json"),
          QByteArrayLiteral(R"({"schemaVersion":1,"id":"fabric-api","version":"0.119.4+1.21.4"})")}});
    QFile jar(mods + QLatin1Char('/') + filename);
    const QByteArray jarBytes = made && jar.open(QIODevice::ReadOnly) ? jar.readAll() : QByteArray();
    jar.close();
    check(made && !jarBytes.isEmpty(), "T46.13 前提：mods/ 里摆着安装页带下来的那一份 Fabric API");
    if (jarBytes.isEmpty()) return;

    // 同一版、同一份文件：安装页默认带的就是最新正式版，预设解析出来的也是它。
    const QJsonObject release = modrinthVersion(QStringLiteral("fa-v4"), QStringLiteral("0.119.4+1.21.4"),
        QStringLiteral("release"), server.base() + QStringLiteral("/fa-preset.jar"), filename, sha1Of(jarBytes),
        jarBytes.size());
    server.setMode(FabricApiFixtureServer::Mode::Serve);
    server.setVersionsBody(QJsonDocument(QJsonArray{release}).toJson(QJsonDocument::Compact));
    server.setHashAnswer(QJsonDocument(QJsonObject{{sha1Of(jarBytes), release}}).toJson(QJsonDocument::Compact));

    ResourceStore store;
    store.setModrinthApiBaseOverride(server.base());
    QPointer<Presets::PresetModInstaller> task = new Presets::PresetModInstaller(&store, &store);
    Presets::ModReference ref;
    ref.platform = QStringLiteral("modrinth");
    ref.projectId = FabricApi::modrinthProjectId();
    ref.name = FabricApi::title();
    Presets::ModInstallStatus reviewed = Presets::ModInstallStatus::Missing;
    bool sawRow = false;
    task->setReviewHandler([&](const Presets::ModInstallPlan &plan,
                               std::function<void(Presets::PresetModInstaller::ReviewDecision)> decide) {
        for (const Presets::ModInstallRow &row : plan.rows) {
            if (row.reference.projectId == FabricApi::modrinthProjectId()) {
                sawRow = true;
                reviewed = row.status;
            }
        }
        Presets::PresetModInstaller::ReviewDecision accept;
        accept.accepted = true;
        decide(accept);
    });
    bool finished = false;
    Presets::PresetModInstaller::Result result;
    const int downloadsBefore = server.hits(QStringLiteral("/fa-preset.jar"));
    task->start({ref}, root, QStringLiteral("1.21.4"), QStringLiteral("fabric"), {}, [] { return false; },
                [&](const Presets::PresetModInstaller::Result &value) { result = value; finished = true; });
    check(pumpUntil([&] { return finished; }, 8000) && result.ok, "T46.13 预设模组那一趟正常收尾",
          result.lines.join(QStringLiteral("; ")));
    check(sawRow && reviewed == Presets::ModInstallStatus::AlreadyInstalled,
          "★ T46.13 预设里的 Fabric API 被盘点判为「已安装」", QString::number(static_cast<int>(reviewed)));
    const QStringList jars = QDir(mods).entryList({QStringLiteral("*.jar")}, QDir::Files);
    check(jars == QStringList{filename} && server.hits(QStringLiteral("/fa-preset.jar")) == downloadsBefore,
          "★ T46.13 装完 mods/ 里只有一个 Fabric API，没有再下一份", jars.join(QStringLiteral(" / ")));
    if (task) delete task.data();
}

}  // namespace

void runFabricApiInstallPageTests() {
    const QString originalDir = AppPaths::minecraftDir();
    QTemporaryDir sandboxRoot;
    check(sandboxRoot.isValid(), "T46.0 临时数据根目录建出来了");
    if (!sandboxRoot.isValid()) return;
    const QString root = sandboxRoot.path();

    QSettings sandbox;
    const QVariant foldersBefore = sandbox.value(QStringLiteral("Launcher/Folders"));
    const QVariant currentBefore = sandbox.value(QStringLiteral("Launcher/CurrentFolder"));
    const QVariant sourceBefore = sandbox.value(QStringLiteral("Download/Source"));
    sandbox.setValue(QStringLiteral("Launcher/Folders"), QStringList({root}));
    sandbox.setValue(QStringLiteral("Launcher/CurrentFolder"), root);
    sandbox.setValue(QStringLiteral("Download/Source"),
                     LauncherSettings::downloadSourceKey(DownloadSource::Official));
    sandbox.sync();
    AppPaths::setMinecraftDir(root);
    QDir().mkpath(AppPaths::versionsDir());

    FabricApiFixtureServer server;
    const bool serving = server.start();
    check(serving, "T46.0 本机夹具起来了");

    // 版本列表：两条正式版 + 一条更新的 beta（默认要跳过 beta 选 0.119.4）。
    const QString cdn = QStringLiteral("https://cdn.modrinth.com/data/P7dR8mSH/versions/");
    const QByteArray pageVersions = QJsonDocument(QJsonArray{
        modrinthVersion(QStringLiteral("fa-beta"), QStringLiteral("0.120.0-beta.1+1.21.4"), QStringLiteral("beta"),
                        cdn + QStringLiteral("b/fabric-api-0.120.0-beta.1+1.21.4.jar"),
                        QStringLiteral("fabric-api-0.120.0-beta.1+1.21.4.jar"), QString(40, QLatin1Char('b')), 2048),
        modrinthVersion(QStringLiteral("fa-v4"), QStringLiteral("0.119.4+1.21.4"), QStringLiteral("release"),
                        cdn + QStringLiteral("v4/fabric-api-0.119.4+1.21.4.jar"),
                        QStringLiteral("fabric-api-0.119.4+1.21.4.jar"), QString(40, QLatin1Char('4')), 2048),
        modrinthVersion(QStringLiteral("fa-v3"), QStringLiteral("0.119.3+1.21.4"), QStringLiteral("release"),
                        cdn + QStringLiteral("v3/fabric-api-0.119.3+1.21.4.jar"),
                        QStringLiteral("fabric-api-0.119.3+1.21.4.jar"), QString(40, QLatin1Char('3')), 2048),
    }).toJson(QJsonDocument::Compact);

    if (serving) {
        MainWindow window;
        window.show();
        QApplication::processEvents();
        auto *activity = window.findChild<ActivityCenterController *>();
        auto *queue = childOf<DownloadQueueController>(window);
        auto *installPage = childOf<InstallPageController>(window);
        auto *store = window.findChild<ResourceStore *>();
        QTreeWidget *tree = window.ui()->getLoaderTree();
        QLineEdit *nameEdit = window.ui()->getInstallNameEdit();
        const bool wired = activity != nullptr && queue != nullptr && installPage != nullptr && store != nullptr &&
                           tree != nullptr && nameEdit != nullptr;
        check(wired, "T46.0 任务中心、下载队列、安装页、资源仓库、加载器树、名称框都找得到");
        if (wired) {
            using State = InstallPageController::FabricApiState;
            Tasks::TaskManager *tasks = activity->tasks();
            const QString gameVersion = QStringLiteral("1.21.4");
            const int fabric = 0;
            const int forge = 1;
            const int none = MainWindowUI::modLoaderNoneIndex();
            const int column = MainWindowUI::loaderTreeKeyColumn();
            store->setModrinthApiBaseOverride(server.base());
            server.setVersionsBody(pageVersions);
            FabricApiPromptWatcher answerer(&window);

            // 安装页要真的翻到前面来：× 走视口上的鼠标事件，藏着的树不排布局。
            if (auto *downloadTabs = window.findChild<QTabWidget *>(MainWindowUI::tabWidgetName()))
                downloadTabs->setCurrentIndex(MainWindowUI::downloadTabIndex());
            QApplication::processEvents();

            const auto topRow = [tree, column](int role) -> QTreeWidgetItem * {
                for (int i = 0; i < tree->topLevelItemCount(); ++i)
                    if (tree->topLevelItem(i)->data(column, Qt::UserRole).toInt() == role) return tree->topLevelItem(i);
                return nullptr;
            };
            const auto apiRow = [&] { return topRow(MainWindowUI::installFabricApiRowRole()); };
            const auto subText = [column](QTreeWidgetItem *item) {
                return item != nullptr ? item->data(column, MainWindowUI::rowSubTextRole()).toString() : QString();
            };
            const auto clearable = [column](QTreeWidgetItem *item) {
                return item != nullptr && item->data(column, MainWindowUI::rowClearRole()).toBool();
            };
            const auto childFor = [column](QTreeWidgetItem *row, const QString &versionId) -> QTreeWidgetItem * {
                for (int i = 0; row != nullptr && i < row->childCount(); ++i)
                    if (row->child(i)->data(column, Qt::UserRole).toString() == versionId) return row->child(i);
                return nullptr;
            };
            const auto clickRow = [tree](QTreeWidgetItem *item) {
                if (item == nullptr) return;
                QMetaObject::invokeMethod(tree, "itemClicked", Qt::DirectConnection, Q_ARG(QTreeWidgetItem *, item),
                                          Q_ARG(int, 0));
                QApplication::processEvents();
            };
            // 行尾 × 必须走真的鼠标事件：产品把它接在视口的事件过滤器上。
            const auto clickClear = [tree](QTreeWidgetItem *item) {
                if (item == nullptr) return;
                tree->scrollToItem(item);
                const QPoint pos = VersionTreeDelegate::clearRect(tree->visualItemRect(item)).center();
                QWidget *viewport = tree->viewport();
                const QPointF local(pos);
                const QPointF global(viewport->mapToGlobal(pos));
                QMouseEvent press(QEvent::MouseButtonPress, local, global, Qt::LeftButton, Qt::LeftButton,
                                  Qt::NoModifier);
                QApplication::sendEvent(viewport, &press);
                QMouseEvent release(QEvent::MouseButtonRelease, local, global, Qt::LeftButton, Qt::NoButton,
                                    Qt::NoModifier);
                QApplication::sendEvent(viewport, &release);
                QApplication::processEvents();
            };
            const auto openWith = [&](FabricApiFixtureServer::Mode mode) {
                server.setMode(mode);
                installPage->openPage(gameVersion);
                QApplication::processEvents();
                if (mode == FabricApiFixtureServer::Mode::Hold) return installPage->fabricApiState() == State::Fetching;
                const State want = mode == FabricApiFixtureServer::Mode::Serve
                                       ? State::Ready
                                       : (mode == FabricApiFixtureServer::Mode::Error ? State::Failed : State::Empty);
                return pumpUntil([&] { return installPage->fabricApiState() == want; }, 8000);
            };
            const auto taskTargeting = [tasks](const QString &target) {
                for (const Tasks::TaskSnapshot &task : tasks->active())
                    if (task.targetId == target) return task.id;
                return Tasks::invalidTaskId();
            };
            // 点「安装」：下载器标成忙，任务停在队列里；回这一趟写出来的日志、排进去的任务 id。
            struct Click { QStringList log; Tasks::TaskId id = Tasks::invalidTaskId(); };
            const auto clickInstall = [&](const QString &name) {
                window.seedDownloadInFlightForTest(true);
                const qsizetype logBefore = messagesSnapshot().size();
                installPage->installClicked();
                QApplication::processEvents();
                Click click;
                click.log = messagesSnapshot().mid(logBefore);
                click.id = taskTargeting(name);
                return click;
            };
            const auto cancelQueued = [&](Tasks::TaskId id) {
                if (id != Tasks::invalidTaskId()) queue->cancelQueued(id);
                window.seedDownloadInFlightForTest(false);
                QApplication::processEvents();
            };
            const QString withApiLog = QStringLiteral("将同时安装 Fabric API");
            const QString skippedLog = QStringLiteral("实例中已有 Fabric API，未重复安装。");

            // ---- T46.10 显隐与位置：只跟着 Fabric 出现，紧贴 Fabric 行下方 ----
            {
                check(openWith(FabricApiFixtureServer::Mode::Serve), "T46.10 前提：Fabric API 列表到了");
                QTreeWidgetItem *api = apiRow();
                QTreeWidgetItem *fabricRow = topRow(fabric);
                check(api != nullptr && fabricRow != nullptr &&
                          tree->indexOfTopLevelItem(api) == tree->indexOfTopLevelItem(fabricRow) + 1,
                      "★ T46.10 「Fabric API」那一行排在 Fabric 行正下方");
                check(api != nullptr && api->isHidden(), "★ T46.10 进页时（没选加载器）那一行藏着");
                installPage->selectLoader(fabric);
                check(api != nullptr && !api->isHidden() && api->text(column) == FabricApi::title(),
                      "★ T46.10 选中 Fabric：那一行露出来，左边写「Fabric API」");
                installPage->selectLoader(forge);
                check(api != nullptr && api->isHidden() && subText(api).isEmpty() && !clearable(api),
                      "★ T46.10 换成 Forge：那一行藏起来，不留小字和 ×");
                installPage->selectLoader(fabric);
                installPage->selectLoader(none);
                check(api != nullptr && api->isHidden(), "★ T46.10 退回「不安装（纯原版）」：那一行藏起来");
            }

            // ---- T46.11 默认自动选最新正式版；× 不装；改选一版；取消 Fabric 后回到自动 ----
            {
                check(openWith(FabricApiFixtureServer::Mode::Serve), "T46.11 前提：Fabric API 列表到了");
                installPage->selectLoader(fabric);
                QTreeWidgetItem *api = apiRow();
                check(subText(api) == QStringLiteral("0.119.4") && clearable(api) &&
                          installPage->fabricApiChoice() != nullptr &&
                          installPage->fabricApiChoice()->id == QStringLiteral("fa-v4"),
                      "★ T46.11 默认带最新正式版（跳过更新的 beta），小字写「0.119.4」、行尾有 ×", subText(api));
                check(api != nullptr && api->childCount() == 3 && childFor(api, QStringLiteral("fa-beta")) != nullptr &&
                          subText(childFor(api, QStringLiteral("fa-beta"))) == MainWindowUI::loaderVersionBetaSubText() &&
                          childFor(api, QStringLiteral("fa-v3")) != nullptr &&
                          childFor(api, QStringLiteral("fa-v3"))->text(column) == QStringLiteral("0.119.3"),
                      "T46.11 底下列着三版（显示去掉「+游戏版本」的版本号，beta 标「测试版」）");
                const bool collapsedBefore = api != nullptr && !api->isExpanded();
                clickClear(api);
                check(subText(api) == MainWindowUI::fabricApiDeclinedText() && !clearable(api) &&
                          api->toolTip(column) == MainWindowUI::fabricApiDeclinedToolTip() &&
                          installPage->fabricApiChoice() == nullptr,
                      "★ T46.11 点 ×（真鼠标）：小字改成「不安装」、× 消失、悬停提示说明依赖", subText(api));
                check(collapsedBefore && api != nullptr && !api->isExpanded() &&
                          installPage->selectedLoader() == fabric,
                      "★ T46.11 点 × 那一下没有顺手展开那一行，Fabric 本身仍选着");
                clickRow(api);
                check(api != nullptr && api->isExpanded(), "T46.11 点那一行：展开版本列表");
                clickRow(childFor(api, QStringLiteral("fa-v3")));
                check(subText(api) == QStringLiteral("0.119.3") && clearable(api) && !api->isExpanded() &&
                          installPage->fabricApiChoice() != nullptr &&
                          installPage->fabricApiChoice()->id == QStringLiteral("fa-v3"),
                      "★ T46.11 改选 0.119.3：重新带上、钉住这一版，列表收起", subText(api));
                installPage->selectLoader(none);
                installPage->selectLoader(fabric);
                check(subText(api) == QStringLiteral("0.119.4") && installPage->fabricApiChoice() != nullptr &&
                          installPage->fabricApiChoice()->id == QStringLiteral("fa-v4"),
                      "★ T46.11 取消 Fabric 再选回来：回到自动（最新正式版）", subText(api));
                clickClear(api);
                installPage->selectLoader(none);
                installPage->selectLoader(fabric);
                check(subText(api) == QStringLiteral("0.119.4") && clearable(api),
                      "★ T46.11 点过 × 之后取消 Fabric 再选回来：也回到自动", subText(api));
                clickClear(api);
                check(openWith(FabricApiFixtureServer::Mode::Serve), "T46.11 前提：重新进页，列表又到了");
                installPage->selectLoader(fabric);
                check(subText(apiRow()) == QStringLiteral("0.119.4") && clearable(apiRow()),
                      "★ T46.11 重新进安装页：回到自动", subText(apiRow()));
            }

            // ---- T46.15 改选 Fabric API 不改默认名 ----
            {
                check(openWith(FabricApiFixtureServer::Mode::Serve), "T46.15 前提：Fabric API 列表到了");
                installPage->selectLoader(fabric);
                const QString name = nameEdit->text();
                QTreeWidgetItem *api = apiRow();
                clickRow(api);
                clickRow(childFor(api, QStringLiteral("fa-v3")));
                const QString pinned = nameEdit->text();
                clickClear(api);
                check(!name.isEmpty() && pinned == name && nameEdit->text() == name &&
                          installPage->defaultInstanceName() == name && !name.contains(QStringLiteral("0.119")),
                      "★ T46.15 改选 / 不装 Fabric API：名称框里的默认名不变（Fabric API 不进默认名）",
                      name + QStringLiteral(" → ") + pinned + QStringLiteral(" → ") + nameEdit->text());
            }

            // ---- T46.12 列表失败 / 为空 / 过期回复 ----
            {
                const qsizetype logBefore = messagesSnapshot().size();
                check(openWith(FabricApiFixtureServer::Mode::Error), "T46.12 前提：版本列表回 500");
                installPage->selectLoader(fabric);
                QTreeWidgetItem *api = apiRow();
                check(api != nullptr && !api->isHidden() && subText(api) == MainWindowUI::loaderVersionFailedText() &&
                          api->childCount() == 0 && !clearable(api) && installPage->fabricApiChoice() == nullptr,
                      "★ T46.12 列表取不到：小字「列表获取失败」，没有子条目、没有 ×", subText(api));
                check(countOccurrences(messagesSnapshot().mid(logBefore),
                                       QStringLiteral("未获取到 Fabric API 在 1.21.4 上的版本列表")) == 1,
                      "T46.12 取不到的原因写进日志");
                const QString failedName = QStringLiteral("fa-list-failed");
                nameEdit->setText(failedName);
                const Click click = clickInstall(failedName);
                check(click.id != Tasks::invalidTaskId() && countOccurrences(click.log, withApiLog) == 0,
                      "★ T46.12 列表取不到时点安装：照常排队，不带 Fabric API", click.log.join(QStringLiteral(" / ")));
                cancelQueued(click.id);

                check(openWith(FabricApiFixtureServer::Mode::Empty), "T46.12 前提：版本列表回空表");
                installPage->selectLoader(fabric);
                api = apiRow();
                check(api != nullptr && subText(api) == MainWindowUI::loaderVersionUnavailableText() &&
                          api->childCount() == 0 && !clearable(api) && installPage->fabricApiChoice() == nullptr,
                      "★ T46.12 列表为空：小字「无可用版本」，没有子条目、没有 ×", subText(api));
                const QString emptyName = QStringLiteral("fa-list-empty");
                nameEdit->setText(emptyName);
                const Click emptyClick = clickInstall(emptyName);
                check(emptyClick.id != Tasks::invalidTaskId() && countOccurrences(emptyClick.log, withApiLog) == 0,
                      "★ T46.12 列表为空时点安装：照常排队，不带 Fabric API");
                cancelQueued(emptyClick.id);

                check(openWith(FabricApiFixtureServer::Mode::Serve), "T46.12 前提：列表到了");
                installPage->selectLoader(fabric);
                installPage->onFabricApiVersionsFinished(FabricApi::requestKey(QStringLiteral("1.20.1")), {},
                                                         QStringLiteral("stale"));
                installPage->onFabricApiVersionsFinished(QStringLiteral("resource-page-key"), {}, QString());
                check(installPage->fabricApiState() == State::Ready && subText(apiRow()) == QStringLiteral("0.119.4") &&
                          apiRow()->childCount() == 3,
                      "★ T46.12 别的游戏版本 / 别人的钥匙的回复不认：那一行不变", subText(apiRow()));
            }

            // ---- T46.9 已有实例（校验并修复）里已经有 Fabric API：不再带一份 ----
            {
                const QString name = QStringLiteral("fa-repair");
                writeFileAt(AppPaths::versionJsonPath(name), QByteArrayLiteral("{\"id\":\"fa-repair\"}"));
                const QString mods = AppPaths::versionDir(name) + QStringLiteral("/mods");
                QDir().mkpath(mods);
                answerer.answers.insert(QStringLiteral("实例已存在"), 0);

                check(openWith(FabricApiFixtureServer::Mode::Serve), "T46.9 前提：列表到了");
                installPage->selectLoader(fabric);
                nameEdit->setText(name);
                qsizetype shownBefore = answerer.count();
                const Click bare = clickInstall(name);
                check(answerer.since(shownBefore).contains(QStringLiteral("实例已存在")) &&
                          bare.id != Tasks::invalidTaskId() && countOccurrences(bare.log, withApiLog) == 1 &&
                          countOccurrences(bare.log, skippedLog) == 0,
                      "T46.9 对照：实例里还没有 Fabric API 时，修复也带上默认那一版",
                      bare.log.join(QStringLiteral(" / ")));
                cancelQueued(bare.id);

                const bool made = makeFakeJar(mods + QStringLiteral("/renamed-api.jar"),
                    {{QStringLiteral("fabric.mod.json"),
                      QByteArrayLiteral(R"({"schemaVersion":1,"id":"fabric-api","version":"0.118.0+1.21.4"})")}});
                check(made, "T46.9 前提：实例 mods/ 里摆一份（改过名的）Fabric API");
                check(openWith(FabricApiFixtureServer::Mode::Serve), "T46.9 前提：重新进页");
                installPage->selectLoader(fabric);
                nameEdit->setText(name);
                shownBefore = answerer.count();
                const Click repair = clickInstall(name);
                check(answerer.since(shownBefore).contains(QStringLiteral("实例已存在")) &&
                          repair.id != Tasks::invalidTaskId() && countOccurrences(repair.log, skippedLog) == 1 &&
                          countOccurrences(repair.log, withApiLog) == 0,
                      "★ T46.9 实例里已有 Fabric API：修复照常排队，不带第二份，日志写「实例中已有 Fabric API，未重复安装。」",
                      repair.log.join(QStringLiteral(" / ")));
                cancelQueued(repair.id);
                answerer.answers.remove(QStringLiteral("实例已存在"));
                QDir(AppPaths::versionDir(name)).removeRecursively();
            }

            // ---- T46.14 列表还没回来就点安装：问一句；「不安装并继续」照常排队、不带；取消就不排队 ----
            {
                check(openWith(FabricApiFixtureServer::Mode::Hold), "T46.14 前提：版本列表挂着不回");
                installPage->selectLoader(fabric);
                check(subText(apiRow()) == MainWindowUI::loaderVersionFetchingText() && !clearable(apiRow()),
                      "T46.14 列表没到：小字「正在获取…」，没有 ×", subText(apiRow()));
                const QString name = QStringLiteral("fa-pending");
                nameEdit->setText(name);
                answerer.answers.insert(MainWindowUI::fabricApiPendingTitle(), 0);
                qsizetype shownBefore = answerer.count();
                const Click go = clickInstall(name);
                check(answerer.since(shownBefore) == QStringList{MainWindowUI::fabricApiPendingTitle()} &&
                          go.id != Tasks::invalidTaskId() && countOccurrences(go.log, withApiLog) == 0,
                      "★ T46.14 问「Fabric API 列表获取中」，点「不安装并继续」：照常排队，不带 Fabric API",
                      answerer.since(shownBefore).join(QStringLiteral(" / ")));
                cancelQueued(go.id);

                check(window.ui()->getGameStack()->currentIndex() == MainWindowUI::downloadGameTreeIndex(),
                      "T46.14 排进去之后照 #168 收起安装页");
                // 收页之后重新进一次（列表仍挂着不回），再验「取消」那一颗。
                check(openWith(FabricApiFixtureServer::Mode::Hold), "T46.14 前提：重新进页，列表仍挂着");
                installPage->selectLoader(fabric);
                const QString cancelled = QStringLiteral("fa-pending-cancel");
                nameEdit->setText(cancelled);
                answerer.answers.insert(MainWindowUI::fabricApiPendingTitle(), 1);
                shownBefore = answerer.count();
                const Click back = clickInstall(cancelled);
                check(answerer.since(shownBefore) == QStringList{MainWindowUI::fabricApiPendingTitle()} &&
                          back.id == Tasks::invalidTaskId() &&
                          window.ui()->getGameStack()->currentIndex() == MainWindowUI::downloadGameInstallIndex(),
                      "★ T46.14 那一问点「取消」：不排队，留在安装页");
                cancelQueued(back.id);
                answerer.answers.remove(MainWindowUI::fabricApiPendingTitle());
                // 换一个回复方式重新进页：挂着的那一趟按同一把钥匙被换掉（ResourceStore::fetchVersions）。
                check(openWith(FabricApiFixtureServer::Mode::Serve), "T46.14 收尾：重新进页，列表照常到");
            }

            installPage->backToVersionTree();
            if (window.ui()->overlay()->isOpen()) window.ui()->overlay()->closeOverlay();
            store->setModrinthApiBaseOverride(QString());
            QApplication::processEvents();
        }
    }

    // ---- T46.13 预设模组里也有 Fabric API：盘点判为已装，不下第二份 ----
    if (serving) runPresetDedupeCase(server);

    sandbox.setValue(QStringLiteral("Launcher/Folders"), foldersBefore);
    sandbox.setValue(QStringLiteral("Launcher/CurrentFolder"), currentBefore);
    sandbox.setValue(QStringLiteral("Download/Source"), sourceBefore);
    sandbox.sync();
    AppPaths::setMinecraftDir(originalDir);
    check(AppPaths::minecraftDir() == originalDir, "T46 收尾：数据根目录换回来了");
}
