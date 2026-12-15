/**
 * @file UserAgreement.cpp
 * @brief 用户协议正文的加载（见 .hpp）。
 */

#include "util/UserAgreement.hpp"

#include "../../ui/UiLanguage.hpp"

#include <QByteArray>
#include <QFile>
#include <QString>

/// 协议 qrc 编进静态库时，没人引用这个初始化函数就会被链接器丢掉。
/// Q_INIT_RESOURCE 不能写在命名空间里；产品里 qrc 已自动初始化时再调用也无副作用。
static void initUserAgreementResources() {
    Q_INIT_RESOURCE(legal);
}

namespace {

QString resourcePath(const QString &language) {
    return QStringLiteral(":/legal/user-agreement.%1.txt").arg(language);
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
    return text.trimmed();
}

}  // namespace

namespace UserAgreement {

QString text(const QString &language) {
    initUserAgreementResources();
    QString wanted = language.trimmed();
    if (wanted.isEmpty()) wanted = UiLanguage::isEnglish() ? QStringLiteral("en") : QStringLiteral("zh-CN");
    QString body = loadBody(resourcePath(wanted));
    if (body.isEmpty() && wanted != QLatin1String("zh-CN")) {
        body = loadBody(resourcePath(QStringLiteral("zh-CN")));
    }
    return body;
}

}  // namespace UserAgreement
