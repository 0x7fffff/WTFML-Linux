/**
 * @file PlayAfterInstallTests.cpp
 * @brief 方案 §8：`play.install` 装完就启动那条收尾（假任务账本 + 假启动回调）。
 *
 * 覆盖四格：成功 → 启动一次；失败 / 取消 → 不启动；同一任务重复终态只启动一次；
 * 两个任务交错各管各的。
 */

#include "Support.hpp"

#include "controllers/PlayAfterInstall.hpp"
#include "tasks/TaskManager.hpp"

#include <QTemporaryDir>

namespace {

struct Rig {
    QTemporaryDir dir;
    Tasks::TaskManager tasks;
    PlayAfterInstall afterInstall;
    QStringList launched;

    Rig() {
        tasks.setHistoryPath(dir.filePath(QStringLiteral("wtfml.tasks")));
        afterInstall.setTaskManager(&tasks);
        afterInstall.setLaunchCallback([this](const QString &instanceName) {
            launched.append(instanceName);
        });
    }

    Tasks::TaskId installTask(const QString &name) {
        return tasks.begin(Tasks::TaskKind::Install, QStringLiteral("安装 %1").arg(name), name);
    }
};

}  // namespace

void runPlayAfterInstallTests() {
    section("PA1. 装成功 → 启动一次；没结束之前不启动");
    {
        Rig rig;
        const Tasks::TaskId task = rig.installTask(QStringLiteral("装完就启动"));
        rig.afterInstall.watch(task, QStringLiteral("装完就启动"));
        check(rig.afterInstall.watching(task) && rig.afterInstall.pendingCount() == 1,
              "PA1 记下这一条");
        check(rig.launched.isEmpty(), "PA1 任务还没结束，不启动");
        check(rig.tasks.succeed(task), "PA1 任务收尾为成功");
        check(rig.launched == QStringList{QStringLiteral("装完就启动")},
              "PA1 成功 → 启动那个实例（名字原样交回）", rig.launched.join(QLatin1Char(',')));
        check(rig.afterInstall.pendingCount() == 0, "PA1 收尾后这条记录摘掉了");
    }

    section("PA2. 失败与取消都不启动");
    {
        Rig rig;
        const Tasks::TaskId failed = rig.installTask(QStringLiteral("失败的"));
        const Tasks::TaskId cancelled = rig.installTask(QStringLiteral("取消的"));
        rig.afterInstall.watch(failed, QStringLiteral("失败的"));
        rig.afterInstall.watch(cancelled, QStringLiteral("取消的"));
        check(rig.tasks.fail(failed, QStringLiteral("磁盘满了")), "PA2 一个失败");
        check(rig.tasks.cancel(cancelled), "PA2 一个在任务中心被取消");
        check(rig.launched.isEmpty(), "PA2 失败与取消都不启动",
              rig.launched.join(QLatin1Char(',')));
        check(rig.afterInstall.pendingCount() == 0, "PA2 两条记录都收掉了");
    }

    section("PA3. 同一任务重复终态只启动一次");
    {
        Rig rig;
        const Tasks::TaskId task = rig.installTask(QStringLiteral("重复"));
        rig.afterInstall.watch(task, QStringLiteral("重复"));
        rig.tasks.succeed(task);
        // 重复的那一发（换会话、重复回调之类）：账本本身只发一次，这一条是兜底。
        rig.afterInstall.onTaskFinished(task, true);
        rig.afterInstall.onTaskFinished(task, false);
        check(rig.launched.size() == 1, "PA3 只启动一次", QString::number(rig.launched.size()));
        check(rig.launched.constFirst() == QStringLiteral("重复"), "PA3 启动的还是那一个");
    }

    section("PA4. 两个任务交错，各管各的");
    {
        Rig rig;
        const Tasks::TaskId first = rig.installTask(QStringLiteral("先装的"));
        const Tasks::TaskId second = rig.installTask(QStringLiteral("后装的"));
        rig.afterInstall.watch(first, QStringLiteral("先装的"));
        rig.afterInstall.watch(second, QStringLiteral("后装的"));
        check(rig.tasks.succeed(second), "PA4 后装的那个先结束");
        check(rig.launched == QStringList{QStringLiteral("后装的")},
              "PA4 只启动它自己", rig.launched.join(QLatin1Char(',')));
        check(rig.afterInstall.watching(first), "PA4 另一个还在等");
        check(rig.tasks.fail(first, QStringLiteral("校验失败")), "PA4 先装的那个失败");
        check(rig.launched == QStringList{QStringLiteral("后装的")},
              "PA4 失败的那个不启动、也不影响已经启动的那一个",
              rig.launched.join(QLatin1Char(',')));
        check(rig.afterInstall.pendingCount() == 0, "PA4 两条都收完了");
    }
}
