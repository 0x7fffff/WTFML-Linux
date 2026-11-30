// HUD 小窗（#432）：只测 HudWindow 本身，不立主窗口（接线在 MwHudChecks）。
// 覆盖方案 §8 UiHudChecks 第 1、2、3、4、6 条（按 §12.2 的新结构：窗口只是一条输入条、实例列表是下拉弹层、
// 登录卡和失败原因在下方浮层），以及 §12 P2 改的最小化按钮（只发信号）与关窗；
// 第 5 条（对话态）归 A3，第 7 条（表面登记）由 wtfml.surface-registry 和 sweep 验。
#include "Support.hpp"
#include "AgentPage.hpp"
#include "HudWindow.hpp"
#include "MicrosoftLoginPrompt.hpp"
#include "OverlayHost.hpp"

#include <QAbstractButton>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QImage>
#include <QMouseEvent>
#include <QScreen>
#include <QEventLoop>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
#include <QScreen>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>

namespace {
QList<HudWindow::Instance> sampleInstances(int count) {
    QList<HudWindow::Instance> rows;
    for (int i = 0; i < count; ++i) {
        rows.append(HudWindow::Instance{QStringLiteral("inst-%1").arg(i), QStringLiteral("实例 %1").arg(i),
                     QStringLiteral("Fabric 1.21.%1").arg(i), QIcon()});
    }
    return rows;
}

void pump() {
    for (int i = 0; i < 4; ++i) QApplication::processEvents();
}

void key(QWidget *target, int code, Qt::KeyboardModifiers mods = Qt::NoModifier) {
    QKeyEvent press(QEvent::KeyPress, code, mods, code == Qt::Key_Space ? QStringLiteral(" ") : QString());
    QApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, code, mods);
    QApplication::sendEvent(target, &release);
}

void leftClick(QWidget *target) {
    const QPoint at = target->rect().center();
    const QPoint global = target->mapToGlobal(at);
    QMouseEvent press(QEvent::MouseButtonPress, at, global, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(target, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, at, global, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(target, &release);
}

QAbstractButton *rowFor(HudWindow &hud, const QString &id) {
    for (QAbstractButton *b : hud.findChildren<QAbstractButton *>(QStringLiteral("hudInstanceRow")))
        if (b->property("hudInstanceId").toString() == id && b->parentWidget() != nullptr) return b;
    return nullptr;
}

QRect available() { return QGuiApplication::primaryScreen()->availableGeometry(); }

/// B3 的默认位置：屏幕约三分之一高处。上方放得下列表、下方放得下登录卡。
void placeDefault(HudWindow &hud) {
    const QRect a = available();
    hud.setAnchor(QPoint(a.center().x(), a.top() + a.height() / 3 + HudWindow::kHeight));
}

QString rectText(const QRect &r) {
    return QStringLiteral("%1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height());
}
}  // namespace

int UiHudChecks(QApplication &app) {
    Q_UNUSED(app);
    // ---- 外框：窗口就是一条输入条，宽高恒定、置顶、不占任务栏按钮（§12.1 托盘） ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(3), QStringLiteral("inst-0"));
        hud.setAnchor(QPoint(800, 900));
        hud.show();
        pump();
        check(hud.width() == HudWindow::kWidth && hud.minimumWidth() == HudWindow::kWidth &&
                  hud.maximumWidth() == HudWindow::kWidth,
              "HUD 宽恒为胶囊宽", QString::number(hud.width()));
        // 外形是第一版那条胶囊：无边框透明底（分层窗口挂不上 DWM 背板），不铺风景。
        check(hud.windowFlags().testFlag(Qt::FramelessWindowHint) && hud.testAttribute(Qt::WA_TranslucentBackground),
              "HUD 无边框、透明底（不挂 DWM 背板）");
        {
            const QImage img = hud.grab().toImage();
            const int w = img.width() - 1, h = img.height() - 1;
            const bool cornersClear = qAlpha(img.pixel(0, 0)) == 0 && qAlpha(img.pixel(w, 0)) == 0 &&
                                      qAlpha(img.pixel(0, h)) == 0 && qAlpha(img.pixel(w, h)) == 0;
            check(cornersClear, "胶囊外的四角全透明（没有风景、没有底）",
                  QStringLiteral("%1 %2 %3 %4").arg(qAlpha(img.pixel(0, 0))).arg(qAlpha(img.pixel(w, 0)))
                      .arg(qAlpha(img.pixel(0, h))).arg(qAlpha(img.pixel(w, h))));
            check(qAlpha(img.pixel(img.width() / 2, 2)) == 255 && qAlpha(img.pixel(img.width() / 2, h - 2)) == 255,
                  "胶囊面不透明（单独浮在桌面上也看得清）");
        }
        check(hud.height() == HudWindow::kHeight && hud.minimumHeight() == hud.maximumHeight(),
              "HUD 高恒为一条输入条", QString::number(hud.height()));
        check(hud.windowTitle() == QStringLiteral("WTFML"), "窗口标题是 WTFML", hud.windowTitle());
        check(!(hud.windowFlags() & Qt::WindowMaximizeButtonHint), "HUD 没有最大化框（双击不放大）");
        check((hud.windowFlags() & Qt::WindowType_Mask) == Qt::Tool, "HUD 是工具窗：不占任务栏按钮（最小化收进托盘，§12.1）");
        check(hud.isPinned() && hud.windowFlags().testFlag(Qt::WindowStaysOnTopHint), "HUD 默认置顶（§12.1）");
        hud.setPinned(false);
        pump();
        check(!hud.isPinned() && !hud.windowFlags().testFlag(Qt::WindowStaysOnTopHint) && hud.isVisible(),
              "取消置顶：标志去掉，窗口不因换标志藏起来");
        hud.setPinned(true);
        pump();
        check(hud.isPinned() && hud.windowFlags().testFlag(Qt::WindowStaysOnTopHint) && hud.isVisible(), "恢复置顶");
        check(hud.anchor() == QPoint(800, 900), "锚点 = 输入条底边中点，摆在哪就在哪",
              QStringLiteral("%1,%2").arg(hud.anchor().x()).arg(hud.anchor().y()));
        check(hud.findChild<QWidget *>(QStringLiteral("hudQuit")) == nullptr, "输入条上没有 ✕（§12 P2 改）");
        auto *chip = hud.findChild<QAbstractButton *>(QStringLiteral("hudInstanceChip"));
        check(chip != nullptr && chip->isVisible() && chip->text().isEmpty(), "条上只有当前实例的图标，不写名字");
        check(chip != nullptr && chip->toolTip() == QStringLiteral("实例 0"), "实例图标悬停提示实例名",
              chip != nullptr ? chip->toolTip() : QString());
        auto *brand = hud.findChild<QAbstractButton *>(QStringLiteral("hudBrand"));
        check(brand != nullptr && brand->toolTip() == HudWindow::tr("打开完整界面") &&
                  brand->accessibleName() == HudWindow::tr("打开完整界面"),
              "品牌标悬停提示 / 无障碍名「打开完整界面」", brand != nullptr ? brand->toolTip() : QString());
        check(hud.belowPanel() != nullptr && !hud.belowPanel()->isVisible(), "没有内容时下方浮层不出现");
        // 条内顺序（用户 11-30 看 d9cf2cdd 样张后定）：W 标、当前实例图标、▷、输入框、最小化；Tab 序同此。
        auto *play = hud.findChild<QAbstractButton *>(QStringLiteral("hudPlay"));
        auto *input = hud.findChild<QWidget *>(QStringLiteral("hudInput"));
        auto *minimize = hud.findChild<QWidget *>(QStringLiteral("hudMinimize"));
        if (brand != nullptr && chip != nullptr && play != nullptr && input != nullptr && minimize != nullptr) {
            check(brand->x() < chip->x() && chip->x() < play->x() && play->x() < input->x() && input->x() < minimize->x(),
                  "条内从左到右：W 标、实例图标、▷、输入框、最小化",
                  QStringLiteral("%1 %2 %3 %4 %5").arg(brand->x()).arg(chip->x()).arg(play->x()).arg(input->x()).arg(minimize->x()));
            QStringList chain;
            QWidget *w = brand;
            for (int i = 0; i < 12 && w != nullptr; ++i) {
                if (w->focusPolicy() & Qt::TabFocus) chain.append(w->objectName());
                w = w->nextInFocusChain();
                if (w == brand) break;
            }
            const QStringList head = chain.mid(0, 5);
            check(head == QStringList{QStringLiteral("hudBrand"), QStringLiteral("hudInstanceChip"), QStringLiteral("hudPlay"),
                                      QStringLiteral("hudInput"), QStringLiteral("hudMinimize")},
                  "Tab 序：W 标 → 实例图标 → ▷ → 输入框 → 最小化", chain.join(QLatin1Char(' ')));
        } else {
            check(false, "条上五个控件都找得到");
        }
    }

    // ---- 1. 实例列表：另开的下拉弹层，默认在输入条上方；≤6 行可滚；选中、Esc、↑↓ 回车、Alt+↓ ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(8), QStringLiteral("inst-0"));
        placeDefault(hud);
        hud.show();
        pump();
        QStringList selected;
        QObject::connect(&hud, &HudWindow::instanceSelected, [&](const QString &id) { selected.append(id); });
        auto *chip = hud.findChild<QAbstractButton *>(QStringLiteral("hudInstanceChip"));
        auto *list = hud.findChild<QScrollArea *>(QStringLiteral("hudInstanceList"));
        QWidget *popup = hud.instancePopup();
        check(popup != nullptr && !popup->isVisible(), "收起态不显示列表弹层");
        const QRect barBefore = hud.geometry();

        if (chip != nullptr) chip->click();
        pump();
        check(hud.isListExpanded() && popup != nullptr && popup->isVisible(), "点实例图标 → 打开列表弹层");
        check(popup != nullptr && popup->isWindow() && popup->windowType() == Qt::Popup, "列表是单独的 Qt::Popup 弹层");
        check(hud.geometry() == barBefore, "打开列表时 HUD 窗口大小、位置都不变",
              rectText(barBefore) + QStringLiteral(" → ") + rectText(hud.geometry()));
        if (popup != nullptr) {
            const QRect g = popup->geometry();
            check(g.bottom() < hud.geometry().top(), "列表弹层在输入条上方、不盖住它",
                  rectText(g) + QStringLiteral(" / bar ") + rectText(hud.geometry()));
        }
        check(list != nullptr && list->height() == 6 * 40, "列表最多显示 6 行",
              list != nullptr ? QString::number(list->height()) : QString());
        check(list != nullptr && list->verticalScrollBar()->maximum() > 0, "多于 6 行能滚");
        QAbstractButton *first = rowFor(hud, QStringLiteral("inst-0"));
        QAbstractButton *second = rowFor(hud, QStringLiteral("inst-1"));
        check(first != nullptr && second != nullptr && first->mapToGlobal(QPoint()).y() > second->mapToGlobal(QPoint()).y(),
              "列表在上方时第 0 行（当前实例）在最下面、贴着输入条");

        // 再点一次实例图标（弹层开着时这一下先落到弹层上）= 收起，而且不被重放成又打开。
        if (popup != nullptr && chip != nullptr) {
            const QPoint global = chip->mapToGlobal(chip->rect().center());
            QMouseEvent press(QEvent::MouseButtonPress, popup->mapFromGlobal(global), global, Qt::LeftButton,
                              Qt::LeftButton, Qt::NoModifier);
            QApplication::sendEvent(popup, &press);
            pump();
            check(!hud.isListExpanded(), "弹层开着时再点实例图标 → 收起");
        }

        hud.expandList();
        pump();
        if (QAbstractButton *pickMe = rowFor(hud, QStringLiteral("inst-3"))) pickMe->click();
        pump();
        check(selected == QStringList{QStringLiteral("inst-3")}, "单击一行发 instanceSelected(id)", selected.join(','));
        check(!hud.isListExpanded(), "选中后弹层关上");
        check(hud.currentInstanceId() == QStringLiteral("inst-3") && chip != nullptr &&
                  chip->toolTip() == QStringLiteral("实例 3"),
              "实例图标换成刚选的实例");

        // Esc 关
        hud.expandList();
        pump();
        if (popup != nullptr) key(popup, Qt::Key_Escape);
        pump();
        check(!hud.isListExpanded(), "Esc 关列表");
        check(selected.size() == 1, "Esc 不算选中");

        // 键盘：Alt+↓ 打开；上方的列表里 ↑ 往远离输入条走、↓ 回来；回车选中并关上
        key(&hud, Qt::Key_Down, Qt::AltModifier);
        pump();
        check(hud.isListExpanded(), "Alt+↓ 打开列表");
        if (popup != nullptr) {
            key(popup, Qt::Key_Up);
            key(popup, Qt::Key_Up);
            key(popup, Qt::Key_Down);
            key(popup, Qt::Key_Return);
        }
        pump();
        // 当前是 inst-3，高亮从它起：↑↑↓ = inst-4。
        check(selected.size() == 2 && selected.last() == QStringLiteral("inst-4"), "↑↓ 移动、回车选中",
              selected.join(','));
        check(!hud.isListExpanded(), "回车选中后关上");

        hud.expandList();
        pump();
        hud.hide();
        pump();
        check(!hud.isListExpanded(), "HUD 藏起来时列表一起关");
    }

    // ---- 1b. 上方放不下：HUD 摆到屏幕上缘，列表翻到下方 ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(8), QStringLiteral("inst-0"));
        const QRect a = available();
        hud.setAnchor(QPoint(a.center().x(), a.top() + HudWindow::kHeight));
        hud.show();
        pump();
        QStringList selected;
        QObject::connect(&hud, &HudWindow::instanceSelected, [&](const QString &id) { selected.append(id); });
        hud.expandList();
        pump();
        QWidget *popup = hud.instancePopup();
        if (popup != nullptr) {
            check(popup->isVisible() && popup->geometry().top() > hud.geometry().bottom(),
                  "上方放不下时列表翻到输入条下方", rectText(popup->geometry()) + QStringLiteral(" / bar ") +
                                                       rectText(hud.geometry()));
        }
        QAbstractButton *first = rowFor(hud, QStringLiteral("inst-0"));
        QAbstractButton *second = rowFor(hud, QStringLiteral("inst-1"));
        check(first != nullptr && second != nullptr && first->mapToGlobal(QPoint()).y() < second->mapToGlobal(QPoint()).y(),
              "列表在下方时第 0 行在最上面、贴着输入条");
        check(hud.height() == HudWindow::kHeight, "翻到下方时 HUD 高度也不变");
        if (popup != nullptr) {
            key(popup, Qt::Key_Down);
            key(popup, Qt::Key_Return);
        }
        pump();
        check(selected == QStringList{QStringLiteral("inst-1")}, "下方的列表里 ↓ 往远离输入条走", selected.join(','));
    }

    // ---- 2. 空列表：弹层里「暂无实例」「下载游戏」，▷ 置灰 ----
    {
        HudWindow hud;
        hud.setInstances({}, QString());
        placeDefault(hud);
        hud.show();
        pump();
        int downloads = 0;
        QObject::connect(&hud, &HudWindow::downloadRequested, [&]() { ++downloads; });
        auto *play = hud.findChild<QAbstractButton *>(QStringLiteral("hudPlay"));
        auto *chip = hud.findChild<QAbstractButton *>(QStringLiteral("hudInstanceChip"));
        check(chip != nullptr && chip->toolTip() == QCoreApplication::translate("MainWindowUI", "暂无实例"),
              "没有实例时图标悬停提示「暂无实例」", chip != nullptr ? chip->toolTip() : QString());
        check(play != nullptr && !play->isEnabled(), "空列表 ▷ 置灰");
        check(play != nullptr && play->toolTip() == QCoreApplication::translate("MainWindowUI", "暂无实例"),
              "置灰的 ▷ 悬停提示「暂无实例」", play != nullptr ? play->toolTip() : QString());
        hud.expandList();
        pump();
        auto *empty = hud.findChild<QWidget *>(QStringLiteral("hudEmpty"));
        auto *text = hud.findChild<QLabel *>(QStringLiteral("hudEmptyText"));
        auto *download = hud.findChild<QPushButton *>(QStringLiteral("hudDownload"));
        check(hud.isListExpanded(), "空列表也能打开弹层");
        check(empty != nullptr && empty->isVisible() && empty->window() == hud.instancePopup(), "空态那一行在弹层里");
        check(text != nullptr && text->text() == QCoreApplication::translate("MainWindowUI", "暂无实例"),
              "空态文字「暂无实例」（与主页同一句）", text != nullptr ? text->text() : QString());
        check(download != nullptr && download->text() == QCoreApplication::translate("MainWindowUI", "下载游戏"),
              "空态文字按钮「下载游戏」（与主页同一句）");
        if (download != nullptr) download->click();
        pump();
        check(downloads == 1 && !hud.isListExpanded(), "点「下载游戏」发 downloadRequested 并关上弹层");
    }

    // ---- ▷：启动当前实例；启动中换环形进度、不再发；失败原因在下方浮层 ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(2), QStringLiteral("inst-1"));
        placeDefault(hud);
        hud.show();
        pump();
        QStringList launches;
        int expands = 0;
        QObject::connect(&hud, &HudWindow::launchRequested, [&](const QString &id) { launches.append(id); });
        QObject::connect(&hud, &HudWindow::expandRequested, [&]() { ++expands; });
        auto *play = hud.findChild<QAbstractButton *>(QStringLiteral("hudPlay"));
        if (play != nullptr) play->click();
        check(launches == QStringList{QStringLiteral("inst-1")}, "▷ 发 launchRequested(当前 id)", launches.join(','));
        hud.setStarting(true);
        check(play != nullptr && play->toolTip() == HudWindow::tr("正在启动"), "启动中 ▷ 悬停提示「正在启动」");
        if (play != nullptr) play->click();
        check(launches.size() == 1, "启动中再点 ▷ 不再发");
        hud.setStarting(false);

        hud.showLaunchFailure(QStringLiteral("找不到 Java"));
        pump();
        QWidget *panel = hud.belowPanel();
        auto *failRow = hud.findChild<QWidget *>(QStringLiteral("hudFailRow"));
        auto *failText = hud.findChild<QLabel *>(QStringLiteral("hudFailText"));
        auto *failExpand = hud.findChild<QPushButton *>(QStringLiteral("hudFailExpand"));
        check(panel != nullptr && panel->isVisible() && panel->isWindow() && panel->windowType() != Qt::Popup,
              "启动失败：下方浮层出现（单独的窗，不是点外面就关的 Popup）");
        check(failRow != nullptr && failRow->isVisible() && failRow->window() == panel, "失败原因在下方浮层里");
        check(failText != nullptr && failText->text() == QStringLiteral("找不到 Java"), "失败行写原因",
              failText != nullptr ? failText->text() : QString());
        check(failExpand != nullptr && failExpand->text() == HudWindow::tr("打开完整界面"), "失败行带「打开完整界面」");
        check(hud.height() == HudWindow::kHeight, "出失败原因时 HUD 高度不变", QString::number(hud.height()));
        if (panel != nullptr) {
            check(panel->geometry().top() > hud.geometry().bottom(), "下方浮层在输入条下方、隔一道缝、不重叠",
                  rectText(panel->geometry()) + QStringLiteral(" / bar ") + rectText(hud.geometry()));
            const QPoint offset = panel->pos() - hud.pos();
            hud.move(hud.pos() + QPoint(-30, 40));
            pump();
            check(panel->pos() - hud.pos() == offset, "拖动输入条时下方浮层跟着走",
                  QStringLiteral("%1,%2").arg((panel->pos() - hud.pos()).x()).arg((panel->pos() - hud.pos()).y()));
        }
        if (failExpand != nullptr) failExpand->click();
        check(expands == 1, "失败行「打开完整界面」发 expandRequested");
        QEventLoop wait;
        QTimer::singleShot(HudWindow::failureVisibleMs() + 200, &wait, &QEventLoop::quit);
        wait.exec();
        pump();
        check(failRow != nullptr && !failRow->isVisible() && panel != nullptr && !panel->isVisible(),
              "6 秒后失败原因淡出、下方浮层收走");

        auto *brand = hud.findChild<QAbstractButton *>(QStringLiteral("hudBrand"));
        if (brand != nullptr) brand->click();
        check(expands == 2, "单击品牌标发 expandRequested");
    }

    // ---- 3. 未配置：只读、占位复用智能体页那一句、点 / 回车 / 空格发 apiSettingsRequested ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(1), QStringLiteral("inst-0"));
        hud.setAgentConfigured(false);
        hud.show();
        pump();
        int settings = 0;
        QStringList prompts;
        QObject::connect(&hud, &HudWindow::apiSettingsRequested, [&]() { ++settings; });
        QObject::connect(&hud, &HudWindow::promptSubmitted, [&](const QString &text) { prompts.append(text); });
        auto *input = hud.findChild<QLineEdit *>(QStringLiteral("hudInput"));
        auto *hint = hud.findChild<QLabel *>(QStringLiteral("hudEnterHint"));
        check(input != nullptr && input->isReadOnly(), "未配置：输入框只读");
        check(input != nullptr && input->placeholderText() == AgentPage::unconfiguredPlaceholder(),
              "未配置：占位文字 == AgentPage::unconfiguredPlaceholder()", input != nullptr ? input->placeholderText() : QString());
        check(AgentPage::unconfiguredPlaceholder() == QCoreApplication::translate("AgentPage", "配置 API 后可输入"),
              "占位文字是智能体页同一条译文");
        check(input != nullptr && input->cursor().shape() == Qt::PointingHandCursor, "未配置：手形光标");
        check(hint != nullptr && !hint->isVisible(), "未配置：「Enter 发送」收起");
        if (input != nullptr) {
            leftClick(input);
            check(settings == 1, "未配置：鼠标单击发 apiSettingsRequested", QString::number(settings));
            input->setFocus();
            key(input, Qt::Key_Return);
            check(settings == 2, "未配置：回车发 apiSettingsRequested", QString::number(settings));
            key(input, Qt::Key_Space);
            check(settings == 3, "未配置：空格发 apiSettingsRequested", QString::number(settings));
            check(input->text().isEmpty(), "未配置：空格不进输入框");
        }
        check(prompts.isEmpty(), "未配置：从不发 promptSubmitted");

        // ---- 4. 已配置：回车发 promptSubmitted(text)，空白不发 ----
        hud.setAgentConfigured(true);
        pump();
        check(input != nullptr && !input->isReadOnly(), "已配置：输入框可写");
        check(input != nullptr && input->placeholderText() == HudWindow::configuredPlaceholder() &&
                  HudWindow::configuredPlaceholder() == HudWindow::tr("描述想玩的版本或整合包…"),
              "已配置：占位「描述想玩的版本或整合包…」");
        check(hint != nullptr && hint->isVisible(), "已配置：显示「Enter 发送」");
        if (input != nullptr) {
            input->setText(QStringLiteral("   "));
            key(input, Qt::Key_Return);
            check(prompts.isEmpty(), "已配置：空白文本回车不发");
            input->setText(QStringLiteral("  装一个 1.21.1 的 Fabric  "));
            key(input, Qt::Key_Enter);
            check(prompts == QStringList{QStringLiteral("装一个 1.21.1 的 Fabric")}, "已配置：回车发去掉首尾空白的文字",
                  prompts.join('|'));
            leftClick(input);
        }
        check(settings == 3, "已配置：点输入框不再发 apiSettingsRequested");
    }

    // ---- 6. 登录卡摆进下方浮层：胶囊宽下不被截断，HUD 高度不变 ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(2), QStringLiteral("inst-0"));
        placeDefault(hud);
        hud.show();
        pump();
        const QRect barBefore = hud.geometry();
        QObject noBrowser;  // 打开网页那一发拦成失败（处理函数不存在），验证不真开浏览器
        QDesktopServices::setUrlHandler(QStringLiteral("https"), &noBrowser, "wtfmlHudNoBrowser");
        MicrosoftLoginPrompt prompt;
        const bool shown = prompt.show(hud.overlay(), QStringLiteral("ABCD-EFGH"),
                                       QUrl(QStringLiteral("https://www.microsoft.com/link")));
        pump();
        pump();
        check(shown && prompt.isOpen(), "登录卡能摆进 HUD 覆盖层");
        QWidget *panel = hud.belowPanel();
        QWidget *card = hud.overlay()->promptCardWidget();
        check(panel != nullptr && panel->isVisible(), "开登录卡时下方浮层出现");
        if (card != nullptr && panel != nullptr) {
            const QRect inPanel(card->mapTo(panel, QPoint()), card->size());
            // 登录卡想要的宽跟着说明文字走（主窗口里约 712），浮层和胶囊同宽、放不下：照 OverlayHost 一贯做法夹窄、
            // 文字折行变高。所以不比宽，只验整张落在浮层里、高度没被夹（折行后的内容全露出来）。
            check(card->window() == panel, "登录卡在下方浮层里");
            check(card->width() >= OverlayHost::promptWidth(), "登录卡不窄于 480", QString::number(card->width()));
            check(panel->rect().contains(inPanel), "登录卡整张落在浮层里",
                  QStringLiteral("card %1 / panel %2x%3").arg(rectText(inPanel)).arg(panel->width()).arg(panel->height()));
            check(card->height() >= card->sizeHint().height(), "登录卡高度没被夹",
                  QStringLiteral("card %1 / hint %2").arg(card->height()).arg(card->sizeHint().height()));
            check(!panel->geometry().intersects(hud.geometry()), "下方浮层不压住输入条",
                  rectText(panel->geometry()) + QStringLiteral(" / bar ") + rectText(hud.geometry()));
        } else {
            check(false, "登录卡能摆进下方浮层（卡片）");
        }
        check(hud.geometry() == barBefore, "开登录卡时 HUD 窗口大小、位置都不变",
              rectText(barBefore) + QStringLiteral(" → ") + rectText(hud.geometry()));
        prompt.close();
        hud.overlay()->closeOverlay();
        pump();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        pump();
        check(panel != nullptr && !panel->isVisible(), "登录卡收起后下方浮层收走");
        check(hud.geometry() == barBefore, "登录卡收起后 HUD 还是原样");
        QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
    }

    // ---- §12 P2 改：最小化按钮；关窗事件只发信号、窗口不关 ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(1), QStringLiteral("inst-0"));
        hud.show();
        pump();
        auto *minimize = hud.findChild<QAbstractButton *>(QStringLiteral("hudMinimize"));
        check(minimize != nullptr, "输入条右端是最小化按钮");
        check(minimize != nullptr && minimize->toolTip() == QCoreApplication::translate("TitleBar", "最小化"),
              "最小化按钮悬停提示「最小化」", minimize != nullptr ? minimize->toolTip() : QString());
        int minimizes = 0;
        QObject::connect(&hud, &HudWindow::minimizeRequested, [&]() { ++minimizes; });
        if (minimize != nullptr) minimize->click();
        pump();
        check(minimizes == 1, "点最小化按钮发 minimizeRequested()", QString::number(minimizes));
        check(!hud.isMinimized() && hud.isVisible(), "点最小化按钮窗口本身不动（去哪由 B3 定）");

        int closes = 0;
        QObject::connect(&hud, &HudWindow::closeRequested, [&]() { ++closes; });
        const bool closed = hud.close();
        pump();
        check(!closed && hud.isVisible(), "关窗（Alt+F4）HUD 自己不关");
        check(closes == 1, "关窗只发 closeRequested", QString::number(closes));
    }

    // ---- §12.1 默认位置、拖完发信号、弹层放不下时整窗临时往里移 ----
    {
        const QRect avail(100, 40, 1200, 900);
        const QPoint def = HudWindow::defaultAnchor(avail);
        check(def.x() == avail.left() + avail.width() / 2 && def.y() - HudWindow::kHeight / 2 == avail.top() + avail.height() / 3,
              "默认锚点：水平居中，胶囊中线在可用区三分之一高处",
              QStringLiteral("%1,%2").arg(def.x()).arg(def.y()));

        HudWindow hud;
        hud.setInstances(sampleInstances(3), QStringLiteral("inst-0"));
        hud.show();
        pump();
        const QRect screen = hud.screen()->availableGeometry();
        // 胶囊一半伸出屏幕左边：开列表时整窗挪进来，弹层和胶囊左对齐；收起后回原处。
        hud.setAnchor(QPoint(screen.left() + 40, screen.top() + screen.height() / 2));
        pump();
        const QPoint home = hud.pos();
        hud.expandList();
        pump();
        check(hud.isListExpanded() && hud.geometry().left() >= screen.left(), "列表开着时胶囊整条挪进屏幕",
              QStringLiteral("%1 vs %2").arg(hud.geometry().left()).arg(screen.left()));
        check(hud.instancePopup() != nullptr && hud.instancePopup()->x() == hud.x(), "挪进来后弹层仍和胶囊左对齐",
              hud.instancePopup() != nullptr ? QStringLiteral("%1 vs %2").arg(hud.instancePopup()->x()).arg(hud.x()) : QString());
        hud.collapseList();
        pump();
        check(hud.pos() == home, "列表收起后回到原处",
              QStringLiteral("%1,%2 vs %3,%4").arg(hud.x()).arg(hud.y()).arg(home.x()).arg(home.y()));

        // 用户按住空白处拖动：松手发一次 dragFinished()；位置由 MainWindow 记。
        hud.setAnchor(HudWindow::defaultAnchor(screen));
        pump();
        int drags = 0;
        QObject::connect(&hud, &HudWindow::dragFinished, [&]() { ++drags; });
        const QPoint grip(4, HudWindow::kHeight / 2);
        const QPoint start = hud.mapToGlobal(grip);
        QMouseEvent press(QEvent::MouseButtonPress, QPointF(grip), QPointF(start), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&hud, &press);
        const QPoint to = start + QPoint(30, 20);
        QMouseEvent move(QEvent::MouseMove, QPointF(hud.mapFromGlobal(to)), QPointF(to), Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&hud, &move);
        QMouseEvent release(QEvent::MouseButtonRelease, QPointF(hud.mapFromGlobal(to)), QPointF(to), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&hud, &release);
        pump();
        check(drags == 1, "拖完松手发一次 dragFinished()", QString::number(drags));
        // 只按一下不动：不算拖。
        QMouseEvent tap(QEvent::MouseButtonPress, QPointF(grip), QPointF(hud.mapToGlobal(grip)), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(&hud, &tap);
        QMouseEvent tapUp(QEvent::MouseButtonRelease, QPointF(grip), QPointF(hud.mapToGlobal(grip)), Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&hud, &tapUp);
        pump();
        check(drags == 1, "按一下没拖动不发 dragFinished()", QString::number(drags));
    }
    return 0;
}
