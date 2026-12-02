#include "SearchText.hpp"

#include <QChar>

namespace SearchText {

namespace {

bool isAsciiAlphanumeric(char32_t character) {
    return (character >= U'a' && character <= U'z') ||
           (character >= U'A' && character <= U'Z') ||
           (character >= U'0' && character <= U'9');
}

struct Pinyin {
    QString full;
    QString initials;
};

Pinyin pinyinFor(const QString &text) {
    Pinyin result;
    for (qsizetype index = 0; index < text.size(); ++index) {
        const QChar first = text.at(index);
        char32_t character = first.unicode();
        if (first.isHighSurrogate() && index + 1 < text.size() && text.at(index + 1).isLowSurrogate()) {
            character = QChar::surrogateToUcs4(first, text.at(++index));
        }
        if (isAsciiAlphanumeric(character)) {
            result.full.append(first);
            result.initials.append(first);
            continue;
        }
        const QString reading = character > 0x7f ? readingFor(character) : QString();
        if (reading.isEmpty()) {
            result.full.append(QLatin1Char(' '));
            result.initials.append(QLatin1Char(' '));
            continue;
        }
        result.full.append(reading);
        result.initials.append(reading.front());
    }
    return result;
}

}  // namespace

bool matchesAll(const QStringList &fields, const QStringList &tokens) {
    QStringList pinyinTokens;
    for (const QString &token : tokens) {
        if (token.isEmpty()) continue;
        bool literalMatch = false;
        for (const QString &field : fields) {
            if (field.contains(token, Qt::CaseInsensitive)) {
                literalMatch = true;
                break;
            }
        }
        if (literalMatch) continue;
        for (const QChar character : token) {
            if (!isAsciiAlphanumeric(character.unicode())) return false;
        }
        pinyinTokens.append(token);
    }
    if (pinyinTokens.isEmpty()) return true;

    for (const QString &field : fields) {
        const Pinyin pinyin = pinyinFor(field);
        pinyinTokens.removeIf([&pinyin](const QString &token) {
            return pinyin.full.contains(token, Qt::CaseInsensitive) ||
                   pinyin.initials.contains(token, Qt::CaseInsensitive);
        });
        if (pinyinTokens.isEmpty()) return true;
    }
    return false;
}

}  // namespace SearchText
