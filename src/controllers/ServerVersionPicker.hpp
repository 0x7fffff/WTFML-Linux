#pragma once
// 服务端表单的异步版本选择接线；页面只接收列表，不负责联网。
#include "NewServerPage.hpp"
#include "net/ControlGet.hpp"
#include "manage/VersionManager.hpp"
#include "download/ServerInstall.hpp"
#include "download/FabricApi.hpp"
#include "download/ResourceStore.hpp"
#include "MainWindowUI.hpp"
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QJsonDocument>
#include <QJsonArray>
#include <QPointer>
#include <QTimer>

class ServerVersionPicker final : public QObject {
public:
    /// 「Fabric API」那一行（#167）的列表状态，和安装页那一行同四档。
    enum class FabricApiState { Fetching, Failed, Empty, Ready };

    ServerVersionPicker(NewServerPage *page, VersionManager *versions, ResourceStore *store = nullptr)
        : QObject(page), m_page(page), m_versions(versions), m_store(store) {
        m_network = new QNetworkAccessManager(this);
        connect(page, &NewServerPage::fieldsChanged, this, [this] { schedule(); });
        connect(page, &NewServerPage::versionsRetryRequested, this, [this] {
            m_cache.remove(m_page->flavorToken()); m_key.clear(); m_apiGame.clear(); schedule();
        });
        if (m_store != nullptr) {
            connect(m_store, &ResourceStore::versionsFinished, this,
                    [this](const QString &key, const QList<ResourceCatalog::VersionEntry> &list, const QString &problem) {
                // 安装页、资源页那几把钥匙和换了游戏版本之后才回来的旧回复一律不认。
                if (m_apiGame.isEmpty() || key != FabricApi::serverRequestKey(m_apiGame)) return;
                m_apiVersions = problem.isEmpty() ? list : QList<ResourceCatalog::VersionEntry>();
                m_apiState = !problem.isEmpty() ? FabricApiState::Failed
                             : list.isEmpty()   ? FabricApiState::Empty
                                                : FabricApiState::Ready;
                pushFabricApi();
            });
        }
        connect(versions, &VersionManager::loaderVersionsFetched, this,
                [this](const QString &game, VersionManager::LoaderKind kind, bool ok,
                       const LoaderMeta::LoaderVersionList &list, const QString &) {
            if (game != m_page->gameVersion() || kind != loaderKind(m_page->flavorToken()) ||
                !needsLoader(m_page->flavorToken())) return;
            m_page->setVersionChoices(false, ok ? ordered(list) : QStringList(),
                                     ok ? tr("暂无可用版本") : tr("获取失败，请刷新重试"));
        });
        schedule();
    }

    FabricApiState fabricApiState() const { return m_apiState; }
    /// 页面上那一行选中的那一版；不装（藏着 / 「不安装」/ 列表没到）回 nullptr。
    const ResourceCatalog::VersionEntry *fabricApiChoice() const {
        const int index = m_apiState == FabricApiState::Ready ? m_page->fabricApiIndex() : -1;
        return index >= 0 && index < m_apiVersions.size() ? &m_apiVersions.at(index) : nullptr;
    }
    /// 每次重新开建服务端页时调一次：页面那边把档位静默摆回原版（`setFlavors()` 带
    /// `QSignalBlocker`，`refresh()` 一次都不跑），这里却还记得上一趟问过哪一档 ——
    /// 用户再切到 Fabric 时 `refresh()` 的判重把它挡回去，那一行留着上一趟选的
    /// 「不安装」。这里就地把那一行按已有列表重摆一遍（回到默认那一版）。
    void resetFabricApiForPageOpen() { pushFabricApi(); }
    /// 测试截图用：不联网，直接按给的列表摆那一行（@p state 不是 Ready 时 @p list 不看）。
    void setFabricApiForTest(const QString &game, FabricApiState state,
                             const QList<ResourceCatalog::VersionEntry> &list) {
        m_apiGame = game;
        m_apiState = state;
        m_apiVersions = state == FabricApiState::Ready ? list : QList<ResourceCatalog::VersionEntry>();
        pushFabricApi();
    }
private:
    void pushFabricApi() {
        QStringList labels;
        for (const ResourceCatalog::VersionEntry &entry : m_apiVersions) {
            const QString shown = FabricApi::displayVersion(entry.versionNumber);
            labels.append(entry.versionType == QStringLiteral("release")
                              ? shown
                              : QStringLiteral("%1 %2").arg(shown, MainWindowUI::loaderVersionBetaSubText()));
        }
        const QString status = m_apiState == FabricApiState::Fetching ? MainWindowUI::loaderVersionFetchingText()
                               : m_apiState == FabricApiState::Failed ? MainWindowUI::loaderVersionFailedText()
                               : m_apiState == FabricApiState::Empty  ? MainWindowUI::loaderVersionUnavailableText()
                                                                      : QString();
        m_page->setFabricApiChoices(labels, FabricApi::defaultVersionIndex(m_apiVersions), status);
    }
    /// 换了游戏版本（或按了「刷新」）才重问；同一个版本来回换档不重问，选过的那一项也留着。
    void requestFabricApi(const QString &game) {
        // 同一版本再切到 Fabric（页面复用、每次开页先停在原版）：用已取回的那份重摆、回到默认，
        // 不留上一个服务端选的「不安装」。
        if (game == m_apiGame) { pushFabricApi(); return; }
        m_apiGame = game;
        m_apiVersions.clear();
        m_apiState = game.isEmpty() || m_store == nullptr ? FabricApiState::Empty : FabricApiState::Fetching;
        pushFabricApi();
        if (m_apiState != FabricApiState::Fetching) return;
        // 和安装页同一条路：官方失败自动改走 MCIM（见 ResourceStore::startResourceGet）。
        m_store->fetchVersions(FabricApi::serverRequestKey(game), FabricApi::modrinthProjectId(),
                               ResourceCatalog::Source::Modrinth, game, QStringLiteral("fabric"));
    }

    static VersionManager::LoaderKind loaderKind(const QString &token) {
        if (token == "forge") return VersionManager::LoaderKind::Forge;
        if (token == "neoforge") return VersionManager::LoaderKind::NeoForge;
        return VersionManager::LoaderKind::Fabric;
    }
    static bool needsLoader(const QString &token) { return token == "fabric" || token == "forge" || token == "neoforge"; }
    static QStringList ordered(const LoaderMeta::LoaderVersionList &list) {
        QStringList result;
        for (bool stable : {true, false}) for (const auto &item : list)
            if (item.stable == stable && !result.contains(item.version)) result.append(item.version);
        return result;
    }
    void schedule() {
        if (m_scheduled) return;
        m_scheduled = true;
        QTimer::singleShot(0, this, [this] { m_scheduled = false; refresh(); });
    }
    void refresh() {
        const QString token = m_page->flavorToken(), game = m_page->gameVersion();
        const QString key = token + "/" + game;
        if (key == m_key) return;
        m_key = key;
        delete m_request.data();
        m_request = nullptr;
        if (token == "fabric") requestFabricApi(game);
        if (needsLoader(token)) {
            m_page->setVersionsLoading(false);
            m_versions->requestLoaderVersions(game, loaderKind(token));
        }
        if (token != "fabric" && token != "quilt") return;
        if (m_cache.contains(token)) { m_page->setVersionChoices(true, m_cache.value(token)); return; }
        m_page->setVersionsLoading(true);
        QNetworkRequest request(QUrl(token == "fabric" ? ServerInstall::fabricInstallerListUrl()
                                                        : ServerInstall::quiltInstallerMetadataUrl()));
        request.setTransferTimeout(15000);
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        m_request = RequestBudget::ControlGet::start(this, m_network, request, 15000,
            [this, token, key](QNetworkReply *reply, const QString &queueError) {
            if (key != m_key) return;
            m_request = nullptr;
            if (!reply) { m_page->setVersionChoices(true, {}, queueError); return; }
            const QByteArray body = reply->isOpen() ? reply->readAll() : QByteArray();
            const bool ok = reply->error() == QNetworkReply::NoError && body.size() <= 2*1024*1024;
            reply->deleteLater();
            if (key != m_key) return;
            const QStringList list = !ok ? QStringList() : ordered(token == "fabric"
                ? ServerInstall::listFabricInstallerVersions(QJsonDocument::fromJson(body).array())
                : ServerInstall::listQuiltInstallerVersions(body));
            if (!list.isEmpty()) m_cache.insert(token, list);
            m_page->setVersionChoices(true, list, list.isEmpty() ? tr("获取失败或无可用版本，请刷新重试") : QString());
        });
    }
    NewServerPage *m_page;
    VersionManager *m_versions;
    ResourceStore *m_store;
    FabricApiState m_apiState = FabricApiState::Empty;
    QList<ResourceCatalog::VersionEntry> m_apiVersions;
    /// 那一行现在这份列表是哪个游戏版本的（空 = 还没问过）。
    QString m_apiGame;
    QNetworkAccessManager *m_network;
    QPointer<RequestBudget::ControlGet> m_request;
    QHash<QString, QStringList> m_cache;
    QString m_key;
    bool m_scheduled = false;
};
