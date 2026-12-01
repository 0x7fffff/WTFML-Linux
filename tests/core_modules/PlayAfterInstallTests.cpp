/**
 * @file PlayAfterInstallTests.cpp
 * @brief 方案 §8：`play.install` 装完就启动那条收尾（假任务账本 + 假启动回调）。
 *
 * 覆盖四格：成功 → 启动一次；失败 / 取消 → 不启动；同一任务重复终态只启动一次；
 * 两个任务交错各管各的。B7 加三格：安装进度与终态的信号、装完那一次启动的进度与结果、
 * 启动早退没建任务时按失败收尾。
 */

#include "Support.hpp"

#include "controllers/PlayAfterInstall.hpp"
#include "tasks/TaskManager.hpp"

#include <QTemporaryDir>
#include <QVariant>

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

/// 记下每个信号收到的参数（core 测试不链 Qt Test，不用 QSignalSpy）。
struct Spies {
    QList<QVariantList> progress, cancelled, failed, launchProgress, launchResult;

    explicit Spies(PlayAfterInstall &a) {
        QObject::connect(&a, &PlayAfterInstall::installProgress, &a,
                         [this](const QString &n, const QString &s, int p, bool w) { progress.append({n, s, p, w}); });
        QObject::connect(&a, &PlayAfterInstall::installCancelled, &a,
                         [this](const QString &n) { cancelled.append({n}); });
        QObject::connect(&a, &PlayAfterInstall::installFailed, &a,
                         [this](const QString &n, const QString &r) { failed.append({n, r}); });
        QObject::connect(&a, &PlayAfterInstall::launchProgress, &a,
                         [this](const QString &n, const QString &s, int p) { launchProgress.append({n, s, p}); });
        QObject::connect(&a, &PlayAfterInstall::launchResult, &a,
                         [this](const QString &n, bool ok, const QString &r) { launchResult.append({n, ok, r}); });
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

    section("PA5. 安装进度、取消、失败都发给 HUD");
    {
        Rig rig;
        Spies spy(rig.afterInstall);
        auto &progress = spy.progress;
        auto &cancelled = spy.cancelled;
        auto &failed = spy.failed;
        const Tasks::TaskId queued = rig.tasks.begin(
            Tasks::TaskKind::Install, QStringLiteral("安装 排队的"), QStringLiteral("排队的"),
            {Tasks::TaskStep{QStringLiteral("下载文件"), Tasks::TaskStepState::Pending, QString()}}, {}, true);
        rig.afterInstall.watch(queued, QStringLiteral("排队的"));
        rig.tasks.setDetail(queued, QStringLiteral("等前一项"));
        check(!progress.isEmpty() && progress.constLast().at(3).toBool(), "PA5 还在排队：waiting 为真");
        rig.tasks.startQueued(queued);
        rig.tasks.setStepState(queued, 0, Tasks::TaskStepState::Running);
        rig.tasks.setProgress(queued, 42, 100);
        const QList<QVariant> last = progress.isEmpty() ? QList<QVariant>() : progress.constLast();
        check(last.size() == 4 && last.at(0).toString() == QStringLiteral("排队的") &&
                  last.at(1).toString() == QStringLiteral("下载文件") && last.at(2).toInt() == 42 &&
                  !last.at(3).toBool(),
              "PA5 开跑之后：实例名、当前步骤原文、百分比", last.isEmpty() ? QString() : last.at(1).toString());
        check(rig.tasks.cancel(queued) && cancelled.size() == 1 && failed.isEmpty() &&
                  cancelled.constFirst().at(0).toString() == QStringLiteral("排队的"),
              "PA5 任务中心取消 → installCancelled，不算失败");

        const Tasks::TaskId broken = rig.installTask(QStringLiteral("坏的"));
        rig.afterInstall.watch(broken, QStringLiteral("坏的"));
        check(rig.tasks.fail(broken, QStringLiteral("磁盘满了")) && failed.size() == 1 &&
                  failed.constFirst().at(1).toString() == QStringLiteral("磁盘满了"),
              "PA5 失败 → installFailed，带任务的失败原因");

        const int before = progress.size();
        const Tasks::TaskId other = rig.installTask(QStringLiteral("别人的"));
        rig.tasks.setProgress(other, 1, 2);
        check(progress.size() == before, "PA5 没盯着的任务不发进度");
    }

    section("PA6. 装完那一次启动：进度跟着新建的 Launch 任务，成功 / 失败都有结果");
    {
        Rig rig;
        Spies spy(rig.afterInstall);
        auto &launchProgress = spy.launchProgress;
        auto &launchResult = spy.launchResult;
        // 装之前就有一项别的实例的启动在跑：不认领。
        const Tasks::TaskId unrelated = rig.tasks.begin(Tasks::TaskKind::Launch, QStringLiteral("启动 别的"),
                                                        QStringLiteral("别的"));
        const Tasks::TaskId install = rig.installTask(QStringLiteral("新实例"));
        rig.afterInstall.watch(install, QStringLiteral("新实例"));
        rig.tasks.succeed(install);
        check(launchProgress.size() == 1 && launchProgress.constFirst().at(0).toString() == QStringLiteral("新实例") &&
                  launchProgress.constFirst().at(2).toInt() == -1,
              "PA6 装成功那一刻：先报「启动 新实例」（不确定进度）");
        rig.tasks.setProgress(unrelated, 1, 2);
        check(launchProgress.size() == 1 && !rig.afterInstall.ownsLaunchTask(unrelated), "PA6 别的实例的启动不认领");
        const Tasks::TaskId launch = rig.tasks.begin(
            Tasks::TaskKind::Launch, QStringLiteral("启动 新实例"), QStringLiteral("新实例"),
            {Tasks::TaskStep{QStringLiteral("校验登录状态"), Tasks::TaskStepState::Running, QString()},
             Tasks::TaskStep{QStringLiteral("检查启动文件"), Tasks::TaskStepState::Pending, QString()}});
        check(rig.afterInstall.ownsLaunchTask(launch) && launchProgress.size() == 2 &&
                  launchProgress.constLast().at(1).toString() == QStringLiteral("校验登录状态"),
              "PA6 新建的启动任务认领上，进度带步骤原文");
        rig.tasks.setStepState(launch, 0, Tasks::TaskStepState::Done);
        rig.tasks.setStepState(launch, 1, Tasks::TaskStepState::Running);
        check(launchProgress.constLast().at(1).toString() == QStringLiteral("检查启动文件") &&
                  launchProgress.constLast().at(2).toInt() == 50,
              "PA6 走到第二步：50%", QString::number(launchProgress.constLast().at(2).toInt()));
        rig.tasks.succeed(launch);
        check(launchResult.size() == 1 && launchResult.constFirst().at(1).toBool(), "PA6 启动任务成功 → 起来了");
        rig.afterInstall.launchReturned(QStringLiteral("新实例"));
        check(launchResult.size() == 1, "PA6 认领过的那一次，回调返回时不再补一发");

        const Tasks::TaskId install2 = rig.installTask(QStringLiteral("起不来"));
        rig.afterInstall.watch(install2, QStringLiteral("起不来"));
        rig.tasks.succeed(install2);
        const Tasks::TaskId launch2 =
            rig.tasks.begin(Tasks::TaskKind::Launch, QStringLiteral("启动 起不来"), QStringLiteral("起不来"));
        rig.tasks.fail(launch2, QStringLiteral("找不到 Java"));
        check(launchResult.size() == 2 && !launchResult.constLast().at(1).toBool() &&
                  launchResult.constLast().at(2).toString() == QStringLiteral("找不到 Java"),
              "PA6 启动任务失败 → 结果为失败，带原因");
    }

    section("PA7. 启动早退一个任务都没建：按失败收尾");
    {
        Rig rig;
        Spies spy(rig.afterInstall);
        auto &launchResult = spy.launchResult;
        const Tasks::TaskId install = rig.installTask(QStringLiteral("早退"));
        rig.afterInstall.watch(install, QStringLiteral("早退"));
        rig.tasks.succeed(install);
        rig.afterInstall.launchReturned(QStringLiteral("早退"));
        check(launchResult.size() == 1 && !launchResult.constFirst().at(1).toBool() &&
                  !launchResult.constFirst().at(2).toString().isEmpty(),
              "PA7 回调返回时还没认领到启动任务 → 失败，带兜底原因");
        rig.afterInstall.launchReturned(QStringLiteral("早退"));
        check(launchResult.size() == 1, "PA7 只收一次尾");
    }
}
