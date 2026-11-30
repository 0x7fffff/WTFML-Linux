/**
 * @file PlayAfterInstall.cpp
 * @brief 装完就启动的收尾（见 .hpp）。
 */

#include "PlayAfterInstall.hpp"

#include "tasks/TaskManager.hpp"

#include <QCoreApplication>

PlayAfterInstall::PlayAfterInstall(QObject *parent) : QObject(parent) {}

void PlayAfterInstall::setTaskManager(Tasks::TaskManager *tasks) {
    if (m_tasks == tasks) return;
    if (m_tasks != nullptr) m_tasks->disconnect(this);
    m_tasks = tasks;
    if (m_tasks != nullptr) {
        connect(m_tasks, &Tasks::TaskManager::taskFinished, this,
                &PlayAfterInstall::onTaskFinished);
        connect(m_tasks, &Tasks::TaskManager::taskChanged, this, &PlayAfterInstall::onTaskChanged);
    }
}

void PlayAfterInstall::watch(Tasks::TaskId taskId, const QString &instanceName) {
    if (taskId == Tasks::invalidTaskId() || instanceName.isEmpty()) return;
    if (m_watched.contains(taskId)) return;
    m_watched.insert(taskId, instanceName);
}

void PlayAfterInstall::onTaskFinished(Tasks::TaskId id, bool success) {
    const Tasks::TaskSnapshot task = m_tasks != nullptr ? m_tasks->snapshot(id) : Tasks::TaskSnapshot{};
    if (const auto launch = m_launchTasks.constFind(id); launch != m_launchTasks.cend()) {
        emit launchResult(launch.value(), success, success ? QString() : task.errorSummary);
        return;
    }
    const auto it = m_watched.find(id);
    if (it == m_watched.end()) return;
    // 先摘掉再启动：同一个任务重复终态只启动一次（`TaskManager` 本来也只发一次，这一条是兜底）。
    const QString instanceName = it.value();
    m_watched.erase(it);
    if (!success) {
        if (task.state == Tasks::TaskState::Cancelled) {
            emit installCancelled(instanceName);
        } else {
            emit installFailed(instanceName, task.errorSummary);
        }
        return;
    }
    if (!m_launch) return;
    expectLaunch(instanceName);
    m_launch(instanceName);
}

void PlayAfterInstall::expectLaunch(const QString &instanceName) {
    if (instanceName.isEmpty()) return;
    m_launching.insert(instanceName);
    emit launchProgress(instanceName, QString(), -1);
}

void PlayAfterInstall::onTaskChanged(Tasks::TaskId id) {
    if (m_tasks == nullptr) return;
    const Tasks::TaskSnapshot task = m_tasks->snapshot(id);
    if (!Tasks::isActiveState(task.state)) return;  // 终态走 onTaskFinished
    if (const auto it = m_watched.constFind(id); it != m_watched.cend()) {
        emit installProgress(it.value(), Tasks::currentStepOf(task).name, Tasks::percentOf(task),
                             task.state == Tasks::TaskState::Queued);
        return;
    }
    if (task.kind != Tasks::TaskKind::Launch) return;
    QString instanceName = m_launchTasks.value(id);
    if (instanceName.isEmpty()) {
        if (!m_launching.remove(task.targetId)) return;
        instanceName = task.targetId;
        m_launchTasks.insert(id, instanceName);
    }
    emit launchProgress(instanceName, Tasks::currentStepOf(task).name, Tasks::percentOf(task));
}

void PlayAfterInstall::launchReturned(const QString &instanceName) {
    if (!m_launching.remove(instanceName)) return;
    // 早退（没选上实例、别的启动正在半路）不建任务；原因要去任务中心看，照抄宿主那一句。
    emit launchResult(instanceName, false,
                      QCoreApplication::translate("AgentPlayHostImpl", "启动没有完成，原因见任务中心。"));
}
