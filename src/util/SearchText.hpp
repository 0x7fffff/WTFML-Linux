#pragma once

#include <QStringList>

namespace SearchText {

/// 每个词可在任一字段匹配原文、拼音全拼或首字母。
/// 拼音使用 Unihan kMandarin 的首读音，保留 ASCII 字母和数字。
/// 标点、空白和表外字符隔开拼音片段，避免跨边界命中。
bool matchesAll(const QStringList &fields, const QStringList &tokens);

/// 由生成的 Unicode 17.0 数据提供首读音，表外码点返回空串。
QString readingFor(char32_t codepoint);

}  // namespace SearchText
