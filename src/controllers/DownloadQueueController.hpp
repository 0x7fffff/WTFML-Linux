/**
 * @file DownloadQueueController.hpp
 * @brief 共享下载器排队（#355）：下载页资源、整合包、安装页、导入、重试、更新、补全、
 *        服务端安装都进同一条 lane `shared-downloader`，严格串行。
 *
 * 为什么串行而不是并行：VersionManager 的几台状态机、`m_downloadInFlight`、下载账本、
 * `m_installOccupancy`、按 label 记的 `m_pendingModpackImports` 全都只有一份。串行正好
 * 和这些单份状态对上 —— 同一时刻只有一件任务在用它们。
 *
 * 约定：
 *  * 所有交互（问名字、续装提示、选 Java、覆盖确认）都在**用户点击、入队之前**问完；
 *  * 任务开始时只做静默复核，复核不过就记失败、写明原因，**绝不弹框**（#160 的教训：
 *    派发器发起的流程里不能有提示）；
 *  * 暂停的任务在有人排队时让位（见 `park()`）：执行器状态拆掉、参数留在这里，
 *    点继续时按原参数重新入队并排到最前。
 */

#pragma once

#include "tasks/TaskManager.hpp"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>

#include <functional>

class MainWindow;

class DownloadQueueController final : public QObject {
    Q_OBJECT

public:
    struct Job {
        Tasks::TaskKind kind = Tasks::TaskKind::Download;
        QString title;
        QString target;
        QList<Tasks::TaskStep> steps;
        /// 将新建的实例名：排队中、运行中、已让位的任务占着它，同名再入队直接拒绝。
        QString reservedName;
        /// `m_pendingModpackImports` 的键（那张表按 label 记，同一 label 只能有一单）。
        QString reservedLabel;
        /// 目标自己的判据（实例在运行、在搬文件…）。共享执行器空闲由这里统一加，不用重复写。
        std::function<bool()> ready;
        /// 开始执行：号已是「进行中」。复核不过要自己 `finishTask(id, false, 原因)`，不弹框。
        std::function<void(Tasks::TaskId)> start;
        /// 还没开始就收尾（取消、关闭启动器、owner 销毁）时调：清掉点击时就备好的临时文件。
        std::function<void()> dropped;
        /// 让位时、拆执行器之前调：交回开始时登记出去的东西（例如临时内包），免得收尾那几路
        /// 把它当成这一趟的遗留清掉。
        std::function<void()> parked;
        /// 队列空闲时在 enqueue() 里当场开始，不等下一拍：点击那一刻就要占住目标实例的入口
        /// （校验补全、完整性检查）用。开了它的调用方，enqueue() 返回时任务可能已经开始。
        bool startNow = false;
    };

    static QString lane() { return QStringLiteral("shared-downloader"); }

    explicit DownloadQueueController(MainWindow &owner);

    /// 入队。失败（同名 / 同 label 已在队里、队列已满）时回 `invalidTaskId()` 并写 @p problem。
    /// 成功时 @p waiting 写这一项要不要排在别人后面（界面据此说「已开始」还是「已加入队列」）。
    Tasks::TaskId enqueue(Job job, QString *problem, bool *waiting = nullptr);
    /// 名称 / label 是否被排队、运行或已让位的任务占着；空串 = 没有冲突。
    QString reservationProblem(const QString &name, const QString &label = QString()) const;
    bool owns(Tasks::TaskId id) const { return m_jobs.contains(id); }
    /// 针对 @p target 的这一类任务还没收尾（排队、运行、已让位都算）。
    bool hasPending(Tasks::TaskKind kind, const QString &target) const;
    bool isQueued(Tasks::TaskId id) const;
    /// 这一趟是不是让位之后按原参数重跑的（目标目录里那份半成品是它自己的，不算重名）。
    bool isResumedRun(Tasks::TaskId id) const { return m_resumed.contains(id); }
    /// 已让位（暂停着、执行器已拆、参数还在这里）。
    bool isParked(Tasks::TaskId id) const { return m_parked.contains(id); }
    /// 继续一项已让位的任务：按原参数重新入队并排到最前。不是让位的任务回 false。
    bool resumeParked(Tasks::TaskId id);
    /// 启动前补全、智能体修复要用下载器：先请暂停着的占用者让位。回 true = 让出来了。
    bool yieldPaused();
    /// 共享 lane 上还没收尾的任务数（排队、运行、已让位都算）：换游戏文件夹的判据。
    int pendingCount() const { return static_cast<int>(m_jobs.size()); }
    /// 关闭启动器时会被取消的排队任务数（让位后又排回去的不算，见 cancelQueuedOnClose()）。
    int queuedCount() const;
    /// 取消一项还没开始的任务（盘上什么都没有，只放占用）。
    /// 也接已让位的任务（释放挡住的收尾、丢掉恢复记录）。
    bool cancelQueued(Tasks::TaskId id);
    /// 启动器关闭：还没开始的任务一律记为已取消。回取消了几项。
    int cancelQueuedOnClose();

private:
    bool ready(Tasks::TaskId id);
    void run(Tasks::TaskId id);
    /// 让位（见文件头）。前提全在动手之前查完；任何一条不满足就不让，lane 照旧占着。
    bool park(Tasks::TaskId id);

    MainWindow &m_owner;
    QHash<Tasks::TaskId, Job> m_jobs;
    QSet<Tasks::TaskId> m_resumed;
    QSet<Tasks::TaskId> m_started;
    QSet<Tasks::TaskId> m_parked;
};
