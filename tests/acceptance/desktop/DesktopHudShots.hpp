#pragma once
// HUD 小窗（#432）真窗口样张：主窗口藏起来，单独摆一个 HudWindow，灌演示实例。
// 暮色雪山（出厂默认，深色）拍收起 / 展开 / 空列表 / 未配置 / 启动失败（最后拍）五张，冰川碧湖（浅色）拍收起 / 展开两张；
// 再开着动效连拍展开、收起两段逐帧（hud-anim-*），核对一步改高有没有撕裂。
// 实例行是写进界面的演示数据。开发工具，不进启动器。
#include "Animations.hpp"
#include "HudWindow.hpp"
#include "MainWindow.hpp"
#include "Theme.hpp"
#include "VersionIcons.hpp"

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
    QScreen *screen = QGuiApplication::primaryScreen();
    const QRect avail = screen->availableGeometry();
    const QPoint anchor(avail.center().x(), avail.bottom() - 72);  // 默认位置：主屏底部居中、离底边 72
    const auto shot = [hud, root](const QString &name) {
        QApplication::processEvents();
        const QRect g = hud->geometry();
        hud->screen()->grabWindow(0, g.x(), g.y(), g.width(), g.height())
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
    struct Stage { int delay; std::function<void()> work; };
    auto *stages = new QList<Stage>{
        {100, [=]() { theme(QStringLiteral("dark")); reset(true); hud->show(); hud->raise(); hud->activateWindow(); }},
        {700, [=]() { shot(QStringLiteral("dark-collapsed")); hud->expandList(); }},
        {500, [=]() { shot(QStringLiteral("dark-expanded")); reset(true); hud->setInstances({}, QString()); hud->setAnchor(anchor); }},
        {400, [=]() { shot(QStringLiteral("dark-empty")); reset(false); }},
        {400, [=]() { shot(QStringLiteral("dark-unconfigured")); theme(QStringLiteral("emerald")); reset(true); }},
        {600, [=]() { shot(QStringLiteral("emerald-collapsed")); hud->expandList(); }},
        {500, [=]() { shot(QStringLiteral("emerald-expanded")); theme(QStringLiteral("dark")); reset(true); }},
        // 开着动效连拍：展开（一步改高 + 行逐个浮上）、收起（行先淡出 + 收高）。
        {600, [=]() { Anim::setEnabled(true); hud->expandList(); shot(QStringLiteral("anim-expand-00")); }},
        {30, [=]() { shot(QStringLiteral("anim-expand-01")); }},
        {30, [=]() { shot(QStringLiteral("anim-expand-02")); }},
        {30, [=]() { shot(QStringLiteral("anim-expand-03")); }},
        {40, [=]() { shot(QStringLiteral("anim-expand-04")); }},
        {60, [=]() { shot(QStringLiteral("anim-expand-05")); }},
        {300, [=]() { shot(QStringLiteral("anim-expand-06")); hud->collapseList(); }},
        {40, [=]() { shot(QStringLiteral("anim-collapse-01")); }},
        {50, [=]() { shot(QStringLiteral("anim-collapse-02")); }},
        {60, [=]() { shot(QStringLiteral("anim-collapse-03")); }},
        {300, [=]() { shot(QStringLiteral("anim-collapse-04")); Anim::setEnabled(false); reset(true);
                      hud->showLaunchFailure(QCoreApplication::translate("MainWindow", "版本不完整")); }},
        // 失败行要 6 秒才自己收，放最后拍，免得混进别的样张。
        {400, [=]() { shot(QStringLiteral("dark-failed")); }},
    };
    auto *at = new int(0);
    auto *next = new std::function<void()>;
    *next = [stages, at, next, &app, hud]() {
        if (*at >= stages->size()) {
            QTimer::singleShot(200, &app, [&app, hud]() { hud->deleteLater(); app.exit(0); });
            return;
        }
        const Stage s = stages->at((*at)++);
        QTimer::singleShot(s.delay, hud, [s, next]() { s.work(); (*next)(); });
    };
    QTimer::singleShot(1500, hud, [next]() { (*next)(); });
}

}  // namespace HudShots
