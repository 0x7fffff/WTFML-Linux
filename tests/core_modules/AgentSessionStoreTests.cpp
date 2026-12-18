/**
 * @file AgentSessionStoreTests.cpp
 * @brief 元数据/正文分开、往返、bodySha256、快照、损坏隔离、删除标记、大小上限。
 */

#include "Support.hpp"

#include "agent/AgentRepairState.hpp"
#include "agent/AgentSessionLog.hpp"
#include "agent/AgentSessionStore.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QThread>

namespace {
Agent::Message userMessage(const QString &text, const QString &id = QString()) {
    Agent::Message message;
    message.id = id.isEmpty() ? QStringLiteral("m-%1").arg(text) : id;
    message.role = Agent::Role::User;
    message.content = text;
    message.status = Agent::MessageStatus::Complete;
    message.createdAt = QDateTime::currentDateTimeUtc();
    return message;
}
}  // namespace

void runAgentSessionStoreTests() {
    {
        AgentSession session;
        session.meta.title = QStringLiteral("闪退排查");
        session.messages = {userMessage(QStringLiteral("启动就崩")), userMessage(QStringLiteral("  "))};
        Agent::Message reply = userMessage(QStringLiteral("先看日志"), QStringLiteral("a1"));
        reply.role = Agent::Role::Assistant;
        Agent::Message tool = userMessage(QStringLiteral("{\"content\":\"secret\"}"), QStringLiteral("t1"));
        tool.role = Agent::Role::Tool;
        session.messages << reply << tool;
        const QString md = AgentSessionExport::toMarkdown(session);
        check(md == QStringLiteral("# 闪退排查\n\n## 我\n\n启动就崩\n\n## 助手\n\n先看日志\n"),
              "会话导出：标题 + 我 / 助手各一节，空消息与工具结果不写", md);
    }
    QTemporaryDir fixture;
    check(fixture.isValid(), "会话存储：临时目录可用");
    AgentSessionStore store(fixture.path());
    AgentSession session;
    QString problem;
    check(store.create(&session, &problem), "会话存储：新建会话", problem);
    check(!session.meta.id.isEmpty(), "会话存储：生成 uuid");
    check(QFileInfo::exists(fixture.path() + "/sessions/" + session.meta.id + ".meta.json"),
          "会话存储：元数据单独落盘");
    check(QFileInfo::exists(fixture.path() + "/sessions/" + session.meta.id + ".json"),
          "会话存储：默认正文是明文 json");

    session.messages.append(userMessage(QStringLiteral("启动就崩溃")));
    session.meta.title = AgentSessionTitle::fromMessage(QStringLiteral("启动就崩溃"));
    check(store.save(session, true, &problem), "会话存储：保存正文+元数据", problem);
    AgentSession loaded;
    check(store.load(session.meta.id, &loaded, &problem), "会话存储：读回同一会话", problem);
    check(loaded.messages.size() == 1 && loaded.messages.at(0).content == QStringLiteral("启动就崩溃"),
          "会话存储：消息往返");
    check(loaded.meta.bodySha256.size() == 64, "会话存储：bodySha256 是 64 位十六进制");
    check(QDir(fixture.path() + "/sessions/.recovery/" + session.meta.id)
              .entryList(QDir::Dirs | QDir::NoDotAndDotDot)
              .size() == 1,
          "会话存储：稳定点生成恢复快照");

    {
        // 旧正文的 usage 是单笔快照，首笔新记录从已知计数开始累计。
        loaded.usage = Agent::Usage{900, 50, false, 256, 644};
        loaded.recordRequestUsage(Agent::Usage{100, 5, false, 0, 100});
        loaded.recordRequestUsage(Agent::Usage{200, -1, false, -1, -1});
        loaded.recordRequestUsage({});
        check(store.save(loaded, false, &problem) && store.load(session.meta.id, &loaded, &problem),
              "会话用量：累计数据可存取", problem);
        check(loaded.usageRequestCount == 3 && loaded.usage.promptTokens == 300 &&
                  loaded.usage.completionTokens == 5 && loaded.usage.cachedPromptTokens == 0 &&
                  loaded.usage.cacheMissTokens == 100,
              "会话用量：累计已知字段，保留真实零命中，旧快照不并入累计");
        loaded.recordRequestUsage(Agent::Usage{400, 3, false, 350, 50});
        check(loaded.usageRequestCount == 4 && loaded.usage.promptTokens == 700 &&
                  loaded.usage.completionTokens == 8 && loaded.usage.cachedPromptTokens == 350 &&
                  loaded.usage.cacheMissTokens == 150,
              "会话用量：重载后继续累计");
    }

    // bodySha 不一致时以正文为准重算元数据，不覆盖/删除正文。
    {
        QFile meta(fixture.path() + "/sessions/" + session.meta.id + ".meta.json");
        check(meta.open(QIODevice::ReadOnly), "会话存储：读元数据准备制造哈希不一致");
        QJsonObject object = QJsonDocument::fromJson(meta.readAll()).object();
        meta.close();
        object.insert(QStringLiteral("bodySha256"), QStringLiteral("deadbeef"));
        check(meta.open(QIODevice::WriteOnly | QIODevice::Truncate), "会话存储：写坏哈希");
        meta.write(QJsonDocument(object).toJson());
        meta.close();
    }
    loaded = {};
    check(store.load(session.meta.id, &loaded, &problem), "会话存储：哈希不一致仍能载入", problem);
    {
        QFile meta(fixture.path() + "/sessions/" + session.meta.id + ".meta.json");
        check(meta.open(QIODevice::ReadOnly), "会话存储：读回元数据看哈希", meta.fileName());
        const QJsonObject object = QJsonDocument::fromJson(meta.readAll()).object();
        check(object.value(QStringLiteral("bodySha256")).toString() != QStringLiteral("deadbeef"),
              "会话存储：按正文重算 bodySha256");
    }

    // 损坏正文：隔离，不删；不当作空会话覆盖。
    QFile body(fixture.path() + "/sessions/" + session.meta.id + ".json");
    check(body.open(QIODevice::WriteOnly | QIODevice::Truncate), "会话存储：制造损坏正文");
    body.write("{not json");
    body.close();
    AgentSession broken;
    check(!store.load(session.meta.id, &broken, &problem), "会话存储：损坏正文拒绝载入");
    check(!QFileInfo::exists(fixture.path() + "/sessions/" + session.meta.id + ".json"),
          "会话存储：损坏正文被移走");
    const QStringList quarantined = QDir(fixture.path() + "/sessions")
                                        .entryList({QStringLiteral("*.corrupt-*")}, QDir::Files);
    check(quarantined.size() == 1, "会话存储：损坏文件改名隔离", quarantined.join(','));

    // 改名/固定/排序。
    AgentSession second;
    check(store.create(&second, &problem), "会话存储：第二个会话");
    second.meta.title = QStringLiteral("B");
    second.meta.updatedAt = QDateTime::currentDateTimeUtc().addSecs(2);
    second.messages.append(userMessage(QStringLiteral("b")));
    store.save(second, false);
    check(store.rename(second.meta.id, QStringLiteral("  新标题  "), &problem), "会话存储：改名");
    check(store.setPinned(second.meta.id, true, &problem), "会话存储：固定");
    QList<AgentSessionMeta> metas;
    check(store.list(&metas, &problem), "会话存储：列表", problem);
    check(!metas.isEmpty() && metas.constFirst().id == second.meta.id && metas.constFirst().pinned,
          "会话存储：固定优先");
    check(metas.constFirst().title == QStringLiteral("新标题"), "会话存储：改名去掉两端空白");

    // 删除标记 + 删除顺序。
    check(store.requestDeletion(second.meta.id, &problem), "会话存储：登记 pending 删除");
    {
        QFile meta(fixture.path() + "/sessions/" + second.meta.id + ".meta.json");
        check(meta.open(QIODevice::ReadOnly), "会话存储：读回元数据看删除标记", meta.fileName());
        const QJsonObject object = QJsonDocument::fromJson(meta.readAll()).object();
        check(object.value(QStringLiteral("deletionState")).toString() == QStringLiteral("pending"),
              "会话存储：pending 落到元数据");
    }
    // 处置状态文件（sessions/<id>.state.json）跟着会话一起删（#221 第 9 项）。
    AgentRepairState::Store repairStateStore(fixture.path());
    AgentRepairState::State repairState = AgentRepairState::fresh(
        second.meta.id, QStringLiteral("inst-1"), QStringLiteral("crash-rescue"));
    check(repairStateStore.save(second.meta.id, repairState, &problem) &&
              QFileInfo::exists(fixture.path() + "/sessions/" + second.meta.id +
                                ".state.json"),
          "会话存储：会话有自己的处置状态文件", problem);
    // 按会话落盘的日志跟着会话一起走（`logs/<id>.log` 与轮转旧档 `<id>.log.1`）：
    // 会话删了，诊断日志留着就是一份对不上任何会话的“幽灵证据”。
    const QString logPath = AgentSessionLog::pathFor(second.meta.id);
    AgentSessionLog::append(second.meta.id, QStringLiteral("tool"), QStringLiteral("删前这一行"));
    QFile rotatedLog(logPath + QStringLiteral(".1"));
    const bool rotatedOpen = rotatedLog.open(QIODevice::WriteOnly);
    if (rotatedOpen) {
        rotatedLog.write("rotated\n");
        rotatedLog.close();
    }
    check(rotatedOpen && QFileInfo::exists(logPath),
          "会话存储：会话日志落在 logs/<会话 id>.log", logPath);
    check(store.completeDeletion(second.meta.id, &problem, nullptr), "会话存储：完成删除", problem);
    check(!QFileInfo::exists(fixture.path() + "/sessions/" + second.meta.id + ".meta.json"),
          "会话存储：删除后元数据消失");
    check(!QFileInfo::exists(fixture.path() + "/sessions/" + second.meta.id + ".state.json"),
          "会话存储：删除后处置状态也一并删掉");
    check(!logPath.isEmpty() && !QFileInfo::exists(logPath),
          "会话存储：删除后会话日志也删掉");
    check(!logPath.isEmpty() && !QFileInfo::exists(logPath + QStringLiteral(".1")),
          "会话存储：删除后轮转旧档也删掉");

    // 大小上限：2000 条消息之后停止追加。
    AgentSession big;
    check(store.create(&big, &problem), "会话存储：大会话创建");
    for (int i = 0; i < AgentSessionStore::maxMessages(); ++i) {
        big.messages.append(userMessage(QStringLiteral("x"), QStringLiteral("id-%1").arg(i)));
    }
    check(store.save(big, false, &problem), "会话存储：2000 条消息可以保存", problem);
    big.messages.append(userMessage(QStringLiteral("overflow"), QStringLiteral("overflow")));
    check(!store.save(big, false, &problem), "会话存储：超过 2000 条拒绝保存");
    check(problem.contains(QStringLiteral("2000")), "会话存储：超限提示条数", problem);

    // 快照只保留最近 3 份。
    AgentSession snap;
    store.create(&snap, &problem);
    for (int i = 0; i < 5; ++i) {
        snap.messages.append(userMessage(QStringLiteral("s%1").arg(i), QStringLiteral("s%1").arg(i)));
        store.save(snap, true);
        QThread::msleep(3);
    }
    check(QDir(fixture.path() + "/sessions/.recovery/" + snap.meta.id)
              .entryList(QDir::Dirs | QDir::NoDotAndDotDot)
              .size() == 3,
          "会话存储：恢复快照最多 3 份");

    // ---------- #389：带附件的消息往返 ----------
    {
        Agent::Attachment attachment;
        attachment.id = QStringLiteral("att-1");
        attachment.fileName = QStringLiteral("shot.png");
        attachment.mimeType = QStringLiteral("image/png");
        attachment.bytes = 2048;
        attachment.width = 1200;
        attachment.height = 800;
        attachment.sha256 = QStringLiteral("abc");

        Agent::Message withAttachment = userMessage(QStringLiteral("看这张图"));
        withAttachment.attachments = {attachment};
        withAttachment.inlinePayloads = {QStringLiteral("data:image/png;base64,AAAA")};

        const QJsonObject json = withAttachment.toJson();
        check(json.contains(QStringLiteral("attachments")) &&
                  !json.contains(QStringLiteral("inlinePayloads")),
              "#389 会话：附件元数据进 toJson，瞬时字段不进");

        AgentSession attached;
        check(store.create(&attached, &problem), "#389 会话：新建带附件的会话", problem);
        attached.messages.append(withAttachment);
        check(store.save(attached, true, &problem), "#389 会话：带附件的消息可保存", problem);
        AgentSession reloaded;
        check(store.load(attached.meta.id, &reloaded, &problem), "#389 会话：带附件的消息可读回", problem);
        const Agent::Message back = reloaded.messages.constFirst();
        check(back.attachments.size() == 1 && back.attachments.constFirst().id ==
                                                 QLatin1String("att-1") &&
                  back.attachments.constFirst().width == 1200 &&
                  back.inlinePayloads.isEmpty(),
              "#389 会话：附件元数据往返一致，瞬时字段不落盘");
        check(AgentSessionStore::maxBodyBytes() == 8 * 1024 * 1024,
              "#389 会话：正文上限不因附件增长");

        // 导出：只带附件的消息不再整条消失，也不导出内容。
        Agent::Message onlyAttachment = userMessage(QStringLiteral("  "), QStringLiteral("only-att"));
        onlyAttachment.attachments = {attachment};
        AgentSession exported;
        exported.meta.title = QStringLiteral("附件会话");
        exported.messages = {onlyAttachment};
        const QString md = AgentSessionExport::toMarkdown(exported);
        check(md.contains(QStringLiteral("- ")) && md.contains(QStringLiteral("shot.png")) &&
                  !md.contains(QStringLiteral("data:image/")),
              "#389 会话：导出写附件元数据，不写内容", md);
    }
}
