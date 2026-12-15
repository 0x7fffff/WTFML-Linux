#include "Support.hpp"

#include "controllers/HudInstanceOrder.hpp"

// HUD 小窗实例列表的次序：当前实例 → 收藏 → 最近启动 → 其余。
//
// 这一节全是**纯函数**：一个本地小结构体（只带 `current` / `favorite` / `recentRank` /
// `title` 四个字段，和 `MainWindowUI::HomePickerInstance` 同形），进去一份、出来一份，
// 不开界面、不碰盘、不联网 —— 核心测试不 include `ui/MainWindowUI.hpp`（那个头一千多行，
// 为一个排序把它拖进来不划算）。
namespace {

struct Row {
    QString title;
    bool current = false;
    bool favorite = false;
    int recentRank = -1;
};

QStringList titles(const QList<Row> &rows) {
    QStringList out;
    for (const Row &row : rows) out << row.title;
    return out;
}

}  // namespace

void runHudInstanceOrderTests() {
    section("HO1. 四段的次序：当前 → 收藏（按名称）→ 最近（按名次）→ 其余（按名称）");
    {
        const QList<Row> rows = {
            {QStringLiteral("其余 B")},
            {QStringLiteral("最近 1"), false, false, 0},
            {QStringLiteral("收藏 B"), false, true},
            {QStringLiteral("其余 A")},
            {QStringLiteral("当前"), true},
            {QStringLiteral("最近 2"), false, false, 1},
            {QStringLiteral("收藏 A"), false, true},
        };
        check(titles(HudInstanceOrder::sorted(rows)) ==
                  QStringList({QStringLiteral("当前"), QStringLiteral("收藏 A"),
                               QStringLiteral("收藏 B"), QStringLiteral("最近 1"),
                               QStringLiteral("最近 2"), QStringLiteral("其余 A"),
                               QStringLiteral("其余 B")}),
              "★ HO1 四段按 当前 / 收藏 / 最近 / 其余 摆，收藏与「其余」段内按名称",
              titles(HudInstanceOrder::sorted(rows)).join(QLatin1Char('/')));
        check(HudInstanceOrder::sorted(rows).size() == rows.size(),
              "HO1 排序前后行数不变（没有丢掉谁、也没有多出来谁）");
    }

    // 最近那一段按 recentRank 升序、不按名称：0 是最近一次，名次才是这一段的次序。
    {
        const QList<Row> rows = {
            {QStringLiteral("A 第三次"), false, false, 2},
            {QStringLiteral("B 最近一次"), false, false, 0},
            {QStringLiteral("C 第二次"), false, false, 1},
        };
        check(titles(HudInstanceOrder::sorted(rows)) ==
                  QStringList({QStringLiteral("B 最近一次"), QStringLiteral("C 第二次"),
                               QStringLiteral("A 第三次")}),
              "★ HO1 最近那一段按 recentRank 升序（0 在最前），不按名称",
              titles(HudInstanceOrder::sorted(rows)).join(QLatin1Char('/')));
    }

    section("HO2. 名称比较开数字感知：1.21.11 排在 1.21.2 后面");
    {
        // 字面比较会把 "1.21.11" 排在 "1.21.2" 前面（'1' < '2'），数字感知比较反过来。
        // 这两行都放进「其余」那一段：它按名称排，正是要验的那一段。
        const QList<Row> rows = {
            {QStringLiteral("Fabric 1.21.11")},
            {QStringLiteral("Fabric 1.21.2")},
            {QStringLiteral("Fabric 1.21.10")},
            {QStringLiteral("Fabric 1.21.1")},
        };
        check(titles(HudInstanceOrder::sorted(rows)) ==
                  QStringList({QStringLiteral("Fabric 1.21.1"), QStringLiteral("Fabric 1.21.2"),
                               QStringLiteral("Fabric 1.21.10"), QStringLiteral("Fabric 1.21.11")}),
              "★ HO2 1.21.2 排在 1.21.10 和 1.21.11 前面（数字感知，不是逐字比）",
              titles(HudInstanceOrder::sorted(rows)).join(QLatin1Char('/')));
        // 收藏那一段同样按名称、同样要数字感知（两段走的是同一个比较器）。
        const QList<Row> favoriteRows = {
            {QStringLiteral("NeoForge 1.21.11"), false, true},
            {QStringLiteral("NeoForge 1.21.2"), false, true},
        };
        check(titles(HudInstanceOrder::sorted(favoriteRows)) ==
                  QStringList({QStringLiteral("NeoForge 1.21.2"),
                               QStringLiteral("NeoForge 1.21.11")}),
              "★ HO2 收藏那一段也是数字感知",
              titles(HudInstanceOrder::sorted(favoriteRows)).join(QLatin1Char('/')));
    }

    section("HO3. 空列表");
    {
        const QList<Row> empty;
        check(HudInstanceOrder::sorted(empty).isEmpty(), "★ HO3 空表进去还是空表（不崩）");
    }

    section("HO4. 当前实例同时是收藏：只出现一次，排在最前");
    {
        const QList<Row> rows = {
            {QStringLiteral("A 收藏"), false, true},
            {QStringLiteral("当前也是收藏"), true, true, 0},
        };
        const QList<Row> sorted = HudInstanceOrder::sorted(rows);
        check(titles(sorted) == QStringList({QStringLiteral("当前也是收藏"),
                                             QStringLiteral("A 收藏")}),
              "★ HO4 当前实例同时是收藏时排在最前，收藏段里不再出现一次",
              titles(sorted).join(QLatin1Char('/')));
        int occurrences = 0;
        for (const Row &row : sorted)
            if (row.title == QStringLiteral("当前也是收藏")) ++occurrences;
        check(occurrences == 1, "★ HO4 那一行只出现一次", QString::number(occurrences));
    }

    section("HO5. 收藏同时也是最近启动过的：只出现在收藏段");
    {
        const QList<Row> rows = {
            {QStringLiteral("最近只有它"), false, false, 0},
            {QStringLiteral("收藏且最近"), false, true, 1},
        };
        const QList<Row> sorted = HudInstanceOrder::sorted(rows);
        check(titles(sorted) == QStringList({QStringLiteral("收藏且最近"),
                                             QStringLiteral("最近只有它")}),
              "★ HO5 收藏且最近的那一行排在收藏段（在只有最近的那一行前面）",
              titles(sorted).join(QLatin1Char('/')));
        int occurrences = 0;
        for (const Row &row : sorted)
            if (row.title == QStringLiteral("收藏且最近")) ++occurrences;
        check(occurrences == 1, "★ HO5 那一行只出现一次（不重复进最近段）",
              QString::number(occurrences));
    }
}
