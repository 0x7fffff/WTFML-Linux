/**
 * @file AgentControllerModel.cpp
 * @brief `AgentController` 的模型配置、API 状态与设置页（见 .hpp）。
 *
 * 密钥只走 `AgentSecretStore`，配置只走 `AgentSettings`；设置页保存前先校验接口地址、
 * 枚举字段与密钥后端，失败时不覆盖旧配置。
 */

#include "AgentController.hpp"

#include "agent/AgentPlayToolEngine.hpp"

#include "AgentControllerInternals.hpp"

#include "AgentPage.hpp"

#include "AgentSettingsPage.hpp"
#include "AgentViewTypes.hpp"
#include "InlineMessage.hpp"
#include "OverlayHost.hpp"

#include "agent/AgentAttachmentPolicy.hpp"
#include "agent/AgentProviderAdapters.hpp"
#include "agent/AgentSecretStore.hpp"

#include <QCoreApplication>
#include <QTimer>
#include <QUrl>
#include <QUuid>

using namespace AgentControllerInternals;

namespace {

/// 设置页的草稿与已保存的配置是不是同一个接口地址（已存的密钥只属于这个地址）。
bool sameEndpoint(const QString &left, const QString &right) {
    return left.trimmed().compare(right.trimmed(), Qt::CaseInsensitive) == 0;
}

}  // namespace

QString AgentController::imageCapabilityKey(const QString &baseUrl, const QString &model,
                                           const QString &authMode) const {
    return baseUrl.trimmed() + QLatin1Char('\n') + model.trimmed() + QLatin1Char('\n') + authMode;
}

std::optional<bool> AgentController::knownImageSupport(const QString &baseUrl, const QString &model,
                                                      const QString &authMode) const {
    const auto cached = m_imageCapabilities.constFind(imageCapabilityKey(baseUrl, model, authMode));
    if (cached != m_imageCapabilities.constEnd() && cached->supports.has_value()) {
        return cached->supports;
    }
    const auto listed = m_listedImageSupport.constFind(baseUrl.trimmed());
    if (listed != m_listedImageSupport.constEnd()) {
        const auto declared = listed->constFind(model);
        if (declared != listed->constEnd()) return *declared;  // 没声明就是 nullopt，去实测
    }
    return std::nullopt;
}

void AgentController::rememberImageSupport(const QString &key, std::optional<bool> supports,
                                          const QString &source) {
    ImageCapability capability;
    capability.supports = supports;
    capability.source = source;
    m_imageCapabilities.insert(key, capability);
}

QString AgentController::imageSupportNote(const QString &imageInput, const QString &providerId,
                                          const QString &baseUrl, const QString &model,
                                          const QString &authMode) const {
    if (imageInput != QLatin1String("auto")) {
        return QCoreApplication::translate("AgentController", "按你的设置处理");
    }
    const auto cached = m_imageCapabilities.constFind(imageCapabilityKey(baseUrl, model, authMode));
    if (cached != m_imageCapabilities.constEnd() && cached->supports.has_value()) {
        return cached->supports.value()
                   ? QCoreApplication::translate("AgentController", "已向接口实测：该模型接受图片输入")
                   : QCoreApplication::translate("AgentController", "已向接口实测：该模型不接受图片输入");
    }
    const auto listed = m_listedImageSupport.constFind(baseUrl.trimmed());
    if (listed != m_listedImageSupport.constEnd()) {
        const auto declared = listed->constFind(model);
        if (declared != listed->constEnd() && declared->has_value()) {
            return declared->value()
                       ? QCoreApplication::translate("AgentController", "接口的模型列表声明该模型接受图片输入")
                       : QCoreApplication::translate("AgentController", "接口的模型列表声明该模型不接受图片输入");
        }
    }
    AgentCatalogModel entry = AgentProviderCatalog::findModel(providerId, model);
    if (entry.id.isEmpty()) entry = AgentProviderCatalog::findModelAnywhere(model);
    if (!entry.id.isEmpty() && entry.supportsImages) {
        return QCoreApplication::translate("AgentController",
                                           "内置清单标注支持图片输入；发送图片前仍会向接口实测一次");
    }
    return QCoreApplication::translate("AgentController", "尚未确认；发送图片前会先向接口实测一次");
}

void AgentController::requestImageProbe(
    const QString &baseUrl, const QString &model, const QString &authMode, const QString &apiKey,
    int timeoutSec, std::function<void(bool ok, bool supported, const QString &summary)> done) {
    const QString requestId =
        QStringLiteral("image-probe-") + QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString key = imageCapabilityKey(baseUrl, model, authMode);
    if (m_imageProbeWatchdog == nullptr) {
        m_imageProbeWatchdog = new QTimer(this);
        m_imageProbeWatchdog->setSingleShot(true);
        connect(m_imageProbeWatchdog, &QTimer::timeout, this, [this] {
            auto pending = std::exchange(m_imageProbeDone, nullptr);
            if (!pending) return;
            pending(false, false,
                    QCoreApplication::translate("AgentController", "接口没有回应这次实测。"));
        });
    }
    m_imageProbeDone = std::move(done);
    m_imageProbeWatchdog->start(qBound(5, timeoutSec, 60) * 1000 + 5000);
    disconnect(m_imageProbeConnection);
    m_imageProbeConnection = connect(
        m_client, &AgentModelClient::imageSupportProbed, this,
        [this, requestId, key](const QString &id, bool ok, bool supported, const QString &summary) {
            if (id != requestId) return;
            disconnect(m_imageProbeConnection);
            if (m_imageProbeWatchdog != nullptr) m_imageProbeWatchdog->stop();
            auto pending = std::exchange(m_imageProbeDone, nullptr);
            if (ok) rememberImageSupport(key, supported, QStringLiteral("probe"));
            if (pending) pending(ok, supported, summary);
        });
    Agent::ModelRequest request;
    request.requestId = requestId;
    request.baseUrl = baseUrl;
    request.model = model;
    request.apiKey = apiKey;
    request.authMode = authMode;
    request.timeoutSec = qBound(5, timeoutSec, 60);
    m_client->probeImageSupport(request);
}

void AgentController::onSettingsImageProbeRequested() {
    AgentSettingsPage *page = m_settingsPage;
    if (page == nullptr || m_imageProbePending) return;
    const AgentView::ProviderDraft draft = page->profile();
    if (draft.baseUrl.trimmed().isEmpty() || draft.model.trimmed().isEmpty()) return;
    const auto refreshNote = [this, page, draft] {
        page->setImageSupportNote(imageSupportNote(draft.imageInput, draft.providerId, draft.baseUrl,
                                                  draft.model, draft.authMode));
    };
    // 已经有结论（实测过 / 列表里声明了）就只刷新说明，不重复发请求。
    if (knownImageSupport(draft.baseUrl, draft.model, draft.authMode).has_value()) {
        refreshNote();
        return;
    }
    QString key = page->apiKey();
    if (key.isEmpty() && !page->clearKeyRequested() && sameEndpoint(draft.baseUrl, m_profile.baseUrl)) {
        key = AgentSecretStore::read(m_profile.id.isEmpty() ? QStringLiteral("default") : m_profile.id)
                  .secret;
    }
    // 没密钥测不了：云端会直接 401。保持「发送前实测」那句说明，别每换一个模型就去撞一次。
    if (key.isEmpty() && draft.authMode != QLatin1String("none") &&
        !AgentProviderCatalog::isLocalBaseUrl(draft.baseUrl)) {
        refreshNote();
        return;
    }
    const QPointer<AgentSettingsPage> guard(page);
    requestImageProbe(draft.baseUrl, draft.model, draft.authMode, key, qMin(draft.timeoutSec, 30),
                      [this, guard, refreshNote](bool ok, bool supported, const QString &summary) {
                          Q_UNUSED(ok);
                          Q_UNUSED(supported);
                          Q_UNUSED(summary);
                          if (guard.isNull()) return;
                          refreshNote();
                      });
}

void AgentController::wireClientSignals() {
    if (m_client == nullptr) return;
    connect(m_client, &AgentModelClient::imageInputRejected, this,
            [this](const QString &profileId, const QString &model) {
                Q_UNUSED(profileId);
                if (model.trimmed().isEmpty()) return;
                // 带着图片真发了一次被拒：这就是最准的结论，记下来，下次发送前先拦。
                rememberImageSupport(imageCapabilityKey(m_profile.baseUrl, model, m_profile.authMode),
                                     false, QStringLiteral("rejected"));
                if (m_page != nullptr) {
                    m_page->showNotice(QCoreApplication::translate(
                        "AgentController", "当前模型不接受图片输入；之后的图片会先拦下，不再重发。"));
                }
            });
}

namespace {

AgentView::ProviderDraft viewProfile(const AgentProviderProfile &profile) {
    AgentView::ProviderDraft draft;
    draft.id = profile.id;
    draft.name = profile.name;
    draft.baseUrl = profile.baseUrl;
    draft.model = profile.model;
    draft.contextWindow = profile.contextWindow;
    draft.maxOutput = profile.maxOutput;
    draft.modelLimitsManual = profile.modelLimitsManual;
    draft.modelLimitsFromInterface = profile.modelLimitsFromInterface;
    draft.temperature = profile.temperature;
    draft.timeoutSec = profile.timeoutSec;
    draft.providerId = profile.providerId;
    draft.reasoningEffort = profile.reasoningEffort;
    draft.authMode = profile.authMode;
    draft.stream = profile.stream;
    draft.maxTokensField = profile.maxTokensField;
    draft.systemRole = profile.systemRole;
    draft.reasoningEcho = profile.reasoningEcho;
    draft.sendTemperature = profile.sendTemperature;
    draft.sendToolChoice = profile.sendToolChoice;
    draft.imageInput = profile.imageInput;
    return draft;
}

AgentProviderProfile coreProfile(const AgentView::ProviderDraft &draft) {
    AgentProviderProfile profile;
    profile.id = draft.id;
    profile.name = draft.name;
    profile.baseUrl = draft.baseUrl;
    profile.model = draft.model;
    profile.contextWindow = draft.contextWindow;
    profile.maxOutput = draft.maxOutput;
    profile.modelLimitsManual = draft.modelLimitsManual;
    profile.modelLimitsFromInterface = draft.modelLimitsFromInterface;
    profile.temperature = draft.temperature;
    profile.timeoutSec = draft.timeoutSec;
    profile.providerId = draft.providerId;
    profile.reasoningEffort = draft.reasoningEffort;
    profile.authMode = draft.authMode;
    profile.stream = draft.stream;
    profile.maxTokensField = draft.maxTokensField;
    profile.systemRole = draft.systemRole;
    profile.reasoningEcho = draft.reasoningEcho;
    profile.sendTemperature = draft.sendTemperature;
    profile.sendToolChoice = draft.sendToolChoice;
    profile.imageInput = draft.imageInput.isEmpty() ? QStringLiteral("auto") : draft.imageInput;
    // 本机与局域网 / 云端不再由用户设：按接口地址的主机推断后写进配置，旧配置不用迁移。
    bool localOrLan = false;
    AgentProviderAdapters::validateBaseUrl(profile.baseUrl, &localOrLan);
    profile.deployment = localOrLan ? QStringLiteral("local") : QStringLiteral("cloud");
    profile.localHttpAllowed = localOrLan;
    return profile;
}

}  // namespace

QString AgentController::currentApiKey() const {
    if (!m_testApiKey.isEmpty()) return m_testApiKey;
    if (m_profile.id.isEmpty()) return {};
    return AgentSecretStore::read(m_profile.id).secret;
}

void AgentController::refreshApiState() {
    QString status;
    if (!m_profile.isValid()) {
        m_configured = false;
        status = QCoreApplication::translate("AgentController", "API 未配置");
    } else {
        QString problem;
        const bool valid = AgentProviderAdapters::validateProfile(m_profile, &problem);
        const QString key = currentApiKey();
        const bool keyOk = !key.isEmpty() || m_profile.authMode == QLatin1String("none");
        m_configured = valid && keyOk;
        if (!valid) {
            status = QCoreApplication::translate("AgentController", "配置无效：%1").arg(problem);
        } else if (!keyOk) {
            status = QCoreApplication::translate("AgentController", "API 未配置（缺少 API Key）");
        } else if (m_profile.authMode == QLatin1String("none")) {
            status = QCoreApplication::translate("AgentController", "本地服务（无认证）");
        } else {
            status = QCoreApplication::translate("AgentController", "API 已配置");
        }
    }
    if (m_page != nullptr) {
        m_page->setConfigured(m_configured, status);
        const QString modelLabel =
            m_profile.isValid() ? QStringLiteral("%1 · %2").arg(m_profile.name, m_profile.model)
                                : QCoreApplication::translate("AgentController", "未配置模型");
        m_page->setModelLabel(modelLabel);
    }
    emit configuredChanged(m_configured);
}

QString AgentController::configurationProblem() const {
    QString problem;
    if (!AgentProviderAdapters::validateProfile(m_profile, &problem)) {
        return problem;
    }
    if (currentApiKey().isEmpty() && m_profile.authMode != QLatin1String("none")) {
        return QCoreApplication::translate("AgentController", "无可用的 API Key，请先在设置中配置。");
    }
    return {};
}

void AgentController::openSettings() {
    if (m_overlay == nullptr || m_page == nullptr) return;
    // 覆盖层被别的页占着（典型：在别的选项卡上开了页再切过来，那页收着、仍占着这一位）时 showPage() 直接返回
    // false，按钮就「点了没反应」。用户亲手点的入口按全窗规矩（MainWindow::runWhenOverlayFree）：静默收掉占着的
    // 那一层、排到下一轮再开；这一层只认自己的 overlay，不依赖 MainWindow，所以在这里做同一件事。
    if (m_overlay->isOpen()) {
        if (!m_settingsOpenQueued && m_overlay->evict()) {
            m_settingsOpenQueued = true;
            QTimer::singleShot(0, this, [this] {
                m_settingsOpenQueued = false;
                openSettings();
            });
        }
        return;
    }
    if (m_settingsPage != nullptr) {
        // 已经开着/收着：把值重摆一遍再让它露头。
        m_settingsPage->setProfile(viewProfile(m_profile), AgentSecretStore::hasSecret(m_profile.id),
                                   AgentSecretStore::read(m_profile.id).backend ==
                                           AgentSecretStore::Backend::DpapiFallback
                                       ? QStringLiteral("dpapi-fallback")
                                       : QStringLiteral("credential-manager"));
        m_settingsPage->setStrictEgress(AgentSettings::strictEgress());
        m_settingsPage->setImageSupportNote(imageSupportNote(
            m_profile.imageInput, m_profile.providerId, m_profile.baseUrl, m_profile.model,
            m_profile.authMode));
        m_overlay->showPage(m_settingsPage, QCoreApplication::translate("AgentController", "API 与模型设置"));
        return;
    }
    auto *page = new AgentSettingsPage(nullptr);
    m_settingsPage = page;
    const AgentSecretStore::ReadResult secret = AgentSecretStore::read(m_profile.id);
    page->setProfile(viewProfile(m_profile), secret.ok,
                     secret.backend == AgentSecretStore::Backend::DpapiFallback
                         ? QStringLiteral("dpapi-fallback")
                         : QStringLiteral("credential-manager"));
    page->setStrictEgress(AgentSettings::strictEgress());
    page->setImageSupportNote(imageSupportNote(m_profile.imageInput, m_profile.providerId,
                                               m_profile.baseUrl, m_profile.model,
                                               m_profile.authMode));
    page->setWebSearchEndpoint(AgentSettings::webSearchEndpoint());
    page->setDiagnoseCommands(AgentSettings::diagnoseCommandsEnabled());
    page->setRepairCases(AgentSettings::repairCasesEnabled());
    connect(page, &AgentSettingsPage::saveRequested, this, &AgentController::onSettingsSave);
    connect(page, &AgentSettingsPage::testRequested, this, &AgentController::onSettingsTest);
    // #456：这条原先漏接，「拉取模型列表」点了什么都不发生；MwAgentCheck 有用例守着。
    connect(page, &AgentSettingsPage::modelsRequested, this, &AgentController::onSettingsModelsRequested);
    // #389：选中的模型换了就去接口实测收不收图片，结果写回「图片输入」下面那行说明。
    connect(page, &AgentSettingsPage::imageProbeRequested, this,
            &AgentController::onSettingsImageProbeRequested);
    connect(page, &AgentSettingsPage::mcpSettingsRequested, this,
            &AgentController::openMcpSettings);
    connect(page, &AgentSettingsPage::deleteProfileRequested, this,
            &AgentController::onSettingsDeleteProfile);
    connect(page, &AgentSettingsPage::clearKeyRequestedSignal, this, [page] {
        page->setStatus(QCoreApplication::translate("AgentController", "保存后清除；不会再回显旧 Key。"));
    });
    if (!m_overlay->showPage(page, QCoreApplication::translate("AgentController", "API 与模型设置"))) {
        page->deleteLater();
        m_settingsPage = nullptr;
    }
}

void AgentController::onSettingsSave() {
    AgentSettingsPage *page = m_settingsPage;
    if (page == nullptr) return;
    AgentProviderProfile profile = coreProfile(page->profile());
    profile.id = m_profile.id.isEmpty() ? QStringLiteral("default") : m_profile.id;
    // #389：外发确认记录不属于设置页里的字段；地址没变就沿用原来那一份。
    profile.imageEgressAcknowledged = m_profile.imageEgressAcknowledged;
    QString problem;
    if (!AgentProviderAdapters::validateProfile(profile, &problem) ||
        !profile.validateEnumFields(&problem)) {
        page->setStatus(problem, true);
        return;
    }

    const QString newKey = page->apiKey();
    if (!newKey.isEmpty()) {
        AgentSecretStore::Backend backend = AgentSecretStore::Backend::Unavailable;
        QString keyProblem;
        if (!AgentSecretStore::write(profile.id, newKey, &backend, &keyProblem)) {
            // 两条路都失败：保留旧 key，也不保存这次改动，避免出现“配置变了但 key 没变”的错觉。
            page->setStatus(keyProblem, true);
            return;
        }
        profile.storageBackend = AgentSecretStore::backendKey(backend);
        m_testApiKey.clear();
    } else if (page->clearKeyRequested()) {
        QString keyProblem;
        if (!AgentSecretStore::clear(profile.id, &keyProblem)) {
            page->setStatus(keyProblem, true);
            return;
        }
        m_testApiKey.clear();
    }

    if (!AgentSettings::saveProfile(profile, &problem)) {
        page->setStatus(problem, true);
        return;
    }
    AgentSettings::setActiveProfileId(profile.id);
    AgentSettings::setStrictEgress(page->strictEgress());
    // Stage 3：SearXNG 地址必须是 http/https；诊断命令开关原样保存（默认关闭）。
    const QString endpoint = page->webSearchEndpoint();
    if (!endpoint.isEmpty()) {
        const QUrl url(endpoint);
        if (!url.isValid() || (url.scheme() != QStringLiteral("http") &&
                               url.scheme() != QStringLiteral("https"))) {
            page->setStatus(QCoreApplication::translate("AgentController", "SearXNG 地址须为 http/https。"), true);
            return;
        }
    }
    AgentSettings::setWebSearchEndpoint(endpoint);
    AgentSettings::setDiagnoseCommandsEnabled(page->diagnoseCommands());
    AgentSettings::setRepairCasesEnabled(page->repairCases());
    if (m_toolEngine != nullptr) m_toolEngine->setStrictEgress(page->strictEgress());
    if (m_launcherTools != nullptr) m_launcherTools->setStrictEgress(page->strictEgress());
    if (m_compositeEngine != nullptr) m_compositeEngine->setStrictEgress(page->strictEgress());
    if (m_playTools != nullptr) m_playTools->setStrictEgress(page->strictEgress());
    // 设置页改了严格外发：页面提示与挂起的那张审批卡都要跟着重算。
    refreshPermissionModeUi();
    resolvePendingApprovalIfAllowed(QStringLiteral("strict-egress"));
    m_profile = profile;
    refreshApiState();
    refreshSessions();
    page->setStatus(QCoreApplication::translate("AgentController", "已保存。"), false);
    page->accept();
}

void AgentController::onSettingsTest() {
    AgentSettingsPage *page = m_settingsPage;
    if (page == nullptr) return;
    AgentProviderProfile profile = coreProfile(page->profile());
    profile.id = m_profile.id.isEmpty() ? QStringLiteral("default") : m_profile.id;
    QString problem;
    if (!AgentProviderAdapters::validateProfile(profile, &problem)) {
        page->setTestResult(problem, false);
        return;
    }
    QString key = page->apiKey();
    if (key.isEmpty()) {
        key = AgentSecretStore::read(profile.id).secret;
    }
    if (key.isEmpty() && profile.authMode != QLatin1String("none")) {
        page->setTestResult(QCoreApplication::translate("AgentController", "无可用的 API Key；"
                                                                           "请填写或保存后再测试。"), false);
        return;
    }
    const QString requestId = QStringLiteral("test-") +
                              QUuid::createUuid().toString(QUuid::WithoutBraces);
    page->setTestResult(QCoreApplication::translate("AgentController", "正在测试连接…"), true);
    connect(m_client, &AgentModelClient::connectionTested, page,
            [page, requestId](const QString &id, bool ok, int status, const QString &summary) {
                if (id != requestId) return;
                Q_UNUSED(status);
                page->setTestResult(summary, ok);
            },
            Qt::SingleShotConnection);
    Agent::ModelRequest request;
    request.requestId = requestId;
    request.baseUrl = profile.baseUrl;
    request.model = profile.model;
    request.apiKey = key;
    request.authMode = profile.authMode;
    request.timeoutSec = profile.timeoutSec;
    m_client->testConnection(request);
}

void AgentController::onSettingsModelsRequested() {
    AgentSettingsPage *page = m_settingsPage;
    if (page == nullptr) return;
    const AgentView::ProviderDraft draft = page->profile();
    if (draft.baseUrl.trimmed().isEmpty()) {
        page->setModelsNote(QCoreApplication::translate("AgentController", "请先填写接口地址。"), true);
        return;
    }
    // 没填密钥时看已存的那把能不能用：它只属于**已保存的那个接口地址**。
    // 换了厂商 / 改了地址还拿旧密钥去拉，只会换来一个 401 和一份「看起来不全」的内置清单，
    // 所以这种情况直接说清楚要哪一家的密钥。本机网关与「不认证」不受影响，照拉不误。
    QString key = page->apiKey();
    if (key.isEmpty() && !page->clearKeyRequested()) {
        if (sameEndpoint(draft.baseUrl, m_profile.baseUrl)) {
            key = AgentSecretStore::read(m_profile.id.isEmpty() ? QStringLiteral("default")
                                                                : m_profile.id)
                      .secret;
        } else if (draft.authMode != QLatin1String("none") &&
                   !AgentProviderCatalog::isLocalBaseUrl(draft.baseUrl)) {
            page->setModelsNote(
                QCoreApplication::translate("AgentController",
                                            "已保存的密钥属于另一个接口地址；填写这一家的 API Key "
                                            "后会自动获取最新模型列表。"),
                true);
            return;
        }
    }
    const QString requestId = QStringLiteral("models-") +
                              QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QString endpoint = draft.baseUrl.trimmed();
    page->setModelsNote(QCoreApplication::translate("AgentController", "正在获取模型列表…"), false);
    // 自动拉取会连发：只认最新一次请求，旧请求的回包直接丢掉。
    disconnect(m_modelsListConnection);
    m_modelsListConnection = connect(
        m_client, &AgentModelClient::modelsListed, page,
        [this, page, requestId, endpoint](const QString &id, bool ok,
                                          const QList<Agent::ModelInfo> &models,
                                          const QString &summary) {
            if (id != requestId) return;
            disconnect(m_modelsListConnection);
            if (!ok) {
                page->setModelsError(summary);
                return;
            }
            // 核心层的值类型翻成界面那一份：ui/ 不 include src/，所以两边各有一份形状。
            QList<AgentView::ModelInfo> listed;
            listed.reserve(models.size());
            QHash<QString, std::optional<bool>> declared;
            for (const Agent::ModelInfo &model : models) {
                AgentView::ModelInfo view;
                view.id = model.id;
                view.contextWindow = model.contextWindow;
                view.maxOutput = model.maxOutput;
                view.name = model.name;
                view.supportsImages = model.supportsImages;
                listed.append(view);
                declared.insert(model.id, model.supportsImages);
            }
            // 接口自己声明的「收不收图片」留下来：发送图片时它比内置清单准，也省一次实测。
            m_listedImageSupport.insert(endpoint, declared);
            page->setAvailableModels(listed);
            const AgentView::ProviderDraft current = page->profile();
            page->setImageSupportNote(imageSupportNote(current.imageInput, current.providerId,
                                                       current.baseUrl, current.model,
                                                       current.authMode));
        });
    Agent::ModelRequest request;
    request.requestId = requestId;
    request.baseUrl = draft.baseUrl;
    request.apiKey = key;
    request.authMode = draft.authMode;
    request.timeoutSec = qMin(draft.timeoutSec, 15);  // 列模型不用等满对话超时
    m_client->listModels(request);
}

void AgentController::onSettingsDeleteProfile() {
    if (m_overlay == nullptr) return;
    const int choice = InlineMessage::ask(
        m_overlay, MessageKind::Question, QCoreApplication::translate("AgentController", "删除模型配置"),
        QCoreApplication::translate("AgentController", "将删除此模型配置及其 API 密钥，保留会话记录。确认删除？"),
        QStringList{QCoreApplication::translate("AgentController", "删除"), QCoreApplication::translate("AgentController", "取消")}, 1, 0);
    if (choice != 0) return;
    QString problem;
    if (!AgentSecretStore::clear(m_profile.id, &problem) ||
        !AgentSettings::removeProfile(m_profile.id, &problem)) {
        if (m_settingsPage != nullptr) m_settingsPage->setStatus(problem, true);
        return;
    }
    m_profile = AgentProviderProfile{};
    m_testApiKey.clear();
    refreshApiState();
    if (m_settingsPage != nullptr) {
        const AgentSecretStore::ReadResult secret = AgentSecretStore::read(m_profile.id);
        m_settingsPage->setProfile(viewProfile(m_profile), secret.ok, QString());
        m_settingsPage->setStatus(QCoreApplication::translate("AgentController", "配置已删除。"), false);
        m_settingsPage->accept();
    }
}
