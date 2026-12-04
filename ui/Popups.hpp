/**
 * @file Popups.hpp
 * @brief 浮层那一层：自绘 tooltip、下拉弹层、菜单共用的磨砂外壳与动效。
 *
 * 「浮层」在这套界面里只有一种面：磨砂玻璃（`tokens().glass`）+ 1px 亮边（`glassEdge`），
 * 没有硬描边。窗口内的一切浮层都走这里，不再各画各的一块不透明方块：
 * - **tooltip**：自绘（系统那个黄底方角气泡不再出现），停 500ms 出、120ms 淡入；淡入**只动
 *   透明度、不动位置**（位置跟着鼠标走，再叠一段位移动画就是两处抢同一个坐标，屏幕上就是抖）；
 *   出现在鼠标右下方并跟着鼠标走，正文最宽 420 到了换行，字少时框跟着变窄；
 *   只给图标按钮和条目用，文字按钮不出提示（按 `text()` 判，见 `TooltipDriver::isTextButton`）；
 *   `ElidedLabel` 那类“控件比文字宽”的控件只有落在**画出来的那截字**上才出（见
 *   `ElidedLabel::textRect()`）；在紧挨着的两格之间挪动时提示原地换字、不收起重弹
 *   （离开后延 `kTooltipSwapMs` 才真收）。
 * - **下拉弹层**（`QComboBox` 那 67 处全仓一个样）：圆角 14、内边距 6、行高 34、圆角 8，
 *   最多露 8 项，超出在弹层里滚（滚轮 / 拖动 / 键盘），右缘一条 3px 细条**只在滚动时**露
 *   出来、停 600ms 淡出；项数超过 15 的（旗帜图案、附魔）顶上多一条搜索框。
 * - **菜单**（右键 / 「…」）、补全列表以及其他 `Qt::Popup` 自建浮层：同一个 `paintSurface()` 画的底，
 *   建窗都走 `preparePopup()`。
 *
 * 真·透桌面：Win11 且磨砂生效时给浮层挂 DWM 瞬态亚克力（`DWMSBT_TRANSIENTWINDOW`），
 * 与主窗口同一档材质；系统背板用不了（Win10 / 关透明 / 高对比度）就只剩这层着色玻璃。
 *
 * 限制：截图（`QWidget::grab()`）拍不到 DWM 合成的那一层，验收图里看到的是自绘着色玻璃。
 */

#pragma once

#include <QColor>
#include <QPoint>
#include <QRect>
#include <QRectF>
#include <QString>

class QApplication;
class QPainter;
class QWidget;

namespace Popups {

/// 产品与验证工程各调一次（`Theme::apply()` 里调，重复调用无副作用）。
void install(QApplication &app);

/// 浮层面：磨砂底 + 1px 亮边，无硬描边。半径按规格给（tooltip 8 / 下拉与菜单 14）。
void paintSurface(QPainter &painter, const QRectF &rect, qreal radius);

/// 建弹层窗的唯一入口：自造的顶层浮层（`Qt::Popup` / `Qt::ToolTip`）一律在构造里、第一次
/// `show()` 之前调一次，接着在 `paintEvent` 里用 `paintSurface()` 画底。
/// 它做三件事：无边框、半透明（两样齐了 Windows 才建分层窗口，圆角外不露直角黑框）、
/// HWND 已在时挂 Win11 瞬态亚克力。幂等，上屏后再调只补背板。
/// 注意：旗标要在显示之前改；已经显示了才来补无边框时只打一条警告，
/// ui_check 的弹层守卫（`PopupWindowGuard`）会把这块窗报成 FAIL。
void preparePopup(QWidget *popup);

/// 自己弹一条提示（列表代理那种 `QToolTip::showText` 的去处用它）。
/// 落在 @p globalPos（鼠标）右下方，放不下翻到另一侧；`anchor` 不参与定位，只为调用方不用改。
void showTooltip(const QString &text, const QPoint &globalPos, const QWidget *anchor = nullptr);
/// 提示正亮着时把它挪到鼠标 @p globalPos 旁（不亮就什么都不做）。
void moveTooltipTo(const QPoint &globalPos);
void hideTooltip();
/// 正在显示的那条（测试用）：文案与它落的全局几何。
QString tooltipText();
QRect tooltipGeometry();
bool tooltipVisible();

/// 文字按钮不出提示：`QAbstractButton` 且 `text()` 非空。图标钮（没字）照旧出。
bool isTextButton(const QWidget *widget);

}  // namespace Popups
