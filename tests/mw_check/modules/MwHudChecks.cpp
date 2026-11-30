/**
 * @file MwHudChecks.cpp
 * @brief 真 MainWindow 上的 HUD 接线：两种形态互斥、自动展开、托盘、置顶、默认位置、▷、登录卡、「启动后」。
 *
 * HudWindow 本身（外形、列表、拖动、临时挪位）在 ui_check 的 UiHudChecks 里量，这里只量它和主窗口之间那几条线。
 */

#include "Support.hpp"

#include "HudWindow.hpp"
#include "InlineMessage.hpp"
#include "MicrosoftLoginPrompt.hpp"
#include "OverlayHost.hpp"
#include "TitleBar.hpp"
#include "auth/AccountStore.hpp"
#include "controllers/AgentController.hpp"
#include "controllers/LaunchController.hpp"
#include "settings/LauncherSettings.hpp"
#include "util/AppPaths.hpp"

#include <QCloseEvent>
#include <QMenu>
#include <QScreen>
#include <QSystemTrayIcon>

namespace {

bool waitUntil(const std::function<bool()> &done, int timeoutMs = 5000) {
    QElapsedTimer clock;
    clock.start();
    while (!done() && clock.elapsed() < timeoutMs) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return done();
}

void settle() {
    for (int i = 0; i < 3; ++i) QCoreApplication::processEvents();
}

/// 一个"看起来已安装"的实例：installedVersions() 只认 <id>/<id>.jar。
void writeInstance(const QString &id) {
    const QString dir = AppPaths::versionDir(id);
    QDir().mkpath(dir);
    writeFileAt(dir + QLatin1Char('/') + id + QStringLiteral(".json"),
                QJsonDocument(QJsonObject{{QStringLiteral("id"), id},
                                          {QStringLiteral("type"), QStringLiteral("release")}})
                    .toJson(QJsonDocument::Compact));
    writeFileAt(dir + QLatin1Char('/') + id + QStringLiteral(".jar"), QByteArrayLiteral("hud-jar"));
}

/// 主覆盖层上那条提示的框（没有就是空）。
InlineMessageBox *promptOn(OverlayHost *overlay) {
    return overlay->findChild<InlineMessageBox *>();
}

}  // namespace

int MwHudChecks(QApplication &app) {
    Q_UNUSED(app);
    const QString idA = QStringLiteral("1.20.1-HudA");
    const QString idB = QStringLiteral("1.21-HudB");
    writeInstance(idA);
    writeInstance(idB);
    {
        LauncherSettings seed;
        seed.setStartupView(StartupView::Hud);
        // 拔掉副屏之后留下的位置：不在任何屏幕上。
        seed.setHudAnchor(QPoint(-99999, -99999));
    }

    MainWindow window;
    HudWindow *hud = window.hudWindow();
    OverlayHost *overlay = window.ui()->overlay();
    check(hud != nullptr && window.trayIcon() != nullptr, "HUD-0 主窗口建好时 HUD 与托盘图标都在");
    if (hud == nullptr || window.trayIcon() == nullptr) return 0;

    // ---------- 启动时打开 HUD：设置行 ↔ 存储 ----------
    check(window.startsInHud(), "HUD-1 「启动时打开」存的是 HUD 时 startsInHud() 为真");
    QComboBox *startup = window.ui()->getStartupViewCombo();
    check(startup != nullptr && startup->currentData().toString() == QStringLiteral("hud"),
          "HUD-1 设置页「启动时打开」那一行读出存储里的 HUD",
          startup != nullptr ? startup->currentData().toString() : QString());
    if (startup != nullptr) {
        startup->setCurrentIndex(startup->findData(QStringLiteral("full")));
        check(LauncherSettings().startupView() == StartupView::Full && !window.startsInHud(),
              "HUD-1 设置行改成「完整界面」：另起一个读盘者读到 Full");
        startup->setCurrentIndex(startup->findData(QStringLiteral("hud")));
        check(LauncherSettings().startupView() == StartupView::Hud, "HUD-1 改回 HUD 也落盘");
    }

    // ---------- 显示 HUD：默认位置、置顶、不占任务栏 ----------
    window.showHud();
    settle();
    check(hud->isVisible() && !window.isVisible() && window.activeSurface() == hud,
          "HUD-2 showHud：HUD 显示、完整界面藏着、当前形态是 HUD");
    const QRect avail = window.screen()->availableGeometry();
    check(hud->anchor() == HudWindow::defaultAnchor(avail),
          "HUD-2 存下的位置不在任何屏幕上：回到默认位置",
          QStringLiteral("%1,%2").arg(hud->anchor().x()).arg(hud->anchor().y()));
    check(hud->anchor().x() == avail.left() + avail.width() / 2 &&
              hud->anchor().y() - HudWindow::kHeight / 2 == avail.top() + avail.height() / 3,
          "HUD-2 默认位置：水平居中，胶囊中线在可用区高度三分之一处");
    check(hud->windowFlags().testFlag(Qt::Tool) && hud->isPinned(),
          "HUD-2 HUD 是工具窗（不占任务栏按钮）且置顶");

    // ---------- 拖动后记住位置 ----------
    const QPoint dragged = HudWindow::defaultAnchor(avail) + QPoint(-30, 40);
    hud->setAnchor(dragged);
    emit hud->dragFinished();
    check(LauncherSettings().hudAnchor() == dragged, "HUD-3 拖动结束：位置落盘");

    // ---------- 展开 / 收起互斥 ----------
    window.expandToFull();
    settle();
    check(window.isVisible() && !hud->isVisible() && window.activeSurface() == &window,
          "HUD-4 expandToFull：完整界面显示、HUD 藏起");
    QAbstractButton *hudSwitch = window.ui()->titleBar()->hudButton();
    check(hudSwitch != nullptr && hudSwitch->isEnabled(), "HUD-4 标题栏有「切换到 HUD」且可点");
    if (hudSwitch != nullptr) hudSwitch->click();
    settle();
    check(hud->isVisible() && !window.isVisible(), "HUD-4 点「切换到 HUD」回到 HUD");
    check(hud->anchor() == dragged, "HUD-4 再次显示时仍在拖过去的位置");

    // ---------- 自动展开 ----------
    overlay->openPage(QStringLiteral("hud-probe-page"));
    settle();
    check(window.isVisible() && !hud->isVisible(), "HUD-5 HUD 显示时主覆盖层开页 → 自动展开完整界面");
    overlay->closeOverlay();
    settle();

    window.showHud();
    settle();
    bool expandedBeforeLoop = false;
    bool switchDisabled = false;
    QTimer::singleShot(50, &window, [&] {
        expandedBeforeLoop = window.isVisible() && !hud->isVisible();
        switchDisabled = hudSwitch != nullptr && !hudSwitch->isEnabled();
        if (InlineMessageBox *box = promptOn(overlay)) box->reject();
    });
    QTimer::singleShot(3000, &window, [&] {  // 兜底：别让嵌套循环卡死整个模块
        if (InlineMessageBox *box = promptOn(overlay)) box->reject();
    });
    InlineMessage::information(overlay, QStringLiteral("hud-probe"), QStringLiteral("body"));
    settle();
    check(expandedBeforeLoop, "HUD-5 HUD 显示时主覆盖层弹提示：等回答期间完整界面已显示");
    check(switchDisabled, "HUD-5 提示开着时「切换到 HUD」置灰");
    check(hudSwitch != nullptr && hudSwitch->isEnabled(), "HUD-5 提示收掉后「切换到 HUD」恢复可点");

    // 收在托盘里的 HUD 也一样展开。
    window.showHud();
    settle();
    emit hud->minimizeRequested();
    settle();
    overlay->openPage(QStringLiteral("hud-probe-page-2"));
    settle();
    check(window.isVisible() && !hud->isVisible(), "HUD-5 HUD 收在托盘时主覆盖层开页 → 也展开完整界面");
    overlay->closeOverlay();
    settle();

    // ---------- 托盘 ----------
    window.showHud();
    settle();
    emit hud->minimizeRequested();
    settle();
    check(!hud->isVisible() && !window.isVisible(), "HUD-6 HUD 的「–」：收进托盘，两种界面都不显示");
    emit window.trayIcon()->activated(QSystemTrayIcon::Trigger);
    settle();
    check(hud->isVisible() && !window.isVisible(), "HUD-6 托盘左键：回到收起前的 HUD");

    window.expandToFull();
    settle();
    emit window.ui()->titleBar()->minimizeRequested();
    settle();
    check(!window.isVisible() && !window.isMinimized() && !hud->isVisible(),
          "HUD-6 完整界面的最小化：收进托盘（藏起而不是最小化到任务栏）");
    emit window.trayIcon()->activated(QSystemTrayIcon::Trigger);
    settle();
    check(window.isVisible() && !hud->isVisible(), "HUD-6 托盘左键：回到收起前的完整界面");

    // 系统那边的最小化（任务栏按钮、Win+M、Win+↓）：同样收进托盘，恢复时不带「最小化」。
    for (const bool maximized : {false, true}) {
        const QString tag = maximized ? QStringLiteral("（之前最大化）") : QString();
        window.setWindowState(maximized ? Qt::WindowMaximized : Qt::WindowNoState);
        settle();
        window.setWindowState(window.windowState() | Qt::WindowMinimized);
        settle();
        check(!window.isVisible() && !hud->isVisible() && window.trayIcon() != nullptr,
              QStringLiteral("HUD-6 系统最小化完整界面：藏起来收进托盘%1").arg(tag));
        emit window.trayIcon()->activated(QSystemTrayIcon::Trigger);
        settle();
        check(window.isVisible() && !window.isMinimized() && window.isMaximized() == maximized,
              QStringLiteral("HUD-6 托盘恢复：不是最小化，最大化与否照旧%1").arg(tag),
              QStringLiteral("state %1").arg(int(window.windowState())));
    }
    window.setWindowState(Qt::WindowNoState);
    settle();

    QStringList menuTexts;
    if (QMenu *menu = window.trayIcon()->contextMenu()) {
        for (QAction *action : menu->actions()) {
            if (!action->isSeparator()) menuTexts.append(action->text());
        }
    }
    check(menuTexts == QStringList({QStringLiteral("打开 HUD"), QStringLiteral("打开完整界面"),
                                    QStringLiteral("退出")}),
          "HUD-6 托盘右键菜单：打开 HUD / 打开完整界面 / 退出", menuTexts.join(QLatin1Char('|')));

    // ---------- 游戏运行期间取消置顶 ----------
    window.showHud();
    settle();
    window.syncHudPinnedForTest(1);
    check(!hud->isPinned() && hud->isVisible(), "HUD-7 有游戏在跑：HUD 取消置顶，仍显示");
    window.syncHudPinnedForTest(0);
    check(hud->isPinned() && hud->isVisible(), "HUD-7 游戏全部退出：恢复置顶");

    // ---------- 智能体配置状态 ----------
    AgentController *agent = window.agentController();
    emit agent->configuredChanged(true);
    check(hud->agentConfigured(), "HUD-8 configuredChanged(true)：HUD 输入框可写");
    emit agent->configuredChanged(false);
    check(!hud->agentConfigured(), "HUD-8 configuredChanged(false)：HUD 输入框回到只读");

    // ---------- 没账号：登录卡摆在 HUD 里 ----------
    QMetaObject::invokeMethod(&window, "onDeviceCodeReady", Qt::DirectConnection,
                              Q_ARG(QString, QStringLiteral("HUDCODE1")),
                              Q_ARG(QUrl, QUrl(QStringLiteral("https://example.invalid/device"))),
                              Q_ARG(int, 900));
    settle();
    check(hud->isVisible() && !window.isVisible() && hud->overlay()->promptOpen() && !overlay->isOpen(),
          "HUD-9 HUD 显示时登录卡摆在 HUD 自己的覆盖层，不展开完整界面");
    if (auto *prompt = window.findChild<MicrosoftLoginPrompt *>()) {
        emit prompt->cancelled();
        prompt->close();
    }
    if (hud->overlay()->isOpen()) hud->overlay()->closeOverlay();
    settle();

    // ---------- ▷ → launchInstance ----------
    QString accountError;
    check(AccountStore::addOffline(QStringLiteral("HudTester"), &accountError), "HUD-10 加一个离线账号", accountError);
    check(waitUntil([&] { return hud->instanceCount() == 2; }), "HUD-10 两个实例灌进 HUD",
          QString::number(hud->instanceCount()));
    QComboBox *combo = window.ui()->getInstalledVersionCombo();
    auto *launch = window.findChild<LaunchController *>();
    check(combo != nullptr && launch != nullptr, "HUD-10 下拉框与启动控制器都在");
    if (combo != nullptr && launch != nullptr) {
        const QString target = combo->currentData().toString() == idA ? idB : idA;
        // 把那面"启动正走在半路"的旗立起来：onStartButtonClicked() 走到开头就返回，不真起游戏。
        launch->setStartingForTest(true);
        emit hud->launchRequested(target);
        check(hud->isStarting(), "HUD-10 点 ▷ 之后 HUD 立刻进入启动中");
        check(waitUntil([&] { return !hud->isStarting(); }), "HUD-10 启动那一趟走完，HUD 退出启动中");
        check(combo->currentData().toString() == target, "HUD-10 ▷ 走 launchInstance：下拉框切到那个实例",
              combo->currentData().toString());
        launch->setStartingForTest(false);
    }

    // ---------- 「启动后」作用在当前形态上 ----------
    QComboBox *behaviour = window.ui()->getLauncherBehaviourCombo();
    for (const LauncherBehaviour mode : {LauncherBehaviour::Minimize, LauncherBehaviour::CloseAndRestore}) {
        int row = behaviour == nullptr ? -1 : behaviour->findData(QVariant::fromValue(mode));
        if (row < 0 && behaviour != nullptr) row = behaviour->findData(int(mode));
        check(row >= 0, "HUD-11 「启动后」下拉里有这一档", QString::number(int(mode)));
        if (row < 0) continue;
        behaviour->setCurrentIndex(row);
        window.showHud();
        settle();
        window.applyLauncherBehaviourAfterLaunchForTest();
        settle();
        check(!hud->isVisible() && !window.isVisible(), "HUD-11 HUD 是当前形态时「启动后」把 HUD 收起",
              QString::number(int(mode)));
        window.restoreFromTray();
        settle();
        check(hud->isVisible() && !window.isVisible(), "HUD-11 恢复（托盘 / 游戏退出）回到 HUD",
              QString::number(int(mode)));
    }

    // ---------- HUD 收到关窗事件 → 主窗口 closeEvent ----------
    if (launch != nullptr) {
        window.showHud();
        settle();
        // 启动正在半路：closeEvent 会问「正在启动」，答「继续启动」就不关。
        launch->setStartingForTest(true);
        QString heading;
        QTimer::singleShot(50, &window, [&] {
            InlineMessageBox *box = promptOn(overlay);
            if (box == nullptr) return;
            if (auto *title = box->findChild<QLabel *>(InlineMessageBox::titleLabelName())) heading = title->text();
            if (auto *keep = box->findChild<QPushButton *>(InlineMessageBox::buttonName(1))) keep->click();
        });
        QTimer::singleShot(3000, &window, [&] {
            if (InlineMessageBox *box = promptOn(overlay)) box->reject();
        });
        QCloseEvent closeEvent;
        QCoreApplication::sendEvent(hud, &closeEvent);
        settle();
        check(heading.contains(QStringLiteral("正在启动")),
              "HUD-12 向 HUD 发关窗事件：走到主窗口 closeEvent（问「正在启动」）", heading);
        check(window.isVisible(), "HUD-12 要确认时自动展开完整界面；答「继续启动」后不退出");
        launch->setStartingForTest(false);
    }

    window.expandToFull();
    settle();
    return 0;
}
