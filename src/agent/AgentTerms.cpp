/**
 * @file AgentTerms.cpp
 * @brief 使用条款正文的加载（见 .hpp）。
 */

#include "AgentTerms.hpp"

#include "AgentPromptLibrary.hpp"

#include "../../ui/UiLanguage.hpp"

#include <QByteArray>
#include <QFile>
#include <QString>

namespace {

constexpr int kCurrentVersion = 1;

QString resourcePath(const QString &language) {
    return QStringLiteral(":/agent/legal/terms.%1.txt").arg(language);
}

QString loadBody(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    QByteArray bytes = file.readAll();
    if (bytes.startsWith("\xEF\xBB\xBF")) bytes.remove(0, 3);
    QString text = QString::fromUtf8(bytes);
    if (text.contains(QChar::ReplacementCharacter)) return {};
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    // 首行 `Version: N` 是版本标记，显示时去掉。
    const qsizetype newline = text.indexOf(QLatin1Char('\n'));
    const QString first = newline < 0 ? text : text.left(newline);
    if (first.trimmed().startsWith(QLatin1String("Version:"), Qt::CaseInsensitive)) {
        text = newline < 0 ? QString() : text.mid(newline + 1);
    }
    return text.trimmed();
}

}  // namespace

namespace AgentTerms {

int currentVersion() { return kCurrentVersion; }

QString text(const QString &language) {
    // 静态库场景下 qrc 要显式初始化一次（和提示词那条同一个入口）。
    AgentPromptLibrary::ensureResources();
    QString wanted = language.trimmed();
    if (wanted.isEmpty()) wanted = UiLanguage::isEnglish() ? QStringLiteral("en") : QStringLiteral("zh-CN");
    QString body = loadBody(resourcePath(wanted));
    if (body.isEmpty() && wanted != QLatin1String("zh-CN")) {
        body = loadBody(resourcePath(QStringLiteral("zh-CN")));
    }
    return body;
}

}  // namespace AgentTerms
