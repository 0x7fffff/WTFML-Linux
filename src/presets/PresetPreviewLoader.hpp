#pragma once

#include "PresetApply.hpp"
#include "PresetStore.hpp"
#include "util/LatestReadLoader.hpp"
#include <QCoreApplication>
#include <optional>

namespace Presets {
struct PreviewRequest {
    QString root;
    QString presetId;
    QString instanceId;
    QString instanceRoot;
    bool supportsDataPacks = true;
    bool gameRunning = false;
    std::optional<QStringList> sectionIds;
    bool includeMods = true;
    std::optional<QSet<QString>> keyBindingAllowlist;
    bool operator==(const PreviewRequest &) const = default;
};

inline void restrictPresetApplication(PresetManifest &manifest, const QStringList &sectionIds, bool includeMods,
                                      const std::optional<QSet<QString>> &keyBindingAllowlist) {
    manifest.sections.removeIf([&sectionIds](const PresetSection &section) {
        return section.mode != ApplyMode::Skip && !sectionIds.contains(section.id);
    });
    if (!includeMods) manifest.modReferences.clear();
    if (!keyBindingAllowlist) return;
    // 继续执行按过滤后的内容核对报告，勾选变化时不能复用另一种范围的报告。
    for (auto it = manifest.sections.begin(); it != manifest.sections.end();) {
        if (it->kind != SectionKind::VanillaKeys || it->mode == ApplyMode::Skip || it->items.isEmpty()) {
            ++it;
            continue;
        }
        for (qsizetype i = it->items.size(); i-- > 0;) {
            const auto key = it->items.at(i).toObject().value("key").toString();
            if (key.startsWith(QLatin1String("key_")) && !keyBindingAllowlist->contains(key))
                it->items.removeAt(i);
        }
        if (it->items.isEmpty()) it = manifest.sections.erase(it);
        else ++it;
    }
}

struct PreviewSnapshot {
    PreviewRequest request;
    PresetManifest manifest;
    ApplyPlan plan;
    QString problem;
    bool ok = false;
};

inline PreviewSnapshot preparePreview(const PreviewRequest &request) {
    PreviewSnapshot result;
    result.request = request;
    bool ok = false;
    QString reason;
    result.manifest = loadManifest(request.root, request.presetId, &ok, &reason);
    if (!ok) {
        result.problem = QCoreApplication::translate("PresetPreviewLoader", "此预设无法读取：%1").arg(reason);
        return result;
    }
    if (request.sectionIds)
        restrictPresetApplication(result.manifest, *request.sectionIds, request.includeMods, request.keyBindingAllowlist);
    auto target = readTargetSnapshot(request.instanceRoot, &result.problem);
    if (!result.problem.isEmpty()) return result;
    target.supportsDataPacks = request.supportsDataPacks;
    PlanRequest plan;
    plan.presetFilesRoot = filesDir(request.root, request.presetId);
    plan.sections = result.manifest.sections;
    plan.target = std::move(target);
    plan.gameRunning = request.gameRunning;
    plan.keyBindingAllowlist = request.keyBindingAllowlist;
    result.plan = planPresetApplication(plan);
    result.ok = true;
    return result;
}

class PreviewLoader final : public LatestReadLoader<PreviewRequest, PreviewSnapshot> {
    using Base = LatestReadLoader<PreviewRequest, PreviewSnapshot>;
public:
    explicit PreviewLoader(QObject *parent, Reader reader = {})
        : Base(parent, [reader = reader ? std::move(reader) : Reader(preparePreview)](const PreviewRequest &request) {
            auto result = reader(request);
            result.request = request;
            return result;
        }) {}
};
} // namespace Presets
