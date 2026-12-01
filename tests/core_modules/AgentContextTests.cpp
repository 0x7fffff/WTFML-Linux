/**
 * @file AgentContextTests.cpp
 * @brief 预算裁剪、CJK 估算、保留最后 user、省略标记。
 */

#include "Support.hpp"

#include "agent/AgentContextBuilder.hpp"

#include <QCoreApplication>
#include <QTranslator>

namespace {

class EnglishUiTranslator final : public QTranslator {
public:
    QString translate(const char *context, const char *sourceText,
                      const char *disambiguation = nullptr, int n = -1) const override {
        Q_UNUSED(disambiguation);
        Q_UNUSED(n);
        if (qstrcmp(context, "UiLanguage") == 0 && qstrcmp(sourceText, "zh") == 0) {
            return QStringLiteral("en");
        }
        return {};
    }
};

Agent::Message messageWithCost(const QString &id, Agent::Role role, int tokens) {
    Agent::Message message;
    message.id = id;
    message.role = role;
    message.content = QString(tokens - 4, QChar(u'文'));
    return message;
}

}  // namespace

void runAgentContextTests() {
    check(AgentContextBuilder::estimateTokens(QStringLiteral("hello")) >= 1,
          "上下文：ASCII 估算非零");
    const int cjk = AgentContextBuilder::estimateTokens(QStringLiteral("启动崩溃"));
    const int ascii = AgentContextBuilder::estimateTokens(QStringLiteral("abcd"));
    check(cjk >= 4 && cjk > ascii, "上下文：CJK 权重高于同长度 ASCII",
          QString("%1 vs %2").arg(cjk).arg(ascii));
    check(!AgentContextBuilder::omissionMarker(3).isEmpty() &&
              AgentContextBuilder::omissionMarker(3).contains(QStringLiteral("3")),
          "上下文：省略标记带条数");

    QList<Agent::Message> history;
    for (int i = 0; i < 20; ++i) {
        Agent::Message message;
        message.id = QStringLiteral("m%1").arg(i);
        message.role = i % 2 == 0 ? Agent::Role::User : Agent::Role::Assistant;
        message.content = QString(200, QLatin1Char('a')) + QString::number(i);
        message.status = Agent::MessageStatus::Complete;
        history.append(message);
    }
    AgentContextReport report;
    const QList<Agent::Message> kept = AgentContextBuilder::build(
        history, QStringLiteral("system"), 1200, 200, &report);
    check(!kept.isEmpty() && kept.constLast().id == QStringLiteral("m19"),
          "上下文：永远保留最后一条消息");
    check(report.omittedMessages > 0 && report.truncated, "上下文：超预算时裁剪并标记",
          QString::number(report.omittedMessages));
    check(!kept.isEmpty() && AgentContextBuilder::isOmissionMarker(kept.constFirst()) &&
              kept.constFirst().content == AgentContextBuilder::omissionMarker(report.omittedMessages),
          "上下文：旧消息位置插入请求专用省略标记");
    check(!report.overBudget && report.estimatedTokens <= report.budgetTokens,
          "上下文：裁剪后 (近似) 在预算内",
          QString("%1/%2").arg(report.estimatedTokens).arg(report.budgetTokens));

    AgentContextReport smallReport;
    const QList<Agent::Message> one = AgentContextBuilder::build(
        {history.constLast()}, QStringLiteral("system"), 1200, 200, &smallReport);
    check(one.size() == 1 && one.constFirst().id == QStringLiteral("m19"),
          "上下文：不需要裁剪时不插标记");
    check(!smallReport.truncated, "上下文：未裁剪时 truncated=false");

    QList<Agent::Message> huge;
    Agent::Message hugeMessage = history.constLast();
    hugeMessage.role = Agent::Role::User;
    hugeMessage.content = QString(100000, QLatin1Char('x'));
    huge.append(hugeMessage);
    AgentContextReport hugeReport;
    const QList<Agent::Message> keptHuge = AgentContextBuilder::build(
        huge, QStringLiteral("system"), 1200, 200, &hugeReport);
    check(keptHuge.size() == 1 && keptHuge.constLast().content.size() == 100000 &&
              hugeReport.overBudget && hugeReport.estimatedTokens > hugeReport.budgetTokens,
          "上下文：最后一条 user 即使超预算也保留，并向 Loop 报告超限");

    {
        // 「顶满模型上限」：128K 窗口下，70k token 量级的历史不该被截掉；预算按真实窗口算。
        QList<Agent::Message> big;
        for (int i = 0; i < 40; ++i) {
            Agent::Message message;
            message.id = QStringLiteral("big%1").arg(i);
            message.role = i % 2 == 0 ? Agent::Role::User : Agent::Role::Assistant;
            message.content = QString(6000, QLatin1Char('a')) + QString::number(i);
            message.status = Agent::MessageStatus::Complete;
            big.append(message);
        }
        AgentContextReport window128k;
        const QList<Agent::Message> kept128 = AgentContextBuilder::build(
            big, QStringLiteral("system"), 131072, 8192, &window128k);
        check(!window128k.truncated && kept128.size() == big.size(),
              "上下文：128K 窗口装得下约 70k token 的历史（不截断）",
              QString("%1/%2").arg(window128k.estimatedTokens).arg(window128k.budgetTokens));
        check(window128k.usedPercent > 30 && window128k.usedPercent < 90,
              "上下文：128K 窗口下这一份只用掉三到九成",
              QString::number(window128k.usedPercent));

        // 同一个 32K 默认窗口装不下：一次裁到历史预算的一半左右。
        AgentContextReport window32k;
        AgentContextBuilder::build(big, QStringLiteral("system"), 32768, 4096, &window32k);
        check(window32k.truncated && !window32k.overBudget &&
                  window32k.usedPercent > 35 && window32k.usedPercent <= 50,
              "上下文：32K 窗口下会裁到历史预算的 50% 以内",
              QString::number(window32k.usedPercent));
        check(AgentContextBuilder::budgetFor(131072, 8192) ==
                  131072 - 8192 - 512,
              "上下文：预算 = 窗口 - 预留输出 - 512");
        check(AgentContextBuilder::usedPercent(0, 131072, 8192) == 0 &&
                  AgentContextBuilder::usedPercent(131072, 131072, 8192) == 100,
              "上下文：占比在 0–100 之间");
    }

    {
        // 1712 - 200 - 512 = 1000，正文用 CJK 字符让边界可以精确到 1 token。
        QList<Agent::Message> turns{
            messageWithCost(QStringLiteral("u0"), Agent::Role::User, 200),
            messageWithCost(QStringLiteral("a0"), Agent::Role::Assistant, 200),
            messageWithCost(QStringLiteral("u1"), Agent::Role::User, 200),
            messageWithCost(QStringLiteral("a1"), Agent::Role::Assistant, 199),
        };
        AgentContextWindow window;
        const auto build = [&] {
            return AgentContextBuilder::build(turns, {}, 1712, 200, &report, {}, false, &window);
        };
        check(build().size() == 4 && report.estimatedTokens == 799 && window.firstKept == 0,
              "上下文：79.9% 保留原请求前缀");
        turns.last().content.append(QChar(u'文'));
        const auto cropped = build();
        check(cropped.size() == 3 && report.omittedMessages == 2 &&
                  window.firstKeptId == QStringLiteral("u1") && report.estimatedTokens <= 500,
              "上下文：达到 80% 时一次裁到 50% 以内");
        turns.append(messageWithCost(QStringLiteral("u2"), Agent::Role::User, 100));
        const auto appended = build();
        const bool keptPrefix = cropped.size() == 3 && appended.size() == 4 &&
                                appended.at(0).toJson() == cropped.at(0).toJson() &&
                                appended.at(1).toJson() == cropped.at(1).toJson() &&
                                appended.at(2).toJson() == cropped.at(2).toJson();
        check(keptPrefix && report.omittedMessages == 2,
              "上下文：追加下一轮时沿用标记与相同请求前缀");
    }
    {
        Agent::Message caller = messageWithCost(QStringLiteral("call"), Agent::Role::Assistant, 230);
        caller.toolCalls = {{QStringLiteral("one"), QStringLiteral("tool"), {}},
                            {QStringLiteral("two"), QStringLiteral("tool"), {}}};
        Agent::Message firstResult = messageWithCost(QStringLiteral("r1"), Agent::Role::Tool, 100);
        firstResult.toolCallId = QStringLiteral("one");
        Agent::Message secondResult = messageWithCost(QStringLiteral("r2"), Agent::Role::Tool, 50);
        secondResult.toolCallId = QStringLiteral("two");
        Agent::Message notice = messageWithCost(QStringLiteral("ui"), Agent::Role::System, 600);
        const Agent::Message older = messageWithCost(QStringLiteral("old"), Agent::Role::User, 200);
        const Agent::Message between = messageWithCost(QStringLiteral("a1"), Agent::Role::Assistant, 30);
        const Agent::Message current = messageWithCost(QStringLiteral("new"), Agent::Role::User, 375);
        const auto context = AgentContextBuilder::build(
            {older, caller, firstResult, notice, between, secondResult, current}, {},
            1712, 200, &report);
        check(context.size() == 2 && report.omittedMessages == 5 &&
                  AgentContextBuilder::isOmissionMarker(context.constFirst()) &&
                  context.constLast().id == current.id,
              "上下文：按调用 id 保持整组，UI 系统消息不计入省略数");
        const auto inFlight = AgentContextBuilder::build(
            {older, current, caller, notice, firstResult, secondResult}, {}, 1712, 200, &report);
        check(inFlight.size() == 5 && report.omittedMessages == 1 && !report.overBudget &&
                  inFlight.at(1).id == current.id && inFlight.at(2).id == caller.id &&
                  inFlight.at(3).toolCallId == QStringLiteral("one") &&
                  inFlight.at(4).toolCallId == QStringLiteral("two"),
              "上下文：保留超过 50% 的整个当前回合和两个工具结果");
    }
    {
        const QString systemPrompt(96, QChar(u'文'));
        const QJsonArray tools{QJsonObject{{QStringLiteral("description"), QString(400, QChar(u'文'))}}};
        const Agent::Message older = messageWithCost(QStringLiteral("old"), Agent::Role::User, 100);
        const Agent::Message current = messageWithCost(QStringLiteral("new"), Agent::Role::User, 500);
        AgentContextBuilder::build({older, current}, systemPrompt, 1712, 200, &report);
        check(!report.truncated && report.estimatedTokens == 700,
              "上下文：扣除系统提示后低于水位，保留旧消息");
        AgentContextBuilder::build({older, current}, systemPrompt, 1712, 200, &report, tools);
        check(report.truncated && report.overBudget && report.estimatedTokens > 1000,
              "上下文：扣除实际工具 schema 后，必要消息超出硬预算");
        const Agent::Message atLimit = messageWithCost(QStringLiteral("limit"), Agent::Role::User, 1000);
        const auto exact = AgentContextBuilder::build({older, atLimit}, {}, 1712, 200, &report);
        check(exact.size() == 1 && exact.constFirst().id == atLimit.id &&
                  report.truncated && !report.overBudget && report.estimatedTokens == 1000,
              "上下文：必要消息刚好装满硬预算时优先保留正文");
    }
    {
        check(AgentContextBuilder::interfaceLanguageName() == QStringLiteral("Simplified Chinese"),
              "上下文：未装英文翻译时界面语言为 Simplified Chinese");
        check(AgentContextBuilder::withRuntimeContext(QStringLiteral("sys")) ==
                  QStringLiteral("sys\n\nInterface language: Simplified Chinese"),
              "上下文：运行时系统提示带 Simplified Chinese");
        EnglishUiTranslator translator;
        QCoreApplication::installTranslator(&translator);
        check(AgentContextBuilder::interfaceLanguageName() == QStringLiteral("English"),
              "上下文：安装英文翻译后动态切为 English");
        check(AgentContextBuilder::withRuntimeContext(QStringLiteral("sys")) ==
                  QStringLiteral("sys\n\nInterface language: English"),
              "上下文：运行时系统提示即时切为 English");
        QCoreApplication::removeTranslator(&translator);
        check(AgentContextBuilder::interfaceLanguageName() == QStringLiteral("Simplified Chinese"),
              "上下文：移除英文翻译后即时回到 Simplified Chinese");
    }
}
