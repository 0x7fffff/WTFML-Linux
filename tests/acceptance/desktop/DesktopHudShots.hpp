#pragma once
// HUD 小窗（#432，§12.2 新结构）真窗口样张：主窗口藏起来，单独摆一个 HudWindow，灌演示实例。
// 每张截输入条 + 开着的下拉弹层 + 下方浮层合起来那一块屏幕（外扩一圈，看得见阴影）。
// 暮色雪山（出厂默认，深色）：收起 / 下拉打开（在上方）/ 下拉翻到下方（HUD 摆在屏幕上缘）/ 空列表 / 未配置 /
// 登录卡（下方浮层）/ 启动失败（下方浮层，最后拍）；冰川碧湖（浅色）：收起 / 下拉打开。
// 另拍收起态叠在纯白、纯黑、风景三块底上（HUD 后面垫一块窗），深浅两套主题各一组，看半透明胶囊面在亮、暗、
// 花桌面上的样子；再拍一张胶囊带对话浮层叠在风景上。
// 之后换真主窗口拍 B3 那几张：标题栏「切换到 HUD」、设置页「启动时打开」那一行、HUD 默认位置整屏、
// 托盘右键菜单整屏（整屏那两张在 HUD 后面垫一块铺满可用区的纯色窗，不拍到桌面上别的东西，任务栏照常露着）。
// 对话态（#447 A3）另起一个 HudWindow、垫一整块暗色桌面底拍：Thinking（流式 + 停止）/ 工具状态行 / Asking /
// Confirming（另一张浅色底）/ Installing 排队中、百分比 / Failed / Cancelled / 停止后的淡字提示 / 长对话封顶滚动 /
// 往上翻过再来新内容（翻前、来后各一张，位置不动）。对话是演示数据。
// 实例行、登录码是写进界面的演示数据。开发工具，不进启动器。
#include "HudConversation.hpp"
#include "HudWindow.hpp"
#include "MainWindow.hpp"
#include "MicrosoftLoginPrompt.hpp"
#include "OverlayHost.hpp"
#include "Theme.hpp"
#include "TitleBar.hpp"
#include "VersionIcons.hpp"

#include <QAbstractItemView>
#include <QClipboard>
#include <QComboBox>
#include <QDesktopServices>
#include <QGuiApplication>
#include <QJsonObject>
#include <QMenu>
#include <QScrollArea>
#include <QScrollBar>
#include <QScreen>
#include <QSystemTrayIcon>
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
    // 默认位置（§12.1，B3 定）：主屏水平居中、胶囊中线在约三分之一高处。
    const QPoint anchor = HudWindow::defaultAnchor(avail);
    const QPoint topAnchor(avail.center().x(), avail.top() + HudWindow::kHeight);  // 贴屏幕上缘：列表上方放不下
    const auto shotOf = [root](HudWindow *w, const QString &name) {
        QApplication::processEvents();
        QRect area = w->geometry();
        for (QWidget *extra : {w->instancePopup(), w->belowPanel()})
            if (extra != nullptr && extra->isVisible()) area |= extra->geometry();
        area.adjust(-24, -24, 24, 24);
        w->screen()->grabWindow(0, area.x(), area.y(), area.width(), area.height())
            .save(QStringLiteral("%1/i-hud-%2.png").arg(root, name));
    };
    const auto shot = [hud, shotOf](const QString &name) { shotOf(hud, name); };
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
    // 风景底：内置的落日海崖图铺满垫窗（胶囊后面有亮有暗）。
    const auto backWithScene = [hud, backing]() {
        backing->setGeometry(hud->geometry().adjusted(-60, -40, 60, 40));
        QPalette pal = backing->palette();
        pal.setBrush(QPalette::Window, QBrush(QPixmap(QStringLiteral(":/assets/scenes/ocean.jpg"))
                                                  .scaled(backing->size(), Qt::KeepAspectRatioByExpanding,
                                                          Qt::SmoothTransformation)));
        backing->setPalette(pal);
        backing->show();
        hud->raise();
        hud->activateWindow();
    };
    const auto grabGlobal = [screen, root](const QRect &area, const QString &name) {
        QApplication::processEvents();
        screen->grabWindow(0, area.x(), area.y(), area.width(), area.height())
            .save(QStringLiteral("%1/i-hud-%2.png").arg(root, name));
    };
    // 整屏样张的垫底：铺满主屏可用区的页底色窗（不拍到桌面上别的窗口），任务栏留在外面照常露着。
    auto *cover = new QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus |
                                           Qt::WindowStaysOnTopHint);
    cover->setAttribute(Qt::WA_ShowWithoutActivating, true);
    cover->setAutoFillBackground(true);
    QObject::connect(hud, &QObject::destroyed, cover, &QObject::deleteLater);
    // ---- 对话态（A3）：单独一个 HUD，垫一整块桌面底（暗色；确认卡另拍一张浅色） ----
    auto *chat = new HudWindow;
    chat->setWindowFlag(Qt::WindowStaysOnTopHint, true);
    chat->belowPanel()->setWindowFlag(Qt::WindowStaysOnTopHint, true);
    QObject::connect(hud, &QObject::destroyed, chat, &QObject::deleteLater);
    auto *desk = new QWidget(nullptr, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowDoesNotAcceptFocus |
                                          Qt::WindowStaysOnTopHint);
    desk->setAttribute(Qt::WA_ShowWithoutActivating, true);
    desk->setAutoFillBackground(true);
    QObject::connect(hud, &QObject::destroyed, desk, &QObject::deleteLater);
    const auto deskColor = [desk](const QColor &color) {
        QPalette pal = desk->palette();
        pal.setColor(QPalette::Window, color);
        desk->setPalette(pal);
        desk->update();
    };
    const auto say = [chat](const QString &id, bool user, const QString &text, bool streaming = false) {
        AgentView::Message m;
        m.id = id;
        m.user = user;
        m.content = text;
        m.status = streaming ? AgentView::MessageStatus::Streaming : AgentView::MessageStatus::Complete;
        chat->showAgentMessage(m);
    };
    const auto ask = [chat, say](const QString &id, const QString &text) {
        chat->conversation()->beginTurn();  // 等同回车提交（演示不走输入框）
        chat->setAgentStreaming(true);
        say(id, true, text);
    };
    const QString packName = QStringLiteral("机械动力：飞升之上");
    const QJsonObject playCard{
        {QStringLiteral("approvalId"), QStringLiteral("demo")},
        {QStringLiteral("play"),
         QJsonObject{{QStringLiteral("instanceName"), packName},
                     {QStringLiteral("minecraftVersion"), QStringLiteral("1.18.2")},
                     {QStringLiteral("loader"), QJsonObject{{QStringLiteral("type"), QStringLiteral("Forge")},
                                                            {QStringLiteral("version"), QStringLiteral("40.2.4")}}},
                     {QStringLiteral("modpack"), QStringLiteral("Create: Above and Beyond 1.3")},
                     {QStringLiteral("source"), QStringLiteral("CurseForge")},
                     {QStringLiteral("downloadSize"), 412000000.0}}}};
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
        {500, [=]() { shot(QStringLiteral("emerald-dropdown")); reset(true); backWith(Qt::white); }},
        {500, [=]() { shot(QStringLiteral("emerald-on-light")); backWith(Qt::black); }},
        {500, [=]() { shot(QStringLiteral("emerald-on-dark")); backWithScene(); }},
        {500, [=]() { shot(QStringLiteral("emerald-on-scenery")); theme(QStringLiteral("dark")); reset(true); backWith(Qt::white); }},
        {500, [=]() { shot(QStringLiteral("dark-on-light")); backWith(Qt::black); }},
        {500, [=]() { shot(QStringLiteral("dark-on-dark")); backWithScene(); }},
        {500, [=]() { shot(QStringLiteral("dark-on-scenery")); backing->hide(); hud->hide();
                      deskColor(QColor(24, 28, 36)); desk->setGeometry(avail); desk->show();
                      chat->setAgentConfigured(true);
                      chat->setInstances(demoInstances(), QStringLiteral("spring"));
                      chat->setAnchor(anchor);
                      chat->show(); chat->raise(); chat->activateWindow();
                      ask(QStringLiteral("u1"), QStringLiteral("想玩机械动力，整合包那种"));
                      say(QStringLiteral("a1"), false,
                          QStringLiteral("好的。机械动力的整合包里，**飞升之上**（Create: Above and Beyond）最适合入门："),
                          true); }},
        // ---- 对话态（A3） ----
        {800, [=]() { shotOf(chat, QStringLiteral("a3-thinking"));
                      chat->showToolStatus(QStringLiteral("搜索整合包")); }},
        {500, [=]() { shotOf(chat, QStringLiteral("a3-tool"));
                      chat->showToolStatus(QString());
                      say(QStringLiteral("a1"), false,
                          QStringLiteral("好的。机械动力的整合包里，**飞升之上**（Create: Above and Beyond）最适合入门，"
                                         "流程有引导、配方围绕机械动力展开。\n\n"
                                         "它只有 1.18.2 的版本，下载约 400 MB。要装这个吗？"));
                      chat->setAgentStreaming(false); }},
        {500, [=]() { QPalette pal = desk->palette();
                      pal.setBrush(QPalette::Window, QBrush(QPixmap(QStringLiteral(":/assets/scenes/ocean.jpg"))
                                                                .scaled(desk->size(), Qt::KeepAspectRatioByExpanding,
                                                                        Qt::SmoothTransformation)));
                      desk->setPalette(pal); desk->update(); }},
        {500, [=]() { shotOf(chat, QStringLiteral("capsule-panel-on-scenery")); deskColor(QColor(24, 28, 36)); }},
        {400, [=]() { shotOf(chat, QStringLiteral("a3-asking"));
                      ask(QStringLiteral("u2"), QStringLiteral("就装这个"));
                      say(QStringLiteral("a2"), false, QStringLiteral("好的，安装前请确认："));
                      chat->showApproval(playCard);
                      chat->setAgentStreaming(false); }},
        {700, [=]() { shotOf(chat, QStringLiteral("a3-confirm")); deskColor(QColor(240, 242, 245)); }},
        {400, [=]() { shotOf(chat, QStringLiteral("a3-confirm-on-light")); deskColor(QColor(24, 28, 36));
                      chat->conversation()->answerApproval(true); }},
        {600, [=]() { shotOf(chat, QStringLiteral("a3-install-waiting"));
                      chat->setInstallProgress(packName, QStringLiteral("下载模组 (87/212)"), 42); }},
        {500, [=]() { shotOf(chat, QStringLiteral("a3-install-progress"));
                      chat->showAgentFailure(QStringLiteral("下载失败：连接 edge.forgecdn.net 超时。")); }},
        {500, [=]() { shotOf(chat, QStringLiteral("a3-failed"));
                      ask(QStringLiteral("u3"), QStringLiteral("那换 All the Mods 10"));
                      say(QStringLiteral("a3"), false, QStringLiteral("好的，已开始安装 All the Mods 10。"));
                      chat->setAgentStreaming(false);
                      chat->setInstallProgress(QStringLiteral("All the Mods 10"), QStringLiteral("下载游戏本体"), 12);
                      chat->setInstallCancelled(); }},
        {500, [=]() { shotOf(chat, QStringLiteral("a3-cancelled"));
                      // 停止：照 AgentController::onStop 的顺序，先收流、再给控制器那句提示。
                      ask(QStringLiteral("u3s"), QStringLiteral("再推荐一个轻量些的"));
                      say(QStringLiteral("a3s"), false,
                          QStringLiteral("轻量一些的可以看看 **Create: Astral**，模组约 200 个，"), true);
                      chat->conversation()->markStopRequested();
                      chat->setAgentStreaming(false);
                      chat->showNotice(QCoreApplication::translate("AgentController", "已停止生成，已保留收到的部分。")); }},
        {500, [=]() { shotOf(chat, QStringLiteral("a3-stop-notice"));
                      ask(QStringLiteral("u4"), QStringLiteral("帮我比较几个科技整合包"));
                      const QStringList packs{QStringLiteral("机械动力：飞升之上"), QStringLiteral("All the Mods 10"),
                                              QStringLiteral("格雷科技：新视野"), QStringLiteral("Enigmatica 9"),
                                              QStringLiteral("FTB Skies"), QStringLiteral("Create: Astral")};
                      QString body = QStringLiteral("下面几个都偏科技向，按上手难度排：\n\n");
                      for (int i = 0; i < packs.size(); ++i)
                          body += QStringLiteral("%1. **%2**：玩法以自动化产线为主，前期引导较完整，"
                                                 "后期需要规划电力与物流。\n").arg(i + 1).arg(packs.at(i));
                      say(QStringLiteral("a4"), false, body);
                      say(QStringLiteral("u5"), true, QStringLiteral("哪个对新手最友好？"));
                      say(QStringLiteral("a5"), false,
                          QStringLiteral("**机械动力：飞升之上**。任务书一步步带着走，不用先懂电力系统。"));
                      say(QStringLiteral("u6"), true, QStringLiteral("它要多大内存？"));
                      say(QStringLiteral("a6"), false,
                          QStringLiteral("建议给 6 GB。装好后可以在实例设置的「最大内存」里调。"));
                      say(QStringLiteral("u7"), true, QStringLiteral("好，装它"));
                      say(QStringLiteral("a7"), false, QStringLiteral("好的，正在准备安装。"));
                      chat->setAgentStreaming(false); }},
        {700, [=]() { shotOf(chat, QStringLiteral("a3-long"));
                      chat->conversation()->scrollArea()->verticalScrollBar()->setValue(0); }},
        {400, [=]() { shotOf(chat, QStringLiteral("a3-scrolled-up"));
                      say(QStringLiteral("a8"), false,
                          QStringLiteral("补充一句：飞升之上首次进入世界较慢，约需一两分钟，属正常现象。")); }},
        {500, [=]() { shotOf(chat, QStringLiteral("a3-scrolled-new")); chat->hide(); desk->hide();
                      reset(true); hud->show(); hud->raise(); hud->activateWindow();
                      hud->showLaunchFailure(QCoreApplication::translate("MainWindow", "版本不完整")); }},
        // 失败行要 6 秒才自己收，放最后拍，免得混进别的样张。
        // 主窗口这几张临时置顶：后台进程抢不到前台，raise() 压不过桌面上别的窗口（下拉框弹层要一起露出来）。
        {600, [=, &window]() { shot(QStringLiteral("dark-failed")); hud->hide();
                      window.setWindowFlag(Qt::WindowStaysOnTopHint, true); window.showNormal(); window.raise();
                      window.activateWindow(); }},
        // ---- 真主窗口：标题栏右上角「切换到 HUD」（从控件本身取图） ----
        {800, [=, &window]() { window.grab(QRect(0, 0, window.width(), 96))
                                   .save(QStringLiteral("%1/i-hud-titlebar.png").arg(root));
                               // 设置页「个性化」那一页，滚到「启动时打开」那一行。
                               window.ui()->getTabWidget()->setCurrentIndex(MainWindowUI::settingsTabIndex());
                               window.ui()->showSettingsCategory(QStringLiteral("look")); }},
        {600, [=, &window]() { if (QWidget *combo = window.ui()->getStartupViewCombo()) {
                                   for (QWidget *up = combo->parentWidget(); up != nullptr; up = up->parentWidget())
                                       if (auto *area = qobject_cast<QScrollArea *>(up)) { area->ensureWidgetVisible(combo, 0, 120); break; }
                               } }},
        {500, [=, &window]() { if (QWidget *combo = window.ui()->getStartupViewCombo()) {
                                   // 整行（标签在下拉框上方）：内容区整宽，上下各留一点；从控件本身取图。
                                   const QRect box(combo->mapTo(&window, QPoint(0, 0)), combo->size());
                                   QWidget *tabs = window.ui()->getTabWidget();
                                   const QRect content(tabs->mapTo(&window, QPoint(0, 0)), tabs->size());
                                   window.grab(QRect(content.left(), box.top() - 64, content.width(), box.height() + 96))
                                       .save(QStringLiteral("%1/i-hud-settings-row.png").arg(root));
                                   if (auto *open = qobject_cast<QComboBox *>(combo)) open->showPopup();
                               } }},
        {500, [=, &window]() { if (auto *open = qobject_cast<QComboBox *>(window.ui()->getStartupViewCombo())) {
                                   const QRect box(open->mapToGlobal(QPoint(0, 0)), open->size());
                                   // 只取主窗口和弹层之内，别带出窗口外桌面上的东西。
                                   const QRect inside = window.geometry().united(open->view()->window()->geometry());
                                   grabGlobal(box.adjusted(-200, -60, 60, 160).intersected(inside),
                                              QStringLiteral("settings-row-open"));
                                   open->hidePopup();
                               }
                               window.setWindowFlag(Qt::WindowStaysOnTopHint, false);
                               window.ui()->getTabWidget()->setCurrentIndex(MainWindowUI::homeTabIndex());
                               cover->setGeometry(avail); cover->show();
                               window.showHud(); }},
        // ---- 真 HUD 的默认位置（整屏）：W 标、实例图标、▷、输入框、最小化 ----
        {900, [=, &window]() { if (HudWindow *real = window.hudWindow()) real->raise();
                               grabGlobal(screen->geometry(), QStringLiteral("default-fullscreen"));
                               if (QSystemTrayIcon *tray = window.trayIcon()) {
                                   // 照系统托盘菜单的位置：底边贴着托盘图标上缘，右边不出可用区。
                                   const QPoint icon = tray->geometry().isValid() ? tray->geometry().topLeft()
                                                                                  : avail.bottomRight() - QPoint(40, 0);
                                   if (QMenu *menu = tray->contextMenu()) {
                                       const QSize size = menu->sizeHint();
                                       menu->popup(QPoint(qMin(icon.x(), avail.right() - size.width() - 8),
                                                          qMin(icon.y(), avail.bottom()) - size.height()));
                                   }
                               } }},
        // ---- 托盘右键菜单（整屏） ----
        {700, [=, &window]() { grabGlobal(screen->geometry(), QStringLiteral("tray-menu-fullscreen"));
                               if (QSystemTrayIcon *tray = window.trayIcon())
                                   if (QMenu *menu = tray->contextMenu()) menu->hide();
                               cover->hide(); }},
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
