/**
 * @file AgentTermsTests.cpp
 * @brief 使用条款资源存在、非空、首行版本号与 `currentVersion()` 一致（#389）。
 */

#include "Support.hpp"

#include "agent/AgentPromptLibrary.hpp"
#include "agent/AgentSettings.hpp"
#include "agent/AgentTerms.hpp"

#include <QFile>
#include <QSettings>

namespace {

/// 两份条款文件的第一行 `Version: N`；读不到或格式不对返回 -1。
int versionInResource(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return -1;
    const QString first = QString::fromUtf8(file.readLine()).trimmed();
    if (!first.startsWith(QLatin1String("Version:"), Qt::CaseInsensitive)) return -1;
    bool ok = false;
    const int version = first.mid(8).trimmed().toInt(&ok);
    return ok ? version : -1;
}

}  // namespace

void runAgentTermsTests() {
    // 静态库场景下 qrc 要显式初始化一次（和提示词那条同一个入口）。
    AgentPromptLibrary::ensureResources();
    const QString zh = QStringLiteral(":/agent/legal/terms.zh-CN.txt");
    const QString en = QStringLiteral(":/agent/legal/terms.en.txt");
    check(versionInResource(zh) == AgentTerms::currentVersion(),
          "条款：中文首行版本号与 currentVersion() 一致",
          QString::number(versionInResource(zh)));
    check(versionInResource(en) == AgentTerms::currentVersion(),
          "条款：英文首行版本号与 currentVersion() 一致",
          QString::number(versionInResource(en)));

    const QString body = AgentTerms::text(QStringLiteral("zh-CN"));
    check(!body.isEmpty() && !body.contains(QStringLiteral("Version:")),
          "条款：中文正文非空且不显示版本标记");
    check(AgentTerms::text(QStringLiteral("en")).contains(QStringLiteral("Prohibited content")),
          "条款：英文正文按语言取");
    check(!AgentTerms::text(QStringLiteral("xx")).isEmpty(), "条款：认不出的语言回落中文");

    // 同意记录走全局 QSettings（测试入口已把默认格式切到临时 ini）。
    const int saved = AgentSettings::userTermsAcceptedVersion();
    AgentSettings::setUserTermsAcceptedVersion(0);
    check(AgentSettings::userTermsAcceptedVersion() == 0 &&
              AgentSettings::userTermsAcceptedVersion() < AgentTerms::currentVersion(),
          "条款：写 0 后小于当前版本");
    AgentSettings::setUserTermsAcceptedVersion(AgentTerms::currentVersion());
    check(AgentSettings::userTermsAcceptedVersion() == AgentTerms::currentVersion(),
          "条款：写回当前版本后不再拦");
    AgentSettings::setUserTermsAcceptedVersion(saved);
}
