/**
 * @file AgentCrashRescueCases.cpp
 * @brief R19 崩溃急救用例库：脱敏现场回放，断言根因标签、阶段与建议动作。
 *
 * 用例数据在 `tests/meta/agent/crash_cases/`；每个文件是一份脱敏现场，包含
 * `report`（引用已有夹具）或 `log`（内嵌日志）、模组清单、实例配置和期望结果。
 * 本测试不连模型、不执行修复，只把现场送进真实的崩溃解析与规则匹配链路。
 */

#include "Support.hpp"

#include "agent/AgentCrashSnapshot.hpp"
#include "agent/AgentKnowledgeRules.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace {

QString caseDir() {
    return QStringLiteral(REPO_ROOT_PATH) + QStringLiteral("/tests/meta/agent/crash_cases");
}

QString readText(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) return {};
    return QString::fromUtf8(file.readAll());
}

QString readCaseLog(const QJsonObject &object) {
    const QString inlineLog = object.value(QStringLiteral("log")).toString();
    if (!inlineLog.isEmpty()) return inlineLog;
    const QString source = object.value(QStringLiteral("report")).toString();
    if (source.isEmpty()) return {};
    return readText(QStringLiteral(REPO_ROOT_PATH) + QStringLiteral("/tests/meta/agent/") + source);
}

QStringList matchedRuleIds(const QJsonObject &snapshot) {
    QStringList ids;
    for (const QJsonValue &value : snapshot.value(QStringLiteral("matchedRules")).toArray()) {
        ids.append(value.toString());
    }
    return ids;
}

}  // namespace

void runAgentCrashRescueCasesTests() {
    const QDir dir(caseDir());
    const QStringList files = dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name);
    check(files.size() >= 20, "崩溃用例库：至少 20 个脱敏现场", QString::number(files.size()));

    const AgentKnowledge::CrashRuleSet rules = AgentKnowledge::loadCrashRules();
    check(rules.ok() && !rules.rules.isEmpty(), "崩溃用例库：规则集可加载", rules.resourceProblem);

    int checked = 0;
    for (const QString &fileName : files) {
        const QJsonObject object =
            QJsonDocument::fromJson(readText(dir.filePath(fileName)).toUtf8()).object();
        const QString id = object.value(QStringLiteral("id")).toString();
        check(!id.isEmpty(), QStringLiteral("崩溃用例 %1：有 id").arg(fileName));
        if (id.isEmpty()) continue;

        const QString log = readCaseLog(object);
        check(!log.isEmpty(), QStringLiteral("崩溃用例 %1：有脱敏日志").arg(id));
        if (log.isEmpty()) continue;

        AgentCrashSnapshot::SnapshotInput input;
        input.parsed = AgentCrashSnapshot::parse(log);
        input.rules = rules;
        input.sourceKind = input.parsed.kind;
        input.sourceLabel = QStringLiteral("tests/meta/agent/crash_cases/") + fileName;
        const QJsonObject mods = object.value(QStringLiteral("mods")).toObject();
        for (auto it = mods.begin(); it != mods.end(); ++it) {
            input.modVersions.insert(it.key().toLower(), it.value().toString());
        }
        const AgentCrashSnapshot::Snapshot snapshot = AgentCrashSnapshot::build(input);
        const QString expectedRule = object.value(QStringLiteral("rootCause")).toString();
        check(matchedRuleIds(snapshot.json).contains(expectedRule),
              QStringLiteral("崩溃用例 %1：命中根因 %2").arg(id, expectedRule),
              matchedRuleIds(snapshot.json).join(QStringLiteral(",")));

        const QJsonObject crash = snapshot.json.value(QStringLiteral("crash")).toObject();
        check(crash.value(QStringLiteral("phase")).toString() ==
                  object.value(QStringLiteral("phase")).toString(),
              QStringLiteral("崩溃用例 %1：阶段一致").arg(id),
              crash.value(QStringLiteral("phase")).toString());
        check(snapshot.json.value(QStringLiteral("suggestedAction")).toString() ==
                  object.value(QStringLiteral("expectedAction")).toString(),
              QStringLiteral("崩溃用例 %1：建议动作一致").arg(id),
              snapshot.json.value(QStringLiteral("suggestedAction")).toString());
        ++checked;
    }
    check(checked >= 20, "崩溃用例库：全部现场完成回放", QString::number(checked));
}

