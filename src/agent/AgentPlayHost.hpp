/**
 * @file AgentPlayHost.hpp
 * @brief 「启动游戏」模式的宿主接口：列实例、启动、查版本与整合包、确认一次后安装。
 *
 * 写法照 `AgentLaunchHost`：核心层的 `AgentPlayToolEngine` 只认这张纯虚表，`verify_agent`
 * 用假宿主逐格验；实现放在 `src/controllers/AgentPlayHostImpl`（B6）。
 *
 * 两条硬约定（方案 §5.2）：
 * - 模型可以传 `instanceId`，宿主**每次都对照当前游戏目录的已安装实例现查**，不把它当路径；
 * - 下载地址不进模型：`AgentPlayVersionEntry` 里没有 url 字段，完整的 `VersionEntry`
 *   由宿主按 `(source, projectId, versionId)` 存在自己的会话缓存里。
 *
 * 异步方法一律先返回 bool（能否开始）+ 同步失败原因，结果走回调；不跑嵌套事件循环。
 */

#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <functional>

/// `play.instances` 的一行：只有名字与版本信息，没有路径。
struct AgentPlayInstanceRow {
    QString instanceId;
    QString name;
    QString minecraftVersion;
    QString loaderType;  ///< fabric / forge / neoforge / quilt；空 = 原版或认不出
    QString loaderVersion;
    bool favorite = false;
    int recentRank = 0;  ///< 最近启动的排名，0 = 不在最近列表里
};

/// `play.gameVersions` 的一条：id 与分类（release / snapshot / …），不带 json 地址。
struct AgentPlayGameVersion {
    QString id;
    QString type;
};

/// `play.searchModpacks` 的一条。不含 URL。
struct AgentPlayHit {
    QString source;  ///< modrinth / curseforge
    QString projectId;
    QString title;
    QString summary;
    qint64 downloads = 0;
    QStringList gameVersions;
    QStringList loaders;
};

/// `play.modpackVersions` 的一条。不含下载地址。
struct AgentPlayVersionEntry {
    QString versionId;
    QString name;
    QString versionNumber;
    QStringList gameVersions;
    QStringList loaders;
    qint64 fileSize = -1;  ///< 主文件字节数；-1 = 不知道
    QString published;     ///< ISO 8601 日期串；空 = 不知道
};

class AgentPlayHost {
public:
    virtual ~AgentPlayHost() = default;

    // play.instances —— B6 用 `AgentLauncherHost::instanceList()`（即 `InstanceFacts` 投影），
    // favorite / recentRank 取自 `currentFolderInstancePickerRows`。
    virtual bool instances(QList<AgentPlayInstanceRow> *items, QString *problem) = 0;

    using LaunchCompletion = std::function<void(bool started, const QString &failReason)>;
    // play.launch —— B6 用 `MainWindow::launchInstance(id)`（方案 §3.3），`QTimer::singleShot`
    // 排到下一轮；启动前先做 §3.5 的登录判断。
    virtual bool launch(const QString &instanceId, const LaunchCompletion &done,
                        QString *problem) = 0;

    using GameVersionsCompletion =
        std::function<void(const QList<AgentPlayGameVersion> &versions)>;
    // play.gameVersions —— B6 用 `VersionManager::availableVersions()`（在线清单缓存）；
    // 没取到时触发一次拉取，类型筛选按 `VersionCategory::channelFor()`。
    virtual bool gameVersions(const QString &query, const QString &type,
                              const GameVersionsCompletion &done, QString *problem) = 0;

    /// `error` 为空 = 查到了（`versions` 可以是空表：这个游戏版本确实没有）；非空 = 没查到，
    /// 此时 `versions` 无意义。引擎按失败回模型，别让模型把「没查到」读成「一个都没有」。
    using LoaderVersionsCompletion =
        std::function<void(const QStringList &versions, const QList<bool> &stable,
                           const QString &error)>;
    // play.loaderVersions —— B6 用 `AgentLauncherHost::loaderVersions("", loader, mc, …)`，
    // 与 `loader.listVersions` 同一份列表；空 `instanceId` 不被接受时补一个不带实例的重载。
    virtual bool loaderVersions(const QString &minecraftVersion, const QString &loader,
                                const LoaderVersionsCompletion &done, QString *problem) = 0;

    using HitsCompletion = std::function<void(const QList<AgentPlayHit> &hits)>;
    // play.searchModpacks —— B6 用 `ResourceStore::search(key, Kind::Modpack, source, …)`，
    // 排序沿用 #186。
    virtual bool searchModpacks(const QString &query, const QString &minecraftVersion,
                                const QString &loader, const QString &source, int limit,
                                const HitsCompletion &done, QString *problem) = 0;

    using VersionListCompletion = std::function<void(const QList<AgentPlayVersionEntry> &versions)>;
    // play.modpackVersions —— B6 用 `ResourceStore::fetchVersions(...)`；完整的 `VersionEntry`
    // （含下载地址）留在宿主的会话缓存里，按 `(source, projectId, versionId)` 存。
    virtual bool modpackVersions(const QString &source, const QString &projectId,
                                 const QString &minecraftVersion, const VersionListCompletion &done,
                                 QString *problem) = 0;

    using InstallCompletion = std::function<void(const QJsonObject &result)>;
    // play.install —— 批准后 B6 用 `InstallPageController::enqueueInstall()`（原版/加载器）或
    // `ResourceInstallController::installModpackConfirmed()`（整合包），再把
    // `(taskId, instanceName)` 交给 `PlayAfterInstall`。
    // 回调交回 `{queued, taskId, instanceName, waiting}`。
    virtual bool install(const QJsonObject &args, const InstallCompletion &done, QString *problem) = 0;

    using InstallValidationCompletion =
        std::function<void(bool ok, const QJsonObject &rows)>;
    // play.install 审批前的校验 —— B6 用 `InstanceFiles::validateDirName()`、
    // `DownloadQueueController::reservationProblem()`、在线清单 / `play.loaderVersions` 的结果，
    // 以及自己的整合包版本缓存。
    //
    // 结果一律走 `done`（宿主排到下一轮再回，别在 `invoke()` 的栈里回调）：装 Fabric 时
    // 要先查一次 Fabric API 的版本列表，那一发是网络的。不合格时 `ok` 为假、`rows` 写
    // `{error, suggestedName?}`；合格时 `ok` 为真、`rows` 写审批卡要显示的行
    // （`instanceName` / `gameVersion` / `loader` / `fabricApi` / `modpack` / `source` /
    // `downloadSize`，没有的行不写）。
    // 返回假 = 连校验都开不了（`problem` 写一句给模型的原因）。
    virtual bool validateInstall(const QJsonObject &args, const InstallValidationCompletion &done,
                                 QString *problem) = 0;
};
