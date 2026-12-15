/**
 * @file HudInstanceOrder.hpp
 * @brief HUD 小窗实例列表的排序：当前实例 → 收藏 → 最近启动 → 其余。
 *
 * 【为什么单独一层】
 *
 * HUD 列表和主页「切换实例」弹层用的是同一个数据源（`currentFolderInstancePickerRows()`），
 * 但 HUD 只显示一列、按"最可能想开的排在前面"摆。这条次序要是写在主窗口里，验证工程
 * 驱动不了它；写成纯函数以后 `tests/core_modules/HudInstanceOrderTests.cpp` 直接钉。
 *
 * 【为什么不 include `ui/MainWindowUI.hpp`】
 *
 * 行类型 `MainWindowUI::HomePickerInstance` 定义在那个一千多行的界面头里，为了一个排序
 * 把整份界面拖进核心测试不划算，所以按行类型展开成模板：只要四个字段
 * `current` / `favorite` / `recentRank` / `title`。
 */
#pragma once

#include <QCollator>
#include <QList>
#include <QString>

#include <algorithm>

namespace HudInstanceOrder {

namespace detail {

/// 名称比较：`QCollator` 开数字感知，`1.21.11` 排在 `1.21.2` 后面。
///
/// 名字完全相同时按原串再定一次次序 —— 两个文件夹里各有一个同名实例是真会出现的，
/// 那种情况下"谁先谁后"不该跟着输入次序变，不然同一份列表每次刷新都可能换位置。
inline bool nameLess(const QString &left, const QString &right, QCollator &collator) {
    const int compared = collator.compare(left, right);
    if (compared != 0) {
        return compared < 0;
    }
    return left < right;
}

}  // namespace detail

/**
 * @brief 把一份实例行按 HUD 要的次序摆好。
 *
 * 分段：当前实例 → 收藏 → 最近启动过的 → 其余。每一行只出现一次 —— 当前实例同时是收藏、
 * 收藏同时是最近启动过的，都只进前面那一段。收藏与"其余"两段按名称排；
 * 「最近启动」那一段按 `recentRank` 升序（0 = 最近一次），名次相同保持输入次序。
 *
 * @param rows 行类型只要带 `current`（bool）、`favorite`（bool）、
 *             `recentRank`（int，-1 = 没启动过）、`title`（QString）四个字段。
 *             `MainWindowUI::HomePickerInstance` 就是其中之一。
 */
template <typename Row>
QList<Row> sorted(const QList<Row> &rows) {
    QList<Row> current;
    QList<Row> favorites;
    QList<Row> recent;
    QList<Row> rest;
    for (const Row &row : rows) {
        if (row.current) {
            current.append(row);
        } else if (row.favorite) {
            favorites.append(row);
        } else if (row.recentRank >= 0) {
            recent.append(row);
        } else {
            rest.append(row);
        }
    }

    QCollator collator;
    collator.setNumericMode(true);
    const auto byName = [&collator](const Row &left, const Row &right) {
        return detail::nameLess(left.title, right.title, collator);
    };
    // 当前实例那一段正常只有一行；输入里真出现两个 current 时也给它一个确定次序。
    std::stable_sort(current.begin(), current.end(), byName);
    std::stable_sort(favorites.begin(), favorites.end(), byName);
    std::stable_sort(rest.begin(), rest.end(), byName);
    std::stable_sort(recent.begin(), recent.end(),
                     [](const Row &left, const Row &right) {
                         return left.recentRank < right.recentRank;
                     });

    QList<Row> out;
    out.reserve(rows.size());
    out += current;
    out += favorites;
    out += recent;
    out += rest;
    return out;
}

}  // namespace HudInstanceOrder
