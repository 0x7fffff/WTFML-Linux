/**
 * @file PlayAfterInstall.cpp
 * @brief 装完就启动的收尾（见 .hpp）。
 */

#include "PlayAfterInstall.hpp"

#include "tasks/TaskManager.hpp"

PlayAfterInstall::PlayAfterInstall(QObject *parent) : QObject(parent) {}

void PlayAfterInstall::setTaskManager(Tasks::TaskManager *tasks) {
    if (m_tasks == tasks) return;
    if (m_tasks != nullptr) m_tasks->disconnect(this);
    m_tasks = tasks;
    if (m_tasks != nullptr) {
        connect(m_tasks, &Tasks::TaskManager::taskFinished, this,
                &PlayAfterInstall::onTaskFinished);
    }
}

void PlayAfterInstall::watch(Tasks::TaskId taskId, const QString &instanceName) {
    if (taskId == Tasks::invalidTaskId() || instanceName.isEmpty()) return;
    if (m_watched.contains(taskId)) return;
    m_watched.insert(taskId, instanceName);
}

void PlayAfterInstall::onTaskFinished(Tasks::TaskId id, bool success) {
    const auto it = m_watched.find(id);
    if (it == m_watched.end()) return;
    // 先摘掉再启动：同一个任务重复终态只启动一次（`TaskManager` 本来也只发一次，这一条是兜底）。
    const QString instanceName = it.value();
    m_watched.erase(it);
    if (!success || !m_launch) return;
    m_launch(instanceName);
}
