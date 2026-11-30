#pragma once
// HUD 小窗（#432，§12.2 新结构）真窗口样张：主窗口藏起来，单独摆一个 HudWindow，灌演示实例。
// 每张截输入条 + 开着的下拉弹层 + 下方浮层合起来那一块屏幕（外扩一圈，看得见阴影）。
// 暮色雪山（出厂默认，深色）：收起 / 下拉打开（在上方）/ 下拉翻到下方（HUD 摆在屏幕上缘）/ 空列表 / 未配置 /
// 登录卡（下方浮层）/ 启动失败（下方浮层，最后拍）；冰川碧湖（浅色）：收起 / 下拉打开。
// 另拍收起态叠在纯白、纯黑两块底上（HUD 后面垫一块白 / 黑窗），看透明边缘和胶囊面在亮、暗桌面上的样子。
// 实例行、登录码是写进界面的演示数据。开发工具，不进启动器。
#include "HudWindow.hpp"
#include "MainWindow.hpp"
#include "MicrosoftLoginPrompt.hpp"
#include "OverlayHost.hpp"
#include "Theme.hpp"
#include "VersionIcons.hpp"

#include <QClipboard>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QScreen>
#include <QTimer>

namespace HudShots {

inline QList<HudWindow::Instance> demoInstances() {
    const auto row = [](const QString &id, const QString &title, const QString &subtitle) {
        return HudWindow::Instance{id, title, subtitle,
                                   QIcon(VersionIcons::isoBlock(VersionIcons::isoBlockKindFor(title), 52))};
    };
    return {row(QStringLiteral("spring"), QStringLiteral("春日生存"), QStringLiteral("Fabric 1.21.4")),
            row(QStringLiteral("create"), QStringLiteral("机械动力 Create"), QStringLiteral("Forge 1.20.1")),
            row(QStringLiteral("sakura"), QStringLiteral("樱花小屋"), QStringLiteral("Fabric 1.21.1")),
            row(QStringLiteral("shader"), QStringLiteral("光影测试"), QStringLiteral("OptiFine 1.21.1")),
            row(QStringLiteral("atm10"), QStringLiteral("All the Mods 10"), QStringLiteral("NeoForge 1.21.1")),
            row(QStringLiteral("vanilla"), QStringLiteral("1.21.11"), QStringLiteral("原版 1.21.11")),
            row(QStringLiteral("skyblock"), QStringLiteral("空岛生存"), QStringLiteral("Fabric 1.20.4")),
            row(QStringLiteral("redstone"), QStringLiteral("红石实验室"), QStringLiteral("原版 1.21.4")),
            row(QStringLiteral("old"), QStringLiteral("1.12.2 怀旧"), QStringLiteral("Forge 1.12.2"))};
}

inline void run(QApplication &app, MainWindow &window, const QString &root) {
    window.hide();  // HUD 显示时主窗口藏着（方案 §2.2）
    auto *hud = new HudWindow;
    // 置顶（§12.1 HUD 本来就置顶）：桌面上别的窗口挡在那块时，截屏截到的是它们。
    hud->setWindowFlag(Qt::WindowStaysOnTopHint, true);
    hud->belowPanel()->setWindowFlag(Qt::WindowStaysOnTopHint, true);
    QScreen *screen = QGuiApplication::primaryScreen();
    const QRect avail = screen->availableGeometry();
    // 默认位置（§12.1，B3 定）：主屏水平居中、约三分之一高处。
    const QPoint anchor(avail.center().x(), avail.top() + avail.height() / 3 + HudWindow::kHeight);
    const QPoint topAnchor(avail.center().x(), avail.top() + HudWindow::kHeight);  // 贴屏幕上缘：列表上方放不下
    const auto shot = [hud, root](const QString &name) {
        QApplication::processEvents();
        QRect area = hud->geometry();
        for (QWidget *extra : {hud->instancePopup(), hud->belowPanel()})
            if (extra != nullptr && extra->isVisible()) area |= extra->geometry();
        area.adjust(-24, -24, 24, 24);
        hud->screen()->grabWindow(0, area.x(), area.y(), area.width(), area.height())
            .save(QStringLiteral("%1/i-hud-%2.png").arg(root, name));
    };
    const auto theme = [&app](const QString &id) {
        Theme::setSpec(Theme::presetSpec(id));
        Theme::apply(app);
    };
    const auto reset = [hud, anchor](bool configured) {
        hud->collapseList();
        hud->setAgentConfigured(configured);
        hud->setInstances(demoInstances(), QStringLiteral("spring"));
        hud->setAnchor(anchor);
    };
    // 登录卡：拦掉打开浏览器那一发，剪贴板拍完还原（它会把登录码拷进去）。
    auto *noBrowser = new QObject(hud);
    auto *login = new MicrosoftLoginPrompt(hud);
    const QString savedClipboard = QGuiApplication::clipboard()->text();
    const auto openLogin = [hud, login, noBrowser]() {
        QDesktopServices::setUrlHandler(QStringLiteral("https"), noBrowser, "wtfmlHudNoBrowser");
        login->show(hud->overlay(), QStringLiteral("K7QF-M2XD"), QUrl(QStringLiteral("https://www.microsoft.com/link")));
    };
    const auto closeLogin = [hud, login, savedClipboard]() {
        login->close();
        hud->overlay()->closeOverlay();
        QGuiApplication::clipboard()->setText(savedClipboard);
    };
    // 垫在 HUD 后面的纯色窗（只在亮 / 暗桌面那两张里露面）。
    auto *backing = new QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus |
                                             Qt::WindowStaysOnTopHint);
    backing->setAttribute(Qt::WA_ShowWithoutActivating, true);
    backing->setAutoFillBackground(true);
    QObject::connect(hud, &QObject::destroyed, backing, &QObject::deleteLater);
    const auto backWith = [hud, backing](const QColor &color) {
        QPalette pal = backing->palette();
        pal.setColor(QPalette::Window, color);
        backing->setPalette(pal);
        backing->setGeometry(hud->geometry().adjusted(-60, -40, 60, 40));
        backing->show();
        hud->raise();
        hud->activateWindow();
    };
    struct Stage { int delay; std::function<void()> work; };
    auto *stages = new QList<Stage>{
        {100, [=]() { theme(QStringLiteral("dark")); reset(true); hud->show(); hud->raise(); hud->activateWindow(); }},
        {700, [=]() { shot(QStringLiteral("dark-collapsed")); hud->expandList(); }},
        {500, [=]() { shot(QStringLiteral("dark-dropdown")); hud->collapseList(); hud->setAnchor(topAnchor); }},
        {300, [=]() { hud->expandList(); }},
        {500, [=]() { shot(QStringLiteral("dark-dropdown-below")); reset(true); hud->setInstances({}, QString()); hud->expandList(); }},
        {500, [=]() { shot(QStringLiteral("dark-empty")); reset(false); }},
        {400, [=]() { shot(QStringLiteral("dark-unconfigured")); reset(true); openLogin(); }},
        {800, [=]() { shot(QStringLiteral("dark-login")); closeLogin(); theme(QStringLiteral("emerald")); reset(true); }},
        {600, [=]() { shot(QStringLiteral("emerald-collapsed")); hud->expandList(); }},
        {500, [=]() { shot(QStringLiteral("emerald-dropdown")); theme(QStringLiteral("dark")); reset(true); backWith(Qt::white); }},
        {500, [=]() { shot(QStringLiteral("dark-on-light")); backWith(Qt::black); }},
        {500, [=]() { shot(QStringLiteral("dark-on-dark")); backing->hide(); reset(true);
                      hud->showLaunchFailure(QCoreApplication::translate("MainWindow", "版本不完整")); }},
        // 失败行要 6 秒才自己收，放最后拍，免得混进别的样张。
        {600, [=]() { shot(QStringLiteral("dark-failed")); }},
    };
    auto *at = new int(0);
    auto *next = new std::function<void()>;
    *next = [stages, at, next, &app, hud]() {
        if (*at >= stages->size()) {
            QTimer::singleShot(200, &app, [&app, hud]() {
                QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
                hud->deleteLater();
                app.exit(0);
            });
            return;
        }
        const Stage s = stages->at((*at)++);
        QTimer::singleShot(s.delay, hud, [s, next]() { s.work(); (*next)(); });
    };
    QTimer::singleShot(1500, hud, [next]() { (*next)(); });
}

}  // namespace HudShots
