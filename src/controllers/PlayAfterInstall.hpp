/**
 * @file PlayAfterInstall.hpp
 * @brief 「确认一次」之后那段全自动：`play.install` 排上的安装任务装完就正式启动那个实例。
 *
 * 依据是那一次批准（方案 §6.1）：模型不在这条链上 —— 整合包可能装十几分钟，让模型一直挂着
 * Pending 既费 token，又受会话取消、换页、重启的影响。
 *
 * 口径：
 * - 只订 `Tasks::TaskManager` 的终态；成功才启动，失败与取消都不启动；
 * - 同一个任务重复终态只启动一次；几个任务各管各的；
 * - 只放在内存里：重启后安装若被续上（#355 的恢复记录），只是装完，不自动启动；
 * - 与窗口无关：HUD 收起、展开、切回完整界面都照常接着启动。
 *
 * 进度（B7）：安装任务的进度、终态，和装完之后那一次启动的进度、结果，都从这里发信号给 HUD
 * （HUD 自己不轮询任务账本）。启动那一项认的是「登记之后、同一个实例新建的 Launch 任务」。
 * `play.launch`（启动已有实例）也走同一套：宿主启动前 `expectLaunch()`、回来后 `launchReturned()`（#453）。
 */

#pragma once

#include "tasks/TaskId.hpp"

#include <QHash>
#include <QObject>
#include <QSet>
#include <QString>

#include <functional>

namespace Tasks {
class TaskManager;
}

class PlayAfterInstall : public QObject {
    Q_OBJECT

public:
    /// 装成功之后做什么：正式启动这个实例（实例名就是 `versions/` 下面那个目录名）。
    using LaunchCallback = std::function<void(const QString &instanceName)>;

    explicit PlayAfterInstall(QObject *parent = nullptr);

    void setTaskManager(Tasks::TaskManager *tasks);
    void setLaunchCallback(LaunchCallback callback) { m_launch = std::move(callback); }

    /// 记一条：这个任务装完就启动这个实例。同一个任务重复记是空操作。
    void watch(Tasks::TaskId taskId, const QString &instanceName);
    bool watching(Tasks::TaskId taskId) const { return m_watched.contains(taskId); }
    int pendingCount() const { return int(m_watched.size()); }

    /// 终态事件（`attach` 之后由 `TaskManager::taskFinished` 喂；测试直接调）。
    void onTaskFinished(Tasks::TaskId id, bool success);
    /// 任务有变化（`TaskManager::taskChanged` 喂）：盯着的安装、认领到的启动发进度。
    void onTaskChanged(Tasks::TaskId id);
    /// 马上要启动这个实例：登记下来认领接下来新建的 Launch 任务，并先报一次「启动 <实例>」（不确定进度）。
    void expectLaunch(const QString &instanceName);
    /// 启动回调那一趟（同步路径）走完了：一个启动任务都没建出来（早退）就按失败收尾。
    void launchReturned(const QString &instanceName);
    /// 这个启动任务是不是装完自动启动的那一次（HUD 的 ▷ 失败行据此让位给对话区那一行）。
    bool ownsLaunchTask(Tasks::TaskId id) const { return m_launchTasks.contains(id); }

signals:
    /// 安装进度：@p waiting 是还在排队；@p percent < 0 是不可测。
    void installProgress(const QString &instanceName, const QString &step, int percent, bool waiting);
    void installFailed(const QString &instanceName, const QString &reason);
    void installCancelled(const QString &instanceName);
    /// 装完之后那一次启动的进度（刚装完、启动任务还没建出来时 @p percent 为 -1）。
    void launchProgress(const QString &instanceName, const QString &step, int percent);
    /// 启动有结果：游戏起来了（启动任务成功）或失败（@p reason 是任务的失败原因）。
    void launchResult(const QString &instanceName, bool started, const QString &reason);

private:
    Tasks::TaskManager *m_tasks = nullptr;
    LaunchCallback m_launch;
    /// 任务号 → 实例名。只在内存里（方案 §6.3「重启」那一条）。
    QHash<Tasks::TaskId, QString> m_watched;
    /// 装好了、已叫启动、还没认领到启动任务的实例。
    QSet<QString> m_launching;
    /// 认领到的启动任务 → 实例名（收尾后也留着，给 `ownsLaunchTask()` 认）。
    QHash<Tasks::TaskId, QString> m_launchTasks;
};
