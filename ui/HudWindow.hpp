/**
 * @file HudWindow.hpp
 * @brief HUD 小窗（#432）：胶囊条（品牌标、▷、输入框、最小化）+ 上方的实例列表。
 *
 * 只是视图：不 include `src/`，数据由 MainWindow 灌进来（`setInstances` 等），动作全部以信号交出去。
 * 接线在 `src/MainWindowHud.cpp`（B3）。方案见 `.tongxi/任务书/方案-HUD模式.md` §2–§4。
 *
 * 几何：宽恒为 560（登录卡 480 + 两边 24），高由内容决定，用户拖不动边。位置按**胶囊条底边中点**
 * （`anchor()`）记，高度变化时这个点不动、窗口向上长。改高一步到位（一次 SetWindowPos），
 * 不逐帧改顶层几何 —— DWM 背板下逐帧改容易闪（方案 P12）。
 *
 * 最小化按钮只发 `minimizeRequested()`，去哪由 B3 定（可能收进托盘，未定）。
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
class QPushButton;
class QScrollArea;
class QVBoxLayout;
class TitleBarButton;
class WindowChrome;

namespace HudParts {
class Capsule;
class InstanceRow;
class PlayButton;
class IconButton;
class NoticeRow;
}  // namespace HudParts

class HudWindow : public QWidget {
    Q_OBJECT

public:
    /// 列表里的一行。顺序由调用方排好（`HudInstanceOrder::sorted`），第一行贴着胶囊条。
    struct Instance {
        QString id;
        QString title;
        QString subtitle;  ///< 例如「Fabric 1.21.11」
        QIcon icon;        ///< 空的话画方块图标，和主页切换弹层一样
    };

    explicit HudWindow(QWidget *parent = nullptr);
    ~HudWindow() override;

    static constexpr int kWidth = 560;
    static constexpr int kMaxVisibleRows = 6;

    void setInstances(const QList<Instance> &instances, const QString &currentId);
    QString currentInstanceId() const { return m_currentId; }
    int instanceCount() const { return int(m_instances.size()); }

    bool isListExpanded() const { return m_expanded; }
    void expandList();
    void collapseList();

    /// 启动中：▷ 换成环形进度（悬停「正在启动」），点了不再发 `launchRequested`。
    void setStarting(bool starting);
    bool isStarting() const { return m_starting; }
    /// 列表上方一行失败原因 + 「展开」，6 秒后淡出。
    void showLaunchFailure(const QString &reason);
    static int failureVisibleMs() { return 6000; }

    /// 智能体有没有配好 API。没配：输入框只读、占位「配置 API 后可输入」、点它发 `apiSettingsRequested()`。
    void setAgentConfigured(bool configured);
    bool agentConfigured() const { return m_configured; }
    static QString configuredPlaceholder();

    /// HUD 自己的覆盖层（登录卡摆在这里）。开着提示时窗口临时长高到放得下卡片。
    OverlayHost *overlay() const { return m_overlay; }

    /// 胶囊条底边中点（全局逻辑坐标）。高度变化时它不动。
    QPoint anchor() const;
    /// 把胶囊条底边中点摆到 @p point。不做屏幕范围校验（B3 负责兜底）。
    void setAnchor(const QPoint &point);

    /// 显示并播开窗动效：胶囊条从下方 12 px 浮上（220 ms），当前实例行晚 60 ms。
    void showAnimated();
    /// 退出前自己淡出（120 ms），跑完调 @p done。
    void fadeOut(const std::function<void()> &done);

    /// 内容决定的窗口高（不含覆盖层临时加的高）。验证工程用。
    int contentHeight() const;

signals:
    /// 品牌标单击、失败行「展开」：回到完整界面。
    void expandRequested();
    /// 任务栏右键「关闭窗口」、Alt+F4：窗口没关，B3 接到 `MainWindow::close()`。
    void closeRequested();
    /// 胶囊条右端的最小化按钮。窗口自己不动：最小化到任务栏还是收进托盘由 B3 定。
    void minimizeRequested();
    /// 列表里选了一行（已收起）。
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
    bool nativeEvent(const QByteArray &eventType, void *message, qintptr *result) override;
    void paintEvent(QPaintEvent *event) override;
    bool eventFilter(QObject *watched, QEvent *event) override;
    void closeEvent(QCloseEvent *event) override;
    void keyPressEvent(QKeyEvent *event) override;

private:
    void rebuildRows();
    void syncState();
    void applyHeight();
    int targetHeight() const;
    void moveHighlight(int step);
    void pick(int index);
    void finishCollapse();
    void fadeList(const std::function<void()> &done);
    void refreshInput();
    void triggerLaunch();
    void restyle();
    void fitOverlay();

    WindowChrome *m_chrome = nullptr;
    OverlayHost *m_overlay = nullptr;
    HudParts::NoticeRow *m_failRow = nullptr;
    QWidget *m_listArea = nullptr;
    HudParts::InstanceRow *m_currentRow = nullptr;
    QScrollArea *m_scroll = nullptr;
    QWidget *m_rowsHost = nullptr;
    QVBoxLayout *m_rowsLayout = nullptr;
    QList<HudParts::InstanceRow *> m_rows;  ///< 和 m_instances 同序（0 = 贴着胶囊条那一行）
    QWidget *m_empty = nullptr;
    HudParts::Capsule *m_capsule = nullptr;
    TitleBarButton *m_brand = nullptr;
    HudParts::PlayButton *m_play = nullptr;
    QLineEdit *m_input = nullptr;
    QLabel *m_hint = nullptr;
    HudParts::IconButton *m_minimize = nullptr;

    QList<Instance> m_instances;
    QString m_currentId;
    int m_highlight = -1;
    bool m_expanded = false;
    bool m_collapsing = false;
    bool m_starting = false;
    bool m_configured = false;
    bool m_brandDragging = false;
    QPoint m_brandPressAt;
    int m_overlayNeed = 0;  ///< 覆盖层开着提示时要的高（0 = 不用让）
    QPointer<QWidget> m_watchedCard;  ///< 盯着它的 LayoutRequest：内容后填、换行重排时卡片会变高
};
