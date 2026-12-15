#!/usr/bin/env python3
"""生成 src/util/SearchTextData.cpp：汉字 → 拼音音节表（实例搜索的拼音兼容）。

数据来源：Unicode 17.0.0 Unihan 数据库的 kMandarin 字段，**只取首读音**。
许可证：Unicode License V3（见生成文件的文件头，全文在 assets/pinyin/LICENSE）。

用法：
  python tools/gen-search-text-data.py                  # 自动下载 Unihan.zip
  python tools/gen-search-text-data.py --source <路径>   # 用本地 Unicode 17.0.0 Unihan.zip

输出：src/util/SearchTextData.cpp（生成文件，别手改，下一次生成会整个盖掉）。

可复现性：源数据固定为 Unicode 17.0.0（URL 写死在下面），转换规则确定，两次运行输出
逐字节一致。生成结果是**单份**内嵌数据：一份 ASCII 压缩串（`码点十六进制=拼音`，`;` 分隔，
按码点升序），运行时懒加载解析成有序数组再二分 —— 不保留第二份原始大表。

转换规则：
  * 逐条读 `U+XXXX\tkMandarin\t<读音...>`，读音按空格分隔，只取第一个（首读音）。
  * 声调去掉（ā->a、ǚ->v 这类预组合字符按表映射）。
  * ü -> v（lü/nü 这类按常见输入法惯例转成 ASCII 的 v）。
  * 按码点升序排。
"""

import argparse
import hashlib
import io
import re
import sys
import urllib.request
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
OUT = REPO / "src" / "util" / "SearchTextData.cpp"

UNIHAN_VERSION = "17.0.0"
UNIHAN_URL = f"https://www.unicode.org/Public/{UNIHAN_VERSION}/ucd/Unihan.zip"
UNIHAN_SHA256 = "f7a48b2b545acfaa77b2d607ae28747404ce02baefee16396c5d2d7a8ef34b5e"

# 声调元音 -> 平声（含 ü -> v）。
TONE_MAP = {
    "ā": "a", "á": "a", "ǎ": "a", "à": "a",
    "ē": "e", "é": "e", "ě": "e", "è": "e",
    "ī": "i", "í": "i", "ǐ": "i", "ì": "i",
    "ō": "o", "ó": "o", "ǒ": "o", "ò": "o",
    "ū": "u", "ú": "u", "ǔ": "u", "ù": "u",
    "ǖ": "v", "ǘ": "v", "ǚ": "v", "ǜ": "v", "ü": "v",
    "ń": "n", "ň": "n", "ǹ": "n",
    "ḿ": "m",
    "ê": "e",
}


def strip_tones(syllable: str) -> str:
    return "".join(TONE_MAP.get(ch, ch) for ch in syllable)


def load_readings(source: str | None) -> str:
    """返回 Unihan_Readings.txt 的全文。source 为空时下载固定版本的 Unihan.zip。"""
    if source:
        archive = Path(source).read_bytes()
    else:
        with urllib.request.urlopen(UNIHAN_URL, timeout=45) as response:
            archive = response.read()
    if hashlib.sha256(archive).hexdigest() != UNIHAN_SHA256:
        raise ValueError("Unihan.zip 的 SHA-256 与 Unicode 17.0.0 源文件不一致")
    with zipfile.ZipFile(io.BytesIO(archive)) as source_zip:
        return source_zip.read("Unihan_Readings.txt").decode("utf-8")


def parse(text: str) -> list[tuple[int, str]]:
    entries = []
    for line in text.splitlines():
        if not line or line.startswith("#") or "\tkMandarin\t" not in line:
            continue
        parts = line.split("\t")
        if len(parts) < 3 or parts[1] != "kMandarin":
            continue
        m = re.match(r"^U\+([0-9A-Fa-f]+)$", parts[0])
        if not m:
            continue
        codepoint = int(m.group(1), 16)
        first = parts[2].strip().split(" ")[0]  # 只取首读音
        syllable = strip_tones(first)
        if not syllable or not syllable.isascii():
            continue
        entries.append((codepoint, syllable))
    entries.sort(key=lambda e: e[0])
    return entries


def emit(entries: list[tuple[int, str]]) -> str:
    blob = "".join(f"{cp:X}={syl};" for cp, syl in entries)
    lines = []
    lines.append("/**")
    lines.append(" * @file SearchTextData.cpp")
    lines.append(" * @brief 生成文件，**别手改**：汉字 → 拼音音节表（单份压缩串），实例搜索的拼音兼容用。")
    lines.append(" *")
    lines.append(" * 数据来源：Unicode 17.0.0 Unihan 数据库的 kMandarin 字段（只取首读音）。")
    lines.append(" * 许可证：Unicode License V3（https://www.unicode.org/license.txt）。")
    lines.append(" *")
    lines.append(" * Copyright © 1991-2026 Unicode, Inc.")
    lines.append(" * Permission is hereby granted, free of charge, to any person obtaining a copy of")
    lines.append(" * data files and any associated documentation (the \"Data Files\") or software and")
    lines.append(" * any associated documentation (the \"Software\") to deal in the Data Files or")
    lines.append(" * Software without restriction, including without limitation the rights to use,")
    lines.append(" * copy, modify, merge, publish, distribute, and/or sell copies of the Data Files")
    lines.append(" * or Software, and to permit persons to whom the Data Files or Software are")
    lines.append(" * furnished to do so, provided that either (a) this copyright and permission notice")
    lines.append(" * appear with all copies of the Data Files or Software, or (b) this copyright and")
    lines.append(" * permission notice appear in associated Documentation.")
    lines.append(" * THE DATA FILES AND SOFTWARE ARE PROVIDED \"AS IS\", WITHOUT WARRANTY OF ANY KIND,")
    lines.append(" * EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,")
    lines.append(" * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT OF THIRD PARTY RIGHTS.")
    lines.append(" * IN NO EVENT SHALL THE COPYRIGHT HOLDER OR HOLDERS INCLUDED IN THIS NOTICE BE")
    lines.append(" * LIABLE FOR ANY CLAIM, OR ANY SPECIAL INDIRECT OR CONSEQUENTIAL DAMAGES, OR ANY")
    lines.append(" * DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN")
    lines.append(" * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF OR IN")
    lines.append(" * CONNECTION WITH THE USE OR PERFORMANCE OF THE DATA FILES OR SOFTWARE.")
    lines.append(" * Except as contained in this notice, the name of a copyright holder shall not be")
    lines.append(" * used in advertising or otherwise to promote the sale, use or other dealings in")
    lines.append(" * these Data Files or Software without prior written authorization of the")
    lines.append(" * copyright holder.")
    lines.append(" *")
    lines.append(" * 重新生成：`python tools/gen-search-text-data.py`（源数据固定 Unicode 17.0.0）。")
    lines.append(" * 下次生成会整个盖掉这个文件。")
    lines.append(" */")
    lines.append('#include "SearchText.hpp"')
    lines.append("")
    lines.append("#include <QList>")
    lines.append("")
    lines.append("namespace SearchText {")
    lines.append("namespace {")
    lines.append("")
    lines.append("// 单份压缩表：`码点十六进制=拼音` 按 `;` 分隔、码点升序。全 ASCII，运行时懒加载。")
    lines.append("constexpr char kPinyinBlob[] =")
    # 切成 <64KB 的相邻字符串字面量，避免单个字面量超长。
    chunk = 16000
    for i in range(0, len(blob), chunk):
        lines.append(f'    "{blob[i:i + chunk]}"')
    lines.append("    ;")
    lines.append("")
    lines.append("}  // namespace")
    lines.append("")
    lines.append("QString readingFor(char32_t codepoint) {")
    lines.append("    struct Entry {")
    lines.append("        uint32_t cp;")
    lines.append("        QString syllable;")
    lines.append("    };")
    lines.append("    // 首次调用把压缩串解析成有序数组（magic static，线程安全），之后二分。")
    lines.append("    static const QList<Entry> table = [] {")
    lines.append("        QList<Entry> out;")
    lines.append("        const QString blob = QString::fromLatin1(kPinyinBlob);")
    lines.append("        const QStringList entries = blob.split(QLatin1Char(';'), Qt::SkipEmptyParts);")
    lines.append("        out.reserve(entries.size());")
    lines.append("        for (const QString &entry : entries) {")
    lines.append("            const qsizetype eq = entry.indexOf(QLatin1Char('='));")
    lines.append("            if (eq <= 0) {")
    lines.append("                continue;")
    lines.append("            }")
    lines.append("            bool ok = false;")
    lines.append("            const uint32_t cp = entry.left(eq).toUInt(&ok, 16);")
    lines.append("            if (ok) {")
    lines.append("                out.append(Entry{cp, entry.mid(eq + 1)});")
    lines.append("            }")
    lines.append("        }")
    lines.append("        return out;")
    lines.append("    }();")
    lines.append("    int lo = 0;")
    lines.append("    int hi = table.size();")
    lines.append("    while (lo < hi) {")
    lines.append("        const int mid = (lo + hi) / 2;")
    lines.append("        if (table.at(mid).cp < codepoint) {")
    lines.append("            lo = mid + 1;")
    lines.append("        } else {")
    lines.append("            hi = mid;")
    lines.append("        }")
    lines.append("    }")
    lines.append("    if (lo >= table.size() || table.at(lo).cp != codepoint) {")
    lines.append("        return QString();")
    lines.append("    }")
    lines.append("    return table.at(lo).syllable;")
    lines.append("}")
    lines.append("")
    lines.append("}  // namespace SearchText")
    lines.append("")
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description="生成 SearchTextData.cpp")
    parser.add_argument("--source", help="本地 Unicode 17.0.0 Unihan.zip 路径")
    parser.add_argument("--output", type=Path, default=OUT, help="生成文件的路径")
    args = parser.parse_args()
    try:
        text = load_readings(args.source)
    except Exception as exc:  # noqa: BLE001
        print(f"取 Unihan 数据失败：{exc}", file=sys.stderr)
        return 1
    entries = parse(text)
    if not entries:
        print("解析出 0 条，源数据格式可能变了", file=sys.stderr)
        return 1
    args.output.write_text(emit(entries), encoding="utf-8", newline="\n")
    print(f"写入 {args.output}")
    print(f"音节条目 {len(entries)} 条")
    return 0


if __name__ == "__main__":
    sys.exit(main())
