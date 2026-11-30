// HUD 小窗（#432）：只测 HudWindow 本身，不立主窗口（接线在 MwHudChecks）。
// 覆盖方案 §8 UiHudChecks 第 1、2、3、4、6 条，以及 §12 P2 改的最小化按钮（只发信号）与关窗；
// 第 5 条（对话态）归 A3，第 7 条（表面登记）由 wtfml.surface-registry 和 sweep 验。
#include "Support.hpp"
#include "AgentPage.hpp"
#include "HudWindow.hpp"
#include "InlineMessage.hpp"
#include "MicrosoftLoginPrompt.hpp"
#include "OverlayHost.hpp"

#include <QAbstractButton>
#include <QCloseEvent>
#include <QDesktopServices>
#include <QEventLoop>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPushButton>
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

void key(QWidget *target, int code) {
    QKeyEvent press(QEvent::KeyPress, code, Qt::NoModifier, code == Qt::Key_Space ? QStringLiteral(" ") : QString());
    QApplication::sendEvent(target, &press);
    QKeyEvent release(QEvent::KeyRelease, code, Qt::NoModifier);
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

QList<QAbstractButton *> listRows(HudWindow &hud) {
    QList<QAbstractButton *> rows;
    for (QAbstractButton *b : hud.findChildren<QAbstractButton *>(QStringLiteral("hudInstanceRow")))
        if (!b->property("hudInstanceId").toString().isEmpty() && b->parentWidget() != nullptr) rows.append(b);
    return rows;
}

QAbstractButton *rowFor(HudWindow &hud, const QString &id) {
    for (QAbstractButton *b : listRows(hud))
        if (b->property("hudInstanceId").toString() == id) return b;
    return nullptr;
}
}  // namespace

int UiHudChecks(QApplication &app) {
    Q_UNUSED(app);
    // ---- 外框：宽恒 560、任务栏标题 WTFML、不能最大化、保留最小化框 ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(3), QStringLiteral("inst-0"));
        hud.setAnchor(QPoint(800, 900));
        hud.show();
        pump();
        check(hud.width() == HudWindow::kWidth && hud.minimumWidth() == 560 && hud.maximumWidth() == 560,
              "HUD 宽恒为 560", QString::number(hud.width()));
        check(hud.minimumHeight() == hud.maximumHeight(), "HUD 高由内容定，用户拖不动");
        check(hud.windowTitle() == QStringLiteral("WTFML"), "任务栏标题是 WTFML", hud.windowTitle());
        check(!(hud.windowFlags() & Qt::WindowMaximizeButtonHint), "HUD 没有最大化框（双击不放大）");
        check(hud.windowFlags().testFlag(Qt::WindowMinimizeButtonHint), "HUD 保留最小化框（任务栏单击能最小化 / 还原）");
        check(!(hud.windowFlags() & Qt::WindowStaysOnTopHint), "HUD 不置顶（P1）");
        check(hud.anchor() == QPoint(800, 900), "锚点 = 胶囊条底边中点，摆在哪就在哪",
              QStringLiteral("%1,%2").arg(hud.anchor().x()).arg(hud.anchor().y()));
        check(hud.findChild<QWidget *>(QStringLiteral("hudQuit")) == nullptr, "胶囊条上没有 ✕（§12 P2 改）");
    }

    // ---- 1. 收起 / 展开：一行 → N 行（≤6，多了能滚），选中、Esc、↑↓ 回车 ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(8), QStringLiteral("inst-0"));
        hud.setAnchor(QPoint(800, 900));
        hud.show();
        pump();
        QStringList selected;
        QObject::connect(&hud, &HudWindow::instanceSelected, [&](const QString &id) { selected.append(id); });
        auto *current = hud.findChild<QAbstractButton *>(QStringLiteral("hudCurrentRow"));
        auto *list = hud.findChild<QScrollArea *>(QStringLiteral("hudInstanceList"));
        check(current != nullptr && current->isVisible(), "收起态显示当前实例那一行");
        check(current != nullptr && current->text() == QStringLiteral("实例 0"), "收起态那一行就是当前实例",
              current != nullptr ? current->text() : QString());
        check(list != nullptr && !list->isVisible(), "收起态不显示列表");
        const int collapsedHeight = hud.height();
        const QPoint anchorBefore = hud.anchor();

        if (current != nullptr) current->click();
        pump();
        check(hud.isListExpanded(), "单击当前行 → 展开");
        check(list != nullptr && list->isVisible() && current != nullptr && !current->isVisible(),
              "展开后当前行收进列表");
        check(listRows(hud).size() == 8, "列表里 8 行都在", QString::number(listRows(hud).size()));
        check(list != nullptr && list->height() == 6 * 40, "展开最多显示 6 行",
              list != nullptr ? QString::number(list->height()) : QString());
        check(list != nullptr && list->verticalScrollBar()->maximum() > 0, "多于 6 行能滚");
        check(hud.height() == collapsedHeight + 5 * 40, "窗口一步长到 6 行的高",
              QStringLiteral("%1 → %2").arg(collapsedHeight).arg(hud.height()));
        check(hud.anchor() == anchorBefore, "展开时锚点不动（向上长）");
        QAbstractButton *first = rowFor(hud, QStringLiteral("inst-0"));
        QAbstractButton *second = rowFor(hud, QStringLiteral("inst-1"));
        check(first != nullptr && second != nullptr && first->mapTo(&hud, QPoint()).y() > second->mapTo(&hud, QPoint()).y(),
              "第 0 行贴着胶囊条，列表往上长");

        if (QAbstractButton *pickMe = rowFor(hud, QStringLiteral("inst-3"))) pickMe->click();
        pump();
        check(selected == QStringList{QStringLiteral("inst-3")}, "单击一行发 instanceSelected(id)", selected.join(','));
        check(!hud.isListExpanded() && hud.height() == collapsedHeight, "选中后收起、高度回去");
        check(hud.currentInstanceId() == QStringLiteral("inst-3") && current != nullptr &&
                  current->text() == QStringLiteral("实例 3"),
              "收起态那一行换成刚选的实例");
        check(hud.anchor() == anchorBefore, "收起时锚点不动");

        // Esc 收起
        hud.expandList();
        pump();
        key(list, Qt::Key_Escape);
        pump();
        check(!hud.isListExpanded(), "Esc 收起");
        check(selected.size() == 1, "Esc 不算选中");

        // 键盘：当前行上按 ↑ 展开；↑ 往上一行、↓ 回来；回车选中并收起
        if (current != nullptr) {
            current->setFocus();
            key(current, Qt::Key_Up);
            pump();
        }
        check(hud.isListExpanded(), "当前行上按 ↑ 展开");
        key(list, Qt::Key_Up);
        key(list, Qt::Key_Up);
        key(list, Qt::Key_Down);
        key(list, Qt::Key_Return);
        pump();
        // 序（第 0 行最下）：inst-0, inst-1, inst-2, inst-3 … 当前是 inst-3（第 3 行），↑↑↓ = 第 4 行。
        check(selected.size() == 2 && selected.last() == QStringLiteral("inst-4"), "↑↓ 移动、回车选中",
              selected.join(','));
        check(!hud.isListExpanded(), "回车选中后收起");
        // 当前行上按空格也展开
        if (current != nullptr) key(current, Qt::Key_Space);
        pump();
        check(hud.isListExpanded(), "当前行上按空格展开");
    }

    // ---- 2. 空列表：「暂无实例」「下载游戏」，▷ 置灰 ----
    {
        HudWindow hud;
        hud.setInstances({}, QString());
        hud.show();
        pump();
        int downloads = 0;
        QObject::connect(&hud, &HudWindow::downloadRequested, [&]() { ++downloads; });
        auto *empty = hud.findChild<QWidget *>(QStringLiteral("hudEmpty"));
        auto *text = hud.findChild<QLabel *>(QStringLiteral("hudEmptyText"));
        auto *download = hud.findChild<QPushButton *>(QStringLiteral("hudDownload"));
        auto *play = hud.findChild<QAbstractButton *>(QStringLiteral("hudPlay"));
        check(empty != nullptr && empty->isVisible(), "空列表显示空态那一行");
        check(text != nullptr && text->text() == QCoreApplication::translate("MainWindowUI", "暂无实例"),
              "空态文字「暂无实例」（与主页同一句）", text != nullptr ? text->text() : QString());
        check(download != nullptr && download->text() == QCoreApplication::translate("MainWindowUI", "下载游戏"),
              "空态文字按钮「下载游戏」（与主页同一句）");
        if (download != nullptr) download->click();
        check(downloads == 1, "点「下载游戏」发 downloadRequested");
        check(play != nullptr && !play->isEnabled(), "空列表 ▷ 置灰");
        check(play != nullptr && play->toolTip() == QCoreApplication::translate("MainWindowUI", "暂无实例"),
              "置灰的 ▷ 悬停提示「暂无实例」", play != nullptr ? play->toolTip() : QString());
        hud.expandList();
        check(!hud.isListExpanded(), "空列表点不开");
    }

    // ---- ▷：启动当前实例；启动中换环形进度、不再发；失败行 ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(2), QStringLiteral("inst-1"));
        hud.setAnchor(QPoint(800, 900));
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

        const int before = hud.height();
        const QPoint anchorBefore = hud.anchor();
        hud.showLaunchFailure(QStringLiteral("找不到 Java"));
        pump();
        auto *failRow = hud.findChild<QWidget *>(QStringLiteral("hudFailRow"));
        auto *failText = hud.findChild<QLabel *>(QStringLiteral("hudFailText"));
        auto *failExpand = hud.findChild<QPushButton *>(QStringLiteral("hudFailExpand"));
        check(failRow != nullptr && failRow->isVisible(), "启动失败：列表上方出一行");
        check(failText != nullptr && failText->text() == QStringLiteral("找不到 Java"), "失败行写原因",
              failText != nullptr ? failText->text() : QString());
        check(failExpand != nullptr && failExpand->text() == HudWindow::tr("展开"), "失败行带「展开」");
        check(hud.height() == before + 32 + 6 && hud.anchor() == anchorBefore, "失败行把窗口往上撑，锚点不动");
        if (failExpand != nullptr) failExpand->click();
        check(expands == 1, "失败行「展开」发 expandRequested");
        QEventLoop wait;
        QTimer::singleShot(HudWindow::failureVisibleMs() + 200, &wait, &QEventLoop::quit);
        wait.exec();
        pump();
        check(failRow != nullptr && !failRow->isVisible() && hud.height() == before, "6 秒后失败行收起、高度回去");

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

    // ---- 6. 登录卡摆进 HUD 覆盖层：宽 560 下不被截断，窗口长高到放得下 ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(2), QStringLiteral("inst-0"));
        hud.setAnchor(QPoint(800, 900));
        hud.show();
        pump();
        const int before = hud.height();
        const QPoint anchorBefore = hud.anchor();
        QObject noBrowser;  // 打开网页那一发拦成失败（处理函数不存在），验证不真开浏览器
        QDesktopServices::setUrlHandler(QStringLiteral("https"), &noBrowser, "wtfmlHudNoBrowser");
        MicrosoftLoginPrompt prompt;
        const bool shown = prompt.show(hud.overlay(), QStringLiteral("ABCD-EFGH"),
                                       QUrl(QStringLiteral("https://www.microsoft.com/link")));
        pump();
        check(shown && prompt.isOpen(), "登录卡能摆进 HUD 覆盖层");
        QWidget *card = hud.overlay()->promptCardWidget();
        if (card != nullptr) {
            const QRect inHud(card->mapTo(&hud, QPoint()), card->size());
            // 登录卡想要的宽跟着说明文字走（主窗口里约 712），HUD 恒宽 560 放不下：照 OverlayHost 一贯做法夹窄、
            // 文字折行变高。所以不比宽，只验整张落在 HUD 里、高度没被夹（折行后的内容全露出来）。
            check(card->width() >= OverlayHost::promptWidth(), "登录卡不窄于 480", QString::number(card->width()));
            check(hud.rect().contains(inHud), "登录卡整张落在 HUD 里",
                  QStringLiteral("card %1,%2 %3x%4 / hud %5x%6")
                      .arg(inHud.x()).arg(inHud.y()).arg(inHud.width()).arg(inHud.height())
                      .arg(hud.width()).arg(hud.height()));
            check(card->height() >= card->sizeHint().height(), "登录卡高度没被夹",
                  QStringLiteral("card %1 / hint %2, overlay %3x%4 at %5,%6, hud %7, content %8")
                      .arg(card->height()).arg(card->sizeHint().height())
                      .arg(hud.overlay()->width()).arg(hud.overlay()->height())
                      .arg(hud.overlay()->x()).arg(hud.overlay()->y()).arg(hud.height()).arg(hud.contentHeight()));
        } else {
            check(false, "登录卡能摆进 HUD 覆盖层（卡片）");
        }
        check(hud.anchor() == anchorBefore, "为登录卡长高时锚点不动");
        prompt.close();
        hud.overlay()->closeOverlay();
        pump();
        QApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        pump();
        check(hud.height() == before, "登录卡收起后高度回去", QStringLiteral("%1 → %2").arg(before).arg(hud.height()));
        QDesktopServices::unsetUrlHandler(QStringLiteral("https"));
    }

    // ---- §12 P2 改：最小化按钮；关窗事件只发信号、窗口不关 ----
    {
        HudWindow hud;
        hud.setInstances(sampleInstances(1), QStringLiteral("inst-0"));
        hud.show();
        pump();
        auto *minimize = hud.findChild<QAbstractButton *>(QStringLiteral("hudMinimize"));
        check(minimize != nullptr, "胶囊条右端是最小化按钮");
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
        check(!closed && hud.isVisible(), "关窗（任务栏「关闭窗口」/ Alt+F4）HUD 自己不关");
        check(closes == 1, "关窗只发 closeRequested", QString::number(closes));
    }
    return 0;
}
