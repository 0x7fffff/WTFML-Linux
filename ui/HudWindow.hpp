/**
 * @file HudWindow.hpp
 * @brief HUD 小窗（#432）：一条输入条（品牌标、▷、当前实例图标、输入框、最小化），
 *        实例列表是另开的下拉弹层，登录卡 / 启动失败等内容放在输入条下方另一块浮层里。
 *
 * 只是视图：不 include `src/`，数据由 MainWindow 灌进来（`setInstances` 等），动作全部以信号交出去。
 * 接线在 `src/MainWindowHud.cpp`（B3）。方案见 `.tongxi/任务书/方案-HUD模式.md` §12.2（覆盖 §2、§3 的窗口结构）。
 *
 * 几何：窗口就是第一版（ff1a4230）那条胶囊，宽 `kWidth`、高 `kHeight` 恒定，不随列表、浮层变化。
 * 无边框、透明底：胶囊外全透明（不挂 DWM 背板、不铺风景、点得穿），胶囊面垫页底色再压玻璃色，和下拉弹层一样实。
 * 位置按**输入条底边中点**（`anchor()`）记。
 * - 实例列表：`Qt::Popup` 顶层弹层（`Popups::preparePopup` + `paintSurface`），默认在输入条上方，
 *   上方放不下才翻到下方（`PopupPlacement::around`）。点外面、Esc 关。
 * - 下方浮层：无边框的工具窗（同一种面），挂在输入条下方、隔一道缝；有内容才出现，点外面不关；
 *   跟着输入条走（拖窗时一起动）。下方放不下时翻到上方。
 *
 * 最小化按钮只发 `minimizeRequested()`，去哪（托盘）由 B3 定。
 * 退出：HUD 上没有 ✕（方案 §12 P2 改）。任务栏右键「关闭窗口」、Alt+F4 进 `closeEvent`，这里不关窗，
 * 只发 `closeRequested()`，由 MainWindow 走自己那条 `close()`（要确认时它会展开完整界面）。
 */
#pragma once

#include <QIcon>
#include <QList>
#include <QPointer>
#include <QString>
#include <QWidget>

#include <functional>

class OverlayHost;
class QLabel;
class QLineEdit;
class QScrollArea;
class QVBoxLayout;
class TitleBarButton;

namespace HudParts {
class InstanceChip;
class InstancePopup;
class InstanceRow;
class PlayButton;
class IconButton;
class NoticeRow;
class BelowPanel;
}  // namespace HudParts

class HudWindow : public QWidget {
    Q_OBJECT

public:
    /// 列表里的一行。顺序由调用方排好（`HudInstanceOrder::sorted`），第一行是当前实例。
    struct Instance {
        QString id;
        QString title;
        QString subtitle;  ///< 例如「Fabric 1.21.11」
        QIcon icon;        ///< 空的话画方块图标，和主页切换弹层一样
    };

    explicit HudWindow(QWidget *parent = nullptr);
    ~HudWindow() override;

    static constexpr int kWidth = 540;
    static constexpr int kHeight = 52;
    static constexpr int kMaxVisibleRows = 6;

    void setInstances(const QList<Instance> &instances, const QString &currentId);
    QString currentInstanceId() const { return m_currentId; }
    int instanceCount() const { return int(m_instances.size()); }

    /// 实例列表弹层开着没有。
    bool isListExpanded() const;
    /// 打开实例列表弹层（点实例图标、Alt+↓ 同此）。空列表时弹层里是「暂无实例」「下载游戏」。
    void expandList();
    void collapseList();
    /// 实例列表弹层（验证工程用）。
    QWidget *instancePopup() const;

    /// 启动中：▷ 换成环形进度（悬停「正在启动」），点了不再发 `launchRequested`。
    void setStarting(bool starting);
    bool isStarting() const { return m_starting; }
    /// 下方浮层出一行失败原因 + 「展开」，6 秒后淡出。
    void showLaunchFailure(const QString &reason);
    static int failureVisibleMs() { return 6000; }

    /// 智能体有没有配好 API。没配：输入框只读、占位「配置 API 后可输入」、点它发 `apiSettingsRequested()`。
    void setAgentConfigured(bool configured);
    bool agentConfigured() const { return m_configured; }
    static QString configuredPlaceholder();

    /// HUD 自己的覆盖层（登录卡摆在这里）：住在下方浮层里，有提示时浮层才出现。
    OverlayHost *overlay() const { return m_overlay; }
    /// 下方浮层（验证工程用）。
    QWidget *belowPanel() const;

    /// 输入条底边中点（全局逻辑坐标）。
    QPoint anchor() const;
    /// 把输入条底边中点摆到 @p point。不做屏幕范围校验（B3 负责兜底）。
    void setAnchor(const QPoint &point);

    /// 显示并播开窗动效：输入条从下方 12 px 浮上、淡入（220 ms）。
    void showAnimated();
    /// 退出前自己淡出（120 ms），跑完调 @p done。
    void fadeOut(const std::function<void()> &done);

signals:
    /// 品牌标单击、失败行「展开」：回到完整界面。
    void expandRequested();
    /// 任务栏右键「关闭窗口」、Alt+F4：窗口没关，B3 接到 `MainWindow::close()`。
    void closeRequested();
    /// 输入条右端的最小化按钮。窗口自己不动：收进托盘由 B3 做。
    void minimizeRequested();
    /// 列表里选了一行（弹层已关）。
    void instanceSelected(const QString &id);
    /// ▷：启动当前实例。
    void launchRequested(const QString &id);
    /// 空态「下载游戏」。
    void downloadRequested();
    /// 已配置时回车，文字已去掉首尾空白，不会是空的。
    void promptSubmitted(const QString &text);
    /// 未配置时点输入框（鼠标、回车、空格）。
    void apiSettingsRequested();

protected:
    void paintEvent(QPaintEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;
    void moveEvent(QMoveEvent *event) override;
    void showEvent(QShowEvent *event) override;
    void hideEvent(QHideEvent *event) override;
    void changeEvent(QEvent *event) override;

private:
    void rebuildRows();
    void syncState();
    void pick(int index);
    void refreshInput();
    void triggerLaunch();
    void restyle();
    void fitPanel();
    void placePopup();

    TitleBarButton *m_brand = nullptr;
    HudParts::PlayButton *m_play = nullptr;
    HudParts::InstanceChip *m_chip = nullptr;
    QLineEdit *m_input = nullptr;
    QLabel *m_hint = nullptr;
    HudParts::IconButton *m_minimize = nullptr;

    HudParts::InstancePopup *m_popup = nullptr;
    QScrollArea *m_scroll = nullptr;
    QWidget *m_rowsHost = nullptr;
    QVBoxLayout *m_rowsLayout = nullptr;
    QList<HudParts::InstanceRow *> m_rows;  ///< 和 m_instances 同序；0 号（当前实例）摆在贴着输入条的那头
    QWidget *m_empty = nullptr;

    HudParts::BelowPanel *m_panel = nullptr;
    HudParts::NoticeRow *m_failRow = nullptr;
    QWidget *m_overlayArea = nullptr;
    OverlayHost *m_overlay = nullptr;
    QPointer<QWidget> m_watchedCard;  ///< 盯着它的 LayoutRequest：内容后填、换行重排时卡片会变高

    QList<Instance> m_instances;
    QString m_currentId;
    bool m_starting = false;
    bool m_configured = false;
    bool m_brandDragging = false;
    bool m_dragging = false;
    QPoint m_dragOffset;  ///< 拖窗：按下点相对窗口左上角
    QPoint m_brandPressAt;
};
