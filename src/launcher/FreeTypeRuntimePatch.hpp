/**
 * @file FreeTypeRuntimePatch.hpp
 * @brief 启动时使用 Mojang 发布的 Windows x64 FreeType 修复库。
 */
#pragma once

#include "LibraryRules.hpp"

namespace FreeTypeRuntimePatch {

inline QJsonObject apply(QJsonObject manifest, const QString &platform, const QString &arch) {
    if (platform != QLatin1String("windows") || arch != QLatin1String("x86_64")) return manifest;

    // 来自 Mojang 的 26.2 和 26.3 版本清单。每个绑定与其原生库使用同一发布版本。
    struct Replacement {
        const char *oldVersion;
        const char *fixedVersion;
        const char *classifier;
        const char *sha1;
        int size;
    };
    static constexpr Replacement replacements[] = {
        {"3.4.1", "3.4.1-mojang-2.15.0.3", "", "adc701da456af7e4efd08385e55428ce986739e8", 465189},
        {"3.4.1", "3.4.1-mojang-2.15.0.3", ":natives-windows", "c9d78fd1df6e7ff7eff4db0126786755a6a19cd9", 1190827},
        {"3.4.3", "3.4.3-mojang-2.15.0", "", "134bc57b83e78a7f954a0f078093e319739d42ea", 469281},
        {"3.4.3", "3.4.3-mojang-2.15.0", ":natives-windows", "f85d0f5acaa594f9e93d657f8feff85d6a427b6a", 1190826},
    };
    const QString nameKey = QStringLiteral("name");
    const QString librariesKey = QStringLiteral("libraries");
    const QString prefix = QStringLiteral("org.lwjgl:lwjgl-freetype:");
    const QJsonArray libraries = manifest.value(librariesKey).toArray();
    QJsonArray patched;
    QSet<QString> selected;
    for (const auto &entry : libraries) {
        QJsonObject library = entry.toObject();
        const QString coordinate = library.value(nameKey).toString();
        if (!coordinate.startsWith(prefix) || !LibraryRules::libraryAllowed(library)) {
            patched.append(entry);
            continue;
        }
        QString target;
        for (const auto &replacement : replacements) {
            const QString fixed = QString::fromLatin1(replacement.fixedVersion);
            const QString classifier = QString::fromLatin1(replacement.classifier);
            const QString candidate = prefix + fixed + classifier;
            if (coordinate != prefix + QLatin1String(replacement.oldVersion) + classifier && coordinate != candidate)
                continue;
            target = candidate;
            const QString path = QStringLiteral("org/lwjgl/lwjgl-freetype/%1/lwjgl-freetype-%1%2.jar")
                .arg(fixed, classifier.isEmpty() ? QString() : QStringLiteral("-natives-windows"));
            library.insert(nameKey, target);
            library.remove(QStringLiteral("natives"));
            library.insert(QStringLiteral("downloads"), QJsonObject{{QStringLiteral("artifact"), QJsonObject{
                {QStringLiteral("path"), path},
                {QStringLiteral("url"), QStringLiteral("https://libraries.minecraft.net/") + path},
                {QStringLiteral("sha1"), QString::fromLatin1(replacement.sha1)},
                {QStringLiteral("size"), replacement.size},
            }}});
            break;
        }
        if (target.isEmpty()) {
            patched.append(entry);
        } else if (!selected.contains(target)) {
            selected.insert(target);
            patched.append(library);
        }
    }
    if (patched != libraries) manifest.insert(librariesKey, patched);
    return manifest;
}

} // namespace FreeTypeRuntimePatch
