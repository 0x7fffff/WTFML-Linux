#include "Support.hpp"
#include "util/SearchText.hpp"

void runPinyinSearchTests() {
    section("ZPY. 本地搜索的拼音兼容");

    using SearchText::matchesAll;
    const QStringList names{QStringLiteral("生活大冒险"), QStringLiteral("Forge 1.20.1")};
    check(matchesAll(names, {QStringLiteral("shenghuodamaoxian")}) &&
              matchesAll(names, {QStringLiteral("SHDMX")}) &&
              matchesAll(names, {QStringLiteral("生活"), QStringLiteral("dmx"),
                                 QStringLiteral("FoRgE"), QStringLiteral("1.20.1")}),
          "ZPY1 原文、全拼和首字母可以组合搜索");
    check(!matchesAll(names, {QStringLiteral("xianforge")}) &&
              !matchesAll(names, {QStringLiteral("shdmx"), QStringLiteral("1.21")}),
          "ZPY2 拼音不跨字段，且每个搜索词都要匹配");
    check(matchesAll({QStringLiteral("生活大冒險")}, {QStringLiteral("shdmx")}),
          "ZPY3 繁体实例名支持首字母");
    check(matchesAll({QStringLiteral("重庆")}, {QStringLiteral("zhongqing")}) &&
              !matchesAll({QStringLiteral("重庆")}, {QStringLiteral("chongqing")}),
          "ZPY4 多音字采用 Unihan 首读音");

    const QStringList mixed{QStringLiteral("生A2活")};
    check(matchesAll(mixed, {QStringLiteral("shengA2huo")}) &&
              matchesAll(mixed, {QStringLiteral("sa2h")}) &&
              !matchesAll(mixed, {QStringLiteral("shenghuo")}),
          "ZPY5 中英数混合名称保留字母和数字");
    for (const QString &name : {QStringLiteral("大-活"), QStringLiteral("大∞活"),
                                QStringLiteral("大 活"), QStringLiteral("大\U00020BB7活")}) {
        check(matchesAll({name}, {QStringLiteral("da"), QStringLiteral("huo")}) &&
                  !matchesAll({name}, {QStringLiteral("dahuo")}) &&
                  !matchesAll({name}, {QStringLiteral("dh")}),
              "ZPY6 标点、空白和表外字隔开拼音片段", name);
    }

    const QString nonBmp = QString::fromUtf8("\xF0\xA0\x80\x80");
    check(matchesAll({nonBmp}, {QStringLiteral("he"), QStringLiteral("h"), nonBmp}),
          "ZPY7 补充平面汉字按一个标量匹配全拼、首字母和原文");
    check(matchesAll({}, {}) && !matchesAll({}, {QStringLiteral("x")}) &&
              !matchesAll(names, {QStringLiteral("shenghuodamaoxianz")}) &&
              !matchesAll(names, {QStringLiteral("完全无关的词")}),
          "ZPY8 空查询匹配，无关原文和拼音排除");
}
