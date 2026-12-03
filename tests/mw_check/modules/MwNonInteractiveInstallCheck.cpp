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
#include "agent/AgentRepairTransaction.hpp"
#include "controllers/AgentPlayHostImpl.hpp"
#include "controllers/DownloadBatchController.hpp"
#include "controllers/DownloadQueueController.hpp"
#include "controllers/DownloadTaskLedgerController.hpp"
#include "controllers/ImportController.hpp"
#include "controllers/InstallPageController.hpp"
#include "controllers/ResourceInstallController.hpp"
#include "download/FabricApi.hpp"
#include "download/ResourceCatalog.hpp"
#include "download/ResourceStore.hpp"
#include "manage/InstanceFiles.hpp"
#include "manage/InstanceIconLookup.hpp"
#include "settings/LauncherSettings.hpp"
#include "util/AppPaths.hpp"

#include <QDir>
#include <QCryptographicHash>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>

namespace {

/// 那几个控制器没有 Q_OBJECT（findChild 的静态断言过不去），按现有写法走 dynamic_cast 找。
template <typename T> T *childOf(QObject &root) {
    for (QObject *child : root.findChildren<QObject *>())
        if (auto *typed = dynamic_cast<T *>(child)) return typed;
    return nullptr;
}

/// HUD 那条路问一次 Fabric API 的版本列表（`/project/P7dR8mSH/version`）：本机回一份清单。
class FabricApiReplyServer {
public:
    bool start() {
        QObject::connect(&m_server, &QTcpServer::newConnection, &m_server, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                    if (socket->property("answered").toBool()) return;
                    const QByteArray input = socket->readAll();
                    if (!input.contains("\r\n\r\n")) return;
                    socket->setProperty("answered", true);
                    const QString path =
                        QString::fromLatin1(input.split(' ').value(1)).section(QLatin1Char('?'), 0, 0);
                    const bool wanted =
                        path == QStringLiteral("/project/%1/version").arg(FabricApi::modrinthProjectId());
                    if (m_fail) {
                        socket->write("HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n"
                                      "Connection: close\r\n\r\n");
                        socket->disconnectFromHost();
                        return;
                    }
                    const QByteArray body = wanted ? m_body : QByteArrayLiteral("[]");
                    socket->write("HTTP/1.1 200 OK\r\nContent-Length: " + QByteArray::number(body.size()) +
                                  "\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n" + body);
                    socket->disconnectFromHost();
                });
                QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
        return m_server.listen(QHostAddress::LocalHost, 0);
    }
    QString base() const { return QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort()); }
    void setBody(const QByteArray &body) { m_body = body; }
    /// 下一发（以及之后每一发，直到再 setFail(false)）回 500，模拟网络失败。
    void setFail(bool fail) { m_fail = fail; }

private:
    QTcpServer m_server;
    QByteArray m_body = QByteArrayLiteral("[]");
    bool m_fail = false;
};

/// 这一节自己收一段日志：`appendLog()` 走的是 `qDebug()`（界面里没有日志面板，见
/// `MainWindow::appendLog()`），而 `messagesSnapshot()` 那套只在主窗口那个二进制里装了
/// 收集器 —— 这个模块要自己装一个。
QStringList g_capturedLog;
void captureLog(QtMsgType, const QMessageLogContext &, const QString &message) {
    g_capturedLog.append(message);
}

/// 一条 Fabric API 版本（字段照 Modrinth 真回复的形状，只留解析要用的那几个）。
QJsonObject fabricApiVersion(const QString &id, const QString &number, const QString &type) {
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("project_id"), FabricApi::modrinthProjectId()},
        {QStringLiteral("name"), number},
        {QStringLiteral("version_number"), number},
        {QStringLiteral("version_type"), type},
        {QStringLiteral("game_versions"), QJsonArray{QStringLiteral("1.21.4"), QStringLiteral("1.21.3")}},
        {QStringLiteral("loaders"), QJsonArray{QStringLiteral("fabric")}},
        {QStringLiteral("date_published"), QStringLiteral("2025-01-01T00:00:00Z")},
        {QStringLiteral("dependencies"), QJsonArray{}},
        {QStringLiteral("files"),
         QJsonArray{QJsonObject{
             {QStringLiteral("url"), QStringLiteral("https://example.invalid/fabric-api.jar")},
             {QStringLiteral("filename"), QStringLiteral("fabric-api-%1.jar").arg(number)},
             {QStringLiteral("primary"), true},
             {QStringLiteral("size"), 2048},
             {QStringLiteral("hashes"), QJsonObject{{QStringLiteral("sha1"), QString(40, QLatin1Char('a'))}}}}}},
    };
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

QString headlessSha1(const QByteArray &bytes) {
    return QString::fromLatin1(
        QCryptographicHash::hash(bytes, QCryptographicHash::Sha1).toHex());
}

QByteArray readHeadlessFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

const ResourceInstallController::HeadlessInstalledFile *headlessFileNamed(
    const ResourceInstallController::HeadlessInstallResult &result, const QString &name) {
    for (const auto &file : result.files) {
        if (QFileInfo(file.path).fileName() == name) return &file;
    }
    return nullptr;
}

QJsonObject headlessRecordFileNamed(const QJsonObject &record, const QString &name) {
    for (const QJsonValue &value : record.value(QStringLiteral("files")).toArray()) {
        const QJsonObject row = value.toObject();
        if (QFileInfo(row.value(QStringLiteral("path")).toString()).fileName() == name) {
            return row;
        }
    }
    return {};
}

/// 把一个实例标成“已认过 mods/”：无界面安装的依赖检查在认不全时按
/// `dependency_unverified` 失败（N5），夹具需要这个入口才能走到正常下载那一段。
void recognizeHeadlessInstance(MainWindow &window, const QString &instanceId) {
    window.markInstanceFilesKnownForTest(instanceId);
}

/// 「这个文件是哪个资源」那一趟的结果（`InstanceIconLookup` 的盘上缓存，一个实例一份 json）。
/// 产品读的是同一份：会话里 `MainWindow::installedModKeys()` 那张表就是它摊开来的，
/// 无界面安装用它判「同项目已装」。这里直接写一条"这个 jar 就是那个项目"。
void seedInstalledModIdentity(const QString &instanceId, const QString &jarPath,
                              const QString &projectId) {
    InstanceIconLookup::Options options;
    options.cacheDir = AppPaths::instanceIconCacheDir();
    options.cacheKey = instanceId;
    const QString cachePath = InstanceIconLookup::cachePath(options);
    const QFileInfo info(jarPath);
    ResourceCatalog::Hit hit;
    hit.projectId = projectId;
    hit.slug = projectId;
    hit.source = ResourceCatalog::Source::Modrinth;
    const QJsonObject row{
        {QStringLiteral("size"), static_cast<double>(info.size())},
        {QStringLiteral("mtime"), static_cast<double>(info.lastModified().toMSecsSinceEpoch())},
        {QStringLiteral("sha1"), headlessSha1(readHeadlessFile(jarPath))},
        {QStringLiteral("hit"), ResourceCatalog::hitToJson(hit)}};
    writeFileAt(cachePath,
                QJsonDocument(QJsonObject{
                    {QStringLiteral("version"), 1},
                    {QStringLiteral("files"), QJsonObject{{info.absoluteFilePath(), row}}}})
                    .toJson(QJsonDocument::Compact));
}

/// 开一个活动修复事务（记录落在这一节隔离的 agent 数据目录里）。回事务号，空 = 没开成。
QString seedActiveRepairTransaction(const QString &instanceId) {
    AgentRepairTransactionStore store;
    AgentRepairTransactionRecord record;
    record.id = AgentRepairTransactionStore::newId();
    record.instanceId = instanceId;
    record.workspaceId = instanceId + QStringLiteral("-workspace");
    record.scopes = QStringList{QStringLiteral("mods")};
    QString problem;
    if (!store.create(record, &problem)) {
        return QString();
    }
    return record.id;
}

void dropRepairTransaction(const QString &id) {
    if (id.isEmpty()) return;
    const AgentRepairTransactionStore store;
    QFile::remove(store.recordPath(id));
}

/// 一个实例里某类目录下的文件名（只要文件，按名字排）。
QStringList headlessDirFiles(const QString &instanceId, const QString &subdir) {
    return QDir(QDir(AppPaths::versionDir(instanceId)).filePath(subdir))
        .entryList(QDir::Files | QDir::NoDotAndDotDot, QDir::Name);
}

/// 把「这个文件是哪个资源」那两个根地址指到本机假接口上一小会儿。
///
/// 反查那两条（`POST /version_files`、`POST /fingerprints`）的地址来自 `LauncherSettings`
/// 那两格（`Launcher/ModrinthApiBase` / `Launcher/CurseForgeApiBase`）—— 产品只读不写，
/// 验证工程把它们写进去再让设置重读一遍。出去时按原样放回去（这两个键平时是空的）。
class ScopedLookupBase {
public:
    ScopedLookupBase(MainWindow &window, const QString &base) : m_window(window) {
        QSettings settings;
        m_oldModrinth = settings.value(QStringLiteral("Launcher/ModrinthApiBase"));
        m_oldCurseForge = settings.value(QStringLiteral("Launcher/CurseForgeApiBase"));
        settings.setValue(QStringLiteral("Launcher/ModrinthApiBase"), base);
        settings.setValue(QStringLiteral("Launcher/CurseForgeApiBase"), base);
        settings.sync();
        reload();
    }
    ~ScopedLookupBase() {
        QSettings settings;
        for (const auto &pair : {qMakePair(QStringLiteral("Launcher/ModrinthApiBase"), m_oldModrinth),
                                 qMakePair(QStringLiteral("Launcher/CurseForgeApiBase"),
                                           m_oldCurseForge)}) {
            if (pair.second.isValid()) {
                settings.setValue(pair.first, pair.second);
            } else {
                settings.remove(pair.first);
            }
        }
        settings.sync();
        reload();
    }

private:
    void reload() {
        if (auto *loaded = m_window.findChild<LauncherSettings *>()) loaded->load();
    }

    MainWindow &m_window;
    QVariant m_oldModrinth;
    QVariant m_oldCurseForge;
};

/// 无界面安装（#209 D1）的本机接口：搜索 / 版本列表 / 文件下载 / 身份反查。
///
/// 这一节要的是「产品自己那条无界面路真的把文件装进了指定实例」——所以版本正文和文件字节
/// 都得由夹具给，不能只断言"请求发出来了"。地址根由 `store->setModrinthApiBaseOverride()`
/// 指到这一台。
///
/// 反查那两条（`POST /version_files`、`POST /fingerprints`，#283 D2-2 R1 用）也在这里：
/// 同项目已装那一道闸在缓存空时会现场问一次身份，那一趟走的是 `InstanceIconLookup`，
/// 根地址来自 `LauncherSettings` 那两格（见 `ScopedLookupBase`）。
class HeadlessInstallApi {
public:
    bool start() {
        QObject::connect(&m_server, &QTcpServer::newConnection, &m_server, [this] {
            while (QTcpSocket *socket = m_server.nextPendingConnection()) {
                QObject::connect(socket, &QTcpSocket::readyRead, socket, [this, socket] {
                    if (socket->property("answered").toBool()) return;
                    const QByteArray input = socket->property("buffer").toByteArray() +
                                             socket->readAll();
                    const int headerEnd = input.indexOf("\r\n\r\n");
                    if (headerEnd < 0) {
                        socket->setProperty("buffer", input);
                        return;
                    }
                    // POST 的正文可能还在路上：`Content-Length` 没读满就再等一拍。
                    // 反查那两条的请求体里带着 sha1，回复要按它编（见 lookupProjectsBySha1）。
                    const QByteArray head = input.left(headerEnd);
                    const int contentLength = [&head] {
                        for (const QByteArray &line : head.split('\n')) {
                            const QByteArray trimmed = line.trimmed();
                            if (!trimmed.toLower().startsWith("content-length:")) continue;
                            return trimmed.mid(15).trimmed().toInt();
                        }
                        return 0;
                    }();
                    const QByteArray body = input.mid(headerEnd + 4);
                    if (body.size() < contentLength) {
                        socket->setProperty("buffer", input);
                        return;
                    }
                    socket->setProperty("answered", true);
                    const QString target = QString::fromLatin1(input.split(' ').value(1));
                    const QString path = target.section(QLatin1Char('?'), 0, 0);
                    requests.append(target);
                    if (files.contains(path)) {
                        const QByteArray payload = files.value(path);
                        if (m_fileDelayMs <= 0) {
                            send(socket, 200, payload, QByteArrayLiteral("application/octet-stream"));
                            return;
                        }
                        // 延迟回文件正文：让用例有机会在下载途中暂停 / 让位。
                        QPointer<QTcpSocket> guard(socket);
                        QTimer::singleShot(m_fileDelayMs, socket, [guard, payload] {
                            if (guard) {
                                send(guard, 200, payload,
                                     QByteArrayLiteral("application/octet-stream"));
                            }
                        });
                        return;
                    }
                    // 身份反查：sha1 → 项目号。`lookupProjectsBySha1` 是夹具给的那张表；
                    // 空表 = 一个都认不出来（照真接口"这两家都没有"的形状）。
                    if (path == QStringLiteral("/version_files")) {
                        if (m_lookupFails) {
                            send(socket, 500, QByteArrayLiteral("{}"));
                            return;
                        }
                        const auto hashes = QJsonDocument::fromJson(body)
                                                .object()
                                                .value(QStringLiteral("hashes"))
                                                .toArray();
                        QJsonObject reply;
                        for (const QJsonValue &value : hashes) {
                            const QString sha1 = value.toString().toLower();
                            const QString projectId = lookupProjectsBySha1.value(sha1);
                            if (projectId.isEmpty()) continue;
                            // 形状照真接口那一发：解析那一层要求 `url` 与 `sha512` 都非空
                            // （`ModpackExport::parseModrinthVersionFiles`），给一份假的。
                            reply.insert(
                                sha1,
                                QJsonObject{
                                    {QStringLiteral("id"), projectId + QStringLiteral("-v")},
                                    {QStringLiteral("project_id"), projectId},
                                    {QStringLiteral("version_number"), QStringLiteral("1.0")},
                                    {QStringLiteral("name"), QStringLiteral("1.0")},
                                    {QStringLiteral("files"),
                                     QJsonArray{QJsonObject{
                                         {QStringLiteral("filename"),
                                          projectId + QStringLiteral(".jar")},
                                         {QStringLiteral("url"),
                                          base() + QStringLiteral("/files/") + projectId +
                                              QStringLiteral(".jar")},
                                         {QStringLiteral("size"), 1},
                                         {QStringLiteral("primary"), true},
                                         {QStringLiteral("hashes"),
                                          QJsonObject{
                                              {QStringLiteral("sha1"), sha1},
                                              {QStringLiteral("sha512"),
                                               QString(128, QLatin1Char('b'))}}}}}}});
                        }
                        send(socket, 200, QJsonDocument(reply).toJson(QJsonDocument::Compact));
                        return;
                    }
                    // CurseForge 那两条：一个都不认（反查那一趟照真接口的形状收工）。
                    if (path == QStringLiteral("/fingerprints")) {
                        send(socket, 200,
                             QByteArrayLiteral("{\"data\":{\"exactMatches\":[]}}"));
                        return;
                    }
                    if (path == QStringLiteral("/search")) {
                        send(socket, 200, searchBody);
                        return;
                    }
                    if (path.startsWith(QStringLiteral("/project/")) &&
                        path.endsWith(QStringLiteral("/version"))) {
                        const QString projectId = path.mid(9, path.size() - 9 - 8);
                        if (versions.contains(projectId)) {
                            send(socket, 200, versions.value(projectId));
                            return;
                        }
                    }
                    send(socket, 404, QByteArrayLiteral("[]"));
                });
                QObject::connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
            }
        });
        return m_server.listen(QHostAddress::LocalHost, 0);
    }
    QString base() const {
        return QStringLiteral("http://127.0.0.1:%1").arg(m_server.serverPort());
    }
    QString fileUrl(const QString &path) const { return base() + path; }
    /// 身份反查那一发故意失败（断网 / 接口报错那一档）。
    void setLookupFails(bool fails) { m_lookupFails = fails; }

    QByteArray searchBody;
    QHash<QString, QByteArray> versions;  ///< 项目号 -> `/project/<id>/version` 的正文
    QHash<QString, QByteArray> files;     ///< 路径 -> 文件字节
    QHash<QString, QString> lookupProjectsBySha1;  ///< sha1 -> 项目号（反查那一发的答案）
    QStringList requests;
    int m_fileDelayMs = 0;                ///< 文件正文延迟多少毫秒再发（0 = 立即）

private:
    bool m_lookupFails = false;
    static void send(QTcpSocket *socket, int status, const QByteArray &body,
                     const QByteArray &contentType = QByteArrayLiteral("application/json")) {
        const QByteArray reason = status == 200   ? QByteArrayLiteral(" OK")
                                  : status == 500 ? QByteArrayLiteral(" Internal Server Error")
                                                  : QByteArrayLiteral(" Not Found");
        socket->write(QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(status) + reason +
                      QByteArrayLiteral("\r\n"));
        socket->write(QByteArrayLiteral("Content-Type: ") + contentType +
                      QByteArrayLiteral("\r\nContent-Length: ") + QByteArray::number(body.size()) +
                      QByteArrayLiteral("\r\nConnection: close\r\n\r\n"));
        socket->write(body);
        socket->flush();
        socket->disconnectFromHost();
    }

    QTcpServer m_server;
};

QJsonObject headlessVersionJson(const QString &id, const QString &number, const QString &type,
                                const QString &gameVersion, const QString &loader,
                                const QString &url, const QString &filename,
                                const QByteArray &body, const QJsonArray &dependencies = {}) {
    return QJsonObject{
        {QStringLiteral("id"), id},
        {QStringLiteral("name"), number},
        {QStringLiteral("version_number"), number},
        {QStringLiteral("version_type"), type},
        {QStringLiteral("game_versions"), QJsonArray{gameVersion}},
        {QStringLiteral("loaders"), QJsonArray{loader}},
        {QStringLiteral("date_published"), QStringLiteral("2025-01-01T00:00:00Z")},
        {QStringLiteral("dependencies"), dependencies},
        {QStringLiteral("files"),
         QJsonArray{QJsonObject{
             {QStringLiteral("url"), url},
             {QStringLiteral("filename"), filename},
             {QStringLiteral("primary"), true},
             {QStringLiteral("size"), body.size()},
             {QStringLiteral("hashes"),
              QJsonObject{{QStringLiteral("sha1"), headlessSha1(body)}}}}}},
    };
}

void seedHeadlessInstance(const QString &id, const QString &gameVersion,
                          const QString &loaderName) {
    const QString dir = AppPaths::versionDir(id);
    QDir().mkpath(dir);
    writeFileAt(dir + QLatin1Char('/') + id + QStringLiteral(".json"),
                QByteArrayLiteral("{\"id\":\"") + id.toUtf8() +
                    QByteArrayLiteral("\",\"type\":\"release\"}"));
    writeFileAt(dir + QStringLiteral("/wtfml.meta"),
                QJsonDocument(QJsonObject{{QStringLiteral("name"), id},
                                          {QStringLiteral("instanceId"), id},
                                          {QStringLiteral("realVersion"), gameVersion},
                                          {QStringLiteral("loaderName"), loaderName}})
                    .toJson(QJsonDocument::Compact));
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

            // ---- T47.11 HUD 的 play.install：装 Fabric 与安装页的默认一致，带上 Fabric API ----
            //
            // 两条判据：审批卡里有那一行（版本号写法照安装页），批准之后 `enqueueInstall()`
            // 那边真的照这一版下一份；列表为空时不加这一行、照样装。
            {
                FabricApiReplyServer api;
                check(api.start(), "T47.11 前提：本机 Modrinth 夹具起来了");
                auto *store = window.findChild<ResourceStore *>();
                check(store != nullptr, "T47.11 前提：资源仓库找得到");
                if (store != nullptr) {
                    store->setModrinthApiBaseOverride(api.base());
                    api.setBody(QJsonDocument(QJsonArray{
                        fabricApiVersion(QStringLiteral("fa-beta"),
                                         QStringLiteral("0.120.0-beta.1+1.21.4"),
                                         QStringLiteral("beta")),
                        fabricApiVersion(QStringLiteral("fa-v4"), QStringLiteral("0.119.4+1.21.4"),
                                         QStringLiteral("release")),
                    }).toJson(QJsonDocument::Compact));

                    AgentPlayHostImpl host(&window);
                    const auto loaderArgs = [](const QString &name, const QString &gameVersion) {
                        return QJsonObject{
                            {QStringLiteral("kind"), QStringLiteral("loader")},
                            {QStringLiteral("instanceName"), name},
                            {QStringLiteral("minecraftVersion"), gameVersion},
                            {QStringLiteral("loader"),
                             QJsonObject{{QStringLiteral("type"), QStringLiteral("fabric")},
                                         {QStringLiteral("version"), QStringLiteral("latest")}}}};
                    };
                    const auto validate = [&host](const QJsonObject &args, bool *okOut) {
                        QJsonObject rows;
                        bool answered = false;
                        QString problem;
                        const bool started = host.validateInstall(
                            args,
                            [&](bool result, const QJsonObject &out) {
                                *okOut = result;
                                rows = out;
                                answered = true;
                            },
                            &problem);
                        check(started, "T47.11 校验开得起来", problem);
                        check(pumpUntil([&] { return answered; }, 8000), "T47.11 校验的结果回来了");
                        return rows;
                    };

                    bool withApiOk = false;
                    const QJsonObject withApi = validate(loaderArgs(QStringLiteral("t47-hud-fa"),
                                                                   QStringLiteral("1.21.4")),
                                                         &withApiOk);
                    check(withApiOk && withApi.value(QStringLiteral("fabricApi")).toString() ==
                                          QStringLiteral("Fabric API 0.119.4"),
                          "★ T47.11 HUD 装 Fabric 的审批卡带「Fabric API 0.119.4」那一行",
                          withApi.value(QStringLiteral("fabricApi")).toString());

                    // 批准之后那一步：请求里真的带着这一版。
                    window.seedDownloadInFlightForTest(true);
                    g_capturedLog.clear();
                    const QtMessageHandler previousHandler = qInstallMessageHandler(captureLog);
                    QJsonObject installResult;
                    bool installed = false;
                    QString installProblem;
                    const bool installStarted = host.install(
                        loaderArgs(QStringLiteral("t47-hud-fa"), QStringLiteral("1.21.4")),
                        [&](const QJsonObject &value) {
                            installResult = value;
                            installed = true;
                        },
                        &installProblem);
                    check(installStarted, "T47.11 安装开得起来", installProblem);
                    check(pumpUntil([&] { return installed; }, 8000), "T47.11 安装的结果回来了");
                    qInstallMessageHandler(previousHandler);
                    const Tasks::TaskId queuedTask =
                        Tasks::TaskId(installResult.value(QStringLiteral("taskId")).toDouble());
                    check(queuedTask != Tasks::invalidTaskId() &&
                              countOccurrences(g_capturedLog,
                                               QStringLiteral("将同时安装 Fabric API 0.119.4。")) == 1,
                          "★ T47.11 HUD 那条路真的把 Fabric API 0.119.4 带进了安装",
                          g_capturedLog.join(QStringLiteral(" / ")));
                    if (queuedTask != Tasks::invalidTaskId()) queue->cancelQueued(queuedTask);
                    window.seedDownloadInFlightForTest(false);
                    QApplication::processEvents();

                    // 列表为空：不加那一行、照样装（与安装页「列表没回来就不带」一致）。
                    // 换一个游戏版本，避开上一次那份缓存。
                    api.setBody(QByteArrayLiteral("[]"));
                    bool emptyOk = false;
                    const QJsonObject withoutApi = validate(
                        loaderArgs(QStringLiteral("t47-hud-fa-empty"), QStringLiteral("1.21.3")),
                        &emptyOk);
                    check(emptyOk && withoutApi.value(QStringLiteral("error")).toString().isEmpty() &&
                              !withoutApi.contains(QStringLiteral("fabricApi")),
                          "★ T47.11 列表为空时审批卡不写 Fabric API 那一行",
                          QString::fromUtf8(QJsonDocument(withoutApi).toJson(QJsonDocument::Compact)));

                    // 列表请求失败一次：这一发不写那一行、照样装；同一游戏版本再问一次（这次
                    // 成功）要重新去查 —— 网络抖一下不该让这一轮都不带 Fabric API。
                    api.setBody(QJsonDocument(QJsonArray{
                        fabricApiVersion(QStringLiteral("fa-v5"), QStringLiteral("0.121.0+1.21.2"),
                                         QStringLiteral("release")),
                    }).toJson(QJsonDocument::Compact));
                    api.setFail(true);
                    bool failedOk = false;
                    const QJsonObject afterFailure = validate(
                        loaderArgs(QStringLiteral("t47-hud-fa-fail"), QStringLiteral("1.21.2")),
                        &failedOk);
                    check(failedOk &&
                              afterFailure.value(QStringLiteral("error")).toString().isEmpty() &&
                              !afterFailure.contains(QStringLiteral("fabricApi")),
                          "★ T47.11 列表请求失败时审批卡不写 Fabric API 那一行、照样装",
                          QString::fromUtf8(
                              QJsonDocument(afterFailure).toJson(QJsonDocument::Compact)));

                    api.setFail(false);
                    bool retryOk = false;
                    const QJsonObject afterRetry = validate(
                        loaderArgs(QStringLiteral("t47-hud-fa-retry"), QStringLiteral("1.21.2")),
                        &retryOk);
                    check(retryOk &&
                              afterRetry.value(QStringLiteral("fabricApi")).toString() ==
                                  QStringLiteral("Fabric API 0.121.0"),
                          "★ T47.11 失败之后同一游戏版本重新查：审批卡带上「Fabric API 0.121.0」",
                          QString::fromUtf8(
                              QJsonDocument(afterRetry).toJson(QJsonDocument::Compact)));

                    window.seedDownloadInFlightForTest(true);
                    g_capturedLog.clear();
                    const QtMessageHandler retryHandler = qInstallMessageHandler(captureLog);
                    QJsonObject retryInstallResult;
                    bool retryInstalled = false;
                    QString retryInstallProblem;
                    const bool retryInstallStarted = host.install(
                        loaderArgs(QStringLiteral("t47-hud-fa-retry"), QStringLiteral("1.21.2")),
                        [&](const QJsonObject &value) {
                            retryInstallResult = value;
                            retryInstalled = true;
                        },
                        &retryInstallProblem);
                    check(retryInstallStarted, "T47.11 重新查回来之后安装开得起来",
                          retryInstallProblem);
                    check(pumpUntil([&] { return retryInstalled; }, 8000),
                          "T47.11 重新查回来之后安装的结果回来了");
                    qInstallMessageHandler(retryHandler);
                    const Tasks::TaskId retryTask =
                        Tasks::TaskId(retryInstallResult.value(QStringLiteral("taskId")).toDouble());
                    check(retryTask != Tasks::invalidTaskId() &&
                              countOccurrences(g_capturedLog,
                                               QStringLiteral("将同时安装 Fabric API 0.121.0。")) == 1,
                          "★ T47.11 重新查回来的那一版真的进了安装请求",
                          g_capturedLog.join(QStringLiteral(" / ")));
                    if (retryTask != Tasks::invalidTaskId()) queue->cancelQueued(retryTask);
                    window.seedDownloadInFlightForTest(false);
                    QApplication::processEvents();
                }
            }

            // ---- T47.12 无界面装模组：搜索 → 按实例挑版本 → 前置 → 下载 → 记录 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                check(store != nullptr, "T47.12 前提：资源仓库找得到");
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.12 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    seedHeadlessInstance(QStringLiteral("t47h-mod"), QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    recognizeHeadlessInstance(window, QStringLiteral("t47h-mod"));
                    const QByteArray modBytes("headless-mod-bytes");
                    const QByteArray depBytes("headless-dependency-bytes");
                    api.files.insert(QStringLiteral("/files/headless-mod.jar"), modBytes);
                    api.files.insert(QStringLiteral("/files/headless-dep.jar"), depBytes);
                    api.searchBody = QJsonDocument(QJsonObject{
                        {QStringLiteral("hits"), QJsonArray{QJsonObject{
                            {QStringLiteral("project_id"), QStringLiteral("head-mod")},
                            {QStringLiteral("slug"), QStringLiteral("head-mod")},
                            {QStringLiteral("title"), QStringLiteral("Headless Mod")},
                            {QStringLiteral("description"), QStringLiteral("夹具")},
                            {QStringLiteral("author"), QStringLiteral("fixture")},
                            {QStringLiteral("downloads"), 1},
                            {QStringLiteral("categories"), QJsonArray{QStringLiteral("fabric")}},
                            {QStringLiteral("versions"), QJsonArray{QStringLiteral("1.20.1")}}}}},
                        {QStringLiteral("offset"), 0},
                        {QStringLiteral("limit"), 20},
                        {QStringLiteral("total_hits"), 1}}).toJson(QJsonDocument::Compact);
                    api.versions.insert(
                        QStringLiteral("head-mod"),
                        QJsonDocument(QJsonArray{
                            // 新但不稳、只支持另一个游戏版本、不带前置的几条：都不该被挑中。
                            headlessVersionJson(QStringLiteral("head-mod-beta"),
                                                QStringLiteral("2.0-beta"), QStringLiteral("beta"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(QStringLiteral("/files/headless-mod.jar")),
                                                QStringLiteral("headless-mod.jar"), modBytes),
                            headlessVersionJson(QStringLiteral("head-mod-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(QStringLiteral("/files/headless-mod.jar")),
                                                QStringLiteral("headless-mod.jar"), modBytes,
                                                QJsonArray{QJsonObject{
                                                    {QStringLiteral("project_id"),
                                                     QStringLiteral("head-dep")},
                                                    {QStringLiteral("version_id"), QString()},
                                                    {QStringLiteral("dependency_type"),
                                                     QStringLiteral("required")}}}),
                            headlessVersionJson(QStringLiteral("head-mod-other"),
                                                QStringLiteral("9.0"), QStringLiteral("release"),
                                                QStringLiteral("1.19.2"), QStringLiteral("fabric"),
                                                api.fileUrl(QStringLiteral("/files/headless-mod.jar")),
                                                QStringLiteral("headless-mod.jar"), modBytes),
                        }).toJson(QJsonDocument::Compact));
                    api.versions.insert(
                        QStringLiteral("head-dep"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-dep-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(QStringLiteral("/files/headless-dep.jar")),
                                                QStringLiteral("headless-dep.jar"), depBytes),
                        }).toJson(QJsonDocument::Compact));

                    const int promptsBefore = promptsNow();
                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-mod");
                    request.kind = ResourceCatalog::Kind::Mod;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.query = QStringLiteral("Headless Mod");
                    request.title = QStringLiteral("Headless Mod");
                    const bool started = installer->installHeadless(
                        request,
                        [&](const ResourceInstallController::HeadlessInstallResult &value) {
                            result = value;
                            finished = true;
                        },
                        &problem);
                    check(started, "T47.12 无界面装模组开得起来", problem);
                    check(pumpUntil([&] { return finished; }, 20000),
                          "T47.12 无界面装模组的结果回来了");
                    check(result.ok && result.error.isEmpty(), "★ T47.12 模组装成功",
                          result.error + QLatin1Char(' ') + result.errorCode);
                    check(result.versionId == QStringLiteral("head-mod-release"),
                          "★ T47.12 按实例的游戏版本与加载器挑了正式版", result.versionId);
                    const QString modsDir = QDir(AppPaths::versionDir(QStringLiteral("t47h-mod")))
                                                .filePath(QStringLiteral("mods"));
                    check(readHeadlessFile(QDir(modsDir).filePath(QStringLiteral("headless-mod.jar"))) ==
                              modBytes &&
                              readHeadlessFile(QDir(modsDir).filePath(QStringLiteral("headless-dep.jar"))) ==
                                  depBytes,
                          "★ T47.12 模组和它的必装前置都落在指定实例的 mods/ 里");
                    check(result.files.size() == 2,
                          "★ T47.12 返回本次新增的两个文件", QString::number(result.files.size()));
                    const auto *modRow = headlessFileNamed(result, QStringLiteral("headless-mod.jar"));
                    const auto *depRow = headlessFileNamed(result, QStringLiteral("headless-dep.jar"));
                    check(modRow != nullptr && modRow->size == modBytes.size() &&
                              modRow->sha1.compare(headlessSha1(modBytes), Qt::CaseInsensitive) == 0 &&
                              depRow != nullptr && depRow->size == depBytes.size() &&
                              depRow->sha1.compare(headlessSha1(depBytes), Qt::CaseInsensitive) == 0,
                          "★ T47.12 结果里每个文件的大小与 SHA-1 都是盘上重算的那一份",
                          modRow == nullptr ? QStringLiteral("no mod row") : modRow->sha1);
                    const QString recordPath =
                        ResourceInstallController::installRecordPath(result.installId);
                    const QJsonObject record =
                        QJsonDocument::fromJson(readHeadlessFile(recordPath)).object();
                    const QJsonObject recordMod =
                        headlessRecordFileNamed(record, QStringLiteral("headless-mod.jar"));
                    const QJsonObject recordDep =
                        headlessRecordFileNamed(record, QStringLiteral("headless-dep.jar"));
                    check(!result.installId.isEmpty() && QFileInfo::exists(recordPath) &&
                              record.value(QStringLiteral("instanceId")).toString() ==
                                  QStringLiteral("t47h-mod") &&
                              record.value(QStringLiteral("kind")).toString() ==
                                  QStringLiteral("mod") &&
                              record.value(QStringLiteral("files")).toArray().size() == 2 &&
                              recordMod.value(QStringLiteral("size")).toDouble() == modBytes.size() &&
                              recordMod.value(QStringLiteral("sha1")).toString().compare(
                                  headlessSha1(modBytes), Qt::CaseInsensitive) == 0 &&
                              recordDep.value(QStringLiteral("size")).toDouble() == depBytes.size() &&
                              recordDep.value(QStringLiteral("sha1")).toString().compare(
                                  headlessSha1(depBytes), Qt::CaseInsensitive) == 0,
                          "★ T47.12 安装记录按 id 写进了盘上，含实例、类别与两个文件的大小 / SHA-1",
                          recordPath);
                    check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                          "★ T47.12 整条路一个框都没弹", g_modalTitle);
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-mod"))).removeRecursively();
                }
            }

            // ---- T47.13 无界面装资源包：实例加载器不参与筛（那一版的 loaders 是 minecraft） ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.13 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    seedHeadlessInstance(QStringLiteral("t47h-rp"), QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    const QByteArray body("headless-resourcepack-bytes");
                    api.files.insert(QStringLiteral("/files/headless-rp.zip"), body);
                    api.versions.insert(
                        QStringLiteral("head-rp"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-rp-other"),
                                                QStringLiteral("9.0"), QStringLiteral("release"),
                                                QStringLiteral("1.19.2"),
                                                QStringLiteral("minecraft"),
                                                api.fileUrl(QStringLiteral("/files/headless-rp.zip")),
                                                QStringLiteral("headless-rp.zip"), body),
                            headlessVersionJson(QStringLiteral("head-rp-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"),
                                                QStringLiteral("minecraft"),
                                                api.fileUrl(QStringLiteral("/files/headless-rp.zip")),
                                                QStringLiteral("headless-rp.zip"), body),
                        }).toJson(QJsonDocument::Compact));

                    const int promptsBefore = promptsNow();
                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-rp");
                    request.kind = ResourceCatalog::Kind::ResourcePack;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-rp");
                    request.title = QStringLiteral("Headless Pack");
                    const bool started = installer->installHeadless(
                        request,
                        [&](const ResourceInstallController::HeadlessInstallResult &value) {
                            result = value;
                            finished = true;
                        },
                        &problem);
                    check(started, "T47.13 无界面装资源包开得起来", problem);
                    check(pumpUntil([&] { return finished; }, 20000),
                          "T47.13 无界面装资源包的结果回来了");
                    check(result.ok && result.versionId == QStringLiteral("head-rp-release"),
                          "★ T47.13 资源包装成功，且没有被实例的 Fabric 加载器筛掉",
                          result.error + QLatin1Char(' ') + result.versionId);
                    const QString dir = QDir(AppPaths::versionDir(QStringLiteral("t47h-rp")))
                                            .filePath(QStringLiteral("resourcepacks"));
                    check(readHeadlessFile(QDir(dir).filePath(QStringLiteral("headless-rp.zip"))) == body,
                          "★ T47.13 资源包落在指定实例的 resourcepacks/ 里");
                    check(result.files.size() == 1 && result.files.first().size == body.size(),
                          "★ T47.13 返回的文件带盘上的大小",
                          QString::number(result.files.size()));
                    const auto *packRow = headlessFileNamed(result, QStringLiteral("headless-rp.zip"));
                    check(packRow != nullptr &&
                              packRow->sha1.compare(headlessSha1(body), Qt::CaseInsensitive) == 0,
                          "★ T47.13 返回的文件带盘上重算的 SHA-1",
                          packRow == nullptr ? QStringLiteral("no row") : packRow->sha1);
                    const QJsonObject record = QJsonDocument::fromJson(
                        readHeadlessFile(ResourceInstallController::installRecordPath(result.installId)))
                                                  .object();
                    const QJsonObject recordRow =
                        headlessRecordFileNamed(record, QStringLiteral("headless-rp.zip"));
                    check(!result.installId.isEmpty() &&
                              record.value(QStringLiteral("kind")).toString() == QStringLiteral("resourcepack") &&
                              record.value(QStringLiteral("files")).toArray().size() == 1 &&
                              recordRow.value(QStringLiteral("size")).toDouble() == body.size() &&
                              recordRow.value(QStringLiteral("sha1")).toString().compare(
                                  headlessSha1(body), Qt::CaseInsensitive) == 0,
                          "★ T47.13 安装记录含资源包的大小与 SHA-1");
                    check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                          "★ T47.13 整条路一个框都没弹", g_modalTitle);
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-rp"))).removeRecursively();
                }
            }

            // ---- T47.14 无界面装光影：同一台实例，落点换成 shaderpacks/ ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.14 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    seedHeadlessInstance(QStringLiteral("t47h-sh"), QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    recognizeHeadlessInstance(window, QStringLiteral("t47h-sh"));
                    const QByteArray body("headless-shader-bytes");
                    api.files.insert(QStringLiteral("/files/headless-shader.zip"), body);
                    api.versions.insert(
                        QStringLiteral("head-sh"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-sh-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("iris"),
                                                api.fileUrl(QStringLiteral("/files/headless-shader.zip")),
                                                QStringLiteral("headless-shader.zip"), body),
                        }).toJson(QJsonDocument::Compact));

                    const int promptsBefore = promptsNow();
                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-sh");
                    request.kind = ResourceCatalog::Kind::Shader;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-sh");
                    request.title = QStringLiteral("Headless Shader");
                    const bool started = installer->installHeadless(
                        request,
                        [&](const ResourceInstallController::HeadlessInstallResult &value) {
                            result = value;
                            finished = true;
                        },
                        &problem);
                    check(started, "T47.14 无界面装光影开得起来", problem);
                    check(pumpUntil([&] { return finished; }, 20000),
                          "T47.14 无界面装光影的结果回来了");
                    check(result.ok, "★ T47.14 光影装成功",
                          result.error + QLatin1Char(' ') + result.errorCode);
                    const QString dir = QDir(AppPaths::versionDir(QStringLiteral("t47h-sh")))
                                            .filePath(QStringLiteral("shaderpacks"));
                    check(readHeadlessFile(QDir(dir).filePath(QStringLiteral("headless-shader.zip"))) ==
                              body,
                          "★ T47.14 光影落在指定实例的 shaderpacks/ 里");
                    const QJsonObject record = QJsonDocument::fromJson(
                        readHeadlessFile(ResourceInstallController::installRecordPath(result.installId)))
                                                  .object();
                    const QJsonObject recordRow =
                        headlessRecordFileNamed(record, QStringLiteral("headless-shader.zip"));
                    check(record.value(QStringLiteral("kind")).toString() ==
                                  QStringLiteral("shader") &&
                              record.value(QStringLiteral("files")).toArray().size() == 1 &&
                              recordRow.value(QStringLiteral("size")).toDouble() == body.size() &&
                              recordRow.value(QStringLiteral("sha1")).toString().compare(
                                  headlessSha1(body), Qt::CaseInsensitive) == 0,
                          "★ T47.14 光影安装记录的类别、文件数、大小与 SHA-1 对得上");
                    check(promptsNow() == promptsBefore && g_modalTitle.isEmpty(),
                          "★ T47.14 整条路一个框都没弹", g_modalTitle);
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-sh"))).removeRecursively();
                }
            }

            // ---- T47.15 目标文件已存在、这一趟一个新增的都没有：按 already_installed 拒绝 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.15 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    seedHeadlessInstance(QStringLiteral("t47h-existing"), QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    const QByteArray remoteBytes("headless-existing-remote");
                    const QByteArray userBytes("headless-existing-user-file");
                    api.files.insert(QStringLiteral("/files/headless-existing.zip"), remoteBytes);
                    api.versions.insert(
                        QStringLiteral("head-existing"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-existing-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"),
                                                QStringLiteral("minecraft"),
                                                api.fileUrl(QStringLiteral("/files/headless-existing.zip")),
                                                QStringLiteral("headless-existing.zip"), remoteBytes),
                        }).toJson(QJsonDocument::Compact));
                    const QString dir = QDir(AppPaths::versionDir(QStringLiteral("t47h-existing")))
                                            .filePath(QStringLiteral("resourcepacks"));
                    QDir().mkpath(dir);
                    const QString existingPath = QDir(dir).filePath(QStringLiteral("headless-existing.zip"));
                    writeFileAt(existingPath, userBytes);

                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-existing");
                    request.kind = ResourceCatalog::Kind::ResourcePack;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-existing");
                    request.title = QStringLiteral("Headless Existing");
                    check(installer->installHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  result = value;
                                  finished = true;
                              },
                              &problem),
                          "T47.15 无界面装资源包开得起来", problem);
                    check(pumpUntil([&] { return finished; }, 20000),
                          "T47.15 结果回来了");
                    check(readHeadlessFile(existingPath) == userBytes,
                          "★ T47.15 已存在的同名文件没有被覆盖", result.error);
                    // d-plan §2.5：主文件被跳过、也没有任何新文件 ⇒ 就是装过了，不再走一遍下载。
                    check(!result.ok && result.errorCode == QStringLiteral("already_installed") &&
                              result.installedFile == QStringLiteral("headless-existing.zip") &&
                              result.error.contains(QStringLiteral("headless-existing.zip")) &&
                              !result.plan.has_value(),
                          "★ T47.15 同名文件已在、没有新文件：回 already_installed 并带上文件名",
                          result.errorCode + QLatin1Char(' ') + result.error);
                    check(result.skippedFiles.size() == 1 && result.skippedFiles.first() == existingPath,
                          "★ T47.15 结果里仍然列着那个跳过的文件",
                          result.skippedFiles.join(QLatin1Char(',')));
                    check(!api.requests.contains(QStringLiteral("/files/headless-existing.zip")),
                          "★ T47.15 已存在的文件根本没有发起下载", api.requests.join(QStringLiteral(" ")));
                    check(headlessDirFiles(QStringLiteral("t47h-existing"),
                                            QStringLiteral("resourcepacks"))
                                  .size() == 1 &&
                              result.installId.isEmpty(),
                          "★ T47.15 没有写安装记录、目录里还是那一份用户文件", result.installId);
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-existing"))).removeRecursively();
                }
            }

            // ---- T47.16 钉了不存在的版本号：no_compatible_version，一个文件都不下 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.16 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    seedHeadlessInstance(QStringLiteral("t47h-pin"), QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    const QByteArray body("headless-pin-bytes");
                    api.files.insert(QStringLiteral("/files/headless-pin.zip"), body);
                    api.versions.insert(
                        QStringLiteral("head-pin"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-pin-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"),
                                                QStringLiteral("minecraft"),
                                                api.fileUrl(QStringLiteral("/files/headless-pin.zip")),
                                                QStringLiteral("headless-pin.zip"), body),
                        }).toJson(QJsonDocument::Compact));

                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-pin");
                    request.kind = ResourceCatalog::Kind::ResourcePack;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-pin");
                    request.versionId = QStringLiteral("no-such-version");
                    check(installer->installHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  result = value;
                                  finished = true;
                              },
                              &problem),
                          "T47.16 无界面装资源包开得起来", problem);
                    check(pumpUntil([&] { return finished; }, 20000),
                          "T47.16 结果回来了");
                    const QString dir = QDir(AppPaths::versionDir(QStringLiteral("t47h-pin")))
                                            .filePath(QStringLiteral("resourcepacks"));
                    check(!result.ok && result.errorCode == QStringLiteral("no_compatible_version") &&
                              QDir(dir).entryList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                          "★ T47.16 钉了不存在的版本号就失败，目录里没有文件",
                          result.errorCode + QLatin1Char(' ') + result.error);
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-pin"))).removeRecursively();
                }
            }

            // ---- T47.17 搜索无结果：search_no_result，不落任何文件 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.17 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    seedHeadlessInstance(QStringLiteral("t47h-empty-search"), QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    api.searchBody = QJsonDocument(QJsonObject{
                        {QStringLiteral("hits"), QJsonArray{}},
                        {QStringLiteral("offset"), 0},
                        {QStringLiteral("limit"), 20},
                        {QStringLiteral("total_hits"), 0}}).toJson(QJsonDocument::Compact);

                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-empty-search");
                    request.kind = ResourceCatalog::Kind::ResourcePack;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.query = QStringLiteral("Nothing Here");
                    check(installer->installHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  result = value;
                                  finished = true;
                              },
                              &problem),
                          "T47.17 无界面安装开得起来", problem);
                    check(pumpUntil([&] { return finished; }, 20000),
                          "T47.17 结果回来了");
                    check(!result.ok && result.errorCode == QStringLiteral("search_no_result"),
                          "★ T47.17 搜索无结果回 search_no_result",
                          result.errorCode + QLatin1Char(' ') + result.error);
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-empty-search"))).removeRecursively();
                }
            }

            // ---- T47.18 前置解不开：dependency_unresolved，目录无残留 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.18 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    seedHeadlessInstance(QStringLiteral("t47h-depfail"), QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    recognizeHeadlessInstance(window, QStringLiteral("t47h-depfail"));
                    const QByteArray body("headless-depfail-bytes");
                    api.files.insert(QStringLiteral("/files/headless-depfail.jar"), body);
                    api.versions.insert(
                        QStringLiteral("head-depfail-main"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-depfail-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(QStringLiteral("/files/headless-depfail.jar")),
                                                QStringLiteral("headless-depfail.jar"), body,
                                                QJsonArray{QJsonObject{
                                                    {QStringLiteral("project_id"),
                                                     QStringLiteral("head-missing-dep")},
                                                    {QStringLiteral("version_id"), QString()},
                                                    {QStringLiteral("dependency_type"),
                                                     QStringLiteral("required")}}}),
                        }).toJson(QJsonDocument::Compact));

                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-depfail");
                    request.kind = ResourceCatalog::Kind::Mod;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-depfail-main");
                    check(installer->installHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  result = value;
                                  finished = true;
                              },
                              &problem),
                          "T47.18 无界面装模组开得起来", problem);
                    check(pumpUntil([&] { return finished; }, 20000),
                          "T47.18 结果回来了");
                    const QString mods = QDir(AppPaths::versionDir(QStringLiteral("t47h-depfail")))
                                             .filePath(QStringLiteral("mods"));
                    check(!result.ok && result.errorCode == QStringLiteral("dependency_unresolved") &&
                              !result.unresolved.isEmpty() &&
                              result.unresolved.join(QLatin1Char(' '))
                                  .contains(QStringLiteral("head-missing-dep")) &&
                              QDir(mods).entryList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                          "★ T47.18 前置解不开就整次失败，目录里没有文件",
                          result.errorCode + QLatin1Char(' ') + result.error);
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-depfail"))).removeRecursively();
                }
            }

            // ---- T47.19 下载失败：删掉本次新增的文件、不写记录 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.19 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    seedHeadlessInstance(QStringLiteral("t47h-404"), QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    const QByteArray body("headless-404-bytes");
                    api.versions.insert(
                        QStringLiteral("head-404"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-404-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"),
                                                QStringLiteral("minecraft"),
                                                api.fileUrl(QStringLiteral("/files/headless-404.zip")),
                                                QStringLiteral("headless-404.zip"), body),
                        }).toJson(QJsonDocument::Compact));

                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-404");
                    request.kind = ResourceCatalog::Kind::ResourcePack;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-404");
                    check(installer->installHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  result = value;
                                  finished = true;
                              },
                              &problem),
                          "T47.19 无界面装资源包开得起来", problem);
                    check(pumpUntil([&] { return finished; }, 30000),
                          "T47.19 结果回来了");
                    const QString dir = QDir(AppPaths::versionDir(QStringLiteral("t47h-404")))
                                            .filePath(QStringLiteral("resourcepacks"));
                    // `QSaveFile` 的临时文件在 StreamedFile 析构时才收，终态信号发出那一刻
                    // 它可能还在；等事件循环转完再断言目录干净。
                    pumpUntil(
                        [&] {
                            return QDir(dir)
                                .entryList(QDir::Files | QDir::NoDotAndDotDot)
                                .isEmpty();
                        },
                        3000);
                    const QStringList leftovers =
                        QDir(dir).entryList(QDir::Files | QDir::NoDotAndDotDot);
                    check(!result.ok && result.errorCode == QStringLiteral("download_failed") &&
                              result.installId.isEmpty() && leftovers.isEmpty(),
                          "★ T47.19 下载失败后目录无残留、不交回安装记录 id",
                          QStringLiteral("code=%1 id=%2 files=[%3] %4")
                              .arg(result.errorCode, result.installId,
                                   leftovers.join(QLatin1Char(',')), result.error));
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-404"))).removeRecursively();
                }
            }

            // ---- T47.20 实例没认过 mods：dependency_unverified，不照着装 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.20 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    seedHeadlessInstance(QStringLiteral("t47h-unknown"), QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    const QByteArray body("headless-unknown-bytes");
                    api.files.insert(QStringLiteral("/files/headless-unknown.jar"), body);
                    api.versions.insert(
                        QStringLiteral("head-unknown-main"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-unknown-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(QStringLiteral("/files/headless-unknown.jar")),
                                                QStringLiteral("headless-unknown.jar"), body,
                                                QJsonArray{QJsonObject{
                                                    {QStringLiteral("project_id"),
                                                     QStringLiteral("head-unknown-dep")},
                                                    {QStringLiteral("version_id"), QString()},
                                                    {QStringLiteral("dependency_type"),
                                                     QStringLiteral("required")}}}),
                        }).toJson(QJsonDocument::Compact));

                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-unknown");
                    request.kind = ResourceCatalog::Kind::Mod;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-unknown-main");
                    check(installer->installHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  result = value;
                                  finished = true;
                              },
                              &problem),
                          "T47.20 无界面装模组开得起来", problem);
                    check(pumpUntil([&] { return finished; }, 20000),
                          "T47.20 结果回来了");
                    check(!result.ok && result.errorCode == QStringLiteral("dependency_unverified"),
                          "★ T47.20 实例的 mods 没认过就回 dependency_unverified",
                          result.errorCode + QLatin1Char(' ') + result.error);
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-unknown"))).removeRecursively();
                }
            }

            // ---- T47.21 安装记录 id 只接 newInstallId() 的格式，不能拼路径 ----
            {
                check(ResourceInstallController::installRecordPath(QStringLiteral("../../escape"))
                          .isEmpty(),
                      "★ T47.21 带路径穿越的安装记录 id 回空串");
                check(ResourceInstallController::installRecordPath(
                          QStringLiteral("install-20260101-000000-DEADBEEF"))
                          .isEmpty(),
                      "★ T47.21 大写十六进制的安装记录 id 也不接");
                check(!ResourceInstallController::installRecordPath(
                           QStringLiteral("install-20260101-000000-deadbeef"))
                           .isEmpty(),
                      "★ T47.21 newInstallId() 那一种格式照常给路径");

                ResourceInstallController::HeadlessInstallRequest escape;
                escape.instanceId = QStringLiteral("..\\..\\escape");
                escape.kind = ResourceCatalog::Kind::ResourcePack;
                escape.projectId = QStringLiteral("head-escape");
                QString problem;
                const bool started = installer->installHeadless(
                    escape, [](const ResourceInstallController::HeadlessInstallResult &) {}, &problem);
                check(!started && !problem.isEmpty(),
                      "★ T47.21 实例 id 带路径穿越时直接拒绝", problem);
            }

            // ---- T47.22 只有 version_id、没有 project_id 的必装前置：整次失败 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.22 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    seedHeadlessInstance(QStringLiteral("t47h-versiononly"),
                                         QStringLiteral("1.20.1"), QStringLiteral("Fabric"));
                    const QByteArray body("headless-versiononly-bytes");
                    api.files.insert(QStringLiteral("/files/headless-versiononly.jar"), body);
                    api.versions.insert(
                        QStringLiteral("head-versiononly-main"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-versiononly-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(QStringLiteral("/files/headless-versiononly.jar")),
                                                QStringLiteral("headless-versiononly.jar"), body,
                                                QJsonArray{QJsonObject{
                                                    {QStringLiteral("project_id"), QString()},
                                                    {QStringLiteral("version_id"),
                                                     QStringLiteral("dep-version-only")},
                                                    {QStringLiteral("dependency_type"),
                                                     QStringLiteral("required")}}}),
                        }).toJson(QJsonDocument::Compact));

                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-versiononly");
                    request.kind = ResourceCatalog::Kind::Mod;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-versiononly-main");
                    check(installer->installHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  result = value;
                                  finished = true;
                              },
                              &problem),
                          "T47.22 无界面装模组开得起来", problem);
                    check(pumpUntil([&] { return finished; }, 20000),
                          "T47.22 结果回来了");
                    const QString mods = QDir(AppPaths::versionDir(QStringLiteral("t47h-versiononly")))
                                             .filePath(QStringLiteral("mods"));
                    check(!result.ok && result.errorCode == QStringLiteral("dependency_unresolved") &&
                              result.unresolved.join(QLatin1Char(' '))
                                  .contains(QStringLiteral("dep-version-only")) &&
                              QDir(mods).entryList(QDir::Files | QDir::NoDotAndDotDot).isEmpty(),
                          "★ T47.22 只有 version_id 的前置解不开就整次失败，不静默跳过",
                          result.errorCode + QLatin1Char(' ') + result.error);
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-versiononly"))).removeRecursively();
                }
            }

            // ---- T47.23 暂停让位后续跑：让位那发终态不算失败，恢复后接着装完 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                auto *ledger = childOf<DownloadTaskLedgerController>(window);
                auto *batches = childOf<DownloadBatchController>(window);
                if (store != nullptr && ledger != nullptr && batches != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.23 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    api.m_fileDelayMs = 1200;
                    seedHeadlessInstance(QStringLiteral("t47h-yield"), QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    const QByteArray body("headless-yield-bytes");
                    const QString filePath = QStringLiteral("/files/headless-yield.zip");
                    api.files.insert(filePath, body);
                    api.versions.insert(
                        QStringLiteral("head-yield"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-yield-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"),
                                                QStringLiteral("minecraft"),
                                                api.fileUrl(filePath),
                                                QStringLiteral("headless-yield.zip"), body),
                        }).toJson(QJsonDocument::Compact));

                    bool finished = false;
                    ResourceInstallController::HeadlessInstallResult result;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = QStringLiteral("t47h-yield");
                    request.kind = ResourceCatalog::Kind::ResourcePack;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-yield");
                    check(installer->installHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  result = value;
                                  finished = true;
                              },
                              &problem),
                          "T47.23 无界面装资源包开得起来", problem);
                    check(pumpUntil([&] { return api.requests.contains(filePath); }, 5000),
                          "T47.23 文件下载开始了");
                    const Tasks::TaskId task = ledger->task();
                    check(task != Tasks::invalidTaskId(), "T47.23 下载任务号在账本上");
                    bool paused = false;
                    pumpUntil([&] {
                        if (batches->pause(task)) {
                            paused = true;
                        }
                        return paused;
                    }, 5000);
                    check(paused, "T47.23 暂停得住（批次已有检查点）");
                    check(queue->yieldPaused(), "T47.23 暂停的任务让出了下载队列");
                    check(pumpUntil([&] { return queue->isParked(task); }, 3000),
                          "T47.23 任务进入让位状态");
                    QApplication::processEvents();
                    check(!finished, "★ T47.23 让位那发终态没有被当成下载失败收尾");
                    check(queue->resumeParked(task), "T47.23 能继续这一单");
                    check(pumpUntil([&] { return finished; }, 20000),
                          "T47.23 续跑之后结果回来了");
                    const QString dir = QDir(AppPaths::versionDir(QStringLiteral("t47h-yield")))
                                            .filePath(QStringLiteral("resourcepacks"));
                    check(result.ok &&
                              readHeadlessFile(QDir(dir).filePath(QStringLiteral("headless-yield.zip"))) ==
                                  body,
                          "★ T47.23 续跑把文件装完，结果成功",
                          result.error + QLatin1Char(' ') + result.errorCode);
                    const QJsonObject record = QJsonDocument::fromJson(
                        readHeadlessFile(ResourceInstallController::installRecordPath(result.installId)))
                                                  .object();
                    check(!result.installId.isEmpty() &&
                              record.value(QStringLiteral("files")).toArray().size() == 1,
                          "★ T47.23 续跑完成之后照常写安装记录", result.installId);
                    QDir(AppPaths::versionDir(QStringLiteral("t47h-yield"))).removeRecursively();
                }
            }

            // ---- T47.24 让位期间被另一单装走同一前置：续跑失败不能删掉别人的前置 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                auto *ledger = childOf<DownloadTaskLedgerController>(window);
                auto *batches = childOf<DownloadBatchController>(window);
                if (store != nullptr && ledger != nullptr && batches != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.24 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    api.m_fileDelayMs = 3000;
                    const QString instanceId = QStringLiteral("t47h-yield-dep");
                    seedHeadlessInstance(instanceId, QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    recognizeHeadlessInstance(window, instanceId);

                    const QByteArray aMainBytes("headless-yield-a-main-bytes");
                    const QByteArray bMainBytes("headless-yield-b-main-bytes");
                    const QByteArray depBytes("headless-yield-shared-dep-bytes");
                    const QString aMainPath = QStringLiteral("/files/headless-yield-a.jar");
                    const QString bMainPath = QStringLiteral("/files/headless-yield-b.jar");
                    const QString depPath = QStringLiteral("/files/headless-yield-dep.jar");
                    api.files.insert(aMainPath, aMainBytes);
                    api.files.insert(bMainPath, bMainBytes);
                    api.files.insert(depPath, depBytes);

                    const QJsonArray sharedDep{QJsonObject{
                        {QStringLiteral("project_id"), QStringLiteral("head-yield-dep")},
                        {QStringLiteral("version_id"), QString()},
                        {QStringLiteral("dependency_type"), QStringLiteral("required")}}};
                    api.versions.insert(
                        QStringLiteral("head-yield-a"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-yield-a-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(aMainPath),
                                                QStringLiteral("headless-yield-a.jar"), aMainBytes,
                                                sharedDep),
                        }).toJson(QJsonDocument::Compact));
                    api.versions.insert(
                        QStringLiteral("head-yield-b"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-yield-b-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(bMainPath),
                                                QStringLiteral("headless-yield-b.jar"), bMainBytes,
                                                sharedDep),
                        }).toJson(QJsonDocument::Compact));
                    api.versions.insert(
                        QStringLiteral("head-yield-dep"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-yield-dep-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(depPath),
                                                QStringLiteral("headless-yield-dep.jar"), depBytes),
                        }).toJson(QJsonDocument::Compact));

                    const QString modsDir =
                        QDir(AppPaths::versionDir(instanceId)).filePath(QStringLiteral("mods"));
                    const QString aMainDisk =
                        QDir(modsDir).filePath(QStringLiteral("headless-yield-a.jar"));
                    const QString bMainDisk =
                        QDir(modsDir).filePath(QStringLiteral("headless-yield-b.jar"));
                    const QString depDisk =
                        QDir(modsDir).filePath(QStringLiteral("headless-yield-dep.jar"));

                    bool aFinished = false;
                    ResourceInstallController::HeadlessInstallResult aResult;
                    QString aProblem;
                    ResourceInstallController::HeadlessInstallRequest reqA;
                    reqA.instanceId = instanceId;
                    reqA.kind = ResourceCatalog::Kind::Mod;
                    reqA.source = ResourceCatalog::Source::Modrinth;
                    reqA.projectId = QStringLiteral("head-yield-a");
                    reqA.title = QStringLiteral("Yield Mod A");
                    check(installer->installHeadless(
                              reqA,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  aResult = value;
                                  aFinished = true;
                              },
                              &aProblem),
                          "T47.24 A 单开得起来", aProblem);
                    check(pumpUntil(
                              [&] {
                                  return api.requests.contains(aMainPath) ||
                                         api.requests.contains(depPath);
                              },
                              5000),
                          "T47.24 A 单文件下载开始了");
                    const Tasks::TaskId taskA = ledger->task();
                    check(taskA != Tasks::invalidTaskId(), "T47.24 A 单任务号在账本上");
                    bool paused = false;
                    pumpUntil(
                        [&] {
                            if (batches->pause(taskA)) paused = true;
                            return paused;
                        },
                        5000);
                    check(paused, "T47.24 A 单暂停得住");
                    check(queue->yieldPaused(), "T47.24 A 单让出了下载队列");
                    check(pumpUntil([&] { return queue->isParked(taskA); }, 3000),
                          "T47.24 A 单进入让位状态");
                    QApplication::processEvents();
                    check(!aFinished && !QFileInfo::exists(depDisk) &&
                              !QFileInfo::exists(aMainDisk),
                          "T47.24 A 单在前置落盘前让位、未收尾");

                    // 同一实例的 B 单装走同一前置并完成。
                    api.m_fileDelayMs = 0;
                    bool bFinished = false;
                    ResourceInstallController::HeadlessInstallResult bResult;
                    QString bProblem;
                    ResourceInstallController::HeadlessInstallRequest reqB;
                    reqB.instanceId = instanceId;
                    reqB.kind = ResourceCatalog::Kind::Mod;
                    reqB.source = ResourceCatalog::Source::Modrinth;
                    reqB.projectId = QStringLiteral("head-yield-b");
                    reqB.title = QStringLiteral("Yield Mod B");
                    check(installer->installHeadless(
                              reqB,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  bResult = value;
                                  bFinished = true;
                              },
                              &bProblem),
                          "T47.24 B 单开得起来", bProblem);
                    check(pumpUntil([&] { return bFinished; }, 20000),
                          "T47.24 B 单结果回来了");
                    check(bResult.ok && !bResult.installId.isEmpty() &&
                              readHeadlessFile(depDisk) == depBytes &&
                              readHeadlessFile(bMainDisk) == bMainBytes,
                          "T47.24 B 单装完主文件与共享前置",
                          bResult.error + QLatin1Char(' ') + bResult.errorCode);

                    // 让 A 单的主文件 404，再让 A 续跑。
                    api.files.remove(aMainPath);
                    check(queue->resumeParked(taskA), "T47.24 能继续 A 单");
                    check(pumpUntil([&] { return aFinished; }, 30000),
                          "T47.24 A 单续跑后结果回来了");
                    pumpUntil([&] { return !QFileInfo::exists(aMainDisk); }, 3000);
                    QApplication::processEvents();

                    bool depInASkipped = false;
                    for (const QString &skipped : aResult.skippedFiles) {
                        if (QFileInfo(skipped).fileName() ==
                            QStringLiteral("headless-yield-dep.jar")) {
                            depInASkipped = true;
                            break;
                        }
                    }
                    check(!aResult.ok && aResult.errorCode == QStringLiteral("download_failed") &&
                              aResult.installId.isEmpty() && depInASkipped,
                          "★ T47.24 A 单续跑下载失败，且让位期间出现的前置归入 skippedFiles",
                          QStringLiteral("ok=%1 code=%2 skipped=[%3]")
                              .arg(aResult.ok ? QStringLiteral("true") : QStringLiteral("false"),
                                   aResult.errorCode,
                                   aResult.skippedFiles.join(QLatin1Char(','))));
                    const QByteArray depOnDisk = readHeadlessFile(depDisk);
                    check(QFileInfo::exists(depDisk) && depOnDisk == depBytes &&
                              readHeadlessFile(bMainDisk) == bMainBytes &&
                              !QFileInfo::exists(aMainDisk),
                          "★ T47.24 A 单失败后未删除 B 单装好的前置与主文件");

                    const QString bRecordPath =
                        ResourceInstallController::installRecordPath(bResult.installId);
                    const QJsonObject bRecord =
                        QJsonDocument::fromJson(readHeadlessFile(bRecordPath)).object();
                    const QJsonObject bRecordDep =
                        headlessRecordFileNamed(bRecord, QStringLiteral("headless-yield-dep.jar"));
                    const QJsonObject bRecordMain =
                        headlessRecordFileNamed(bRecord, QStringLiteral("headless-yield-b.jar"));
                    check(bRecord.value(QStringLiteral("ok")).toBool() &&
                              bRecord.value(QStringLiteral("files")).toArray().size() == 2 &&
                              bRecordDep.value(QStringLiteral("size")).toDouble() ==
                                  depOnDisk.size() &&
                              bRecordDep.value(QStringLiteral("sha1"))
                                      .toString()
                                      .compare(headlessSha1(depOnDisk), Qt::CaseInsensitive) == 0 &&
                              bRecordMain.value(QStringLiteral("size")).toDouble() ==
                                  bMainBytes.size() &&
                              bRecordMain.value(QStringLiteral("sha1"))
                                      .toString()
                                      .compare(headlessSha1(bMainBytes), Qt::CaseInsensitive) == 0,
                          "★ T47.24 B 单的安装记录完整，前置的 size / sha1 与盘上一致",
                          bRecordPath);

                    QDir(AppPaths::versionDir(instanceId)).removeRecursively();
                }
            }

            // ---- T47.25 / T47.26 拆两段：预览只交 plan；按 plan 下载不再联网挑版本 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                auto *queue = childOf<DownloadQueueController>(window);
                if (store != nullptr && queue != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.25 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    const QString instanceId = QStringLiteral("t47h-preview");
                    seedHeadlessInstance(instanceId, QStringLiteral("1.20.1"), QStringLiteral("Fabric"));
                    recognizeHeadlessInstance(window, instanceId);
                    const QByteArray modBytes("headless-preview-mod-bytes");
                    const QByteArray depBytes("headless-preview-dep-bytes");
                    api.files.insert(QStringLiteral("/files/headless-preview.jar"), modBytes);
                    api.files.insert(QStringLiteral("/files/headless-preview-dep.jar"), depBytes);
                    api.versions.insert(
                        QStringLiteral("head-preview"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-preview-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(QStringLiteral("/files/headless-preview.jar")),
                                                QStringLiteral("headless-preview.jar"), modBytes,
                                                QJsonArray{QJsonObject{
                                                    {QStringLiteral("project_id"),
                                                     QStringLiteral("head-preview-dep")},
                                                    {QStringLiteral("version_id"), QString()},
                                                    {QStringLiteral("dependency_type"),
                                                     QStringLiteral("required")}}}),
                        }).toJson(QJsonDocument::Compact));
                    api.versions.insert(
                        QStringLiteral("head-preview-dep"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-preview-dep-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(QStringLiteral("/files/headless-preview-dep.jar")),
                                                QStringLiteral("headless-preview-dep.jar"), depBytes),
                        }).toJson(QJsonDocument::Compact));

                    bool previewed = false;
                    ResourceInstallController::HeadlessInstallResult preview;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = instanceId;
                    request.kind = ResourceCatalog::Kind::Mod;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-preview");
                    request.title = QStringLiteral("Headless Preview");
                    check(installer->previewHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  preview = value;
                                  previewed = true;
                              },
                              &problem),
                          "T47.25 预览开得起来", problem);
                    check(pumpUntil([&] { return previewed; }, 20000), "T47.25 预览结果回来了");
                    check(preview.ok && preview.plan.has_value(),
                          "★ T47.25 预览交回 plan、不是结果",
                          preview.errorCode + QLatin1Char(' ') + preview.error);
                    if (preview.plan.has_value()) {
                        const ResourceInstallController::HeadlessInstallPlan plan = *preview.plan;
                        check(plan.version.id == QStringLiteral("head-preview-release") &&
                                  plan.version.versionNumber == QStringLiteral("1.0"),
                              "★ T47.25 plan 里是解析出来的那一版",
                              plan.version.id + QLatin1Char(' ') + plan.version.versionNumber);
                        check(plan.mainFile.filename == QStringLiteral("headless-preview.jar") &&
                                  plan.mainFile.size == modBytes.size(),
                              "★ T47.25 plan 里主文件的名字与大小是接口报的那一份",
                              plan.mainFile.filename + QLatin1Char(' ') +
                                  QString::number(plan.mainFile.size));
                        check(plan.dependencyFiles.size() == 1 &&
                                  plan.dependencyFiles.first().filename ==
                                      QStringLiteral("headless-preview-dep.jar") &&
                                  plan.dependencyFiles.first().versionNumber ==
                                      QStringLiteral("1.0") &&
                                  plan.dependencyFiles.first().size == depBytes.size() &&
                                  !plan.dependencyFiles.first().title.isEmpty(),
                              "★ T47.25 plan 里前置清单逐条有名、有版本号、有文件名与大小",
                              QString::number(plan.dependencyFiles.size()));
                        check(plan.totalSize == modBytes.size() + depBytes.size(),
                              "★ T47.25 plan 的总下载大小是主文件加前置",
                              QString::number(plan.totalSize));
                        check(plan.skippedFiles.isEmpty(),
                              "★ T47.25 盘上什么都没有，plan 里没有要跳过的文件",
                              plan.skippedFiles.join(QLatin1Char(',')));
                        check(headlessDirFiles(instanceId, QStringLiteral("mods")).isEmpty() &&
                                  !api.requests.contains(QStringLiteral("/files/headless-preview.jar")) &&
                                  queue->pendingCount() == 0,
                              "★ T47.25 预览不排队、不下载：盘上没新文件、队列里没任务",
                              QString::fromUtf8(QJsonDocument(QJsonObject{
                                  {QStringLiteral("queue"), queue->pendingCount()}})
                                  .toJson(QJsonDocument::Compact)));

                        // T47.26：把假网络那一版的版本列表整个换掉，再按 plan 下载 ——
                        // 这一段不该再问一遍版本。
                        const int versionAsks =
                            api.requests.count(QStringLiteral("/project/head-preview/version"));
                        api.files.insert(QStringLiteral("/files/headless-other.jar"),
                                         QByteArrayLiteral("headless-other-bytes"));
                        api.versions.insert(
                            QStringLiteral("head-preview"),
                            QJsonDocument(QJsonArray{
                                headlessVersionJson(
                                    QStringLiteral("head-preview-other"), QStringLiteral("9.0"),
                                    QStringLiteral("release"), QStringLiteral("1.20.1"),
                                    QStringLiteral("fabric"),
                                    api.fileUrl(QStringLiteral("/files/headless-other.jar")),
                                    QStringLiteral("headless-other.jar"),
                                    QByteArrayLiteral("headless-other-bytes")),
                            }).toJson(QJsonDocument::Compact));
                        bool installed = false;
                        ResourceInstallController::HeadlessInstallResult done;
                        QString installProblem;
                        check(installer->installHeadlessPlanned(
                                  plan,
                                  [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                      done = value;
                                      installed = true;
                                  },
                                  &installProblem),
                              "T47.26 按 plan 下载开得起来", installProblem);
                        check(pumpUntil([&] { return installed; }, 20000),
                              "T47.26 按 plan 下载的结果回来了");
                        check(done.ok && done.versionId == plan.version.id &&
                                  done.files.size() == 2,
                              "★ T47.26 装的是 plan 里的那一版、两个文件都落了盘",
                              done.error + QLatin1Char(' ') + done.versionId);
                        check(headlessDirFiles(instanceId, QStringLiteral("mods")) ==
                                  QStringList{QStringLiteral("headless-preview-dep.jar"),
                                              QStringLiteral("headless-preview.jar")},
                              "★ T47.26 下载的文件名与 plan 完全一致（换掉的那一版没被用上）",
                              headlessDirFiles(instanceId, QStringLiteral("mods"))
                                  .join(QLatin1Char(',')));
                        check(api.requests.count(QStringLiteral("/project/head-preview/version")) ==
                                  versionAsks,
                              "★ T47.26 按 plan 下载不再问版本列表",
                              QString::number(api.requests.count(
                                  QStringLiteral("/project/head-preview/version"))));
                    }
                    QDir(AppPaths::versionDir(instanceId)).removeRecursively();
                }
            }

            // ---- T47.27 同项目已装：按 projectKey 判，回 already_installed 并带上文件名 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.27 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    const QString instanceId = QStringLiteral("t47h-installed");
                    seedHeadlessInstance(instanceId, QStringLiteral("1.20.1"), QStringLiteral("Fabric"));
                    const QByteArray body("headless-installed-bytes");
                    api.files.insert(QStringLiteral("/files/headless-installed.jar"), body);
                    api.versions.insert(
                        QStringLiteral("head-installed"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-installed-release"),
                                                QStringLiteral("2.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(QStringLiteral("/files/headless-installed.jar")),
                                                QStringLiteral("headless-installed.jar"), body),
                        }).toJson(QJsonDocument::Compact));
                    const QString modsDir =
                        QDir(AppPaths::versionDir(instanceId)).filePath(QStringLiteral("mods"));
                    QDir().mkpath(modsDir);
                    const QString installedJar =
                        QDir(modsDir).filePath(QStringLiteral("sodium-0.5.jar"));
                    writeFileAt(installedJar, QByteArrayLiteral("installed-mod-bytes"));
                    // 已装模组清单：这个 jar 就是 head-installed 那个项目（写的是产品读的
                    // 同一份身份缓存，见 seedInstalledModIdentity()）。
                    seedInstalledModIdentity(instanceId, installedJar,
                                             QStringLiteral("head-installed"));

                    bool previewed = false;
                    ResourceInstallController::HeadlessInstallResult preview;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = instanceId;
                    request.kind = ResourceCatalog::Kind::Mod;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-installed");
                    request.title = QStringLiteral("Sodium");
                    check(installer->previewHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  preview = value;
                                  previewed = true;
                              },
                              &problem),
                          "T47.27 预览开得起来", problem);
                    check(pumpUntil([&] { return previewed; }, 20000), "T47.27 预览结果回来了");
                    check(!preview.ok &&
                              preview.errorCode == QStringLiteral("already_installed") &&
                              preview.installedFile == QStringLiteral("sodium-0.5.jar") &&
                              !preview.plan.has_value(),
                          "★ T47.27 同一个项目已经装了就回 already_installed，不出 plan",
                          preview.errorCode + QLatin1Char(' ') + preview.error);
                    check(preview.error ==
                              QStringLiteral("「Sodium」已安装（sodium-0.5.jar），未重复安装。"),
                          "★ T47.27 那句话里带着资源名与已装的文件名", preview.error);
                    check(headlessDirFiles(instanceId, QStringLiteral("mods")) ==
                              QStringList{QStringLiteral("sodium-0.5.jar")} &&
                              !api.requests.contains(
                                  QStringLiteral("/files/headless-installed.jar")),
                          "★ T47.27 被拒的那一版一个字节都没有下",
                          headlessDirFiles(instanceId, QStringLiteral("mods"))
                              .join(QLatin1Char(',')));
                    QDir(AppPaths::versionDir(instanceId)).removeRecursively();
                }
            }

            // ---- T47.28 活动修复事务（预览）：transaction_active，事务结束后照样能预览 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.28 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    const QString instanceId = QStringLiteral("t47h-txpreview");
                    seedHeadlessInstance(instanceId, QStringLiteral("1.20.1"), QStringLiteral("Fabric"));
                    const QByteArray body("headless-txpreview-bytes");
                    api.files.insert(QStringLiteral("/files/headless-txpreview.zip"), body);
                    api.versions.insert(
                        QStringLiteral("head-txpreview"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-txpreview-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("minecraft"),
                                                api.fileUrl(QStringLiteral("/files/headless-txpreview.zip")),
                                                QStringLiteral("headless-txpreview.zip"), body),
                        }).toJson(QJsonDocument::Compact));
                    const QString transactionId = seedActiveRepairTransaction(instanceId);
                    check(!transactionId.isEmpty(), "T47.28 前提：事务开起来了");

                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = instanceId;
                    request.kind = ResourceCatalog::Kind::ResourcePack;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-txpreview");
                    request.title = QStringLiteral("Headless Tx");
                    const auto previewOnce = [&](ResourceInstallController::HeadlessInstallResult *out) {
                        bool finished = false;
                        QString problem;
                        const bool started = installer->previewHeadless(
                            request,
                            [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                *out = value;
                                finished = true;
                            },
                            &problem);
                        return started && pumpUntil([&] { return finished; }, 20000);
                    };
                    ResourceInstallController::HeadlessInstallResult refused;
                    check(previewOnce(&refused), "T47.28 预览结果回来了");
                    check(!refused.ok &&
                              refused.errorCode == QStringLiteral("transaction_active") &&
                              !refused.plan.has_value() &&
                              refused.error.contains(QStringLiteral("mods.installFix")),
                          "★ T47.28 有活动修复事务时预览就回 transaction_active、不出 plan",
                          refused.errorCode + QLatin1Char(' ') + refused.error);

                    dropRepairTransaction(transactionId);
                    ResourceInstallController::HeadlessInstallResult allowed;
                    check(previewOnce(&allowed), "T47.28 事务结束后的预览结果回来了");
                    check(allowed.ok && allowed.plan.has_value(),
                          "★ T47.28 事务结束之后同一单能预览出来（拒的是事务，不是别的）",
                          allowed.errorCode + QLatin1Char(' ') + allowed.error);
                    QDir(AppPaths::versionDir(instanceId)).removeRecursively();
                }
            }

            // ---- T47.29 活动修复事务（开始下载）：plan 排队后再开事务，一个字节都不写 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                auto *queue = childOf<DownloadQueueController>(window);
                if (store != nullptr && queue != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.29 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    // 先把共享下载器占住（另一个实例的一单，慢慢下），要装的那一单才会真的
                    // 停在队列里 —— 这一节要的正是"排队之后再开事务"那一刻。
                    api.m_fileDelayMs = 3000;
                    const QString blockerInstance = QStringLiteral("t47h-txblocker");
                    const QString blockerProject = QStringLiteral("head-txblocker");
                    const QString blockerFile = QStringLiteral("/files/headless-txblocker.zip");
                    const QByteArray blockerBytes("headless-txblocker-bytes");
                    seedHeadlessInstance(blockerInstance, QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    api.files.insert(blockerFile, blockerBytes);
                    api.versions.insert(
                        blockerProject,
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-txblocker-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("minecraft"),
                                                api.fileUrl(blockerFile),
                                                QStringLiteral("headless-txblocker.zip"),
                                                blockerBytes),
                        }).toJson(QJsonDocument::Compact));

                    const QString instanceId = QStringLiteral("t47h-txstart");
                    const QString project = QStringLiteral("head-txstart");
                    const QString filePath = QStringLiteral("/files/headless-txstart.jar");
                    const QByteArray body("headless-txstart-bytes");
                    seedHeadlessInstance(instanceId, QStringLiteral("1.20.1"), QStringLiteral("Fabric"));
                    recognizeHeadlessInstance(window, instanceId);
                    api.files.insert(filePath, body);
                    api.versions.insert(
                        project,
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-txstart-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                                api.fileUrl(filePath),
                                                QStringLiteral("headless-txstart.jar"), body),
                        }).toJson(QJsonDocument::Compact));

                    bool blockerFinished = false;
                    ResourceInstallController::HeadlessInstallResult blockerResult;
                    QString blockerProblem;
                    ResourceInstallController::HeadlessInstallRequest blockerRequest;
                    blockerRequest.instanceId = blockerInstance;
                    blockerRequest.kind = ResourceCatalog::Kind::ResourcePack;
                    blockerRequest.source = ResourceCatalog::Source::Modrinth;
                    blockerRequest.projectId = blockerProject;
                    check(installer->installHeadless(
                              blockerRequest,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  blockerResult = value;
                                  blockerFinished = true;
                              },
                              &blockerProblem),
                          "T47.29 占住下载器的那一单开得起来", blockerProblem);
                    check(pumpUntil([&] { return api.requests.contains(blockerFile); }, 10000),
                          "T47.29 下载器被占住了");

                    bool previewed = false;
                    ResourceInstallController::HeadlessInstallResult preview;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = instanceId;
                    request.kind = ResourceCatalog::Kind::Mod;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = project;
                    request.title = QStringLiteral("Headless Tx Start");
                    check(installer->previewHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  preview = value;
                                  previewed = true;
                              },
                              &problem),
                          "T47.29 预览开得起来", problem);
                    check(pumpUntil([&] { return previewed; }, 20000), "T47.29 预览结果回来了");
                    check(preview.ok && preview.plan.has_value(), "T47.29 预览交回 plan",
                          preview.errorCode + QLatin1Char(' ') + preview.error);
                    if (preview.plan.has_value()) {
                        bool installed = false;
                        ResourceInstallController::HeadlessInstallResult refused;
                        QString installProblem;
                        check(installer->installHeadlessPlanned(
                                  *preview.plan,
                                  [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                      refused = value;
                                      installed = true;
                                  },
                                  &installProblem),
                              "T47.29 按 plan 下载排进队列", installProblem);
                        QApplication::processEvents();
                        check(!installed, "T47.29 plan 在队列里排着（下载器被占着）");
                        // 排队期间玩家让智能体开了修复事务。
                        const QString transactionId = seedActiveRepairTransaction(instanceId);
                        check(!transactionId.isEmpty(), "T47.29 前提：事务开起来了");
                        check(pumpUntil([&] { return blockerFinished; }, 30000),
                              "T47.29 占着下载器的那一单下完了");
                        check(blockerResult.ok, "T47.29 占着下载器的那一单装成功了",
                              blockerResult.error + QLatin1Char(' ') + blockerResult.errorCode);
                        check(pumpUntil([&] { return installed; }, 30000),
                              "T47.29 排队的那一单有结果了");
                        check(!refused.ok &&
                                  refused.errorCode == QStringLiteral("transaction_active") &&
                                  refused.error ==
                                      QStringLiteral("此实例已开始修复，安装未进行。"),
                              "★ T47.29 开始下载时复查活动事务，拒绝并说清原因",
                              refused.errorCode + QLatin1Char(' ') + refused.error);
                        check(headlessDirFiles(instanceId, QStringLiteral("mods")).isEmpty() &&
                                  !api.requests.contains(filePath),
                              "★ T47.29 盘上没有留下任何新文件、也没发起下载",
                              headlessDirFiles(instanceId, QStringLiteral("mods"))
                                  .join(QLatin1Char(',')));
                        dropRepairTransaction(transactionId);
                    }
                    QDir(AppPaths::versionDir(instanceId)).removeRecursively();
                    QDir(AppPaths::versionDir(blockerInstance)).removeRecursively();
                }
            }

            // ---- T47.30 实例正在安装 / 搬文件：预览回 instance_busy ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.30 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    const QString instanceId = QStringLiteral("t47h-busy");
                    seedHeadlessInstance(instanceId, QStringLiteral("1.20.1"), QStringLiteral("Fabric"));
                    const QByteArray body("headless-busy-bytes");
                    api.files.insert(QStringLiteral("/files/headless-busy.zip"), body);
                    api.versions.insert(
                        QStringLiteral("head-busy"),
                        QJsonDocument(QJsonArray{
                            headlessVersionJson(QStringLiteral("head-busy-release"),
                                                QStringLiteral("1.0"), QStringLiteral("release"),
                                                QStringLiteral("1.20.1"), QStringLiteral("minecraft"),
                                                api.fileUrl(QStringLiteral("/files/headless-busy.zip")),
                                                QStringLiteral("headless-busy.zip"), body),
                        }).toJson(QJsonDocument::Compact));
                    window.markFileOperationBusyForTest(instanceId);

                    bool previewed = false;
                    ResourceInstallController::HeadlessInstallResult preview;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = instanceId;
                    request.kind = ResourceCatalog::Kind::ResourcePack;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-busy");
                    request.title = QStringLiteral("Headless Busy");
                    check(installer->previewHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  preview = value;
                                  previewed = true;
                              },
                              &problem),
                          "T47.30 预览开得起来", problem);
                    check(pumpUntil([&] { return previewed; }, 20000), "T47.30 预览结果回来了");
                    check(!preview.ok && preview.errorCode == QStringLiteral("instance_busy") &&
                              !preview.plan.has_value(),
                          "★ T47.30 实例正被别的操作占着就回 instance_busy",
                          preview.errorCode + QLatin1Char(' ') + preview.error);
                    check(api.requests.isEmpty(), "★ T47.30 被占用时连版本列表都不问",
                          api.requests.join(QLatin1Char(' ')));

                    window.releaseFileOperationBusyForTest(instanceId);
                    bool allowedFinished = false;
                    ResourceInstallController::HeadlessInstallResult allowed;
                    check(installer->previewHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  allowed = value;
                                  allowedFinished = true;
                              },
                              &problem),
                          "T47.30 占用解除后预览开得起来", problem);
                    check(pumpUntil([&] { return allowedFinished; }, 20000),
                          "T47.30 占用解除后的结果回来了");
                    check(allowed.ok && allowed.plan.has_value(),
                          "★ T47.30 占用解除之后同一单就能预览（拒的是占用，不是别的）",
                          allowed.errorCode + QLatin1Char(' ') + allowed.error);
                    QDir(AppPaths::versionDir(instanceId)).removeRecursively();
                }
            }

            // ---- T47.31 同项目已装（身份缓存是空的）：现场反查认出来了 → already_installed ----
            //
            // 这一条钉的是 R1：玩家从没打开过这个实例的模组页时身份缓存是空的。以前这一道
            // 闸这时候看不见任何已装模组，智能体会装上同一个模组的第二个版本。
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.31 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    // 反查那两条的地址走设置（产品那一份），让它指到同一台假接口上。
                    ScopedLookupBase lookupBase(window, api.base());
                    const QString instanceId = QStringLiteral("t47h-lookup");
                    seedHeadlessInstance(instanceId, QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    recognizeHeadlessInstance(window, instanceId);
                    const QString jarName = QStringLiteral("sodium-0.5.jar");
                    const QByteArray jarBytes("headless-lookup-installed-jar-bytes");
                    const QString modsDir =
                        QDir(AppPaths::versionDir(instanceId)).filePath(QStringLiteral("mods"));
                    QDir().mkpath(modsDir);
                    writeFileAt(QDir(modsDir).filePath(jarName), jarBytes);
                    // 反查那一发认得出来：这个 jar 的 sha1 属于 head-lookup 那个项目。
                    api.lookupProjectsBySha1.insert(headlessSha1(jarBytes),
                                                    QStringLiteral("head-lookup"));
                    const QByteArray body("headless-lookup-new-bytes");
                    api.files.insert(QStringLiteral("/files/headless-lookup.jar"), body);
                    api.versions.insert(
                        QStringLiteral("head-lookup"),
                        QJsonDocument(QJsonArray{headlessVersionJson(
                                          QStringLiteral("head-lookup-release"),
                                          QStringLiteral("2.0"), QStringLiteral("release"),
                                          QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                          api.fileUrl(QStringLiteral("/files/headless-lookup.jar")),
                                          QStringLiteral("headless-lookup.jar"), body)})
                            .toJson(QJsonDocument::Compact));

                    bool previewed = false;
                    ResourceInstallController::HeadlessInstallResult preview;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = instanceId;
                    request.kind = ResourceCatalog::Kind::Mod;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-lookup");
                    request.title = QStringLiteral("Sodium");
                    check(installer->previewHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  preview = value;
                                  previewed = true;
                              },
                              &problem),
                          "T47.31 预览开得起来", problem);
                    check(pumpUntil([&] { return previewed; }, 30000),
                          "T47.31 结果回来了（含后台那一次反查）");
                    check(api.requests.contains(QStringLiteral("/version_files")),
                          "★ T47.31 缓存空时真的发了一发身份反查",
                          api.requests.join(QLatin1Char(' ')));
                    check(!preview.ok &&
                              preview.errorCode == QStringLiteral("already_installed") &&
                              preview.installedFile == jarName && !preview.plan.has_value() &&
                              preview.error ==
                                  QStringLiteral("「Sodium」已安装（sodium-0.5.jar），未重复安装。"),
                          "★ T47.31 反查认出来之后就回 already_installed（带文件名）",
                          preview.errorCode + QLatin1Char(' ') + preview.error);
                    check(headlessDirFiles(instanceId, QStringLiteral("mods")) ==
                              QStringList{jarName} &&
                              !api.requests.contains(QStringLiteral("/files/headless-lookup.jar")),
                          "★ T47.31 被拒的那一版一个字节都没有下",
                          headlessDirFiles(instanceId, QStringLiteral("mods"))
                              .join(QLatin1Char(',')));
                    QDir(AppPaths::versionDir(instanceId)).removeRecursively();
                }
            }

            // ---- T47.32 同项目已装（缓存空 + 反查失败）：照旧出 plan，宁可不拦也不猜 ----
            {
                auto *store = window.findChild<ResourceStore *>();
                if (store != nullptr) {
                    HeadlessInstallApi api;
                    check(api.start(), "T47.32 前提：本机接口起来了");
                    store->setModrinthApiBaseOverride(api.base());
                    ScopedLookupBase lookupBase(window, api.base());
                    const QString instanceId = QStringLiteral("t47h-lookupfail");
                    seedHeadlessInstance(instanceId, QStringLiteral("1.20.1"),
                                         QStringLiteral("Fabric"));
                    recognizeHeadlessInstance(window, instanceId);
                    const QByteArray jarBytes("headless-lookupfail-installed-jar-bytes");
                    const QString modsDir =
                        QDir(AppPaths::versionDir(instanceId)).filePath(QStringLiteral("mods"));
                    QDir().mkpath(modsDir);
                    writeFileAt(QDir(modsDir).filePath(QStringLiteral("sodium-0.5.jar")), jarBytes);
                    api.lookupProjectsBySha1.insert(headlessSha1(jarBytes),
                                                    QStringLiteral("head-lookupfail"));
                    // 反查那一发挂掉（断网 / 接口报错是同一档）。
                    api.setLookupFails(true);
                    const QByteArray body("headless-lookupfail-new-bytes");
                    api.files.insert(QStringLiteral("/files/headless-lookupfail.jar"), body);
                    api.versions.insert(
                        QStringLiteral("head-lookupfail"),
                        QJsonDocument(QJsonArray{headlessVersionJson(
                                          QStringLiteral("head-lookupfail-release"),
                                          QStringLiteral("2.0"), QStringLiteral("release"),
                                          QStringLiteral("1.20.1"), QStringLiteral("fabric"),
                                          api.fileUrl(QStringLiteral("/files/headless-lookupfail.jar")),
                                          QStringLiteral("headless-lookupfail.jar"), body)})
                            .toJson(QJsonDocument::Compact));

                    bool previewed = false;
                    ResourceInstallController::HeadlessInstallResult preview;
                    QString problem;
                    ResourceInstallController::HeadlessInstallRequest request;
                    request.instanceId = instanceId;
                    request.kind = ResourceCatalog::Kind::Mod;
                    request.source = ResourceCatalog::Source::Modrinth;
                    request.projectId = QStringLiteral("head-lookupfail");
                    request.title = QStringLiteral("Sodium");
                    check(installer->previewHeadless(
                              request,
                              [&](const ResourceInstallController::HeadlessInstallResult &value) {
                                  preview = value;
                                  previewed = true;
                              },
                              &problem),
                          "T47.32 预览开得起来", problem);
                    check(pumpUntil([&] { return previewed; }, 30000),
                          "T47.32 结果回来了");
                    check(api.requests.contains(QStringLiteral("/version_files")) &&
                              preview.ok && preview.plan.has_value(),
                          "★ T47.32 反查失败时照旧出 plan（不拦）",
                          preview.errorCode + QLatin1Char(' ') + preview.error);
                    if (preview.plan.has_value()) {
                        check(preview.plan->mainFile.filename ==
                                  QStringLiteral("headless-lookupfail.jar"),
                              "★ T47.32 出的 plan 就是要装的那一版",
                              preview.plan->mainFile.filename);
                    }
                    QDir(AppPaths::versionDir(instanceId)).removeRecursively();
                }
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
