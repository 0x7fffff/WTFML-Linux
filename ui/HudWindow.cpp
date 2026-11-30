#include "HudWindow.hpp"

#include "AgentPage.hpp"
#include "Animations.hpp"
#include "ChromeDialog.hpp"
#include "OverlayHost.hpp"
#include "Theme.hpp"
#include "TitleBar.hpp"
#include "VersionIcons.hpp"
#include "WindowChrome.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimer>
#include <QVBoxLayout>
#include <QVariantAnimation>
#include <QWindow>

#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace HudParts {
namespace {
constexpr int kMargin = 10;     // 窗口四周
constexpr int kGap = 6;         // 失败行 / 列表 / 胶囊条之间
constexpr int kRowH = 40;
constexpr int kCapsuleH = 52;
constexpr int kFailH = 32;
constexpr int kOpenRise = 12;   // 开窗：从下方 12 px 浮上
constexpr int kOpenMs = 220;
constexpr int kOpenRowDelayMs = 60;
constexpr int kRowStaggerMs = 18;  // 展开：每行间隔 18 ms、各 160 ms
constexpr int kRowMs = 160;
constexpr int kRowRise = 8;
constexpr int kListFadeMs = 120;   // 收起：先淡出行
constexpr int kExitFadeMs = 120;
constexpr int kNoticeFadeMs = 200;

bool keyboardReason(Qt::FocusReason reason) {
    return reason == Qt::TabFocusReason || reason == Qt::BacktabFocusReason;
}

QFont pixelFont(QFont font, int px) {
    font.setPixelSize(px);
    return font;
}
}  // namespace

/// 圆形小按钮的公共部分：悬停 / 按下重画、键盘焦点才画焦点圈。
class RoundButton : public QAbstractButton {
public:
    explicit RoundButton(int side, QWidget *parent) : QAbstractButton(parent) {
        setFixedSize(side, side);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setFocusPolicy(Qt::TabFocus);
    }

protected:
    bool event(QEvent *event) override {
        if (event->type() == QEvent::HoverEnter || event->type() == QEvent::HoverLeave) update();
        return QAbstractButton::event(event);
    }
    void focusInEvent(QFocusEvent *event) override {
        m_keyboardFocus = keyboardReason(event->reason());
        QAbstractButton::focusInEvent(event);
        update();
    }
    void focusOutEvent(QFocusEvent *event) override {
        m_keyboardFocus = false;
        QAbstractButton::focusOutEvent(event);
        update();
    }
    void paintFocus(QPainter &p) const {
        if (!m_keyboardFocus || !hasFocus()) return;
        p.setPen(QPen(Theme::tokens().focus, 2));
        p.setBrush(Qt::NoBrush);
        p.drawEllipse(QRectF(rect()).adjusted(1, 1, -1, -1));
    }
    bool hot() const { return isEnabled() && (underMouse() || isDown()); }

private:
    bool m_keyboardFocus = false;
};

/// 胶囊条的底：和智能体页输入岛同一层玻璃面，圆头。
class Capsule final : public QWidget {
public:
    using QWidget::QWidget;

protected:
    void paintEvent(QPaintEvent *) override {
        const Theme::Tokens t = Theme::tokens();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        p.setPen(QPen(t.stroke, 1));
        p.setBrush(t.glass);
        p.drawRoundedRect(r, r.height() / 2, r.height() / 2);
    }
};

/// 实例一行：26 封面 + 名字 + 右边版本小字（画法同主页「切换实例」弹层）；收起态那一行右边多一个 ⌃。
class InstanceRow final : public QAbstractButton {
public:
    explicit InstanceRow(QWidget *parent) : QAbstractButton(parent) {
        setFixedHeight(kRowH);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setFocusPolicy(Qt::NoFocus);
    }
    void setInstance(const HudWindow::Instance &item) {
        m_item = item;
        setText(item.title);
        setAccessibleName(item.title);
        setAccessibleDescription(item.subtitle);
        setProperty("hudInstanceId", item.id);
        update();
    }
    QString id() const { return m_item.id; }
    void setCurrent(bool on) { m_current = on; update(); }
    bool isCurrent() const { return m_current; }
    void setKeyHot(bool on) { m_keyHot = on; update(); }
    bool keyHot() const { return m_keyHot; }
    void setChevron(bool on) { m_chevron = on; update(); }
    QSize sizeHint() const override { return QSize(200, kRowH); }

protected:
    bool event(QEvent *event) override {
        if (event->type() == QEvent::HoverEnter || event->type() == QEvent::HoverLeave) update();
        return QAbstractButton::event(event);
    }
    void focusInEvent(QFocusEvent *event) override {
        m_keyboardFocus = keyboardReason(event->reason());
        QAbstractButton::focusInEvent(event);
        update();
    }
    void focusOutEvent(QFocusEvent *event) override {
        m_keyboardFocus = false;
        QAbstractButton::focusOutEvent(event);
        update();
    }
    void paintEvent(QPaintEvent *) override {
        const Theme::Tokens t = Theme::tokens();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRect r = rect();
        const bool hot = underMouse() || isDown() || m_keyHot;
        if (m_current || hot) {
            p.setPen(Qt::NoPen);
            p.setBrush(m_current ? t.selected : t.fillPress);
            p.drawRoundedRect(QRectF(r), 8, 8);
        }
        if (m_keyboardFocus && hasFocus()) {
            p.setPen(QPen(t.focus, 2));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(r).adjusted(1, 1, -1, -1), 7, 7);
        }
        const QRect cover(r.left() + 12, r.center().y() - 13 + 1, 26, 26);
        if (!m_item.icon.isNull()) {
            m_item.icon.paint(&p, cover);
        } else {
            p.drawPixmap(cover, VersionIcons::isoBlock(VersionIcons::isoBlockKindFor(m_item.title), 26));
        }
        int right = r.right() - 12;
        if (m_chevron) {
            VersionIcons::paintLine(p, QStringLiteral("up"), QRectF(right - 14, r.center().y() - 7 + 1, 14, 14),
                                    t.secondary, 1.6);
            right -= 14 + 10;
        }
        const QColor ink = m_current ? Theme::textTone(t.accentInk, t.deep) : t.text;
        const QFont name = pixelFont(font(), Theme::textSize(Theme::TextRole::Body));
        const QFont small = pixelFont(font(), Theme::textSize(Theme::TextRole::Caption));
        const int subWidth = m_item.subtitle.isEmpty() ? 0 : QFontMetrics(small).horizontalAdvance(m_item.subtitle);
        const int textLeft = r.left() + 48;
        const QRect nameBox(textLeft, r.top(), qMax(0, right - textLeft - (subWidth > 0 ? subWidth + 12 : 0)), r.height());
        p.setFont(name);
        p.setPen(ink);
        p.drawText(nameBox, Qt::AlignLeft | Qt::AlignVCenter,
                   QFontMetrics(name).elidedText(m_item.title, Qt::ElideRight, nameBox.width()));
        if (subWidth > 0) {
            QColor subInk = m_current ? ink : t.secondary;
            if (m_current) subInk.setAlphaF(0.8);
            p.setFont(small);
            p.setPen(subInk);
            p.drawText(QRect(right - subWidth, r.top(), subWidth, r.height()), Qt::AlignRight | Qt::AlignVCenter,
                       m_item.subtitle);
        }
    }

private:
    HudWindow::Instance m_item;
    bool m_current = false;
    bool m_keyHot = false;
    bool m_chevron = false;
    bool m_keyboardFocus = false;
};

/// ▷：主题色实心圆 + 实心三角；启动中换成环形进度。
class PlayButton final : public RoundButton {
public:
    explicit PlayButton(QWidget *parent) : RoundButton(36, parent) {
        m_spin = new QVariantAnimation(this);
        m_spin->setStartValue(0.0);
        m_spin->setEndValue(360.0);
        m_spin->setDuration(900);
        m_spin->setLoopCount(-1);
        connect(m_spin, &QVariantAnimation::valueChanged, this, [this](const QVariant &value) {
            m_angle = value.toReal();
            update();
        });
    }
    void setStarting(bool on) {
        m_starting = on;
        on ? m_spin->start() : m_spin->stop();
        setCursor(on ? Qt::ArrowCursor : Qt::PointingHandCursor);
        update();
    }
    bool starting() const { return m_starting; }

protected:
    void paintEvent(QPaintEvent *) override {
        const Theme::Tokens t = Theme::tokens();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r = QRectF(rect()).adjusted(1, 1, -1, -1);
        if (m_starting) {
            const QRectF ring = r.adjusted(4, 4, -4, -4);
            p.setBrush(Qt::NoBrush);
            p.setPen(QPen(t.fillPress, 3));
            p.drawEllipse(ring);
            QPen arc(t.primary, 3);
            arc.setCapStyle(Qt::RoundCap);
            p.setPen(arc);
            p.drawArc(ring, qRound((90.0 - m_angle) * 16), -100 * 16);
            paintFocus(p);
            return;
        }
        const QColor fill = !isEnabled() ? t.fillPress
                            : isDown()   ? Theme::primaryPressedFill()
                            : hot()      ? Theme::primaryHoverFill()
                                         : t.primary;
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawEllipse(r);
        // 三角形视觉重心偏左，往右挪 1.5 px 才看着居中。
        const QPointF c = r.center() + QPointF(1.5, 0);
        QPainterPath tri;
        tri.moveTo(c + QPointF(-4.5, -6.5));
        tri.lineTo(c + QPointF(6.5, 0));
        tri.lineTo(c + QPointF(-4.5, 6.5));
        tri.closeSubpath();
        p.setPen(QPen(isEnabled() ? t.onPrimary : t.disabled, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.setBrush(isEnabled() ? t.onPrimary : t.disabled);
        p.drawPath(tri);
        paintFocus(p);
    }

private:
    QVariantAnimation *m_spin = nullptr;
    qreal m_angle = 0.0;
    bool m_starting = false;
};

/// 胶囊条右端的小圆钮（最小化）：无底，悬停 / 按下走中性灰。
class IconButton final : public RoundButton {
public:
    IconButton(const QString &icon, QWidget *parent) : RoundButton(28, parent), m_icon(icon) {}

protected:
    void paintEvent(QPaintEvent *) override {
        const Theme::Tokens t = Theme::tokens();
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        if (hot()) {
            p.setPen(Qt::NoPen);
            p.setBrush(t.fillPress);
            p.drawEllipse(QRectF(rect()));
        }
        const QRectF box(width() / 2.0 - 7, height() / 2.0 - 7, 14, 14);
        VersionIcons::paintLine(p, m_icon, box, hot() ? t.text : t.secondary, 1.6);
        paintFocus(p);
    }

private:
    QString m_icon;
};

/// 列表上方那一行失败原因 + 「展开」。6 秒后淡出，淡完调 onGone。
class NoticeRow final : public QWidget {
public:
    explicit NoticeRow(QWidget *parent) : QWidget(parent) {
        setObjectName(QStringLiteral("hudFailRow"));
        setFixedHeight(kFailH);
        auto *row = new QHBoxLayout(this);
        row->setContentsMargins(12, 0, 4, 0);
        row->setSpacing(8);
        m_text = new QLabel(this);
        m_text->setObjectName(QStringLiteral("hudFailText"));
        m_text->setFont(pixelFont(m_text->font(), Theme::textSize(Theme::TextRole::Caption)));
        m_text->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        row->addWidget(m_text, 1);
        expand = new QPushButton(HudWindow::tr("展开"), this);
        expand->setObjectName(QStringLiteral("hudFailExpand"));
        expand->setCursor(Qt::PointingHandCursor);
        Theme::markButton(expand, Theme::ButtonKind::Ghost);
        row->addWidget(expand);
        m_timer = new QTimer(this);
        m_timer->setSingleShot(true);
        connect(m_timer, &QTimer::timeout, this, [this]() { vanish(); });
    }
    void showReason(const QString &reason) {
        m_reason = reason;
        setToolTip(reason);
        setGraphicsEffect(nullptr);
        elide();
        show();
        m_timer->start(HudWindow::failureVisibleMs());
    }
    QString reason() const { return m_reason; }
    void restyle() {
        const Theme::Tokens t = Theme::tokens();
        QPalette pal = m_text->palette();
        pal.setColor(QPalette::WindowText, Theme::textTone(t.dangerInk, t.danger));
        m_text->setPalette(pal);
        update();
    }

    QPushButton *expand = nullptr;
    std::function<void()> onGone;

protected:
    void paintEvent(QPaintEvent *) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(Theme::tokens().dangerSoft);
        p.drawRoundedRect(QRectF(rect()), 8, 8);
    }
    void resizeEvent(QResizeEvent *event) override {
        QWidget::resizeEvent(event);
        elide();
    }

private:
    void elide() {
        m_text->setText(m_text->fontMetrics().elidedText(m_reason, Qt::ElideRight, qMax(0, m_text->width())));
    }
    void vanish() {
        const auto gone = [this]() {
            hide();
            setGraphicsEffect(nullptr);
            if (onGone) onGone();
        };
        if (!Anim::enabled()) {  // 只有验证工程会关动效
            gone();
            return;
        }
        auto *effect = new QGraphicsOpacityEffect(this);
        setGraphicsEffect(effect);
        auto *fade = new QPropertyAnimation(effect, "opacity", this);
        fade->setDuration(kNoticeFadeMs);
        fade->setStartValue(1.0);
        fade->setEndValue(0.0);
        connect(fade, &QPropertyAnimation::finished, this, [this, gone]() { QTimer::singleShot(0, this, gone); });
        fade->start(QAbstractAnimation::DeleteWhenStopped);
    }

    QLabel *m_text = nullptr;
    QTimer *m_timer = nullptr;
    QString m_reason;
};
}  // namespace HudParts

using namespace HudParts;

HudWindow::HudWindow(QWidget *parent) : QWidget(parent, Qt::Window) {
    setObjectName(QStringLiteral("hudWindow"));
    setWindowTitle(QStringLiteral("WTFML"));
    // 不要最大化框（双击不放大）；最小化框要留：任务栏单击才能在最小化 / 还原之间切换。
    setWindowFlags(Qt::Window | Qt::WindowTitleHint | Qt::WindowSystemMenuHint | Qt::WindowMinimizeButtonHint |
                   Qt::WindowCloseButtonHint);

    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(kMargin, kMargin, kMargin, kMargin);
    root->setSpacing(kGap);
    root->addStretch(1);  // 覆盖层临时撑高时，多出来的高都在上面，胶囊条仍贴底

    m_failRow = new NoticeRow(this);
    m_failRow->hide();
    m_failRow->onGone = [this]() { applyHeight(); };
    connect(m_failRow->expand, &QPushButton::clicked, this, &HudWindow::expandRequested);
    root->addWidget(m_failRow);

    m_listArea = new QWidget(this);
    m_listArea->setObjectName(QStringLiteral("hudListArea"));
    auto *list = new QVBoxLayout(m_listArea);
    list->setContentsMargins(0, 0, 0, 0);
    list->setSpacing(0);
    m_currentRow = new InstanceRow(m_listArea);
    m_currentRow->setObjectName(QStringLiteral("hudCurrentRow"));
    m_currentRow->setChevron(true);
    m_currentRow->setFocusPolicy(Qt::StrongFocus);
    m_currentRow->installEventFilter(this);
    connect(m_currentRow, &QAbstractButton::clicked, this, &HudWindow::expandList);
    list->addWidget(m_currentRow);

    m_scroll = new QScrollArea(m_listArea);
    m_scroll->setObjectName(QStringLiteral("hudInstanceList"));
    m_scroll->setFrameShape(QFrame::NoFrame);
    m_scroll->setWidgetResizable(true);
    m_scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_scroll->setAutoFillBackground(false);
    m_scroll->viewport()->setAutoFillBackground(false);
    m_scroll->setFocusPolicy(Qt::StrongFocus);
    m_scroll->installEventFilter(this);
    m_rowsHost = new QWidget;
    m_rowsHost->setObjectName(QStringLiteral("hudInstanceRows"));
    m_rowsHost->setAutoFillBackground(false);
    m_rowsLayout = new QVBoxLayout(m_rowsHost);
    m_rowsLayout->setContentsMargins(0, 0, 0, 0);
    m_rowsLayout->setSpacing(0);
    m_scroll->setWidget(m_rowsHost);
    Anim::installSmoothWheel(m_scroll, kRowH);
    m_scroll->hide();
    list->addWidget(m_scroll);

    m_empty = new QWidget(m_listArea);
    m_empty->setObjectName(QStringLiteral("hudEmpty"));
    m_empty->setFixedHeight(kRowH);
    {
        auto *row = new QHBoxLayout(m_empty);
        row->setContentsMargins(12, 0, 4, 0);
        row->setSpacing(8);
        auto *text = new QLabel(QCoreApplication::translate("MainWindowUI", "暂无实例"), m_empty);
        text->setObjectName(QStringLiteral("hudEmptyText"));
        row->addWidget(text);
        row->addStretch(1);
        auto *download = new QPushButton(QCoreApplication::translate("MainWindowUI", "下载游戏"), m_empty);
        download->setObjectName(QStringLiteral("hudDownload"));
        download->setCursor(Qt::PointingHandCursor);
        Theme::markButton(download, Theme::ButtonKind::Ghost);
        connect(download, &QPushButton::clicked, this, &HudWindow::downloadRequested);
        row->addWidget(download);
    }
    m_empty->hide();
    list->addWidget(m_empty);
    root->addWidget(m_listArea);

    m_capsule = new Capsule(this);
    m_capsule->setObjectName(QStringLiteral("hudCapsule"));
    m_capsule->setFixedHeight(kCapsuleH);
    auto *bar = new QHBoxLayout(m_capsule);
    bar->setContentsMargins(14, 8, 10, 8);
    bar->setSpacing(10);
    m_brand = new TitleBarButton(TitleBarButton::Glyph::Logo, QColor(), QColor(), m_capsule);
    m_brand->setObjectName(QStringLiteral("hudBrand"));
    m_brand->setToolTip(tr("展开"));
    m_brand->setAccessibleName(tr("展开"));
    m_brand->installEventFilter(this);
    connect(m_brand, &QAbstractButton::clicked, this, &HudWindow::expandRequested);
    bar->addWidget(m_brand);
    m_play = new PlayButton(m_capsule);
    m_play->setObjectName(QStringLiteral("hudPlay"));
    connect(m_play, &QAbstractButton::clicked, this, &HudWindow::triggerLaunch);
    bar->addWidget(m_play);
    m_input = new QLineEdit(m_capsule);
    m_input->setObjectName(QStringLiteral("hudInput"));
    m_input->setFrame(false);
    m_input->setStyleSheet(QStringLiteral("QLineEdit { background: transparent; border: none; padding: 0; }"));
    m_input->installEventFilter(this);
    bar->addWidget(m_input, 1);
    m_hint = new QLabel(tr("Enter 发送"), m_capsule);
    m_hint->setObjectName(QStringLiteral("hudEnterHint"));
    m_hint->setFont(pixelFont(m_hint->font(), Theme::textSize(Theme::TextRole::Caption)));
    m_hint->setForegroundRole(QPalette::PlaceholderText);
    bar->addWidget(m_hint);
    m_minimize = new IconButton(QStringLiteral("min"), m_capsule);
    m_minimize->setObjectName(QStringLiteral("hudMinimize"));
    m_minimize->setToolTip(QCoreApplication::translate("TitleBar", "最小化"));
    m_minimize->setAccessibleName(QCoreApplication::translate("TitleBar", "最小化"));
    // 最小化后去哪（任务栏 / 托盘）由 B3 接线定，这里只交出去。
    connect(m_minimize, &QAbstractButton::clicked, this, &HudWindow::minimizeRequested);
    bar->addWidget(m_minimize);
    root->addWidget(m_capsule);

    // 最后建：叠在所有内容上面。登录卡（480）+ 两边 24 = 528，宽 560 放得下。
    m_overlay = new OverlayHost(this, this);
    m_overlay->setObjectName(QStringLiteral("hudOverlay"));
    m_overlay->installEventFilter(this);

    // 没有标题栏：拖窗靠胶囊条空白处和品牌标（按住拖动，见 eventFilter）。自己拖窗，不带出贴靠。
    m_chrome = new WindowChrome(this, nullptr, this);
    m_chrome->setOwnMove(true);
    m_chrome->addDragStrip(m_brand);

    Theme::follow(this, [this]() { restyle(); });
    restyle();
    refreshInput();
    syncState();
}

HudWindow::~HudWindow() = default;

QString HudWindow::configuredPlaceholder() { return tr("描述想玩的版本或整合包…"); }

void HudWindow::restyle() {
    const Theme::Tokens t = Theme::tokens();
    m_brand->setInkColor(t.text);
    if (auto *text = m_empty->findChild<QLabel *>(QStringLiteral("hudEmptyText"))) {
        QPalette pal = text->palette();
        pal.setColor(QPalette::WindowText, t.secondary);
        text->setPalette(pal);
    }
    m_failRow->restyle();
    for (QWidget *w : findChildren<QWidget *>()) w->update();
    update();
}

void HudWindow::setInstances(const QList<Instance> &instances, const QString &currentId) {
    m_instances = instances;
    m_currentId = currentId;
    const auto found = std::find_if(m_instances.cbegin(), m_instances.cend(),
                                    [&](const Instance &item) { return item.id == currentId; });
    if (found == m_instances.cend()) m_currentId = m_instances.isEmpty() ? QString() : m_instances.first().id;
    if (m_instances.isEmpty()) m_expanded = false;
    rebuildRows();
    syncState();
}

void HudWindow::rebuildRows() {
    // 行可能正处在自己的 clicked 里（选中 → 调用方立刻重灌列表），不能当场删。
    for (InstanceRow *row : std::as_const(m_rows)) {
        m_rowsLayout->removeWidget(row);
        row->hide();
        row->deleteLater();
    }
    m_rows.clear();
    m_highlight = -1;
    // 第 0 行贴着胶囊条：列表从选中行往上长（方案 §3.2），所以倒着摆。
    for (int i = int(m_instances.size()) - 1; i >= 0; --i) {
        auto *row = new InstanceRow(m_rowsHost);
        row->setObjectName(QStringLiteral("hudInstanceRow"));
        row->setInstance(m_instances.at(i));
        row->setCurrent(m_instances.at(i).id == m_currentId);
        connect(row, &QAbstractButton::clicked, this, [this, row]() { pick(int(m_rows.indexOf(row))); });
        m_rowsLayout->addWidget(row);
        m_rows.prepend(row);
    }
    for (int i = 0; i < m_rows.size(); ++i) {
        if (m_rows.at(i)->isCurrent()) m_highlight = i;
    }
}

void HudWindow::syncState() {
    const int count = int(m_instances.size());
    const bool empty = count == 0;
    if (!empty) {
        const auto it = std::find_if(m_instances.cbegin(), m_instances.cend(),
                                     [this](const Instance &item) { return item.id == m_currentId; });
        m_currentRow->setInstance(it != m_instances.cend() ? *it : m_instances.first());
    }
    m_empty->setVisible(empty);
    m_currentRow->setVisible(!empty && !m_expanded);
    m_scroll->setVisible(!empty && m_expanded);
    m_scroll->setFixedHeight(qMin(count, kMaxVisibleRows) * kRowH);
    for (int i = 0; i < m_rows.size(); ++i) {
        m_rows.at(i)->setCurrent(m_rows.at(i)->id() == m_currentId);
        m_rows.at(i)->setKeyHot(m_expanded && i == m_highlight);
    }
    m_play->setEnabled(!empty);
    m_play->setToolTip(m_starting ? tr("正在启动")
                       : empty    ? QCoreApplication::translate("MainWindowUI", "暂无实例")
                                  : QCoreApplication::translate("MainWindowUI", "启动游戏"));
    m_play->setAccessibleName(m_play->toolTip());
    applyHeight();
}

int HudWindow::contentHeight() const {
    int h = 2 * kMargin + kCapsuleH + kGap;
    if (!m_failRow->isHidden()) h += kFailH + kGap;
    const int count = int(m_instances.size());
    h += (m_expanded && count > 0) ? qMin(count, kMaxVisibleRows) * kRowH : kRowH;
    return h;
}

int HudWindow::targetHeight() const { return qMax(contentHeight(), m_overlayNeed); }

QPoint HudWindow::anchor() const {
    const QRect g = geometry();
    return QPoint(g.x() + kWidth / 2, g.y() + g.height() - kMargin);
}

void HudWindow::setAnchor(const QPoint &point) {
    const int h = targetHeight();
    setMinimumSize(kWidth, 0);
    setMaximumSize(kWidth, QWIDGETSIZE_MAX);
    setGeometry(point.x() - kWidth / 2, point.y() + kMargin - h, kWidth, h);
    setFixedSize(kWidth, h);
}

void HudWindow::applyHeight() {
    const int h = targetHeight();
    if (h == height() && minimumHeight() == h && maximumHeight() == h && width() == kWidth) return;
    // 一次 setGeometry = 一次 SetWindowPos，位置和大小同一拍落地，锚点不跳。
    setAnchor(anchor());
}

void HudWindow::expandList() {
    if (m_expanded || m_collapsing || m_instances.isEmpty()) return;
    m_expanded = true;
    if (m_highlight < 0) m_highlight = 0;
    syncState();  // 窗口一步长到目标高
    m_scroll->setFocus(Qt::OtherFocusReason);
    const auto reveal = [this]() {
        if (!m_expanded || m_highlight < 0 || m_highlight >= m_rows.size()) return;
        m_scroll->verticalScrollBar()->setValue(m_scroll->verticalScrollBar()->maximum());
        m_scroll->ensureWidgetVisible(m_rows.at(m_highlight), 0, 0);
    };
    reveal();
    QTimer::singleShot(0, this, reveal);
    // 当前那一行原地不动；别的行从下往上逐行浮现，看不见的那几行不用动。
    int k = 0;
    for (int i = 0; i < m_rows.size() && i <= kMaxVisibleRows; ++i) {
        if (m_rows.at(i)->isCurrent()) continue;
        Anim::riseIn(m_rows.at(i), kRowStaggerMs * k++, kRowMs, kRowRise);
    }
}

void HudWindow::collapseList() {
    if (!m_expanded || m_collapsing) return;
    m_collapsing = true;
    fadeList([this]() { finishCollapse(); });
}

void HudWindow::fadeList(const std::function<void()> &done) {
    if (!Anim::enabled()) {  // 只有验证工程会关动效
        done();
        return;
    }
    auto *effect = new QGraphicsOpacityEffect(m_scroll);
    m_scroll->setGraphicsEffect(effect);
    auto *fade = new QPropertyAnimation(effect, "opacity", this);
    fade->setDuration(kListFadeMs);
    fade->setStartValue(1.0);
    fade->setEndValue(0.0);
    fade->setEasingCurve(QEasingCurve::OutQuad);
    connect(fade, &QPropertyAnimation::finished, this, [this, done]() {
        QTimer::singleShot(0, this, [this, done]() {
            m_scroll->setGraphicsEffect(nullptr);
            done();
        });
    });
    fade->start(QAbstractAnimation::DeleteWhenStopped);
}

void HudWindow::finishCollapse() {
    const bool hadFocus = m_scroll->hasFocus();
    m_collapsing = false;
    m_expanded = false;
    syncState();  // 先收高度，再让当前行浮上来
    if (m_currentRow->isVisible()) {
        Anim::riseIn(m_currentRow, 0, kRowMs, kRowRise);
        if (hadFocus) m_currentRow->setFocus(Qt::OtherFocusReason);
    }
}

void HudWindow::moveHighlight(int step) {
    if (m_rows.isEmpty()) return;
    m_highlight = qBound(0, (m_highlight < 0 ? 0 : m_highlight) + step, int(m_rows.size()) - 1);
    for (int i = 0; i < m_rows.size(); ++i) m_rows.at(i)->setKeyHot(i == m_highlight);
    m_scroll->ensureWidgetVisible(m_rows.at(m_highlight), 0, 0);
}

void HudWindow::pick(int index) {
    if (index < 0 || index >= m_rows.size()) return;
    const QString id = m_rows.at(index)->id();
    m_currentId = id;
    m_highlight = index;
    for (InstanceRow *row : std::as_const(m_rows)) row->setCurrent(row->id() == id);
    collapseList();
    emit instanceSelected(id);
}

void HudWindow::setStarting(bool starting) {
    m_starting = starting;
    m_play->setStarting(starting);
    syncState();
}

void HudWindow::triggerLaunch() {
    if (m_starting || m_currentId.isEmpty()) return;
    emit launchRequested(m_currentId);
}

void HudWindow::showLaunchFailure(const QString &reason) {
    m_failRow->showReason(reason);
    applyHeight();
}

void HudWindow::setAgentConfigured(bool configured) {
    m_configured = configured;
    refreshInput();
}

void HudWindow::refreshInput() {
    m_input->setReadOnly(!m_configured);
    m_input->setPlaceholderText(m_configured ? configuredPlaceholder() : AgentPage::unconfiguredPlaceholder());
    m_input->setCursor(m_configured ? Qt::IBeamCursor : Qt::PointingHandCursor);
    m_hint->setVisible(m_configured);
}

void HudWindow::fitOverlay() {
    int need = 0;
    if (m_overlay->isVisible() && m_overlay->promptOpen()) {
        if (QWidget *card = m_overlay->promptCardWidget()) {
            // 上下留白照 OverlayHost::relayout 的算法：自适应卡片可以自带更宽的 wtfmlPromptMargin（登录卡是 32）。
            int margin = OverlayHost::promptMargin();
            for (const QWidget *w : card->findChildren<QWidget *>())
                margin = qMax(margin, w->property("wtfmlPromptMargin").toInt());
            need = card->sizeHint().height() + 2 * margin;
            if (m_watchedCard != card) {
                m_watchedCard = card;
                card->installEventFilter(this);
            }
        }
    }
    if (need == m_overlayNeed) return;
    m_overlayNeed = need;
    applyHeight();
}

void HudWindow::showAnimated() {
    setWindowOpacity(1.0);
    applyHeight();
    show();
    raise();
    activateWindow();
    // riseIn 同步盖上幕布（第一帧就是透明的），不必先藏起来。
    Anim::riseIn(m_capsule, 0, kOpenMs, kOpenRise);
    QWidget *row = m_instances.isEmpty() ? m_empty : (m_expanded ? static_cast<QWidget *>(m_scroll) : m_currentRow);
    Anim::riseIn(row, kOpenRowDelayMs, kOpenMs, kOpenRise);
}

void HudWindow::fadeOut(const std::function<void()> &done) {
    if (!Anim::enabled() || !isVisible()) {  // 关动效只在验证工程里
        if (done) done();
        return;
    }
    auto *fade = new QPropertyAnimation(this, "windowOpacity", this);
    fade->setDuration(kExitFadeMs);
    fade->setStartValue(windowOpacity());
    fade->setEndValue(0.0);
    connect(fade, &QPropertyAnimation::finished, this, [done]() {
        if (done) done();
    });
    fade->start(QAbstractAnimation::DeleteWhenStopped);
}

void HudWindow::paintEvent(QPaintEvent *) { ChromeDialog::paintBackdrop(this); }

void HudWindow::closeEvent(QCloseEvent *event) {
    // 任务栏右键「关闭窗口」/ Alt+F4：窗口自己不关，交给 MainWindow 那条 close()（需要确认时它会展开）。
    event->ignore();
    emit closeRequested();
}

void HudWindow::keyPressEvent(QKeyEvent *event) {
    if (event->key() == Qt::Key_Escape && m_expanded) {
        collapseList();
        return;
    }
    QWidget::keyPressEvent(event);
}

bool HudWindow::eventFilter(QObject *watched, QEvent *event) {
    const QEvent::Type type = event->type();
    if (watched == m_brand) {
        // 品牌标：单击 = 展开；按住拖过一小段 = 拖窗（转给 WindowChrome，那颗已登记成拖拽区）。
        auto *me = static_cast<QMouseEvent *>(event);
        if (type == QEvent::MouseButtonPress && me->button() == Qt::LeftButton) {
            m_brandPressAt = me->globalPosition().toPoint();
            m_brandDragging = false;
        } else if (type == QEvent::MouseMove && (me->buttons() & Qt::LeftButton)) {
            if (m_brandDragging) return true;
            if ((me->globalPosition().toPoint() - m_brandPressAt).manhattanLength() >= QApplication::startDragDistance()) {
                m_brandDragging = true;
                m_brand->setDown(false);  // 这一下不再算单击
                QMouseEvent press(QEvent::MouseButtonPress, mapFromGlobal(m_brandPressAt), m_brandPressAt,
                                  Qt::LeftButton, Qt::LeftButton, me->modifiers());
                QCoreApplication::sendEvent(this, &press);
                return true;
            }
        } else if (type == QEvent::MouseButtonRelease && m_brandDragging) {
            m_brandDragging = false;
            return true;
        }
        return false;
    }
    if (watched == m_input) {
        if (!m_configured) {
            // 只读：鼠标松开、回车、空格都去打开 API 设置。按下也吃掉，免得出选区。
            if (type == QEvent::MouseButtonPress || type == QEvent::MouseButtonDblClick) {
                if (static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton) {
                    m_input->setFocus(Qt::MouseFocusReason);
                    return true;
                }
            } else if (type == QEvent::MouseButtonRelease) {
                if (static_cast<QMouseEvent *>(event)->button() == Qt::LeftButton &&
                    m_input->rect().contains(static_cast<QMouseEvent *>(event)->position().toPoint())) {
                    emit apiSettingsRequested();
                    return true;
                }
            } else if (type == QEvent::KeyPress) {
                const int key = static_cast<QKeyEvent *>(event)->key();
                if (key == Qt::Key_Return || key == Qt::Key_Enter || key == Qt::Key_Space) {
                    emit apiSettingsRequested();
                    return true;
                }
            }
            return false;
        }
        if (type == QEvent::KeyPress) {
            const int key = static_cast<QKeyEvent *>(event)->key();
            if (key == Qt::Key_Return || key == Qt::Key_Enter) {
                const QString text = m_input->text().trimmed();
                if (!text.isEmpty()) emit promptSubmitted(text);
                return true;
            }
        }
        return false;
    }
    if (watched == m_currentRow && type == QEvent::KeyPress) {
        if (static_cast<QKeyEvent *>(event)->key() == Qt::Key_Up) {
            expandList();
            return true;
        }
        return false;
    }
    if (watched == m_scroll && type == QEvent::KeyPress) {
        switch (static_cast<QKeyEvent *>(event)->key()) {
        case Qt::Key_Up: moveHighlight(1); return true;  // 第 0 行在最下面，往上 = 序号加一
        case Qt::Key_Down: moveHighlight(-1); return true;
        case Qt::Key_Return:
        case Qt::Key_Enter:
        case Qt::Key_Space: pick(m_highlight); return true;
        case Qt::Key_Escape: collapseList(); return true;
        default: return false;
        }
    }
    if ((watched == m_overlay && (type == QEvent::Show || type == QEvent::Hide)) ||
        (watched == m_watchedCard && type == QEvent::LayoutRequest)) {
        // 调用方 openPrompt() 之后才往卡片里填内容：下一拍再量。
        QTimer::singleShot(0, this, [this]() { fitOverlay(); });
    }
    return QWidget::eventFilter(watched, event);
}

bool HudWindow::nativeEvent(const QByteArray &eventType, void *message, qintptr *result) {
    if (!m_chrome) return QWidget::nativeEvent(eventType, message, result);  // 构造途中建出原生窗口时
#ifdef Q_OS_WIN
    const MSG *msg = static_cast<const MSG *>(message);
    if (msg->message == WM_NCHITTEST) {
        // 宽高都由内容定：WindowChrome 给的上沿缩放边、系统那圈边框，一律改成不能拖的边。
        qintptr hit = 0;
        if (!m_chrome->handleNativeEvent(message, &hit))
            hit = DefWindowProcW(msg->hwnd, msg->message, msg->wParam, msg->lParam);
        if (hit >= HTLEFT && hit <= HTBOTTOMRIGHT) hit = HTBORDER;
        *result = hit;
        return true;
    }
#endif
    if (m_chrome->handleNativeEvent(message, result)) return true;
    return QWidget::nativeEvent(eventType, message, result);
}
