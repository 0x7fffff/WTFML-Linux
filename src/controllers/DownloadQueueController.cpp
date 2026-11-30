#include "DownloadQueueController.hpp"

#include "MainWindow.hpp"
#include "controllers/ActivityCenterController.hpp"
#include "controllers/DownloadBatchController.hpp"
#include "controllers/DownloadTaskLedgerController.hpp"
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
                m_parked.remove(id);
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
            // label 是资源的「名称 版本号」或服务端那一行的标题，本身可能带书名号；与资源日志一样不加引号。
            return MainWindow::tr("%1 已在任务队列中，请等待其完成或取消后再试。").arg(label);
        }
    }
    return {};
}

Tasks::TaskId DownloadQueueController::enqueue(Job job, QString *problem, bool *waiting) {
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
    if (waiting != nullptr) *waiting = behindOthers;
    const QString title = job.title;
    const bool startNow = job.startNow && !behindOthers;
    m_jobs.insert(id, std::move(job));
    if (behindOthers) {
        m_owner.appendLog(MainWindow::tr("已加入任务队列，当前任务结束后开始：%1").arg(title));
    }
    m_owner.updateFolderButtons();
    if (startNow) activity->startReady();
    return id;
}

bool DownloadQueueController::hasPending(Tasks::TaskKind kind, const QString &target) const {
    for (const Job &job : m_jobs) {
        if (job.kind == kind && job.target == target) return true;
    }
    return false;
}

bool DownloadQueueController::isQueued(Tasks::TaskId id) const {
    return m_jobs.contains(id) && m_owner.m_activityCenter->isQueued(id);
}

int DownloadQueueController::queuedCount() const {
    int count = 0;
    for (auto it = m_jobs.cbegin(); it != m_jobs.cend(); ++it) {
        if (isQueued(it.key()) && !m_resumed.contains(it.key())) ++count;
    }
    return count;
}

bool DownloadQueueController::ready(Tasks::TaskId id) {
    const auto it = m_jobs.constFind(id);
    if (it == m_jobs.cend()) return true;
    // 冷恢复那一批暂停着也占着下载器，而它不在这条 lane 上、没人会请它让位：这里卸下它。
    if (!m_owner.sharedDownloaderIdle() && m_owner.m_downloadBatches != nullptr) {
        m_owner.m_downloadBatches->parkRestoring();
    }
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
    // 暂停后有人排队就让位（派发器在占用者暂停、同 lane 有人等时调它）。
    m_owner.m_activityCenter->setYield(id, [this, id] { return park(id); });
    start(id);
}

bool DownloadQueueController::park(Tasks::TaskId id) {
    Tasks::TaskManager *tasks = m_owner.m_activityCenter->tasks();
    const auto it = m_jobs.constFind(id);
    if (it == m_jobs.cend() || m_parked.contains(id)) return false;
    const Tasks::TaskSnapshot before = tasks->snapshot(id);
    // 只认「账本上就是这一件、数据层自己开的这一批正暂停着、恢复控制器能卸下」的那种。
    // 模组更新（账本只记主人、不记号）、服务端安装（不走数据层）、预设模组阶段（自带下载器，
    // 本来就不能暂停）都不在此列：它们暂停时照旧占着队列，等继续或取消。
    if (before.state != Tasks::TaskState::Paused || m_owner.m_downloadTaskLedger->task() != id
        || m_owner.m_versionManager == nullptr || !m_owner.m_versionManager->ownsPausedBatch()
        || m_owner.m_downloadBatches == nullptr || !m_owner.m_downloadBatches->canPark(id)) {
        return false;
    }
    const auto parkedHook = it->parked;
    // 拆执行器时那几路终态会去收这一件：挡住，它要保持「已暂停」。
    tasks->holdTerminal(id, true);
    if (!m_owner.m_downloadBatches->park(id)) {
        tasks->holdTerminal(id, false);
        return false;
    }
    if (parkedHook) parkedHook();
    // 账本先放手：收尾那几路就不会把重试资格、失败红点记到这一件头上。
    m_owner.m_downloadTaskLedger->clear();
    // 让位不是用户取消：收尾的槽据此不写「已由用户取消」、不消费这一单的状态。
    m_owner.m_downloadTaskLedger->setYieldInFlight(true);
    m_owner.m_versionManager->suspendPausedBatch(MainWindow::tr("已暂停，并让出下载队列。"));
    m_owner.m_downloadTaskLedger->setYieldInFlight(false);
    // 收尾那几路可能改了这一行的步骤、进度和按钮：按让位前的样子摆回去。
    tasks->setSteps(id, before.steps);
    tasks->setProgress(id, before.doneUnits, before.totalUnits);
    Tasks::TaskCapabilities caps = before.capabilities;
    caps.canPause = false;
    caps.canCancel = true;
    caps.cancelBlockedReason.clear();
    tasks->setCapabilities(id, caps);
    tasks->setRecovery(id, before.recoveryToken.isEmpty() ? lane() : before.recoveryToken, true);
    tasks->setDetail(id, MainWindow::tr("已暂停，并让出下载队列；继续时将重新排队。"));
    m_parked.insert(id);
    m_owner.appendLog(MainWindow::tr("「%1」已暂停，已让出下载队列。").arg(before.title));
    m_owner.updateFolderButtons();
    return true;
}

bool DownloadQueueController::resumeParked(Tasks::TaskId id) {
    if (!m_parked.contains(id)) return false;
    Tasks::TaskManager *tasks = m_owner.m_activityCenter->tasks();
    tasks->holdTerminal(id, false);
    if (!m_owner.m_activityCenter->queueRecovery(
            id, this, [this](Tasks::TaskId task) { run(task); }, lane(), true,
            [this, id] { return ready(id); })) {
        tasks->holdTerminal(id, true);
        m_owner.appendLog(MainWindow::tr("任务队列已满，请等待部分任务完成后再继续。"));
        return true;  // 仍是让位那一件：别落到冷恢复那条路上
    }
    m_parked.remove(id);
    m_resumed.insert(id);
    tasks->setDetail(id, MainWindow::tr("已重新排队，开始后按原设置继续，已下载的文件会跳过。"));
    return true;
}

bool DownloadQueueController::yieldPaused() {
    ActivityCenterController *activity = m_owner.m_activityCenter;
    const Tasks::TaskId holder = activity->laneHolder(lane());
    if (holder == Tasks::invalidTaskId() || !park(holder)) return false;
    activity->setYield(holder, {});
    activity->releaseLane(holder);
    return true;
}

bool DownloadQueueController::cancelQueued(Tasks::TaskId id) {
    if (m_parked.contains(id)) {
        Tasks::TaskManager *tasks = m_owner.m_activityCenter->tasks();
        tasks->holdTerminal(id, false);
        m_parked.remove(id);
        // 恢复记录一起丢（恢复控制器取消非当前批次时删记录、记为已取消）。
        if (m_owner.m_downloadBatches != nullptr && m_owner.m_downloadBatches->cancel(id)) return true;
        return tasks->cancel(id);
    }
    if (!isQueued(id)) return false;
    return m_owner.m_activityCenter->tasks()->cancel(id);
}

int DownloadQueueController::cancelQueuedOnClose() {
    int cancelled = 0;
    auto *tasks = m_owner.m_activityCenter->tasks();
    for (const Tasks::TaskId id : m_jobs.keys()) {
        // 让位后又排回去的那件不取消：恢复记录在盘上，下次启动照常可以继续。
        if (!isQueued(id) || m_resumed.contains(id)) continue;
        tasks->setDetail(id, MainWindow::tr("启动器关闭时尚未开始，已取消。"));
        if (tasks->cancel(id)) ++cancelled;
    }
    return cancelled;
}
