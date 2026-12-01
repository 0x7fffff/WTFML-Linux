/**
 * @file AgentLoaderInstall.cpp
 * @brief 加载器安装的定向记录（见 .hpp）。
 */

#include "AgentLoaderInstall.hpp"

#include "AgentPaths.hpp"

#include "util/AppPaths.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSaveFile>
#include <QUuid>

namespace {

QString recordDir(const QString &id) {
    return AgentLoaderInstall::installsRoot() + QLatin1Char('/') + id;
}

QString manifestPath(const QString &id) {
    return recordDir(id) + QStringLiteral("/manifest.json");
}

bool writeFileAtomic(const QString &path, const QByteArray &bytes, QString *problem) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit()) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentLoaderInstall", "写入失败：%1")
                           .arg(file.errorString());
        }
        return false;
    }
    return true;
}

}  // namespace

namespace AgentLoaderInstall {

QString installsRoot() { return AgentPaths::transactionsDir() + QStringLiteral("/installs"); }

QJsonObject Record::toJson() const {
    return QJsonObject{{QStringLiteral("schema"), 1},
                       {QStringLiteral("id"), id},
                       {QStringLiteral("instanceId"), instanceId},
                       {QStringLiteral("loaderKind"), loaderKind},
                       {QStringLiteral("loaderVersion"), loaderVersion},
                       {QStringLiteral("minecraftVersion"), minecraftVersion},
                       {QStringLiteral("targetVersionId"), targetVersionId},
                       {QStringLiteral("stagingDir"), stagingDir},
                       {QStringLiteral("files"), files},
                       {QStringLiteral("state"), state},
                       {QStringLiteral("note"), note},
                       {QStringLiteral("createdAt"), createdAt.toString(Qt::ISODate)}};
}

Record Record::fromJson(const QJsonObject &object) {
    Record record;
    record.id = object.value(QStringLiteral("id")).toString();
    record.instanceId = object.value(QStringLiteral("instanceId")).toString();
    record.loaderKind = object.value(QStringLiteral("loaderKind")).toString();
    record.loaderVersion = object.value(QStringLiteral("loaderVersion")).toString();
    record.minecraftVersion = object.value(QStringLiteral("minecraftVersion")).toString();
    record.targetVersionId = object.value(QStringLiteral("targetVersionId")).toString();
    record.stagingDir = object.value(QStringLiteral("stagingDir")).toString();
    record.files = object.value(QStringLiteral("files")).toArray();
    record.state = object.value(QStringLiteral("state")).toString();
    record.note = object.value(QStringLiteral("note")).toString();
    record.createdAt =
        QDateTime::fromString(object.value(QStringLiteral("createdAt")).toString(), Qt::ISODate);
    return record;
}

bool prepare(const QString &instanceId, const QString &loaderKind, const QString &loaderVersion,
             const QString &minecraftVersion, const QString &targetVersionId,
             const QStringList &plannedFiles, Record *recordOut, QString *problem) {
    if (loaderKind.trimmed().isEmpty() || loaderVersion.trimmed().isEmpty() ||
        minecraftVersion.trimmed().isEmpty()) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentLoaderInstall",
                                                   "加载器种类、版本或 Minecraft 版本为空。");
        }
        return false;
    }
    Record record;
    record.id = QStringLiteral("install-") +
                QUuid::createUuid().toString(QUuid::WithoutBraces);
    record.instanceId = instanceId;
    record.loaderKind = loaderKind.trimmed().toLower();
    record.loaderVersion = loaderVersion.trimmed();
    record.minecraftVersion = minecraftVersion.trimmed();
    record.targetVersionId = targetVersionId;
    record.state = QStringLiteral("prepared");
    record.createdAt = QDateTime::currentDateTimeUtc();
    for (const QString &relative : plannedFiles) {
        if (relative.trimmed().isEmpty()) continue;
        // 相对路径只记形状，不记绝对路径：这份记录会被测试与报告读。
        record.files.append(QJsonObject{{QStringLiteral("path"), relative.trimmed()}});
    }
    if (!QDir().mkpath(recordDir(record.id))) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentLoaderInstall", "无法创建安装记录目录。");
        }
        return false;
    }
    const QByteArray manifest =
        QJsonDocument(record.toJson()).toJson(QJsonDocument::Indented);
    if (!writeFileAtomic(manifestPath(record.id), manifest, problem)) return false;
    // 回读核对：记录落稳之后才允许开始下载。
    QFile check(manifestPath(record.id));
    if (!check.open(QIODevice::ReadOnly) ||
        QJsonDocument::fromJson(check.readAll()).object().value(QStringLiteral("id")).toString() !=
            record.id) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentLoaderInstall",
                                                   "安装记录回读失败，已中止（未开始下载）。");
        }
        QDir(recordDir(record.id)).removeRecursively();
        return false;
    }
    if (recordOut != nullptr) *recordOut = record;
    return true;
}

Record load(const QString &recordId) {
    if (recordId.isEmpty()) return {};
    QFile file(manifestPath(recordId));
    if (!file.open(QIODevice::ReadOnly)) return {};
    return Record::fromJson(QJsonDocument::fromJson(file.readAll()).object());
}

bool writeRecord(const Record &record, QString *problem) {
    return writeFileAtomic(manifestPath(record.id),
                           QJsonDocument(record.toJson()).toJson(QJsonDocument::Indented), problem);
}

bool setStaging(const QString &recordId, const QString &stagingDir, QString *problem) {
    Record record = load(recordId);
    if (record.id.isEmpty()) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentLoaderInstall", "找不到这条安装记录。");
        }
        return false;
    }
    record.stagingDir = stagingDir;
    record.state = QStringLiteral("installing");
    return writeRecord(record, problem);
}

bool setState(const QString &recordId, const QString &state, const QString &note,
              QString *problem) {
    Record record = load(recordId);
    if (record.id.isEmpty()) {
        if (problem != nullptr) {
            *problem = QCoreApplication::translate("AgentLoaderInstall", "找不到这条安装记录。");
        }
        return false;
    }
    record.state = state;
    record.note = note.left(500);
    return writeRecord(record, problem);
}

bool verifyInstalled(const Record &record, QString *problem) {
    const auto fail = [problem](const QString &message) {
        if (problem != nullptr) *problem = message;
        return false;
    };
    const QString id = record.targetVersionId;
    if (id.isEmpty()) {
        return fail(QCoreApplication::translate("AgentLoaderInstall",
                                                "缺少已安装版本的 ID，无法核对。"));
    }
    const QString dir = AppPaths::versionDir(id);
    if (!QFileInfo(dir).isDir()) return fail(QCoreApplication::translate(
                                         "AgentLoaderInstall", "版本目录不存在：%1").arg(id));
    const QString jsonPath = AppPaths::versionJsonPath(id);
    QFile file(jsonPath);
    if (!file.open(QIODevice::ReadOnly)) {
        return fail(QCoreApplication::translate("AgentLoaderInstall",
                                                "版本 json 不存在：%1").arg(id));
    }
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
    if (error.error != QJsonParseError::NoError || !document.isObject()) {
        return fail(QCoreApplication::translate("AgentLoaderInstall",
                                                "版本 json 无法解析：%1").arg(id));
    }
    const QJsonObject object = document.object();
    const QString jsonId = object.value(QStringLiteral("id")).toString();
    if (!jsonId.isEmpty() && jsonId != id) {
        return fail(QCoreApplication::translate("AgentLoaderInstall",
                                                "版本 JSON 中的 ID（%1）与目录名（%2）不一致。")
                        .arg(jsonId, id));
    }
    if (object.value(QStringLiteral("inheritsFrom")).toString().isEmpty()) {
        return fail(QCoreApplication::translate("AgentLoaderInstall",
                                                "版本 JSON 缺少 inheritsFrom，安装未完成。"));
    }
    // 库文件：json 里声明了 `path` 的，落地目录里必须有一份。缺哪个就点名，
    // 让下一次定向恢复知道该补什么。
    const QJsonArray libraries = object.value(QStringLiteral("libraries")).toArray();
    QStringList missing;
    for (const QJsonValue &value : libraries) {
        const QJsonObject library = value.toObject();
        const QString relative = library.value(QStringLiteral("path")).toString();
        if (relative.isEmpty()) continue;
        if (!QFileInfo::exists(AppPaths::libraryDir() + QLatin1Char('/') + relative)) {
            missing.append(relative);
            if (missing.size() >= 8) break;
        }
    }
    if (!missing.isEmpty()) {
        return fail(QCoreApplication::translate("AgentLoaderInstall",
                                                "缺少 %1 个库文件：%2")
                        .arg(missing.size())
                        .arg(missing.join(QStringLiteral(", "))));
    }
    return true;
}

Record latestForTarget(const QString &targetVersionId) {
    QDir root(installsRoot());
    if (!root.exists() || targetVersionId.isEmpty()) return {};
    const QFileInfoList dirs = root.entryInfoList({QStringLiteral("install-*")},
                                                  QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
    for (const QFileInfo &dir : dirs) {
        const Record record = load(dir.fileName());
        if (record.targetVersionId != targetVersionId) continue;
        if (record.state == QLatin1String("prepared") ||
            record.state == QLatin1String("installing") ||
            record.state == QLatin1String("failed")) {
            return record;
        }
    }
    return {};
}

QJsonObject info(const QString &recordId) {
    const Record record = load(recordId);
    if (record.id.isEmpty()) return {};
    return QJsonObject{{QStringLiteral("recordId"), record.id},
                       {QStringLiteral("loaderKind"), record.loaderKind},
                       {QStringLiteral("loaderVersion"), record.loaderVersion},
                       {QStringLiteral("minecraftVersion"), record.minecraftVersion},
                       {QStringLiteral("targetVersionId"), record.targetVersionId},
                       {QStringLiteral("state"), record.state},
                       {QStringLiteral("fileCount"), int(record.files.size())}};
}

}  // namespace AgentLoaderInstall
