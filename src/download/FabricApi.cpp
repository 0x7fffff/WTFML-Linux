#include "FabricApi.hpp"

#include "util/ZipUtil.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>

namespace FabricApi {

QString requestKey(const QString &gameVersion) {
    return QStringLiteral("install-fabric-api|") +
           ResourceCatalog::versionsRequestKey(modrinthProjectId(), gameVersion,
                                               QStringLiteral("fabric"),
                                               ResourceCatalog::Source::Modrinth);
}

int defaultVersionIndex(const QList<ResourceCatalog::VersionEntry> &versions) {
    for (int i = 0; i < versions.size(); ++i) {
        if (versions.at(i).versionType == QStringLiteral("release")) return i;
    }
    return versions.isEmpty() ? -1 : 0;
}

QString displayVersion(const QString &versionNumber) {
    const int plus = versionNumber.indexOf(QLatin1Char('+'));
    return plus < 0 ? versionNumber : versionNumber.left(plus);
}

bool toInstanceFile(const ResourceCatalog::VersionEntry &version, const QString &versionDir,
                    VersionManager::ResourceFile *out, QString *problem) {
    const ResourceCatalog::FileEntry *file = version.primaryFile();
    QString why;
    if (file == nullptr) {
        why = QCoreApplication::translate("FabricApi", "该版本没有可下载的文件。");
    } else {
        VersionManager::ResourceFile candidate;
        candidate.url = file->url;
        candidate.filename = file->filename;
        candidate.sha1 = file->sha1;
        candidate.size = file->size;
        candidate.dir = QDir::cleanPath(versionDir + QStringLiteral("/mods"));
        candidate.title = title();
        why = VersionManager::instanceFileProblem(candidate);
        if (why.isEmpty()) {
            if (out != nullptr) *out = candidate;
            return true;
        }
    }
    if (problem != nullptr) *problem = why;
    return false;
}

bool installedIn(const QString &modsDir) {
    const QFileInfoList entries =
        QDir(modsDir).entryInfoList({QStringLiteral("*.jar"), QStringLiteral("*.jar.disabled")},
                                    QDir::Files | QDir::Hidden);
    QStringList jars;
    for (const QFileInfo &entry : entries) jars.append(entry.absoluteFilePath());
    if (jars.isEmpty()) return false;
    const QString entryName = QStringLiteral("fabric.mod.json");
    const auto metadata = ZipUtil::readMetadataBatch(jars, {entryName});
    for (const auto &record : metadata) {
        const QJsonObject json = QJsonDocument::fromJson(record.entries.value(entryName)).object();
        if (json.value(QStringLiteral("id")).toString() == QStringLiteral("fabric-api")) return true;
    }
    return false;
}

}  // namespace FabricApi
