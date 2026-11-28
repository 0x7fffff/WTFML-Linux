#include "DownloadQueueController.hpp"

#include "MainWindow.hpp"
#include "controllers/ActivityCenterController.hpp"
#include "controllers/DownloadBatchController.hpp"
#include "controllers/ImportController.hpp"
#include "download/DownloadManager.hpp"
#include "manage/VersionManager.hpp"
#include "server/ServerInstallController.hpp"

#include <memory>

DownloadQueueController::DownloadQueueController(MainWindow &owner) : QObject(&owner), m_owner(owner) {
    connect(m_owner.m_activityCenter->tasks(), &Tasks::TaskManager::taskFinished, this,
            [this](Tasks::TaskId id, bool) {
                // 收尾即放占用（名称、label）；换文件夹那一列跟着重算。
                m_resumed.remove(id);
                const auto it = m_jobs.constFind(id);
                if (it == m_jobs.cend()) return;
                const bool started = m_started.remove(id);
                const auto dropped = it->dropped;
                m_jobs.erase(it);
                if (!started && dropped) dropped();
                m_owner.updateFolderButtons();
            });
}

bool MainWindow::sharedDownloaderIdle() const {
    // `m_downloadInFlight` 要一起问：版本安装取 version.json 那一段是元数据作业，
    // 不计进 `isDownloading()`，可那一趟的号已经在账本上了。
    // DownloadManager 的 isBusy() 把暂停的批次也算作忙：暂停的任务要先让位（见 park()）。
    // 导入流程（预览 / 问名字 / 提示排队）期间也不开始：那一段还没有忙态，却马上要用下载器。
    const DownloadManager *downloads = m_versionManager->downloads();
    return !m_downloadInFlight && !m_versionManager->isDownloading()
           && !m_versionManager->isLoaderInstalling() && !m_versionManager->isModpackImporting()
           && !m_versionManager->isNamedInstanceInstalling()
           && (downloads == nullptr || !downloads->isBusy())
           && (m_serverInstall == nullptr || !m_serverInstall->isRunning())
           && (m_downloadBatches == nullptr || !m_downloadBatches->isRestoring())
           && (m_importController == nullptr || !m_importController->importFlowActive());
}

QString DownloadQueueController::reservationProblem(const QString &name, const QString &label) const {
    for (const Job &job : m_jobs) {
        if (!name.isEmpty() && job.reservedName.compare(name, Qt::CaseInsensitive) == 0) {
            return MainWindow::tr("已有排队任务将安装到同名实例「%1」，请更换名称。").arg(name);
        }
        if (!label.isEmpty() && job.reservedLabel == label) {
            return MainWindow::tr("「%1」已在任务队列中，请等待其完成或取消后再试。").arg(label);
        }
    }
    return {};
}

Tasks::TaskId DownloadQueueController::enqueue(Job job, QString *problem) {
    const QString clash = reservationProblem(job.reservedName, job.reservedLabel);
    if (!clash.isEmpty()) {
        if (problem != nullptr) *problem = clash;
        return Tasks::invalidTaskId();
    }
    ActivityCenterController *activity = m_owner.m_activityCenter;
    const bool behindOthers = activity->laneHolder(lane()) != Tasks::invalidTaskId()
                              || activity->queuedCount(lane()) > 0 || !m_owner.sharedDownloaderIdle();
    // 号要等 enqueue() 回来才知道；派发是 singleShot(0) 异步的，问判据时这一格早已填上。
    const auto slot = std::make_shared<Tasks::TaskId>(Tasks::invalidTaskId());
    const Tasks::TaskId id = activity->enqueue(
        job.kind, job.title, job.target, job.steps, lane(), this,
        [this](Tasks::TaskId task) { run(task); }, [this, slot] { return ready(*slot); });
    if (id == Tasks::invalidTaskId()) {
        if (problem != nullptr) *problem = MainWindow::tr("任务队列已满，请等待部分任务完成后再试。");
        return id;
    }
    *slot = id;
    const QString title = job.title;
    m_jobs.insert(id, std::move(job));
    if (behindOthers) {
        m_owner.appendLog(MainWindow::tr("已加入任务队列，当前任务结束后开始：%1").arg(title));
    }
    m_owner.updateFolderButtons();
    return id;
}

bool DownloadQueueController::isQueued(Tasks::TaskId id) const {
    return m_jobs.contains(id) && m_owner.m_activityCenter->isQueued(id);
}

int DownloadQueueController::queuedCount() const {
    return m_owner.m_activityCenter->queuedCount(lane());
}

bool DownloadQueueController::ready(Tasks::TaskId id) {
    const auto it = m_jobs.constFind(id);
    if (it == m_jobs.cend()) return true;
    if (!m_owner.sharedDownloaderIdle()) return false;
    if (it->ready && !it->ready()) {
        if (!it->target.isEmpty()) {
            m_owner.m_activityCenter->tasks()->setDetail(
                id, MainWindow::tr("等待「%1」的其他操作结束。").arg(m_owner.instanceDisplayName(it->target)));
        }
        return false;
    }
    return true;
}

void DownloadQueueController::run(Tasks::TaskId id) {
    const auto it = m_jobs.constFind(id);
    if (it == m_jobs.cend()) return;
    // 拷一份：start 可能同步收尾（taskFinished 会把这一项从表里摘掉）。
    const auto start = it->start;
    m_started.insert(id);
    m_owner.m_activityCenter->tasks()->setDetail(id, QString());
    start(id);
}

bool DownloadQueueController::cancelQueued(Tasks::TaskId id) {
    if (!isQueued(id)) return false;
    return m_owner.m_activityCenter->tasks()->cancel(id);
}

int DownloadQueueController::cancelQueuedOnClose() {
    int cancelled = 0;
    auto *tasks = m_owner.m_activityCenter->tasks();
    for (const Tasks::TaskId id : m_jobs.keys()) {
        if (!isQueued(id)) continue;
        tasks->setDetail(id, MainWindow::tr("启动器关闭时尚未开始，已取消。"));
        if (tasks->cancel(id)) ++cancelled;
    }
    return cancelled;
}
