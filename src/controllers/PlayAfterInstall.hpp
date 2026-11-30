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
 */

#pragma once

#include "tasks/TaskId.hpp"

#include <QHash>
#include <QObject>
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

private:
    Tasks::TaskManager *m_tasks = nullptr;
    LaunchCallback m_launch;
    /// 任务号 → 实例名。只在内存里（方案 §6.3「重启」那一条）。
    QHash<Tasks::TaskId, QString> m_watched;
};
