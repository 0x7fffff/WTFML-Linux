/**
 * @file ResourceInstallHeadless.cpp
 * @brief `ResourceInstallController` 的无界面安装入口（#209 D1）。
 *
 * 界面那一趟要问落点、缺的前置要不要一起下、加载器对不上还装不装。这一条没有一处询问：
 * 落点就是调用方点名的实例，前置一律按目标实例解析。顺序是搜索（只在没给项目号时）→
 * 问主版本 → 按实例的游戏版本与加载器挑一版 → 问缺的必装前置 → 一起塞进共享下载器队列。
 * 每一发都带自己的消费方名字：`ResourceStore` 按钥匙去重，和界面那一趟撞上会让先发的
 * 那一发永远等不到回信。下载完按盘上的实际字节重算大小和 SHA-1，只记“下载前不存在”的
 * 那些文件（已有的同名文件是覆盖，撤销时删掉会把用户原来那份弄丢）。记录在
 * `<数据目录>/cache/resource-install-records/<id>.json`，id 跟着结果交回去。
 */

#include "controllers/ResourceInstallController.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QSaveFile>
#include <QUuid>
#include <algorithm>

#include "MainWindow.hpp"
#include "controllers/ActivityCenterController.hpp"
#include "controllers/DownloadQueueController.hpp"
#include "controllers/DownloadTaskLedgerController.hpp"
#include "download/ResourceStore.hpp"
#include "manage/InstanceFiles.hpp"
#include "tasks/TaskManager.hpp"
#include "util/AppPaths.hpp"

namespace {

QString foldedPath(const QString &path) {
    return QDir::cleanPath(path).toCaseFolded();
}

bool pathOccupied(const QString &path) {
    const QFileInfo info(path);
    return info.exists() || info.isSymLink() || info.isJunction();
}

/// 落盘之后重算一遍：记录里的大小 / SHA-1 是**盘上这一份**的，不是接口报的那一串。
bool hashInstalledFile(const QString &path, qint64 *size, QString *sha1) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return false;
    QCryptographicHash hash(QCryptographicHash::Sha1);
    qint64 total = 0;
    while (true) {
        const QByteArray chunk = file.read(1024 * 1024);
        if (chunk.isEmpty()) break;
        hash.addData(chunk);
        total += chunk.size();
    }
    if (size != nullptr) *size = total;
    if (sha1 != nullptr) *sha1 = QString::fromLatin1(hash.result().toHex());
    return true;
}

QString newInstallId() {
    return QStringLiteral("install-") +
           QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-HHmmss")) +
           QLatin1Char('-') + QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
}

ResourceInstallController::HeadlessInstallResult headlessFailure(
    const QString &code, const QString &message, const QString &projectId = {},
    const QString &title = {}) {
    ResourceInstallController::HeadlessInstallResult result;
    result.errorCode = code;
    result.error = message;
    result.projectId = projectId;
    result.title = title;
    return result;
}

}  // namespace

bool ResourceInstallController::writeHeadlessRecord(
    const HeadlessJob &job, const QList<HeadlessInstalledFile> &files, bool ok,
    const QString &error, QString *problem) {
    if (problem != nullptr) problem->clear();
    QDir().mkpath(AppPaths::resourceInstallRecordsDir());
    QJsonArray rows;
    for (const auto &file : files) {
        rows.append(QJsonObject{{QStringLiteral("path"), file.path},
                                {QStringLiteral("size"), static_cast<double>(file.size)},
                                {QStringLiteral("sha1"), file.sha1}});
    }
    QJsonObject record{
        {QStringLiteral("schema"), 1},
        {QStringLiteral("id"), job.installId},
        {QStringLiteral("createdAt"),
         QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {QStringLiteral("instanceId"), job.request.instanceId},
        {QStringLiteral("kind"), ResourceCatalog::kindKey(job.request.kind)},
        {QStringLiteral("source"), ResourceCatalog::sourceKey(job.request.source)},
        {QStringLiteral("projectId"), job.projectId},
        {QStringLiteral("versionId"), job.version.id},
        {QStringLiteral("versionNumber"), job.version.versionNumber},
        {QStringLiteral("title"), job.title},
        {QStringLiteral("ok"), ok},
        {QStringLiteral("files"), rows},
    };
    if (!error.isEmpty()) record.insert(QStringLiteral("error"), error);

    QSaveFile file(ResourceInstallController::installRecordPath(job.installId));
    if (!file.open(QIODevice::WriteOnly)) {
        if (problem != nullptr) *problem = file.errorString();
        return false;
    }
    file.write(QJsonDocument(record).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (problem != nullptr) *problem = file.errorString();
        return false;
    }
    return true;
}

ResourceInstallController::HeadlessJob *ResourceInstallController::headlessJob(quint64 id) {
    const auto it = m_headlessJobs.find(id);
    return it == m_headlessJobs.end() ? nullptr : &it.value();
}

QString ResourceInstallController::installRecordPath(const QString &installId) {
    if (installId.isEmpty()) return QString();
    return QDir(AppPaths::resourceInstallRecordsDir())
        .filePath(installId + QStringLiteral(".json"));
}

bool ResourceInstallController::installHeadless(HeadlessInstallRequest request,
                                                HeadlessCompletion done, QString *problem) {
    if (problem != nullptr) problem->clear();
    const auto reject = [problem](const QString &why) {
        if (problem != nullptr) *problem = why;
        return false;
    };
    if (!done) {
        return reject(MainWindow::tr("没有接收安装结果的回调。"));
    }
    request.instanceId = request.instanceId.trimmed();
    request.projectId = request.projectId.trimmed();
    request.query = request.query.trimmed();
    request.versionId = request.versionId.trimmed();
    request.title = request.title.trimmed();
    if (request.instanceId.isEmpty()) {
        return reject(MainWindow::tr("没有指定要装进哪个实例。"));
    }
    if (request.kind == ResourceCatalog::Kind::Modpack ||
        ResourceCatalog::folderForKind(request.kind).isEmpty()) {
        return reject(MainWindow::tr("整合包走它自己的安装入口。"));
    }
    if (request.projectId.isEmpty() && request.query.isEmpty()) {
        return reject(MainWindow::tr("至少要给一个项目号或搜索词。"));
    }
    if (!QDir(AppPaths::versionDir(request.instanceId)).exists()) {
        return reject(MainWindow::tr("实例「%1」不在当前游戏目录里。").arg(request.instanceId));
    }
    if (m_owner.m_resourceStore == nullptr || m_owner.m_versionManager == nullptr ||
        m_owner.m_downloadQueue == nullptr) {
        return reject(MainWindow::tr("资源安装还没接好。"));
    }
    HeadlessJob job;
    job.id = m_nextHeadlessId++;
    job.request = request;
    job.done = std::move(done);
    job.consumer = QStringLiteral("headless-") + QString::number(job.id);
    job.projectId = request.projectId;
    job.title = request.title;
    job.gameRoot = AppPaths::minecraftDir();
    job.dependencyTarget = m_owner.dependencyTargetFor(request.instanceId, request.source);
    job.dependencyTarget.requestConsumer = job.consumer;
    job.gameVersion = job.dependencyTarget.gameVersion;
    // 资源包 / 光影 / 数据包那一版的 `loaders` 写的是 `minecraft` / `iris` / `datapack`，
    // 和实例的模组加载器不是一套；拿实例加载器去筛只会一条都不剩。
    job.loader = ModDependencies::kindUsesLoader(request.kind) ? job.dependencyTarget.loader
                                                               : QString();
    const quint64 id = job.id;
    if (job.projectId.isEmpty()) {
        job.stage = HeadlessJob::Stage::Search;
        job.searchKey = ResourceCatalog::searchRequestKey(request.kind, request.source) +
                        QLatin1Char('|') + job.consumer;
        const QString query = job.request.query;
        const QString gameVersion = job.gameVersion;
        const QString loader = job.loader;
        const ResourceCatalog::Kind kind = job.request.kind;
        const ResourceCatalog::Source source = job.request.source;
        const QString searchKey = job.searchKey;
        m_headlessJobs.insert(id, std::move(job));
        m_owner.m_resourceStore->search(searchKey, kind, source, query, gameVersion, loader);
        return true;
    }
    m_headlessJobs.insert(id, std::move(job));
    requestHeadlessVersions(id);
    return true;
}

void ResourceInstallController::onHeadlessSearchFinished(
    const QString &requestKey, const ResourceCatalog::SearchResult &result) {
    for (auto it = m_headlessJobs.begin(); it != m_headlessJobs.end(); ++it) {
        if (it->stage != HeadlessJob::Stage::Search || it->searchKey != requestKey) continue;
        const quint64 id = it->id;
        if (!result.ok || !result.problem.isEmpty()) {
            concludeHeadless(
                id, headlessFailure(QStringLiteral("network_error"),
                                    result.problem.isEmpty()
                                        ? MainWindow::tr("搜索资源时没有拿到结果。")
                                        : result.problem));
            return;
        }
        if (result.hits.isEmpty()) {
            concludeHeadless(id,
                             headlessFailure(QStringLiteral("search_no_result"),
                                             MainWindow::tr("没有搜到「%1」。")
                                                 .arg(it->request.query)));
            return;
        }
        const ResourceCatalog::Hit hit = result.hits.first();
        if (it->title.isEmpty()) it->title = hit.title;
        it->projectId = hit.projectId;
        requestHeadlessVersions(id);
        return;
    }
}

void ResourceInstallController::requestHeadlessVersions(quint64 id) {
    auto *job = headlessJob(id);
    if (job == nullptr) return;
    job->stage = HeadlessJob::Stage::Versions;
    job->mainKey = ModDependencies::versionsKeyFor(
        job->consumer, job->projectId, job->gameVersion, job->loader, job->request.source);
    m_owner.m_resourceStore->fetchVersions(job->mainKey, job->projectId, job->request.source,
                                           job->gameVersion, job->loader);
}

void ResourceInstallController::startHeadlessDependencyCheck(quint64 id) {
    auto *job = headlessJob(id);
    if (job == nullptr) return;
    const bool checksDependencies =
        job->request.installDependencies &&
        (job->request.kind == ResourceCatalog::Kind::Mod ||
         job->request.kind == ResourceCatalog::Kind::Shader);
    // 光影的豁免和界面那一趟同一条：OptiFine / 已经装了 iris 的实例再去装一份用不上的前置。
    if (!checksDependencies ||
        (job->request.kind == ResourceCatalog::Kind::Shader &&
         m_owner.instanceShaderUsable(job->request.instanceId))) {
        startHeadlessDownload(id, {});
        return;
    }
    const QSet<QString> installed = m_owner.installedModKeys(job->request.instanceId, nullptr);
    job->missing =
        ModDependencies::missingRequiredDependencies(job->version, installed, job->dependencyTarget);
    if (job->missing.isEmpty()) {
        startHeadlessDownload(id, {});
        return;
    }
    job->stage = HeadlessJob::Stage::Dependencies;
    job->answers.clear();
    job->pendingDependencyKeys.clear();
    QList<ModDependencies::Lookup> lookups;
    for (const ModDependencies::Lookup &lookup : job->missing) {
        if (job->pendingDependencyKeys.contains(lookup.requestKey)) continue;
        job->pendingDependencyKeys.insert(lookup.requestKey);
        lookups.append(lookup);
    }
    const auto source = job->request.source;
    const auto gameVersion = job->dependencyTarget.gameVersion;
    const auto loader = job->dependencyTarget.loader;
    for (const ModDependencies::Lookup &lookup : lookups) {
        m_owner.m_resourceStore->fetchVersions(lookup.requestKey, lookup.dependency.projectId, source,
                                               gameVersion, loader);
    }
}

bool ResourceInstallController::onHeadlessVersionsFinished(
    const QString &requestKey, const QList<ResourceCatalog::VersionEntry> &versions,
    const QString &problem) {
    for (auto it = m_headlessJobs.begin(); it != m_headlessJobs.end(); ++it) {
        auto &job = it.value();
        if (job.stage == HeadlessJob::Stage::Versions && job.mainKey == requestKey) {
            const quint64 id = job.id;
            if (!problem.isEmpty()) {
                concludeHeadless(id, headlessFailure(QStringLiteral("network_error"), problem));
                return true;
            }
            ModDependencies::Target mainTarget = job.dependencyTarget;
            if (!ModDependencies::kindUsesLoader(job.request.kind)) mainTarget.loader.clear();
            const auto compatible = ModDependencies::compatibleVersions(versions, mainTarget);
            ResourceCatalog::VersionEntry picked;
            QString why;
            if (!ModDependencies::pickVersion(compatible, job.request.versionId, &picked, &why)) {
                concludeHeadless(id, headlessFailure(QStringLiteral("no_compatible_version"), why));
                return true;
            }
            job.version = picked;
            if (job.title.isEmpty()) {
                job.title = picked.name.isEmpty() ? job.projectId : picked.name;
            }
            startHeadlessDependencyCheck(id);
            return true;
        }
        if (job.stage == HeadlessJob::Stage::Dependencies &&
            job.pendingDependencyKeys.contains(requestKey)) {
            const quint64 id = job.id;
            job.pendingDependencyKeys.remove(requestKey);
            // 失败时不往 answers 里放空表：`buildPlan` 把"没问到"和"它没有版本"分开说。
            if (problem.isEmpty()) {
                job.answers.insert(
                    requestKey,
                    ModDependencies::compatibleVersions(versions, job.dependencyTarget));
            }
            if (!job.pendingDependencyKeys.isEmpty()) return true;
            const ModDependencies::Plan plan =
                ModDependencies::buildPlan(job.missing, job.answers, {});
            if (!plan.unresolved.isEmpty() || plan.downloads.size() != job.missing.size()) {
                HeadlessInstallResult failure = headlessFailure(
                    QStringLiteral("dependency_unresolved"), plan.unresolved.join(QLatin1Char('\n')));
                failure.unresolved = plan.unresolved;
                if (failure.error.isEmpty()) {
                    failure.error = MainWindow::tr("有必装前置没能解析出可下载的版本。");
                }
                concludeHeadless(id, failure);
                return true;
            }
            startHeadlessDownload(id, plan.downloads);
            return true;
        }
    }
    return false;
}

void ResourceInstallController::startHeadlessDownload(
    quint64 id, const QList<ModDependencies::Resolved> &extras) {
    auto *job = headlessJob(id);
    if (job == nullptr) return;
    const auto fail = [this, id](const QString &why) {
        concludeHeadless(id, headlessFailure(QStringLiteral("invalid_file"), why));
    };

    const ResourceCatalog::FileEntry *mainFile = job->version.primaryFile();
    if (mainFile == nullptr || mainFile->url.isEmpty()) {
        const QString why = mainFile == nullptr
                                ? MainWindow::tr("此版本无可下载的文件。")
                                : (mainFile->unavailableNote.isEmpty()
                                       ? MainWindow::tr("此版本无可下载的文件。")
                                       : mainFile->unavailableNote);
        fail(why);
        return;
    }
    const QString instanceDir = AppPaths::versionDir(job->request.instanceId);
    job->targetDir = QDir(instanceDir).filePath(ResourceCatalog::folderForKind(job->request.kind));
    const QString dependencyDir =
        extras.isEmpty() ? QString() : QDir(instanceDir).filePath(QStringLiteral("mods"));
    QDir().mkpath(job->targetDir);
    if (!dependencyDir.isEmpty()) QDir().mkpath(dependencyDir);

    QList<VersionManager::ResourceFile> files;
    QSet<QString> seenPaths;
    const auto append = [&](const QString &dir, const QString &url, const QString &filename,
                            const QString &sha1, qint64 size) {
        const QString fileNameProblem = InstanceFiles::validateFileName(filename);
        if (!fileNameProblem.isEmpty()) {
            fail(MainWindow::tr("版本文件名无效，已取消下载（%1）：%2").arg(filename, fileNameProblem));
            return false;
        }
        const QString path = QDir(dir).filePath(filename);
        const QString key = foldedPath(path);
        if (seenPaths.contains(key)) return true;
        seenPaths.insert(key);
        if (!pathOccupied(path)) job->newPaths.insert(key);
        VersionManager::ResourceFile file;
        file.url = url;
        file.filename = filename;
        file.sha1 = sha1;
        file.size = size;
        if (!dir.isEmpty() && dir != job->targetDir) file.dir = dir;
        files.append(file);
        return true;
    };

    if (!append(job->targetDir, mainFile->url, mainFile->filename, mainFile->sha1,
                mainFile->size)) {
        return;
    }
    for (const ModDependencies::Resolved &extra : extras) {
        if (extra.file.url.isEmpty() || extra.file.filename.isEmpty()) continue;
        if (!append(dependencyDir.isEmpty() ? job->targetDir : dependencyDir, extra.file.url,
                    extra.file.filename, extra.file.sha1, extra.file.size)) {
            return;
        }
    }
    if (files.isEmpty()) {
        fail(MainWindow::tr("此版本无可下载的文件。"));
        return;
    }

    QString label = QStringLiteral("%1 %2").arg(job->title.isEmpty() ? job->projectId : job->title,
                                                job->version.versionNumber);
    if (!extras.isEmpty()) {
        label += MainWindow::tr("（含 %1 个前置）").arg(extras.size());
    }
    job->files = files;
    job->label = label;
    job->installId = newInstallId();
    job->stage = HeadlessJob::Stage::Downloading;

    DownloadQueueController::Job queued;
    queued.kind = Tasks::TaskKind::Download;
    queued.title = label;
    queued.target = job->request.instanceId;
    queued.reservedLabel = label;
    const QPointer<ResourceInstallController> guard(this);
    queued.start = [guard, id](Tasks::TaskId task) {
        if (guard) guard->startHeadlessQueuedDownload(id, task);
    };
    queued.dropped = [guard, id] {
        if (!guard) return;
        auto *pending = guard->headlessJob(id);
        if (pending == nullptr) return;
        HeadlessInstallResult result;
        result.cancelled = true;
        result.errorCode = QStringLiteral("cancelled");
        result.error = MainWindow::tr("安装已取消。");
        guard->concludeHeadless(id, result);
    };
    QString queueProblem;
    const Tasks::TaskId task =
        m_owner.m_downloadQueue->enqueue(std::move(queued), &queueProblem, nullptr);
    if (task == Tasks::invalidTaskId()) {
        concludeHeadless(id, headlessFailure(
                                QStringLiteral("queue_rejected"),
                                queueProblem.isEmpty() ? MainWindow::tr("无法加入任务队列。")
                                                       : queueProblem));
        return;
    }
    auto *started = headlessJob(id);
    if (started != nullptr) started->task = task;
}

void ResourceInstallController::startHeadlessQueuedDownload(quint64 id, Tasks::TaskId task) {
    auto *job = headlessJob(id);
    if (job == nullptr) {
        m_owner.finishTask(task, false, MainWindow::tr("安装已取消。"));
        return;
    }
    job->task = task;
    QString problem;
    if (!QDir(AppPaths::versionDir(job->request.instanceId)).exists()) {
        problem = MainWindow::tr("目标实例已移除，未开始下载。");
    } else if (QDir(AppPaths::minecraftDir()) != QDir(job->gameRoot)) {
        problem = MainWindow::tr("游戏目录已切换，未开始下载。");
    }
    if (!problem.isEmpty()) {
        m_owner.finishTask(task, false, problem);
        concludeHeadless(id, headlessFailure(QStringLiteral("instance_unavailable"), problem));
        return;
    }
    QDir().mkpath(job->targetDir);
    const QString label = job->label;
    const QString instanceId = job->request.instanceId;
    const QString targetDir = job->targetDir;
    const QList<VersionManager::ResourceFile> files = job->files;
    m_owner.m_downloadTaskLedger->setResourceLabel(label);
    m_owner.m_downloadTaskLedger->setTask(task);
    const bool opened =
        m_owner.m_versionManager->downloadResourceFiles(targetDir, instanceId, label, files, false);
    if (opened) {
        if (m_owner.m_downloadTaskLedger->task() == task) {
            m_owner.m_downloadTaskLedger->setOwner(task);
            m_owner.m_activityCenter->tasks()->setProgress(task, 0, 0);
        }
        return;
    }
    // 早退那几条路会**同步**发一次终态（`handleHeadlessDownloadFinished()` 已经收走这一单）。
    if (headlessJob(id) == nullptr) return;
    m_owner.m_downloadTaskLedger->clearTask();
    m_owner.m_downloadTaskLedger->setResourceLabel(QString());
    m_owner.finishTask(task, false, MainWindow::tr("无法开始下载。"));
    concludeHeadless(id, headlessFailure(QStringLiteral("download_failed"),
                                         MainWindow::tr("无法开始下载。")));
}

bool ResourceInstallController::handleHeadlessDownloadFinished(const QString &label, bool success,
                                                               const QString &message) {
    if (label.isEmpty()) return false;
    HeadlessJob *found = nullptr;
    for (auto it = m_headlessJobs.begin(); it != m_headlessJobs.end(); ++it) {
        if (it->stage == HeadlessJob::Stage::Downloading && it->label == label) {
            found = &it.value();
            break;
        }
    }
    if (found == nullptr) return false;
    const quint64 id = found->id;
    const Tasks::TaskId task = found->task;
    const QString installId = found->installId;
    const QString targetDir = found->targetDir;
    const QList<VersionManager::ResourceFile> files = found->files;
    const QSet<QString> newPaths = found->newPaths;

    if (m_owner.m_downloadTaskLedger->task() == task) {
        m_owner.m_downloadTaskLedger->clearTask();
        m_owner.m_downloadTaskLedger->setResourceLabel(QString());
    }

    QList<HeadlessInstalledFile> installed;
    for (const VersionManager::ResourceFile &file : files) {
        const QString dir = file.dir.isEmpty() ? targetDir : file.dir;
        const QString path = QDir(dir).filePath(file.filename);
        if (!newPaths.contains(foldedPath(path))) continue;
        const QFileInfo info(path);
        if (!info.exists() || !info.isFile()) continue;
        HeadlessInstalledFile row;
        row.path = path;
        row.size = info.size();
        // 读不动就留着空 sha1：文件已经在了，撤销那一侧会保守跳过它。
        hashInstalledFile(path, &row.size, &row.sha1);
        installed.append(row);
    }
    HeadlessInstallResult result;
    result.installId = installId;
    result.projectId = found->projectId;
    result.versionId = found->version.id;
    result.versionNumber = found->version.versionNumber;
    result.title = found->title;
    result.files = installed;
    // 取消和真失败走同一条终态信号；要在界面那一趟之前读账本里那一小段标志。
    const bool userCancelled =
        !success && m_owner.m_downloadTaskLedger->userCancelInFlight();
    QString recordProblem;
    const bool recorded = writeHeadlessRecord(*found, installed, success, message, &recordProblem);
    if (!recorded) result.recordProblem = recordProblem;

    if (!success) {
        result.cancelled = userCancelled;
        result.errorCode = userCancelled ? QStringLiteral("cancelled")
                                         : QStringLiteral("download_failed");
        result.error = userCancelled
                           ? MainWindow::tr("安装已取消。")
                           : (message.isEmpty() ? MainWindow::tr("文件下载失败。") : message);
        if (userCancelled) {
            m_owner.m_activityCenter->tasks()->cancel(task);
            m_owner.m_downloadTaskLedger->clearOwnerIf(task);
        } else {
            m_owner.finishTask(task, false, result.error);
        }
        concludeHeadless(id, result);
        return true;
    }

    result.ok = true;
    m_owner.finishTask(task, true, QString());
    concludeHeadless(id, result);
    return true;
}
void ResourceInstallController::concludeHeadless(quint64 id, HeadlessInstallResult result) {
    const auto it = m_headlessJobs.find(id);
    if (it == m_headlessJobs.end()) return;
    HeadlessCompletion done = std::move(it->done);
    m_headlessJobs.erase(it);
    if (done) done(result);
}
