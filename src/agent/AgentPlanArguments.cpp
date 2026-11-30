/**
 * @file AgentPlanArguments.cpp
 * @brief 计划参数执行期解析（见 .hpp）。
 */

#include "AgentPlanArguments.hpp"

#include <QCoreApplication>
#include <QJsonArray>
#include <QRegularExpression>

namespace {

constexpr int kMaxReferenceLength = 160;

bool splitReference(const QString &reference, int *stepIndex, QString *path) {
    static const QRegularExpression pattern(
        QStringLiteral("^step:(\\d{1,3})\\.(.{1,140})$"));
    const QRegularExpressionMatch match = pattern.match(reference.trimmed());
    if (!match.hasMatch()) return false;
    if (stepIndex != nullptr) *stepIndex = match.captured(1).toInt();
    if (path != nullptr) *path = match.captured(2);
    return true;
}

/// 把 `a.b[0].c` 这种路径按 `.` 与 `[]` 拆成一段段：`{"a"}、{"b","0"}、{"c"}`。
QStringList tokensOf(const QString &path) {
    QStringList tokens;
    QString current;
    for (int i = 0; i < path.size(); ++i) {
        const QChar ch = path.at(i);
        if (ch == QLatin1Char('.')) {
            if (!current.isEmpty()) tokens.append(current);
            current.clear();
            continue;
        }
        if (ch == QLatin1Char('[')) {
            if (!current.isEmpty()) tokens.append(current);
            current.clear();
            continue;
        }
        if (ch == QLatin1Char(']')) continue;
        current.append(ch);
    }
    if (!current.isEmpty()) tokens.append(current);
    return tokens;
}

}  // namespace

namespace AgentPlanArguments {

int referencedStep(const QString &reference) {
    int index = -1;
    QString path;
    if (!splitReference(reference, &index, &path)) return -1;
    return index;
}

QJsonValue lookup(const QList<StepResult> &executed, const QString &reference) {
    int index = -1;
    QString path;
    if (!splitReference(reference, &index, &path)) return QJsonValue(QJsonValue::Undefined);
    // 引用一律写成 `result.<data 里的路径>`：`result` 之后就是那一步结果 data 里的字段。
    // `data` 那一段可写可不写（`result.data.workspaceId` 与 `result.workspaceId` 等价）。
    if (!path.startsWith(QStringLiteral("result"))) return QJsonValue(QJsonValue::Undefined);
    path = path.mid(int(qstrlen("result")));
    if (path.startsWith(QLatin1Char('.'))) path = path.mid(1);
    if (path.startsWith(QStringLiteral("data."))) path = path.mid(int(qstrlen("data.")));
    if (path == QStringLiteral("data")) return QJsonValue(QJsonValue::Undefined);
    if (path.isEmpty()) return QJsonValue(QJsonValue::Undefined);

    const StepResult *source = nullptr;
    for (const StepResult &result : executed) {
        if (result.index == index) {
            source = &result;
            break;
        }
    }
    if (source == nullptr) return QJsonValue(QJsonValue::Undefined);

    QJsonValue value(source->data);
    for (const QString &token : tokensOf(path)) {
        if (value.isObject()) {
            value = value.toObject().value(token);
        } else if (value.isArray()) {
            bool ok = false;
            const int position = token.toInt(&ok);
            if (!ok || position < 0 || position >= value.toArray().size()) {
                return QJsonValue(QJsonValue::Undefined);
            }
            value = value.toArray().at(position);
        } else {
            return QJsonValue(QJsonValue::Undefined);
        }
        if (value.isUndefined() || value.isNull()) return QJsonValue(QJsonValue::Undefined);
    }
    return value;
}

QJsonObject referencesOf(const QJsonObject &deferredArguments) {
    QJsonObject out;
    for (auto it = deferredArguments.begin(); it != deferredArguments.end(); ++it) {
        out.insert(it.key(), it.value().toObject().value(QStringLiteral("$from")).toString());
    }
    return out;
}

Resolved resolve(const QJsonObject &arguments, const QJsonObject &deferredArguments,
                 const QList<StepResult> &executed) {
    Resolved resolved;
    resolved.arguments = arguments;
    for (auto it = deferredArguments.begin(); it != deferredArguments.end(); ++it) {
        const QString reference = it.value().toObject().value(QStringLiteral("$from")).toString();
        if (reference.size() > kMaxReferenceLength) {
            resolved.failedField = it.key();
            resolved.failedReference = reference.left(kMaxReferenceLength);
            resolved.problem = QCoreApplication::translate(
                                   "AgentPlanArguments",
                                   "参数 %1 的引用过长，未执行这一步。")
                                   .arg(it.key());
            return resolved;
        }
        const QJsonValue value = lookup(executed, reference);
        if (value.isUndefined()) {
            resolved.failedField = it.key();
            resolved.failedReference = reference;
            const int index = referencedStep(reference);
            resolved.problem =
                index < 0
                    ? QCoreApplication::translate("AgentPlanArguments",
                                                  "参数 %1 的引用写法不对（%2），未执行这一步。")
                          .arg(it.key(), reference)
                    : QCoreApplication::translate(
                          "AgentPlanArguments",
                          "第 %1 步的结果里没有 %2（引用 %3），未执行这一步。"
                          "请先确认那一步成功并带出了该字段，或改用已存在的值。")
                          .arg(index + 1)
                          .arg(it.key(), reference);
            return resolved;
        }
        resolved.arguments.insert(it.key(), value);
    }
    resolved.ok = true;
    return resolved;
}

}  // namespace AgentPlanArguments
