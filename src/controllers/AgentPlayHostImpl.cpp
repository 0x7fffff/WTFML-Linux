/**
 * @file AgentPlayHostImpl.cpp
 * @brief 「启动游戏」的工具接到启动器现成流程上（见 .hpp）。
 */

#include "AgentPlayHostImpl.hpp"

#include "ActivityCenterController.hpp"
#include "AgentLauncherHostImpl.hpp"
#include "DownloadQueueController.hpp"
#include "InstallPageController.hpp"
#include "PlayAfterInstall.hpp"
#include "ResourceInstallController.hpp"

#include "auth/AuthManager.hpp"

#include "MainWindow.hpp"

#include "download/DownloadManager.hpp"
#include "download/ResourceStore.hpp"
#include "download/VersionCategory.hpp"
#include "launcher/LauncherManager.hpp"
#include "manage/InstanceFiles.hpp"
#include "tasks/TaskManager.hpp"
#include "util/AppPaths.hpp"

#include <QComboBox>
#include <QCoreApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonValue>
#include <QTimer>
#include <QUuid>

#include <memory>

namespace {

// 来源的键与那一行字都在 `ResourceCatalog` 里（`sourceKey` / `sourceFromKey` /
// `sourceLabel`），这一层不另写一份。
QString sourceKeyOf(ResourceCatalog::Source source) { return ResourceCatalog::sourceKey(source); }
QString sourceTitle(ResourceCatalog::Source source) { return ResourceCatalog::sourceLabel(source); }

bool loaderKindOf(const QString &type, VersionManager::LoaderKind *out) {
    const QString key = type.trimmed().toLower();
    if (key == QLatin1String("fabric")) {
        *out = VersionManager::LoaderKind::Fabric;
        return true;
    }
    if (key == QLatin1String("forge")) {
        *out = VersionManager::LoaderKind::Forge;
        return true;
    }
    if (key == QLatin1String("neoforge")) {
        *out = VersionManager::LoaderKind::NeoForge;
        return true;
    }
    if (key == QLatin1String("quilt")) {
        *out = VersionManager::LoaderKind::Quilt;
        return true;
    }
    return false;
}

/// 整合包那一版的缓存钥匙：`(source, projectId, versionId)` 三样一起认（方案 §5.3）。
QString modpackKey(const QString &source, const QString &projectId, const QString &versionId) {
    return source + QLatin1Char('|') + projectId + QLatin1Char('|') + versionId;
}

QString loaderKey(const QString &minecraftVersion, const QString &loader) {
    return minecraftVersion.trimmed().toLower() + QLatin1Char('|') + loader.trimmed().toLower();
}

/// 审批卡上那一行「下载大小」；不知道就不写这一行（方案 §6.2）。
QString sizeText(qint64 bytes) {
    if (bytes <= 0) return QString();
    if (bytes >= 1024 * 1024) {
        return QStringLiteral("%1 MB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
    }
    return QStringLiteral("%1 KB").arg(double(bytes) / 1024.0, 0, 'f', 0);
}

QString modpackSizeText(const ResourceCatalog::VersionEntry &version) {
    const ResourceCatalog::FileEntry *file = version.primaryFile();
    return file == nullptr ? QString() : sizeText(file->size);
}

/// 重名时给模型一个能直接问用户的候选名（方案 P11：不弹「校验并修复」）。
QString suggestedNameFor(const QString &name) {
    for (int i = 2; i <= 99; ++i) {
        const QString candidate = name + QString::number(i);
        if (!InstanceFiles::validateDirName(candidate).isEmpty()) continue;
        if (InstanceFiles::isUnfinishedImport(candidate)) continue;
        if (InstanceFiles::isUnfinishedNamedInstall(candidate)) continue;
        if (QFile::exists(AppPaths::versionJsonPath(candidate))) continue;
        return candidate;
    }
    return QString();
}

bool isLoaderChannel(const QString &version) {
    return version == QLatin1String("latest") || version == QLatin1String("stable");
}

}  // namespace

AgentPlayHostImpl::AgentPlayHostImpl(MainWindow *owner) : m_owner(owner) {}

bool AgentPlayHostImpl::instances(QList<AgentPlayInstanceRow> *items, QString *problem) {
    if (items != nullptr) items->clear();
    if (m_owner == nullptr || m_owner->m_agentLauncherHost == nullptr) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentPlayHostImpl", "启动器还没接好，读不到实例清单。");
        }
        return false;
    }
    QList<AgentDiagnosticProjection::InstanceFacts> facts;
    QString why;
    if (!m_owner->m_agentLauncherHost->instanceList(&facts, &why)) {
        if (problem != nullptr) {
            *problem = why.isEmpty()
                           ? QCoreApplication::translate("AgentPlayHostImpl", "读不到实例清单。")
                           : why;
        }
        return false;
    }
    // 收藏与「最近启动」的排名只有主页那份挑实例的清单里有（和弹层同一个口径）。这里的
    // recentRank 用 1 起算（1 = 最近一次），0 = 没进最近列表。
    QComboBox *combo = m_owner->m_ui->getInstalledVersionCombo();
    const QString currentId = combo != nullptr ? combo->currentData().toString() : QString();
    struct Extra {
        bool favorite = false;
        int recentRank = 0;
    };
    QHash<QString, Extra> extras;
    for (const MainWindowUI::HomePickerInstance &row :
         m_owner->currentFolderInstancePickerRows(currentId)) {
        extras.insert(row.id, Extra{row.favorite, row.recentRank >= 0 ? row.recentRank + 1 : 0});
    }
    for (const AgentDiagnosticProjection::InstanceFacts &fact : facts) {
        AgentPlayInstanceRow row;
        row.instanceId = fact.instanceId;
        row.name = fact.instanceName.isEmpty() ? fact.instanceId : fact.instanceName;
        row.minecraftVersion = fact.minecraftVersion;
        row.loaderType = fact.loaderName.trimmed().toLower();
        row.loaderVersion = fact.loaderVersion;
        const Extra extra = extras.value(fact.instanceId);
        row.favorite = extra.favorite;
        row.recentRank = extra.recentRank;
        if (items != nullptr) items->append(row);
    }
    return true;
}

bool AgentPlayHostImpl::instanceAvailable(const QString &instanceId, QString *problem) const {
    const auto unavailable = [problem](const QString &why) {
        if (problem != nullptr) *problem = why;
        return false;
    };
    if (m_owner == nullptr || m_owner->m_versionManager == nullptr) {
        return unavailable(
            QCoreApplication::translate("AgentPlayHostImpl", "启动器还没接好，不能启动实例。"));
    }
    const QString id = instanceId.trimmed();
    if (id.isEmpty() || id != instanceId) {
        return unavailable(QCoreApplication::translate("AgentPlayHostImpl", "缺 instanceId。"));
    }
    // 现查：已安装清单是这个目录里真有一份能启动的实例的唯一判据（不认模型给的路径）。
    if (!m_owner->m_versionManager->installedVersions().contains(id)) {
        return unavailable(QCoreApplication::translate("AgentPlayHostImpl",
                                                        "当前游戏目录里没有实例「%1」。")
                               .arg(id));
    }
    if (m_owner->installingVersionIds().contains(id)) {
        return unavailable(QCoreApplication::translate(
                               "AgentPlayHostImpl", "「%1」正在安装、导入或搬运文件，现在不能操作。")
                               .arg(id));
    }
    if (InstanceFiles::isUnfinishedImport(id)) {
        return unavailable(QCoreApplication::translate(
                               "AgentPlayHostImpl", "「%1」的整合包还没导入完成。")
                               .arg(id));
    }
    return true;
}

bool AgentPlayHostImpl::launch(const QString &instanceId, const LaunchCompletion &done,
                               QString *problem) {
    if (!instanceAvailable(instanceId, problem)) return false;
    if (m_owner->m_launcherManager == nullptr || m_owner->m_authManager == nullptr) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentPlayHostImpl", "启动器还没接好，不能启动实例。");
        }
        return false;
    }
    // §3.5：没有可用账号时先走 HUD 那张登录卡（B3 的接法），登录成功后那边接着启动这个实例。
    if (!m_owner->offlineIdentity() && !m_owner->m_authManager->loggedIn()) {
        m_owner->launchFromHud(instanceId);
        QTimer::singleShot(0, m_owner, [done] {
            if (done) {
                done(false, QCoreApplication::translate(
                                "AgentPlayHostImpl",
                                "还没有可用的登录账号，已在 HUD 里打开登录；登录成功后会自动启动。"));
            }
        });
        return true;
    }
    // 排到下一轮再启动：`onStartButtonClicked()` 是同步路径（会转嵌套事件循环、可能等几分钟），
    // 不能在工具调用的栈里直接进（方案 §11 第二条）。
    QTimer::singleShot(0, m_owner, [this, instanceId, done] {
        if (m_owner == nullptr) return;
        m_owner->launchInstance(instanceId);
        bool started = false;
        for (const LauncherManager::GameSession &session : m_owner->m_launcherManager->runningGames()) {
            if (session.versionId == instanceId) {
                started = true;
                break;
            }
        }
        if (started) {
            if (done) done(true, QString());
            return;
        }
        // 早退的原因在任务中心那一项上（界面上显示的也是它），这里照抄一句。
        QString failReason;
        Tasks::TaskManager *tasks =
            m_owner->m_activityCenter != nullptr ? m_owner->m_activityCenter->tasks() : nullptr;
        if (tasks != nullptr) {
            for (const Tasks::TaskSnapshot &task : tasks->finished()) {
                if (task.kind != Tasks::TaskKind::Launch || task.targetId != instanceId) continue;
                failReason = task.errorSummary;
                break;
            }
        }
        if (failReason.isEmpty()) {
            failReason = QCoreApplication::translate("AgentPlayHostImpl",
                                                     "启动没有完成，原因见任务中心。");
        }
        if (done) done(false, failReason);
    });
    return true;
}

QList<AgentPlayGameVersion> AgentPlayHostImpl::gameVersionList(const QString &filter,
                                                               const QString &query) const {
    QList<AgentPlayGameVersion> out;
    if (m_owner == nullptr || m_owner->m_versionManager == nullptr ||
        m_owner->m_versionManager->downloads() == nullptr) {
        return out;
    }
    const bool releaseOnly = filter == QLatin1String("release");
    const bool snapshotOnly = filter == QLatin1String("snapshot");
    for (const MinecraftVersion &version :
         m_owner->m_versionManager->downloads()->getAvailableVersions()) {
        if (releaseOnly || snapshotOnly) {
            // 判据只有一处（含愚人节版那张名单），别按 type 自己拼。
            const VersionCategory::Channel channel =
                VersionCategory::channelFor(version.id, version.type);
            if (releaseOnly && channel != VersionCategory::Channel::Release) continue;
            if (snapshotOnly && channel != VersionCategory::Channel::Snapshot) continue;
        }
        if (!query.isEmpty() && !version.id.contains(query, Qt::CaseInsensitive)) continue;
        out.append(AgentPlayGameVersion{version.id, version.type});
    }
    return out;
}

bool AgentPlayHostImpl::gameVersions(const QString &query, const QString &type,
                                     const GameVersionsCompletion &done, QString *problem) {
    if (m_owner == nullptr || m_owner->m_versionManager == nullptr) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentPlayHostImpl", "版本管理还没接好。");
        }
        return false;
    }
    const QString filter = type.trimmed().isEmpty() ? QStringLiteral("release") : type.trimmed();
    const QString needle = query.trimmed();
    if (!m_owner->m_versionManager->availableVersions().isEmpty()) {
        QTimer::singleShot(0, m_owner, [this, filter, needle, done] {
            if (done) done(gameVersionList(filter, needle));
        });
        return true;
    }
    // 清单还没拉过：触发一次，回来再答（这一发在引擎那边一直是 Pending）。
    auto answered = std::make_shared<bool>(false);
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = QObject::connect(m_owner->m_versionManager, &VersionManager::versionsFetched,
                                   m_owner,
                                   [this, filter, needle, done, answered, connection](const QStringList &) {
                                       if (*answered) return;
                                       *answered = true;
                                       QObject::disconnect(*connection);
                                       if (done) done(gameVersionList(filter, needle));
                                   });
    m_owner->m_versionManager->fetchAvailableVersions();
    return true;
}

bool AgentPlayHostImpl::loaderVersions(const QString &minecraftVersion, const QString &loader,
                                       const LoaderVersionsCompletion &done, QString *problem) {
    if (m_owner == nullptr || m_owner->m_versionManager == nullptr) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentPlayHostImpl", "版本管理还没接好。");
        }
        return false;
    }
    const QString game = minecraftVersion.trimmed();
    VersionManager::LoaderKind kind = VersionManager::LoaderKind::Fabric;
    if (game.isEmpty() || !loaderKindOf(loader, &kind)) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentPlayHostImpl",
                                                    "缺 minecraftVersion 或认不出加载器。");
        }
        return false;
    }
    // 走 `VersionManager` 的异步一回一答（`AgentLauncherHost::loaderVersions` 会开嵌套事件循环，
    // 这一层不许 —— 方案 §5.1）。
    const QString cacheKey = loaderKey(game, loader);
    auto answered = std::make_shared<bool>(false);
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = QObject::connect(
        m_owner->m_versionManager, &VersionManager::loaderVersionsFetched, m_owner,
        [this, done, game, kind, cacheKey, answered, connection](
            const QString &gameVersion, VersionManager::LoaderKind fetched, bool success,
            const LoaderMeta::LoaderVersionList &list, const QString &) {
            if (*answered || fetched != kind || gameVersion != game) return;
            *answered = true;
            QObject::disconnect(*connection);
            QStringList versions;
            QList<bool> stable;
            if (success) {
                for (const LoaderMeta::LoaderVersionEntry &entry : list) {
                    versions.append(entry.version);
                    stable.append(entry.stable);
                }
                m_loaderVersionsCache.insert(cacheKey, versions);
            }
            if (done) done(versions, stable);
        });
    m_owner->m_versionManager->requestLoaderVersions(game, kind);
    return true;
}

bool AgentPlayHostImpl::searchModpacks(const QString &query, const QString &minecraftVersion,
                                       const QString &loader, const QString &source, int limit,
                                       const HitsCompletion &done, QString *problem) {
    ResourceCatalog::Source src = ResourceCatalog::Source::Modrinth;
    if (!ResourceCatalog::sourceFromKey(source, &src)) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentPlayHostImpl", "认不出来源「%1」。")
                           .arg(source);
        }
        return false;
    }
    if (m_owner == nullptr || m_owner->m_resourceStore == nullptr) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentPlayHostImpl", "资源搜索还没接好。");
        }
        return false;
    }
    // 钥匙自己起：`ResourceCatalog::searchRequestKey()` 那把是下载页的，撞上会互相取消。
    const QString requestKey =
        QStringLiteral("play-modpack-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = QObject::connect(
        m_owner->m_resourceStore, &ResourceStore::searchFinished, m_owner,
        [this, done, requestKey, limit, connection](const QString &key,
                                                    const ResourceCatalog::SearchResult &result) {
            if (key != requestKey) return;
            QObject::disconnect(*connection);
            QList<AgentPlayHit> hits;
            for (const ResourceCatalog::Hit &hit : result.hits) {
                if (hits.size() >= limit) break;
                AgentPlayHit row;
                row.source = sourceKeyOf(hit.source);
                row.projectId = hit.projectId;
                row.title = hit.title;
                row.summary = hit.description;
                row.downloads = hit.downloads;
                row.gameVersions = hit.gameVersions;
                row.loaders = hit.loaders();
                hits.append(row);
                m_modpackTitles.insert(row.source + QLatin1Char('|') + hit.projectId, hit.title);
            }
            if (done) done(hits);
        });
    m_owner->m_resourceStore->search(requestKey, ResourceCatalog::Kind::Modpack, src, query,
                                     minecraftVersion.trimmed(), loader);
    return true;
}

bool AgentPlayHostImpl::modpackVersions(const QString &source, const QString &projectId,
                                        const QString &minecraftVersion,
                                        const VersionListCompletion &done, QString *problem) {
    ResourceCatalog::Source src = ResourceCatalog::Source::Modrinth;
    const QString project = projectId.trimmed();
    if (!ResourceCatalog::sourceFromKey(source, &src) || project.isEmpty()) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentPlayHostImpl",
                                                    "缺 source 或 projectId。");
        }
        return false;
    }
    if (m_owner == nullptr || m_owner->m_resourceStore == nullptr) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentPlayHostImpl", "资源搜索还没接好。");
        }
        return false;
    }
    const QString requestKey =
        QStringLiteral("play-versions-%1").arg(QUuid::createUuid().toString(QUuid::WithoutBraces));
    const QString sourceKey = sourceKeyOf(src);
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = QObject::connect(
        m_owner->m_resourceStore, &ResourceStore::versionsFinished, m_owner,
        [this, done, requestKey, sourceKey, project, connection](
            const QString &key, const QList<ResourceCatalog::VersionEntry> &versions,
            const QString &) {
            if (key != requestKey) return;
            QObject::disconnect(*connection);
            QList<AgentPlayVersionEntry> out;
            for (const ResourceCatalog::VersionEntry &version : versions) {
                // 完整的 VersionEntry（带下载地址）只留在这一层（方案 §5.3）。
                m_modpackVersionsCache.insert(modpackKey(sourceKey, project, version.id), version);
                AgentPlayVersionEntry row;
                row.versionId = version.id;
                row.name = version.name;
                row.versionNumber = version.versionNumber;
                row.gameVersions = version.gameVersions;
                row.loaders = version.loaders;
                const ResourceCatalog::FileEntry *file = version.primaryFile();
                row.fileSize = file != nullptr ? file->size : -1;
                row.published = version.datePublished;
                out.append(row);
            }
            if (done) done(out);
        });
    m_owner->m_resourceStore->fetchVersions(requestKey, project, src, minecraftVersion.trimmed());
    return true;
}

bool AgentPlayHostImpl::planInstall(const QJsonObject &args, InstallPlan *plan,
                                    QJsonObject *rows) const {
    const auto fail = [rows](const QString &message) {
        if (rows != nullptr) rows->insert(QStringLiteral("error"), message);
        return false;
    };
    if (m_owner == nullptr || m_owner->m_versionManager == nullptr) {
        return fail(QCoreApplication::translate("AgentPlayHostImpl", "启动器还没接好。"));
    }
    plan->kind = args.value(QStringLiteral("kind")).toString();
    plan->name = args.value(QStringLiteral("instanceName")).toString().trimmed();
    plan->gameVersion = args.value(QStringLiteral("minecraftVersion")).toString().trimmed();
    if (rows != nullptr) rows->insert(QStringLiteral("instanceName"), plan->name);

    // ---- 名字：与安装页那条路同一份判据（`enqueueInstall()` 里也是这几道）----
    QString invalid = InstanceFiles::validateDirName(plan->name);
    if (invalid.isEmpty() && m_owner->m_downloadQueue != nullptr) {
        invalid = m_owner->m_downloadQueue->reservationProblem(plan->name);
    }
    if (!invalid.isEmpty()) return fail(invalid);
    const bool unfinishedNamed = InstanceFiles::isUnfinishedNamedInstall(plan->name);
    if (!unfinishedNamed && InstanceFiles::isUnfinishedImport(plan->name)) {
        return fail(QCoreApplication::translate(
                        "AgentPlayHostImpl",
                        "「%1」中有未完成的整合包导入记录，请更换名称，或重新导入原整合包。")
                        .arg(plan->name));
    }
    if (unfinishedNamed || QFile::exists(AppPaths::versionJsonPath(plan->name))) {
        // P11：不弹「校验并修复」，回错误并给一个候选名，由模型再问用户。
        const QString suggestion = suggestedNameFor(plan->name);
        if (rows != nullptr && !suggestion.isEmpty()) {
            rows->insert(QStringLiteral("suggestedName"), suggestion);
        }
        return fail(QCoreApplication::translate("AgentPlayHostImpl",
                                                 "实例「%1」已存在，请换一个名称。")
                        .arg(plan->name));
    }

    if (plan->kind == QLatin1String("modpack")) {
        const QJsonObject modpack = args.value(QStringLiteral("modpack")).toObject();
        const QString projectId = modpack.value(QStringLiteral("projectId")).toString().trimmed();
        const QString versionId = modpack.value(QStringLiteral("versionId")).toString().trimmed();
        if (!ResourceCatalog::sourceFromKey(modpack.value(QStringLiteral("source")).toString(),
                                             &plan->source) ||
            projectId.isEmpty() || versionId.isEmpty()) {
            return fail(QCoreApplication::translate(
                "AgentPlayHostImpl", "整合包参数不完整：需要 source、projectId 与 versionId。"));
        }
        const auto cached =
            m_modpackVersionsCache.constFind(modpackKey(sourceKeyOf(plan->source), projectId, versionId));
        if (cached == m_modpackVersionsCache.constEnd()) {
            // 下载地址不经过模型：不在缓存里就不装（方案 §5.3）。
            return fail(QCoreApplication::translate(
                "AgentPlayHostImpl",
                "这个整合包版本不在本次会话的缓存里：先查一次版本列表，再从里面挑。"));
        }
        plan->modpack = cached.value();
        plan->modpackTitle = m_modpackTitles.value(
            sourceKeyOf(plan->source) + QLatin1Char('|') + projectId, projectId);
        plan->downloadSize = modpackSizeText(plan->modpack);
        if (rows != nullptr) {
            if (!plan->gameVersion.isEmpty()) {
                rows->insert(QStringLiteral("gameVersion"), plan->gameVersion);
            } else if (!plan->modpack.gameVersions.isEmpty()) {
                rows->insert(QStringLiteral("gameVersion"), plan->modpack.gameVersions.constFirst());
            }
            if (!plan->modpack.loaders.isEmpty()) {
                rows->insert(QStringLiteral("loader"),
                             plan->modpack.loaders.join(QStringLiteral(" / ")));
            }
            const QString versionLabel = plan->modpack.versionNumber.isEmpty()
                                             ? plan->modpack.name
                                             : plan->modpack.versionNumber;
            rows->insert(QStringLiteral("modpack"),
                         QStringLiteral("%1 %2").arg(plan->modpackTitle, versionLabel).trimmed());
            rows->insert(QStringLiteral("source"), sourceTitle(plan->source));
            if (!plan->downloadSize.isEmpty()) {
                rows->insert(QStringLiteral("downloadSize"), plan->downloadSize);
            }
        }
        return true;
    }

    // ---- 原版 / 加载器：原版号必须在线清单认得出来（清单没拉过时按长相兜底）----
    if (plan->kind != QLatin1String("vanilla") && plan->kind != QLatin1String("loader")) {
        return fail(QCoreApplication::translate("AgentPlayHostImpl",
                                                 "kind 只能是 vanilla、loader 或 modpack。"));
    }
    if (plan->gameVersion.isEmpty()) {
        return fail(QCoreApplication::translate("AgentPlayHostImpl", "缺 minecraftVersion。"));
    }
    const QList<MinecraftVersion> known =
        m_owner->m_versionManager->downloads() != nullptr
            ? m_owner->m_versionManager->downloads()->getAvailableVersions()
            : QList<MinecraftVersion>();
    if (!VersionManager::isKnownGameVersion(plan->gameVersion, known)) {
        return fail(QCoreApplication::translate("AgentPlayHostImpl", "在线版本清单里没有「%1」。")
                        .arg(plan->gameVersion));
    }
    if (rows != nullptr) rows->insert(QStringLiteral("gameVersion"), plan->gameVersion);

    if (plan->kind == QLatin1String("loader")) {
        const QJsonObject loader = args.value(QStringLiteral("loader")).toObject();
        plan->loaderType = loader.value(QStringLiteral("type")).toString().trimmed().toLower();
        plan->loaderVersion = loader.value(QStringLiteral("version")).toString().trimmed();
        if (!loaderKindOf(plan->loaderType, &plan->loaderKind) || plan->loaderVersion.isEmpty()) {
            return fail(QCoreApplication::translate(
                "AgentPlayHostImpl", "加载器参数不完整：需要 type 与 version。"));
        }
        plan->withLoader = true;
        if (!isLoaderChannel(plan->loaderVersion)) {
            const QStringList knownVersions =
                m_loaderVersionsCache.value(loaderKey(plan->gameVersion, plan->loaderType));
            if (!knownVersions.contains(plan->loaderVersion)) {
                return fail(QCoreApplication::translate(
                                "AgentPlayHostImpl",
                                "「%1 %2」不在 %3 的加载器版本列表里：先查一次 play.loaderVersions。")
                                .arg(plan->loaderType, plan->loaderVersion, plan->gameVersion));
            }
        }
        if (rows != nullptr) {
            rows->insert(QStringLiteral("loader"),
                         QStringLiteral("%1 %2").arg(plan->loaderType, plan->loaderVersion));
        }
    }
    return true;
}

bool AgentPlayHostImpl::validateInstall(const QJsonObject &args, QJsonObject *out) {
    InstallPlan plan;
    QJsonObject rows;
    const bool ok = planInstall(args, &plan, &rows);
    if (out != nullptr) *out = rows;
    return ok;
}

void AgentPlayHostImpl::deliverLater(const InstallCompletion &done, const QJsonObject &result) {
    if (!done) return;
    QTimer::singleShot(0, m_owner, [done, result] {
        if (done) done(result);
    });
}

bool AgentPlayHostImpl::install(const QJsonObject &args, const InstallCompletion &done,
                                QString *problem) {
    // 批准之后再核一遍：从弹卡到点「安装并启动」之间可能有人建了同名实例。
    InstallPlan plan;
    QJsonObject rows;
    if (!planInstall(args, &plan, &rows)) {
        if (problem != nullptr) *problem = rows.value(QStringLiteral("error")).toString();
        return false;
    }
    if (plan.kind == QLatin1String("modpack")) {
        if (m_owner->m_resourceInstall == nullptr) {
            if (problem != nullptr) {
                *problem = QCoreApplication::translate("AgentPlayHostImpl", "整合包安装还没接好。");
            }
            return false;
        }
        QString why;
        const QString title = plan.modpackTitle.isEmpty() ? plan.modpack.name : plan.modpackTitle;
        const Tasks::TaskId taskId = m_owner->m_resourceInstall->installModpackConfirmed(
            title, plan.modpack, plan.name, QString(), &why);
        if (taskId == Tasks::invalidTaskId()) {
            if (problem != nullptr) *problem = why;
            return false;
        }
        if (m_afterInstall != nullptr) m_afterInstall->watch(taskId, plan.name);
        deliverLater(done, QJsonObject{{QStringLiteral("queued"), true},
                                       {QStringLiteral("taskId"), double(taskId)},
                                       {QStringLiteral("instanceName"), plan.name},
                                       {QStringLiteral("waiting"), false}});
        return true;
    }

    if (m_owner->m_installPage == nullptr) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentPlayHostImpl", "安装页还没接好。");
        }
        return false;
    }
    InstallPageController::InstallRequest request;
    request.name = plan.name;
    request.gameVersion = plan.gameVersion;
    if (plan.withLoader) {
        request.loaderIndex = VersionManager::loaderIndexForKind(plan.loaderKind);
        if (request.loaderIndex < 0) {
            if (problem != nullptr) {
                *problem = QCoreApplication::translate("AgentPlayHostImpl", "认不出加载器「%1」。")
                               .arg(plan.loaderType);
            }
            return false;
        }
        // 频道键（latest / stable）交给数据层按稳定档挑；具体版本号原样钉住。
        request.pinnedLoaderVersion = isLoaderChannel(plan.loaderVersion) ? QString()
                                                                         : plan.loaderVersion;
    }
    QString why;
    bool waiting = false;
    const Tasks::TaskId taskId =
        m_owner->m_installPage->enqueueInstall(request, &why, &waiting, nullptr);
    if (taskId == Tasks::invalidTaskId()) {
        if (problem != nullptr) *problem = why;
        return false;
    }
    if (m_afterInstall != nullptr) m_afterInstall->watch(taskId, plan.name);
    deliverLater(done, QJsonObject{{QStringLiteral("queued"), true},
                                   {QStringLiteral("taskId"), double(taskId)},
                                   {QStringLiteral("instanceName"), plan.name},
                                   {QStringLiteral("waiting"), waiting}});
    return true;
}
