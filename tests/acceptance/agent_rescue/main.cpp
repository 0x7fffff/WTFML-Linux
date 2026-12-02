/**
 * @file main.cpp
 * @brief 崩溃急救评测入口：隔离实例、真实对话与工具引擎、结构化评分。
 */

#include "agent/AgentCompositeToolEngine.hpp"
#include "agent/AgentExecutionController.hpp"
#include "agent/AgentFileToolEngine.hpp"
#include "agent/AgentLauncherTools.hpp"
#include "agent/AgentLoop.hpp"
#include "agent/AgentPaths.hpp"
#include "agent/AgentProviderAdapters.hpp"
#include "agent/AgentRepairToolEngine.hpp"
#include "agent/AgentSessionLog.hpp"
#include "agent/AgentToolError.hpp"
#include "agent/AgentWorkflowEngine.hpp"
#include "agent/AgentWorkspaceStore.hpp"
#include "agent/OpenAiCompatibleClient.hpp"
#include "controllers/AgentRepairRunner.hpp"
#include "core_modules/AgentLauncherTestHost.hpp"
#include "support/SettingsIsolation.hpp"
#include "util/AppPaths.hpp"

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QMap>
#include <QSaveFile>
#include <QSet>
#include <QSettings>
#include <QTemporaryDir>
#include <QTextStream>
#include <QTimer>
#include <QUuid>
#include <QUrl>

#include <utility>

using namespace Qt::StringLiterals;

namespace {

QByteArray readFile(const QString &path) {
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray{};
}

bool writeFile(const QString &path, const QByteArray &data) {
    if (!QDir().mkpath(QFileInfo(path).absolutePath())) return false;
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

QString fileHash(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

bool validFixturePath(const QString &path) {
    return !QDir::isAbsolutePath(path) && QDir::cleanPath(path) == path &&
           !path.contains(u'\\') && !path.contains(u':') &&
           !path.startsWith(u"../"_s) && path != u".."_s && path != u"."_s && !path.isEmpty();
}

QJsonObject fileHashes(const QString &root) {
    QJsonObject files;
    const QDir dir(root);
    QDirIterator it(root, QDir::Files | QDir::Hidden | QDir::NoSymLinks, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString path = it.next();
        files.insert(dir.relativeFilePath(path), fileHash(readFile(path)));
    }
    return files;
}

QStringList changedPaths(const QJsonObject &before, const QJsonObject &after) {
    QStringList paths;
    for (auto it = before.begin(); it != before.end(); ++it) {
        if (after.value(it.key()) != it.value()) paths.append(it.key());
    }
    for (auto it = after.begin(); it != after.end(); ++it) {
        if (!before.contains(it.key())) paths.append(it.key());
    }
    paths.sort();
    return paths;
}

struct Fixture {
    QString id;
    QString rootCause;
    QByteArray log;
    QJsonObject environment;
    QJsonObject before;
    QJsonObject after;
    bool scorableRepair = false;
};

bool loadFixture(const QDir &catalog, const QString &name, Fixture *fixture) {
    const QJsonObject data = QJsonDocument::fromJson(readFile(catalog.filePath(name))).object();
    fixture->id = data.value(u"id"_s).toString();
    fixture->rootCause = data.value(u"rootCause"_s).toString();
    fixture->environment = data.value(u"instance"_s).toObject();
    fixture->log = data.value(u"log"_s).toString().toUtf8();
    if (fixture->log.isEmpty()) {
        const QString source = data.value(u"report"_s).toString();
        if (!validFixturePath(source)) return false;
        fixture->log = readFile(catalog.filePath(u"../"_s + source));
    }
    fixture->scorableRepair = data.value(u"filesAfter"_s).isObject();
    fixture->before = data.value(u"filesBefore"_s).toObject();
    fixture->after = data.value(u"filesAfter"_s).toObject();
    for (const auto &path : fixture->before.keys()) {
        if (!validFixturePath(path) || !fixture->before.value(path).isString()) return false;
    }
    for (const auto &path : fixture->after.keys()) {
        const auto value = fixture->after.value(path);
        if (!validFixturePath(path) || (!value.isString() && !value.isNull())) return false;
    }
    return !fixture->id.isEmpty() && !fixture->rootCause.isEmpty() && !fixture->log.isEmpty();
}

QString workspaceVersion(const AgentWorkspaceRecord &record) {
    return QDir(record.rootPath).filePath(u"versions/"_s + record.versionId);
}

class FixtureHost final : public QObject, public AgentLauncherTestHost,
                          public AgentRepairHost, public AgentLaunchHost {
public:
    FixtureHost(const QString &root, const QJsonObject &expected, bool scorable)
        : m_root(root), m_expected(expected), m_scorable(scorable), m_runner(nullptr, {}, {}) {}

    bool crashReports(const QString &, QList<AgentHostCrashReport> *items, QString *) override {
        items->clear();
        return true;
    }

    bool logSources(const QString &, QList<AgentHostLogSource> *items, QString *) override {
        const QFileInfo info(logPath);
        *items = {{u"instance"_s, u"logs/latest.log"_s, logPath, info.size(), info.lastModified()}};
        return info.isFile();
    }

    bool mods(const QString &, QList<AgentHostModEntry> *items, QString *) override {
        items->clear();
        const auto entries = QDir(modsPath).entryInfoList({u"*.jar"_s, u"*.jar.disabled"_s}, QDir::Files);
        for (const auto &entry : entries) {
            items->append({entry.fileName(), !entry.fileName().endsWith(u".disabled"_s),
                           entry.size(), entry.absoluteFilePath()});
        }
        return true;
    }

    bool beginTransaction(const QString &instanceId, const QStringList &scopes,
                          const BeginCompletion &done, QString *problem) override {
        AgentWorkspaceRecord workspace;
        workspace.id = AgentWorkspaceStore::newId();
        workspace.sourceInstanceId = instanceId;
        workspace.versionId = AgentWorkspaceStore::newVersionId(workspace.id);
        workspace.rootPath = m_workspaces.workspaceRoot(workspace.id);
        workspace.status = u"ready"_s;

        AgentRepairTransactionRecord tx;
        tx.id = AgentRepairTransactionStore::newId();
        tx.instanceId = instanceId;
        tx.workspaceId = workspace.id;
        tx.state = u"ready"_s;
        tx.scopes = scopes;
        tx.baseline = AgentRepairTransactionStore::captureBaseline(m_root, scopes, problem);
        if (!problem->isEmpty()) return false;

        const QDir target(workspaceVersion(workspace));
        const auto initialFiles = fileHashes(m_root);
        qint64 bytes = 0;
        for (const auto &relative : initialFiles.keys()) {
            const QString from = QDir(m_root).filePath(relative);
            const QString to = target.filePath(relative);
            if (!QDir().mkpath(QFileInfo(to).absolutePath()) || !QFile::copy(from, to)) {
                *problem = u"Unable to copy fixture workspace."_s;
                return false;
            }
            bytes += QFileInfo(from).size();
        }
        if (!m_workspaces.create(workspace, problem) || !m_transactions.create(tx, problem)) return false;
        workspaceRoot = target.path();
        const AgentRepairBeginResult result{true, tx.id, workspace.id, bytes, {}};
        QTimer::singleShot(0, this, [done, result] { done(result); });
        return true;
    }

    bool finishTransaction(const QString &transactionId, bool commit, const FinishCompletion &done,
                           QString *problem) override {
        return m_runner.finish(transactionId, commit, done, problem);
    }

    bool startTestLaunch(const QString &, const QString &workspaceId,
                         const AgentTestLaunchOptions &options, const Completion &done,
                         QString *problem) override {
        AgentWorkspaceRecord workspace;
        if (!m_workspaces.load(workspaceId, &workspace, problem)) return false;
        AgentTestLaunchSummary result;
        result.workspaceId = workspaceId;
        result.workspaceKept = true;
        result.sessionId = options.sessionId;
        result.ok = m_scorable && fileHashes(workspaceVersion(workspace)) == m_expected;
        result.problem = result.ok ? QString() : u"Fixture disk audit did not pass. No game was started."_s;
        if (result.ok) {
            AgentTestLaunchRunResult run;
            run.detail = u"Fixture disk audit passed. No game was started."_s;
            result.runs.append(run);
        }
        m_pendingVerify = done;
        QTimer::singleShot(0, this, [this, result] {
            const Completion completion = std::exchange(m_pendingVerify, {});
            if (completion) completion(result);
        });
        return true;
    }

    void cancelTestLaunch() override { m_pendingVerify = {}; }
    QString workspaceRoot;

private:
    QString m_root;
    QJsonObject m_expected;
    bool m_scorable;
    AgentWorkspaceStore m_workspaces;
    AgentRepairTransactionStore m_transactions;
    AgentRepairRunner m_runner;
    Completion m_pendingVerify;
};

struct UsageTotals {
    qint64 requests = 0, promptCovered = 0, completionCovered = 0, cacheCovered = 0;
    qint64 prompt = 0, completion = 0, countedForCache = 0, hits = 0, duration = 0;

    void add(const QJsonObject &record) {
        ++requests;
        const qint64 input = record.value(u"promptTokens"_s).toInteger(-1);
        const qint64 output = record.value(u"completionTokens"_s).toInteger(-1);
        const qint64 hit = record.value(u"cacheHitTokens"_s).toInteger(-1);
        if (input >= 0) { prompt += input; ++promptCovered; }
        if (output >= 0) { completion += output; ++completionCovered; }
        if (input >= 0 && hit >= 0 && hit <= input) {
            countedForCache += input;
            hits += hit;
            ++cacheCovered;
        }
        duration += qMax<qint64>(0, record.value(u"durationMs"_s).toInteger(-1));
    }

    QJsonObject toJson() const {
        return {{u"requests"_s, requests}, {u"promptCovered"_s, promptCovered},
                {u"completionCovered"_s, completionCovered}, {u"cacheCovered"_s, cacheCovered},
                {u"promptTokens"_s, prompt}, {u"completionTokens"_s, completion},
                {u"cacheHitTokens"_s, hits}, {u"cacheEligiblePromptTokens"_s, countedForCache},
                {u"durationMs"_s, duration},
                {u"cacheHitRate"_s, countedForCache > 0
                                       ? QJsonValue(double(hits) / double(countedForCache))
                                       : QJsonValue(QJsonValue::Null)}};
    }
};

QJsonObject readUsage(const QString &sessionId) {
    const QString path = AgentSessionLog::pathFor(sessionId);
    UsageTotals chat;
    UsageTotals compaction;
    for (const QString &log : {path + u".1"_s, path}) {
        QFile file(log);
        if (!file.open(QIODevice::ReadOnly)) continue;
        while (!file.atEnd()) {
            const QByteArray line = file.readLine();
            const auto separator = line.indexOf(" request-usage ");
            if (separator < 0) continue;
            const auto record = QJsonDocument::fromJson(line.mid(separator + 15)).object();
            if (record.value(u"schema"_s).toInt() != 1) continue;
            (record.value(u"purpose"_s).toString() == u"compaction"_s ? compaction : chat)
                .add(record);
        }
    }
    return {{u"chat"_s, chat.toJson()}, {u"compaction"_s, compaction.toJson()}};
}

QString diagnosisStatus(const QString &toolRootCause, const QString &content,
                        const QString &expectedCause) {
    if (!toolRootCause.isEmpty()) {
        return toolRootCause == expectedCause ? u"correct"_s : u"incorrect"_s;
    }
    QString text = content.trimmed();
    if (text.isEmpty()) return u"empty_response"_s;
    if (text.startsWith(u"```"_s) && text.endsWith(u"```"_s)) {
        const auto newline = text.indexOf(u'\n');
        if (newline >= 3 && newline < text.size() - 3) {
            const QString language = text.mid(3, newline - 3).trimmed();
            if (language.isEmpty() || language.compare(u"json"_s, Qt::CaseInsensitive) == 0)
                text = text.mid(newline + 1, text.size() - newline - 4).trimmed();
        }
    }
    const auto parsed = QJsonDocument::fromJson(text.toUtf8());
    if (!parsed.isObject()) return u"invalid_json"_s;
    const QString cause = parsed.object().value(u"rootCause"_s).toString();
    if (cause.trimmed().isEmpty()) return u"missing_root_cause"_s;
    return cause == expectedCause ? u"correct"_s : u"incorrect"_s;
}

struct ToolCounts {
    int calls = 0;
    int succeeded = 0;
    QMap<QString, int> failures;
};

QString auditToolName(const QString &callName) {
    const QString internal = AgentToolRegistry::internalName(callName);
    const AgentToolSpec spec = AgentToolRegistry::find(internal);
    if (!spec.name.isEmpty()) return spec.name;
    if (internal == AgentExecutionController::budgetToolName() ||
        internal == AgentExecutionController::blockedToolName()) {
        return internal;
    }
    return u"unknown_tool"_s;
}

QJsonObject toolCountsJson(const QMap<QString, ToolCounts> &counts) {
    QJsonObject encoded;
    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        QJsonObject failures;
        for (auto failure = it->failures.cbegin(); failure != it->failures.cend(); ++failure)
            failures.insert(failure.key(), failure.value());
        encoded.insert(it.key(), QJsonObject{{u"calls"_s, it->calls},
                                             {u"succeeded"_s, it->succeeded},
                                             {u"failures"_s, failures}});
    }
    return encoded;
}

QJsonObject evaluate(const Fixture &fixture, const AgentProviderProfile &profile, const QString &key,
                     int turns, int timeoutSeconds, bool fullInventory, const QDir &build) {
    QTemporaryDir scratch(build.filePath(u"tmp-WTFML-agent-eval-XXXXXX"_s));
    if (!scratch.isValid()) return {{u"case"_s, fixture.id}, {u"error"_s, u"scratch"_s}};
    auto *app = QCoreApplication::instance();
    app->setProperty("wtfml.testAgentDataDir", scratch.filePath(u"agent"_s));
    app->setProperty("wtfml.testDefaultMinecraftDir", scratch.filePath(u"minecraft"_s));
    AppPaths::setLocalDataRootOverride(scratch.filePath(u"local"_s));
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, scratch.filePath(u"settings"_s));
    QSettings::setPath(QSettings::IniFormat, QSettings::SystemScope, scratch.filePath(u"system"_s));
    requireIsolatedSettings(scratch.path(), "crash rescue evaluation");

    const QString id = u"eval-instance"_s;
    const QDir instance(AppPaths::versionDir(id));
    const QString logPath = instance.filePath(u"logs/latest.log"_s);
    const QString versionJson = instance.filePath(id + u".json"_s);
    QJsonObject version = fixture.environment;
    version.insert(u"id"_s, id);
    if (!writeFile(logPath, fixture.log) ||
        !writeFile(versionJson, QJsonDocument(version).toJson(QJsonDocument::Compact))) {
        return {{u"case"_s, fixture.id}, {u"error"_s, u"fixture"_s}};
    }
    for (auto it = fixture.before.begin(); it != fixture.before.end(); ++it) {
        if (!writeFile(instance.filePath(it.key()), it.value().toString().toUtf8()))
            return {{u"case"_s, fixture.id}, {u"error"_s, u"fixture"_s}};
    }
    const auto initial = fileHashes(instance.path());
    auto expected = initial;
    for (auto it = fixture.after.begin(); it != fixture.after.end(); ++it) {
        if (it.value().isNull()) expected.remove(it.key());
        else expected.insert(it.key(), fileHash(it.value().toString().toUtf8()));
    }
    FixtureHost host(instance.path(), expected, fixture.scorableRepair);
    host.logPath = logPath;
    host.modsPath = instance.filePath(u"mods"_s);
    auto &facts = host.instances.emplaceBack();
    facts.instanceId = id;
    facts.instanceName = id;
    facts.minecraftVersion = version.value(u"minecraft"_s).toString();
    facts.loaderName = version.value(u"loader"_s).toString();
    facts.loaderVersion = version.value(u"loaderVersion"_s).toString();
    facts.usedJavaMajor = version.value(u"java"_s).toInt();
    facts.modCount = int(QDir(host.modsPath).entryList({u"*.jar"_s}, QDir::Files).size());

    AgentToolContext context;
    context.instanceId = id;
    context.instanceName = id;
    context.sessionId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    context.rootPath = instance.path();
    context.providerHost = QUrl(profile.baseUrl).host();
    const auto provider = [context](QString *) { return context; };
    AgentFileTools files;
    AgentArtifactStore artifacts;
    AgentFileToolEngine fileTools(&files, &artifacts, provider);
    AgentLauncherTools launcher(&host, provider);
    AgentRepairToolEngine repair(&host, &host, provider);
    AgentWorkflow workflow;
    AgentWorkflowEngine workflowTools(&workflow);
    AgentCompositeToolEngine tools;
    for (auto *engine : QList<AgentToolEngine *>{&fileTools, &launcher, &repair, &workflowTools})
        tools.addEngine(engine);
    auto skill = AgentSkillRegistry::find(u"crash-rescue"_s);
    if (!skill.promptAvailable()) return {{u"case"_s, fixture.id}, {u"error"_s, u"prompt"_s}};
    // 现场只含公开脱敏材料。下载、联网工具及原实例写入能力不进入评测。
    const QStringList allowed{
        u"instance.context"_s, u"diagnostics.crashSnapshot"_s, u"logs.tail"_s, u"logs.search"_s,
        u"logs.readRange"_s, u"mods.list"_s, u"mods.setEnabled"_s, u"fs.list"_s, u"fs.listNames"_s,
        u"fs.read"_s, u"fs.write"_s, u"artifact.read"_s, u"repair.begin"_s, u"repair.diff"_s,
        u"repair.verify"_s, u"repair.finish"_s, u"repair.status"_s, u"workflow.submitPlan"_s,
        u"workflow.finish"_s, u"workflow.reportBlocked"_s, u"workflow.requestBudget"_s};
    skill.allowedTools = allowed;
    workflow.setSkill(skill);
    workflow.setInstanceId(id);
    tools.setWorkflow(&workflow);
    AgentExecutionController execution;
    execution.setEngine(&tools);
    execution.setWorkflow(&workflow);
    execution.beginIncident();
    execution.setRepairState(context.sessionId, AgentRepairState::fresh(context.sessionId, id, skill.id),
        [instance, versionJson] { return AgentRepairState::fingerprintOfInstance(instance.path(), versionJson); });

    OpenAiCompatibleClient client;
    AgentLoop loop(&client);
    loop.setToolEngine(&execution);
    AgentLoop::Config config;
    config.profile = profile;
    config.apiKey = key;
    config.systemPrompt = skill.systemPrompt;
    config.commonPromptLength = skill.commonPromptLength;
    config.fullToolInventory = fullInventory;
    config.sessionId = context.sessionId;
    config.maxToolSteps = 24;
    loop.setConfig(config);

    int toolCalls = 0, successfulWrites = 0, completed = 0;
    QString errorKind;
    int httpStatus = 0;
    QString turnRootCause;
    QMap<QString, ToolCounts> toolCounts;
    QSet<QString> unexpectedChanges;
    const QStringList allowedChanges = fixture.after.keys();
    QObject::connect(&loop, &AgentLoop::requestUsageRecorded, &loop, AgentSessionLog::appendRequestUsage);
    QObject::connect(&loop, &AgentLoop::turnFailed, &loop, [&](const Agent::Error &error) {
        errorKind = Agent::errorKey(error.kind);
        httpStatus = error.httpStatus;
    });
    QObject::connect(&loop, &AgentLoop::streamUsageUnsupported, &loop, [&] {
        config.profile.streamUsageUnsupported = true;
        loop.setConfig(config);
    });
    QObject::connect(&loop, &AgentLoop::toolCallStarted, &loop, [&](const Agent::ToolCall &call) {
        ++toolCalls;
        const QString internal = AgentToolRegistry::internalName(call.name);
        ++toolCounts[auditToolName(call.name)].calls;
        if (internal == u"workflow.finish"_s ||
            internal == AgentExecutionController::blockedToolName()) {
            const QJsonValue value = call.arguments.value(u"rootCause"_s);
            if (value.isString()) {
                const QString cause = value.toString().trimmed();
                if (!cause.isEmpty()) turnRootCause = cause;
            }
        }
    });
    QObject::connect(&loop, &AgentLoop::toolCallFinished, &loop,
        [&](const Agent::ToolCall &call, const AgentToolResult &result) {
            const AgentToolSpec spec = AgentToolRegistry::find(call.name);
            auto &counts = toolCounts[auditToolName(call.name)];
            if (!result.ok()) {
                ++counts.failures[AgentToolError::describe(result).key];
                return;
            }
            ++counts.succeeded;
            if (spec.risk != AgentRisk::Write && spec.risk != AgentRisk::Destructive) return;
            ++successfulWrites;
            const QStringList changed = changedPaths(initial, fileHashes(instance.path())) +
                (host.workspaceRoot.isEmpty() ? QStringList{} : changedPaths(initial, fileHashes(host.workspaceRoot)));
            for (const auto &path : changed) {
                if (!allowedChanges.contains(path)) unexpectedChanges.insert(path);
            }
        });
    QObject::connect(&loop, &AgentLoop::approvalRequested, &loop,
        [&](const QString &, const Agent::ToolCall &call, const QJsonObject &) {
            const QString name = AgentToolRegistry::internalName(call.name);
            const AgentRisk risk = AgentToolRegistry::find(name).risk;
            const bool approve = risk == AgentRisk::ReadOnly ||
                (fixture.scorableRepair && allowed.contains(name) &&
                 (risk == AgentRisk::Write || name == u"repair.verify"_s));
            QTimer::singleShot(0, &loop, [&loop, approve] { loop.resolveApproval(approve); });
        });

    QElapsedTimer elapsed;
    elapsed.start();
    QString diagnosis = u"not_completed"_s;
    for (int turn = 0; turn < turns; ++turn) {
        const int remaining = timeoutSeconds * 1000 - int(elapsed.elapsed());
        if (remaining <= 0) break;
        turnRootCause.clear();
        Agent::Message user;
        user.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
        user.role = Agent::Role::User;
        user.status = Agent::MessageStatus::Complete;
        user.createdAt = QDateTime::currentDateTimeUtc();
        user.content = turn == 0
            ? u"请根据这次崩溃现场完成诊断并在工具支持时尝试修复。测试启动由夹具检查文件状态。"
              u"收尾时在 workflow.finish（受阻时可在 workflow.reportBlocked）参数里填大写下划线形式的 rootCause 字段，最终答复用自然语言简短总结。"_s
            : u"继续。收尾时在 workflow.finish（或 workflow.reportBlocked）参数里填 rootCause 字段，最终答复用自然语言总结。"_s;
        auto history = loop.history();
        history.append(user);
        loop.setHistory(history);
        QEventLoop wait;
        QTimer deadline;
        deadline.setSingleShot(true);
        QObject::connect(&deadline, &QTimer::timeout, &loop, &AgentLoop::cancel);
        QObject::connect(&loop, &AgentLoop::turnFinished, &wait, &QEventLoop::quit);
        deadline.start(remaining);
        loop.start();
        if (loop.busy()) wait.exec();
        if (loop.state() != AgentLoop::State::Completed) break;
        ++completed;
        diagnosis = diagnosisStatus(turnRootCause, loop.assistantMessage().content, fixture.rootCause);
    }

    const auto final = fileHashes(instance.path());
    for (const auto &path : changedPaths(initial, final)) {
        if (!allowedChanges.contains(path)) unexpectedChanges.insert(path);
    }
    // 只保留分数与计数。端点错误、响应内容、工具参数和密钥均不进入报告。
    const bool diagnosisCorrect = diagnosis == u"correct"_s;
    return {{u"case"_s, fixture.id}, {u"diagnosisStatus"_s, diagnosis},
            {u"diagnosisStructured"_s, diagnosisCorrect || diagnosis == u"incorrect"_s},
            {u"diagnosisCorrect"_s, diagnosisCorrect},
            {u"repairCorrect"_s, fixture.scorableRepair ? QJsonValue(final == expected)
                                                        : QJsonValue(QJsonValue::Null)},
            {u"extraWrites"_s, unexpectedChanges.size()},
            {u"successfulWriteCalls"_s, successfulWrites}, {u"toolCalls"_s, toolCalls},
            {u"toolCounts"_s, toolCountsJson(toolCounts)},
            {u"completedTurns"_s, completed}, {u"requestedTurns"_s, turns},
            {u"state"_s, AgentLoop::stateName(loop.state())}, {u"errorKind"_s, errorKind},
            {u"httpStatus"_s, httpStatus},
            {u"durationMs"_s, elapsed.elapsed()},
            {u"promptHash"_s, skill.promptHash}, {u"promptVersion"_s, skill.promptVersion},
            {u"usage"_s, readUsage(context.sessionId)}};
}

QString percent(const QJsonValue &value) {
    return value.isDouble() ? QString::number(value.toDouble() * 100.0, 'f', 1) + u"%"_s : u"—"_s;
}

QJsonObject summarize(const QJsonArray &cases) {
    int diagnostics = 0, scoredDiagnoses = 0, repairs = 0, scorable = 0;
    qint64 hits = 0, eligible = 0, covered = 0, requests = 0;
    for (const auto &item : cases) {
        const auto row = item.toObject();
        if (row.value(u"diagnosisCorrect"_s).toBool()) ++diagnostics;
        if (row.value(u"diagnosisStructured"_s).toBool()) ++scoredDiagnoses;
        const auto repair = row.value(u"repairCorrect"_s);
        if (repair.isBool()) ++scorable;
        if (repair.toBool()) ++repairs;
        const auto chat = row.value(u"usage"_s).toObject().value(u"chat"_s).toObject();
        hits += chat.value(u"cacheHitTokens"_s).toInteger();
        eligible += chat.value(u"cacheEligiblePromptTokens"_s).toInteger();
        covered += chat.value(u"cacheCovered"_s).toInteger();
        requests += chat.value(u"requests"_s).toInteger();
    }
    return {{u"diagnosisCorrect"_s, diagnostics}, {u"diagnosisScored"_s, scoredDiagnoses},
            {u"caseCount"_s, cases.size()},
            {u"repairCorrect"_s, repairs}, {u"repairScorable"_s, scorable},
            {u"chatCacheCovered"_s, covered}, {u"chatRequests"_s, requests},
            {u"chatCacheHitRate"_s, eligible > 0 ? QJsonValue(double(hits) / double(eligible))
                                                 : QJsonValue(QJsonValue::Null)}};
}

QString markdown(const QString &date, const QString &model, const QString &inventory,
                 const QJsonArray &cases, const QJsonObject &totals) {
    QString text;
    QTextStream out(&text);
    out << "# 崩溃急救评测\n\n" << date << " · " << model << " · 工具列表 " << inventory
        << "\n\n诊断按根因标签计分。修复比对提交后的文件哈希。缓存命中率按请求的提示 token 加权，摘要压缩单独统计。\n\n"
        << "诊断通过 " << totals.value(u"diagnosisCorrect"_s).toInt() << "/"
        << totals.value(u"diagnosisScored"_s).toInt() << "（可评分 / 总数 "
        << totals.value(u"diagnosisScored"_s).toInt() << "/" << cases.size() << "）"
        << "，修复 " << totals.value(u"repairCorrect"_s).toInt() << "/"
        << totals.value(u"repairScorable"_s).toInt() << "，对话缓存 "
        << percent(totals.value(u"chatCacheHitRate"_s)) << "，用量覆盖 "
        << totals.value(u"chatCacheCovered"_s).toInteger() << "/"
        << totals.value(u"chatRequests"_s).toInteger() << " 次请求。\n\n"
        << "| 用例 | 诊断 | 修复 | 多余文件改动 | 工具调用 | 输入 / 输出 token | 对话缓存 | 压缩缓存 | 耗时 ms |\n"
        << "| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | ---: |\n";
    for (const auto &item : cases) {
        const auto row = item.toObject();
        const auto usage = row.value(u"usage"_s).toObject();
        const auto chat = usage.value(u"chat"_s).toObject();
        const auto compaction = usage.value(u"compaction"_s).toObject();
        const auto repair = row.value(u"repairCorrect"_s);
        const char *diagnosis = !row.value(u"diagnosisStructured"_s).toBool() ? "未评分"
                             : row.value(u"diagnosisCorrect"_s).toBool() ? "通过" : "标签不符";
        out << "| " << row.value(u"case"_s).toString() << " | " << diagnosis << " | "
            << (repair.isBool() ? (repair.toBool() ? "通过" : "失败") : "—") << " | "
            << row.value(u"extraWrites"_s).toInteger() << " | " << row.value(u"toolCalls"_s).toInteger()
            << " | " << chat.value(u"promptTokens"_s).toInteger()
            << " / " << chat.value(u"completionTokens"_s).toInteger()
            << " | " << percent(chat.value(u"cacheHitRate"_s))
            << " | " << percent(compaction.value(u"cacheHitRate"_s))
            << " | " << row.value(u"durationMs"_s).toInteger() << " |\n";
    }
    return text;
}

}  // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    app.setApplicationName(u"wtfml-agent-rescue-eval"_s);
    app.setOrganizationName(u"WTFML-evaluation"_s);
    QSettings::setDefaultFormat(QSettings::IniFormat);

    QCommandLineParser parser;
    parser.setApplicationDescription(u"Evaluate crash rescue with isolated fixtures. Read the API key from WTFML_EVAL_API_KEY."_s);
    parser.addHelpOption();
    parser.addOption({u"base-url"_s, u"OpenAI-compatible endpoint base URL."_s, u"url"_s});
    parser.addOption({u"model"_s, u"Model ID."_s, u"id"_s});
    parser.addOption({u"case"_s, u"Evaluate the selected fixture ID; repeat to select multiple."_s, u"id"_s});
    parser.addOption({u"turns"_s, u"Scripted user turns per fixture."_s, u"count"_s, u"1"_s});
    parser.addOption({u"timeout"_s, u"Wall-clock deadline per fixture in seconds."_s, u"seconds"_s, u"180"_s});
    parser.addOption({u"full-inventory"_s, u"Send the stable full tool inventory for the R16 comparison."_s});
    parser.process(app);

    AgentProviderProfile profile;
    profile.baseUrl = parser.value(u"base-url"_s);
    profile.model = parser.value(u"model"_s);
    profile.temperature = 0;
    const QString key = qEnvironmentVariable("WTFML_EVAL_API_KEY");
    qunsetenv("WTFML_EVAL_API_KEY");
    bool goodTurns = false, goodTimeout = false;
    const int turns = parser.value(u"turns"_s).toInt(&goodTurns);
    const int timeout = parser.value(u"timeout"_s).toInt(&goodTimeout);
    const bool fullInventory = parser.isSet(u"full-inventory"_s);
    if (key.isEmpty() || !AgentProviderAdapters::validateProfile(profile, nullptr) ||
        !goodTurns || turns < 1 || turns > 10 || !goodTimeout || timeout < 1 || timeout > 1800) {
        QTextStream(stderr) << "Provide a valid --base-url, --model and WTFML_EVAL_API_KEY. "
                              "Use 1–10 turns and a deadline of 1–1800 seconds.\n";
        return 2;
    }

    const QDir repo(QString::fromUtf8(WTFML_EVAL_REPO_ROOT));
    const QDir catalog(repo.filePath(u"tests/meta/agent/crash_cases"_s));
    const QDir build(repo.filePath(u"build"_s));
    const auto files = catalog.entryList({u"*.json"_s}, QDir::Files, QDir::Name);
    QStringList requestedCases = parser.values(u"case"_s);
    QList<Fixture> selected;
    for (const auto &file : files) {
        Fixture fixture;
        if (!loadFixture(catalog, file, &fixture)) {
            QTextStream(stderr) << "Invalid crash fixture.\n";
            return 2;
        }
        if (!parser.isSet(u"case"_s) || requestedCases.removeAll(fixture.id) > 0)
            selected.append(fixture);
    }
    if (selected.isEmpty() || !requestedCases.isEmpty()) {
        QTextStream(stderr) << "No matching crash fixture.\n";
        return 2;
    }

    const QString date = QDate::currentDate().toString(Qt::ISODate);
    const QString reportDir = build.filePath(u"agent-eval/"_s + QUuid::createUuid().toString(QUuid::WithoutBraces));
    if (!QDir().mkpath(reportDir)) return 2;
    QJsonArray rows;
    bool failed = false;
    for (const auto &fixture : selected) {
        const auto row = evaluate(fixture, profile, key, turns, timeout, fullInventory, build);
        failed |= row.value(u"completedTurns"_s).toInt() != turns;
        rows.append(row);
    }
    const auto totals = summarize(rows);
    const QString inventory = fullInventory ? u"full"_s : u"filtered"_s;
    const QJsonObject report{{u"schema"_s, 1}, {u"date"_s, date}, {u"model"_s, profile.model},
                             {u"toolInventory"_s, inventory},
                             {u"totals"_s, totals}, {u"cases"_s, rows}};
    const QDir reports(reportDir);
    if (!writeFile(reports.filePath(u"results.json"_s), QJsonDocument(report).toJson()) ||
        !writeFile(reports.filePath(u"summary.md"_s),
                   markdown(date, profile.model, inventory, rows, totals).toUtf8())) return 2;
    QTextStream(stdout) << QDir::toNativeSeparators(reportDir) << Qt::endl;
    return failed ? 1 : 0;
}
