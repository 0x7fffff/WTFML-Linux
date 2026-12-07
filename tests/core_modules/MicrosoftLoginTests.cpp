/**
 * @file MicrosoftLoginTests.cpp
 * @brief 微软登录（设备代码流程）与令牌刷新策略的验证。
 *
 * 这一节只碰认证层：一条本机模拟服务端（127.0.0.1、随机端口）代替 login.microsoftonline.com，
 * 设备代码端点、令牌端点、Xbox/XSTS/Minecraft 那几步全都指到它上面。不联网、不打开浏览器、
 * 不碰用户真实的账号文件（QSettings 由模块入口重定向到临时目录，见 accounts_main.cpp）。
 *
 * 设备代码的节奏（轮询间隔、`slow_down` 的增量）由 EndpointOverrides 压到毫秒级：
 * 产品路径照 RFC 8628 走 5 秒，测试照毫秒走 —— 否则一轮"等代码 → 成功"要跑好几秒。
 */

#include "Support.hpp"
#include "auth/AccountStore.hpp"
#include "auth/AuthManager.hpp"
#include "auth/TokenStore.hpp"

#include <QJsonArray>
#include <QPointer>
#include <QSettings>
#include <QTcpServer>
#include <QTcpSocket>

namespace {

/// 设备代码端点 / 令牌端点 / Xbox 那条链共用的假服务端。
///
/// NOTE: 每一发都**按 Content-Length 收全了再答、答完带 `Connection: close`**。理由和
/// Support.hpp 里那个 FakeCurseForgeApi 一样：QNetworkAccessManager 会把连接留着复用，
/// 一个连接上只答一发的写法在第二发上会一声不响地不答，那一发就得等满 15 秒超时。
struct MockLoginServer {
    QTcpServer server;
    QByteArray deviceCodeBody =
        QByteArrayLiteral("{\"device_code\":\"dc-1\",\"user_code\":\"ABCD-1234\","
                          "\"verification_uri\":\"https://example.invalid/device\","
                          "\"expires_in\":900,\"interval\":5}");
    /// `/token` 的答复，按到达次序取（比脚本长的按最后一条算）。
    /// 空的那一条 = **不回正文、直接断开**，客户端看到的就是网络错误。
    QList<QByteArray> tokenBodies;
    QList<int> tokenStatuses;  ///< 与 tokenBodies 一一对应；缺省 400
    int deviceCodeHits = 0;
    int profileStatus = 200;
    /// `/devicecode` 的答复延迟多少毫秒（默认 0 = 立刻答）。
    ///
    /// 用它演"申请代码的那一发还在路上，这一轮就被取消 / 被新一轮替换"：那一发是**同步**
    /// 等的（sendJson 里是内嵌事件循环），所以等待期间定时器和别的信号照样跑得到。
    int deviceCodeDelayMs = 0;
    int tokenHits = 0;
    int totalHits = 0;                     ///< 每一发请求（不管哪条路径）都算一次
    QList<QByteArray> deviceCodeRequests;  ///< 每一发申请代码的请求体（原样字节）
    QStringList tokenDeviceCodes;          ///< 每一发轮询带的 device_code
    QList<qint64> tokenTimes;              ///< 每一发轮询到达的时刻（毫秒）

    bool start() {
        QObject::connect(&server, &QTcpServer::newConnection, &server, [this] {
            while (QTcpSocket *sock = server.nextPendingConnection()) {
                sock->setParent(&server);
                QObject::connect(sock, &QTcpSocket::readyRead, sock,
                                 [this, sock] { onReadyRead(sock); });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, &QTcpSocket::deleteLater);
            }
        });
        return server.listen(QHostAddress::LocalHost, 0);
    }

    QString baseUrl() const {
        return QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
    }

    void setTokenScript(const QList<QByteArray> &bodies, const QList<int> &statuses = {}) {
        tokenBodies = bodies;
        tokenStatuses = statuses;
        // 换脚本 = 换一场戏，从第一发重新数（否则上一场问过几发会把这一场挤到脚本外）。
        tokenHits = 0;
    }

    static void reply(QTcpSocket *sock, int status, const QByteArray &body) {
        sock->write(QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(status) + ' ' +
                    (status == 200 ? QByteArrayLiteral("OK") : QByteArrayLiteral("Bad Request")) +
                    QByteArrayLiteral("\r\nContent-Type: application/json\r\nContent-Length: ") +
                    QByteArray::number(body.size()) +
                    QByteArrayLiteral("\r\nConnection: close\r\n\r\n") + body);
        sock->disconnectFromHost();
    }

    void onReadyRead(QTcpSocket *sock) {
        QByteArray buffer = sock->property("buffer").toByteArray() + sock->readAll();
        const int headerEnd = buffer.indexOf("\r\n\r\n");
        if (headerEnd < 0) {
            sock->setProperty("buffer", buffer);
            return;
        }
        int length = 0;
        for (const QByteArray &line : buffer.left(headerEnd).split('\n')) {
            const QByteArray trimmed = line.trimmed();
            if (trimmed.toLower().startsWith("content-length:")) {
                length = trimmed.mid(15).trimmed().toInt();
            }
        }
        const QByteArray rest = buffer.mid(headerEnd + 4);
        if (rest.size() < length) {
            sock->setProperty("buffer", buffer);
            return;
        }
        sock->setProperty("buffer", QByteArray());
        const QByteArray path = buffer.left(buffer.indexOf("\r\n")).split(' ').value(1);
        const QByteArray body = rest.left(length);
        ++totalHits;

        if (path == "/devicecode") {
            ++deviceCodeHits;
            deviceCodeRequests << body;
            if (deviceCodeDelayMs > 0) {
                // 晚点再答。socket 用 QPointer 看着：调用方可能在等待期间就把连接放掉了。
                QPointer<QTcpSocket> socket(sock);
                const QByteArray payload = deviceCodeBody;
                QTimer::singleShot(deviceCodeDelayMs, &server, [socket, payload] {
                    if (socket) {
                        reply(socket, 200, payload);
                    }
                });
                return;
            }
            reply(sock, 200, deviceCodeBody);
            return;
        }
        if (path == "/token") {
            const int index = tokenHits;
            ++tokenHits;
            tokenTimes << QDateTime::currentMSecsSinceEpoch();
            tokenDeviceCodes << formValue(body, "device_code");
            if (index >= tokenBodies.size() || tokenBodies.at(index).isEmpty()) {
                // 脚本用完了 / 这一条就是要"网络错误"：不回，直接断。
                sock->disconnectFromHost();
                return;
            }
            reply(sock, tokenStatuses.value(index, 400), tokenBodies.at(index));
            return;
        }
        if (path == "/xbl") {
            reply(sock, 200,
                  QByteArrayLiteral("{\"Token\":\"xbl-tok\",\"DisplayClaims\":{\"xui\":[{\"uhs\":\"u123\"}]}}"));
            return;
        }
        if (path == "/xsts") {
            reply(sock, 200,
                  QByteArrayLiteral("{\"Token\":\"xsts-tok\",\"DisplayClaims\":{\"xui\":[{\"uhs\":\"u123\"}]}}"));
            return;
        }
        if (path == "/mc") {
            reply(sock, 200, QByteArrayLiteral("{\"access_token\":\"mc-device\",\"expires_in\":86400}"));
            return;
        }
        if (path == "/profile") {
            reply(sock, profileStatus,
                  QByteArrayLiteral("{\"id\":\"11111111111111111111111111111111\",\"name\":\"Alice\"}"));
            return;
        }
        reply(sock, 404, QByteArrayLiteral("{}"));
    }

    /// 从 form-urlencoded 的正文里取一个字段（百分号解码回来）。
    static QString formValue(const QByteArray &body, const char *key) {
        for (const QByteArray &pair : body.split('&')) {
            const int equals = pair.indexOf('=');
            if (equals > 0 && pair.left(equals) == QByteArray(key)) {
                return QUrl::fromPercentEncoding(pair.mid(equals + 1));
            }
        }
        return QString();
    }

    AuthManager::EndpointOverrides overrides(int pollIntervalMs, int slowDownStepMs) const {
        AuthManager::EndpointOverrides value;
        value.oauthDeviceCodeUrl = baseUrl() + QStringLiteral("/devicecode");
        value.oauthTokenUrl = baseUrl() + QStringLiteral("/token");
        value.xboxLiveAuthUrl = baseUrl() + QStringLiteral("/xbl");
        value.xstsAuthUrl = baseUrl() + QStringLiteral("/xsts");
        value.minecraftLoginUrl = baseUrl() + QStringLiteral("/mc");
        value.minecraftProfileUrl = baseUrl() + QStringLiteral("/profile");
        value.clientId = QStringLiteral("test-client-id");
        value.deviceCodePollIntervalMs = pollIntervalMs;
        value.deviceCodeSlowDownStepMs = slowDownStepMs;
        return value;
    }
};

/// 把 AuthManager 发出来的东西记下来，并能在等结果时把事件循环叫醒。
struct LoginProbe {
    QStringList succeeded;
    QStringList failed;
    QStringList started;
    /// 每一组设备代码长这样：`userCode|verificationUri|expiresInSecs`。
    QStringList deviceCodes;
    QEventLoop *loop = nullptr;

    void attach(AuthManager &auth) {
        QObject::connect(&auth, &AuthManager::loginStarted, &auth,
                         [this] { started << QStringLiteral("started"); });
        QObject::connect(&auth, &AuthManager::deviceCodeReady, &auth,
                         [this](const QString &code, const QUrl &uri, int secs) {
                             deviceCodes << QStringLiteral("%1|%2|%3")
                                                .arg(code, uri.toString())
                                                .arg(secs);
                         });
        QObject::connect(&auth, &AuthManager::loginSucceeded, &auth,
                         [this](const QString &name) {
                             succeeded << name;
                             if (loop != nullptr) loop->quit();
                         });
        QObject::connect(&auth, &AuthManager::loginFailed, &auth,
                         [this](const QString &message) {
                             failed << message;
                             if (loop != nullptr) loop->quit();
                         });
    }

    int outcomes() const { return int(succeeded.size() + failed.size()); }
};

/// 等这一轮给出结果（成功或失败），超时也返回 —— 超时本身就是一条要断言的失败。
void waitOneRound(AuthManager &auth, LoginProbe &probe, int timeoutMs = 8000) {
    if (!auth.loginInFlight() || probe.outcomes() > 0) {
        return;
    }
    QEventLoop loop;
    probe.loop = &loop;
    QTimer guard;
    guard.setSingleShot(true);
    QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
    guard.start(timeoutMs);
    loop.exec();
    probe.loop = nullptr;
}

/// 让事件循环转一会儿（"取消之后再也没有请求"那一条要等够几个轮询间隔）。
void spinFor(int milliseconds) {
    QEventLoop loop;
    QTimer::singleShot(milliseconds, &loop, &QEventLoop::quit);
    loop.exec();
}

void clearCachedCredentials() {
    TokenStore::clear(TokenStore::microsoftKey());
    TokenStore::clear(TokenStore::minecraftKey());
    TokenStore::clear(TokenStore::accountsKey());
    TokenStore::clear(TokenStore::currentUuidKey());
#ifdef Q_OS_LINUX
    QSettings().remove(QStringLiteral("MicrosoftAccountRecovery"));
    QSettings().remove(QStringLiteral("OfflineAccounts"));
#endif
}

QByteArray pendingBody() {
    return QByteArrayLiteral("{\"error\":\"authorization_pending\","
                             "\"error_description\":\"AADSTS70016: pending\"}");
}

QByteArray oauthErrorBody(const char *code, const char *description) {
    return QByteArrayLiteral("{\"error\":\"") + code +
           QByteArrayLiteral("\",\"error_description\":\"") + description + QByteArrayLiteral("\"}");
}

QByteArray successBody(const char *refreshToken) {
    return QByteArrayLiteral("{\"access_token\":\"ms-device\",\"refresh_token\":\"") +
           refreshToken + QByteArrayLiteral("\",\"expires_in\":3600}");
}

/// 一条脚本反复答同一个答复（"一直 pending 到底"那种戏：这一轮要由取消或本地到期收尾，
/// 不是被脚本用光 —— 脚本用光在 MockLoginServer 里是"网络错误"）。
void setRepeatedTokenScript(MockLoginServer &mock, const QByteArray &body, int status, int count) {
    QList<QByteArray> bodies;
    QList<int> statuses;
    for (int i = 0; i < count; ++i) {
        bodies << body;
        statuses << status;
    }
    mock.setTokenScript(bodies, statuses);
}

}  // namespace

#ifdef Q_OS_LINUX
void runFreshMicrosoftLoginTest() {
    MockLoginServer mock;
    const bool listening = mock.start();
    check(listening, "Fresh Microsoft sign-in has an isolated local service");
    if (!listening) return;
    mock.setTokenScript({successBody("rt-fresh-profile")}, {200});
    AuthManager::setEndpointOverridesForTest(mock.overrides(40, 40));
    AuthManager auth;
    LoginProbe probe;
    probe.attach(auth);
    check(!AccountStore::hasAccountsToUnlock() && auth.loginMicrosoft() && probe.deviceCodes.size() == 1,
          "A fresh profile opens Microsoft authorization without any saved account");
    waitOneRound(auth, probe);
    check(probe.succeeded == QStringList{QStringLiteral("Alice")} && probe.failed.isEmpty() &&
              auth.loggedIn() && AccountStore::contains(AccountStore::activeUuid()) &&
              TokenStore::rawValue(TokenStore::microsoftKey()).startsWith("WTFML-PROTECTED-1\nWTFML-GCM-1\n"),
          "The first completed Microsoft login creates protected storage and an active account",
          probe.failed.join(QLatin1Char(',')));
    AuthManager::setEndpointOverridesForTest({});
    clearCachedCredentials();
}
#endif

void runMicrosoftLoginTests() {
    section("ZA. 微软登录的构建配置");

    if (!AuthManager::loginConfigurationError().isEmpty()) {
        AuthManager auth;
        QString failure;
        int failures = 0;
        QObject::connect(&auth, &AuthManager::loginFailed, &auth, [&](const QString &message) {
            failure = message;
            ++failures;
        });
        check(!auth.loginMicrosoft() && !auth.loginInFlight(),
              "ZA0 缺少登录构建配置时拒绝开启授权，不进入等待状态");
        check(failures == 1 && failure == AuthManager::loginConfigurationError(),
              "ZA0 同步给出一次可读的配置错误，界面可以恢复按钮");
    }

    // ---- ZB. 按需刷新策略（6 小时窗口）、失败分类与「需要重新登录」状态 ----
    section("ZB. 凭据按需刷新策略与失败分类");
    {
        using Kind = AuthManager::RefreshFailureKind;
        check(AuthManager::classifyRefreshFailure(-1, QStringLiteral("Connection refused")) == Kind::Network &&
                  AuthManager::classifyRefreshFailure(0, QString()) == Kind::Network &&
                  AuthManager::classifyRefreshFailure(429, QString()) == Kind::Network &&
                  AuthManager::classifyRefreshFailure(503, QString()) == Kind::Network &&
                  AuthManager::classifyRefreshFailure(400, QString(), QStringLiteral("temporarily_unavailable")) ==
                      Kind::Network,
              "ZB1 网络超时/连接失败/429/5xx 分类为 Network");
        check(AuthManager::classifyRefreshFailure(400, QString(), QStringLiteral("invalid_grant")) ==
                      Kind::ReloginRequired &&
                  AuthManager::classifyRefreshFailure(400, QString(), QStringLiteral("interaction_required")) ==
                      Kind::ReloginRequired &&
                  AuthManager::classifyRefreshFailure(401, QString()) == Kind::ReloginRequired,
              "ZB1 invalid_grant / interaction_required / 401 分类为 ReloginRequired");
        check(AuthManager::classifyRefreshFailure(403, QString()) == Kind::Other &&
                  AuthManager::classifyRefreshFailure(404, QString()) == Kind::Other,
              "ZB1 403/404 等非网络/非刷新失效错误分类为 Other");
    }

    // 搭建本机模拟认证服务，验证真实 HTTP 刷新链
    {
        MockLoginServer mock;
        check(mock.start(), "ZB2 本机模拟认证服务启动成功");
        mock.setTokenScript({successBody("rt-new")}, {200});
        AuthManager::setEndpointOverridesForTest(mock.overrides(50, 50));

        const QString uuidA = QStringLiteral("11111111111111111111111111111111");
        const QString uuidB = QStringLiteral("22222222222222222222222222222222");
        clearCachedCredentials();

        const auto seedAccount = [](const QString &uuid, const QString &name,
                                    const QString &mcToken, int secsLeft) {
            QJsonObject ms{{QStringLiteral("access_token"), QStringLiteral("ms-") + name},
                           {QStringLiteral("refresh_token"), QStringLiteral("rt-") + name}};
            QJsonObject mc{{QStringLiteral("access_token"), mcToken},
                           {QStringLiteral("expires_at"),
                            QDateTime::currentDateTimeUtc().addSecs(secsLeft).toString(Qt::ISODate)},
                           {QStringLiteral("name"), name},
                           {QStringLiteral("uuid"), uuid}};
            return TokenStore::writeJson(TokenStore::microsoftKey(), ms) &&
                   TokenStore::writeJson(TokenStore::minecraftKey(), mc) &&
                   AccountStore::captureActive();
        };

        // 1) 剩余 > 6 小时：不刷新、0 个请求
        check(seedAccount(uuidA, QStringLiteral("Alice"), QStringLiteral("mc-fresh"),
                          AuthManager::tokenRefreshWindowSecs + 3600),
              "ZB2 准备剩余 > 6h 的账号 Alice");
        AuthManager auth;
        QString err;
        check(auth.loadSavedToken(&err) == QStringLiteral("mc-fresh") && mock.totalHits == 0 &&
                  auth.lastRefreshFailureKind() == AuthManager::RefreshFailureKind::None,
              "ZB2 剩余 > 6h 时直接返回旧令牌且不发网络请求", err);

        // 2) 剩余 < 6 小时（但未过期，例如剩 5 小时）：触发刷新
        check(seedAccount(uuidA, QStringLiteral("Alice"), QStringLiteral("mc-expiring"),
                          AuthManager::tokenRefreshWindowSecs - 3600),
              "ZB3 准备剩余 5h（< 6h 但未过期）的账号 Alice");
        mock.totalHits = 0;
        err.clear();
        check(auth.loadSavedToken(&err) == QStringLiteral("mc-device") && mock.totalHits == 5 &&
                  !auth.needsRelogin() && !AccountStore::needsRelogin(uuidA),
              "ZB3 剩余 < 6h 时按统一策略触发完整链刷新（令牌 + XBL + XSTS + MC + 档案）", err);

        // 3) 网络不通（关闭端口）：分类为 Network，不标「需要重新登录」，保留现有凭据
        check(seedAccount(uuidA, QStringLiteral("Alice"), QStringLiteral("mc-keep-local"), 1800),
              "ZB4 准备剩余 30 分钟的账号 Alice");
        QTcpServer deadPort;
        check(deadPort.listen(QHostAddress::LocalHost, 0), "ZB4 分配一个临时关闭端口");
        const quint16 closedPort = deadPort.serverPort();
        deadPort.close();
        AuthManager::EndpointOverrides deadOverrides = mock.overrides(50, 50);
        deadOverrides.oauthTokenUrl = QStringLiteral("http://127.0.0.1:%1/token").arg(closedPort);
        AuthManager::setEndpointOverridesForTest(deadOverrides);
        err.clear();
        check(auth.loadSavedToken(&err).isEmpty() && !err.isEmpty() &&
                  auth.lastRefreshFailureKind() == AuthManager::RefreshFailureKind::Network &&
                  !auth.needsRelogin() && !AccountStore::needsRelogin(uuidA) &&
                  auth.loggedIn() && auth.savedAccessToken() == QStringLiteral("mc-keep-local"),
              "ZB4 断网/连接失败分类为 Network，不置需要重新登录且保留本地档案与令牌", err);

        // 4) 微软返回 invalid_grant：分类为 ReloginRequired，标记「需要重新登录」，切走再切回仍保留
        AuthManager::setEndpointOverridesForTest(mock.overrides(50, 50));
        int reloginChanges = 0;  // 标记真变化才发 needsReloginChanged()，账号页靠它刷新列表
        QObject::connect(&auth, &AuthManager::needsReloginChanged, &auth, [&reloginChanges] { ++reloginChanges; });
        mock.setTokenScript({oauthErrorBody("invalid_grant", "AADSTS70000: expired refresh token")}, {400});
        err.clear();
        SavedAccount foundA;
        check(auth.loadSavedToken(&err).isEmpty() &&
                  auth.lastRefreshFailureKind() == AuthManager::RefreshFailureKind::ReloginRequired &&
                  auth.needsRelogin() && AccountStore::needsRelogin(uuidA) &&
                  AccountStore::find(uuidA, &foundA) && foundA.needsRelogin,
              "ZB5 invalid_grant 分类为 ReloginRequired 并持久化「需要重新登录」状态", err);
        check(reloginChanges == 1, "ZB5 打上标记发一次 needsReloginChanged()", QString::number(reloginChanges));

        // 添加另一个健康账号 B 并切过去；再切回 A 时应恢复「需要重新登录」查询结果
        check(seedAccount(uuidB, QStringLiteral("Bob"), QStringLiteral("mc-bob"), 86400),
              "ZB5 准备健康账号 Bob");
        auth.reloadStoredAccount();
        check(!auth.needsRelogin() && !AccountStore::needsRelogin(uuidB) &&
                  AccountStore::needsRelogin(uuidA),
              "ZB5 切到 Bob 后 AuthManager::needsRelogin() 为 false，Alice 仍保持标记");
        check(AccountStore::activate(uuidA), "ZB5 切回 Alice");
        auth.reloadStoredAccount();
        check(auth.needsRelogin() && AccountStore::needsRelogin(uuidA),
              "ZB5 切回 Alice 并 reloadStoredAccount() 后仍能查出需要重新登录");

        // 5) 再次刷新成功（模拟重新登录 / 续期恢复）：清除「需要重新登录」标记
        mock.setTokenScript({successBody("rt-new")}, {200});
        err.clear();
        check(auth.loadSavedToken(&err) == QStringLiteral("mc-device") &&
                  !auth.needsRelogin() && !AccountStore::needsRelogin(uuidA) &&
                  AccountStore::find(uuidA, &foundA) && !foundA.needsRelogin,
              "ZB6 重新刷新成功后清除「需要重新登录」状态", err);
        check(reloginChanges == 2, "ZB6 清掉标记再发一次 needsReloginChanged()", QString::number(reloginChanges));

        AuthManager::setEndpointOverridesForTest({});
        clearCachedCredentials();
    }

    // ---- ZC. 设备代码流程：申请代码、轮询、失败分类、取消 ----
    section("ZC. 微软登录设备代码流程");
    {
        MockLoginServer mock;
        check(mock.start(), "ZC0 本机模拟登录服务启动成功");
        clearCachedCredentials();

        // 1) pending、pending、成功：loginSucceeded 发出，refresh_token 落盘
        {
            mock.deviceCodeHits = 0;
            mock.tokenHits = 0;
            mock.deviceCodeRequests.clear();
            mock.tokenDeviceCodes.clear();
            mock.tokenTimes.clear();
            mock.setTokenScript({pendingBody(), pendingBody(), successBody("rt-device")},
                                {400, 400, 200});
            AuthManager::setEndpointOverridesForTest(mock.overrides(40, 120));

            AuthManager auth;
            LoginProbe probe;
            probe.attach(auth);
            check(auth.loginMicrosoft(), "ZC1 登录流程开得起来");
            check(probe.started.size() == 1 && probe.deviceCodes.size() == 1 &&
                      probe.deviceCodes.first() ==
                          QStringLiteral("ABCD-1234|https://example.invalid/device|900"),
                  "ZC1 先发 loginStarted，再带出 user_code / 验证页 / 有效期",
                  probe.deviceCodes.join(QLatin1Char(',')));
            check(auth.loginInFlight(), "ZC1 拿到代码后处于等待状态（轮询已排上）");
            check(!mock.deviceCodeRequests.isEmpty() &&
                      mock.deviceCodeRequests.first().contains("client_id=test-client-id") &&
                      mock.deviceCodeRequests.first().contains("offline_access") &&
                      mock.deviceCodeRequests.first().contains("XboxLive.signin"),
                  "ZC1 申请代码提交了 client_id 与 XboxLive.signin offline_access",
                  QString::fromLatin1(mock.deviceCodeRequests.value(0)));

            waitOneRound(auth, probe);
            check(probe.succeeded == QStringList{QStringLiteral("Alice")} &&
                      probe.failed.isEmpty(),
                  "ZC1 两发 pending 之后成功，发出 loginSucceeded",
                  probe.failed.join(QLatin1Char(',')));
            check(mock.tokenHits == 3, "ZC1 令牌端点一共问到 3 次（两发 pending + 一发成功）",
                  QString::number(mock.tokenHits));
            check(!mock.tokenDeviceCodes.isEmpty() &&
                      std::all_of(mock.tokenDeviceCodes.cbegin(), mock.tokenDeviceCodes.cend(),
                                  [](const QString &code) { return code == QStringLiteral("dc-1"); }),
                  "ZC1 每一发轮询都带着同一组 device_code", mock.tokenDeviceCodes.join(QLatin1Char(',')));
            const QJsonObject stored = TokenStore::readJson(TokenStore::microsoftKey());
            check(stored.value(QStringLiteral("refresh_token")).toString() ==
                          QStringLiteral("rt-device") &&
                      stored.value(QStringLiteral("access_token")).toString() ==
                          QStringLiteral("ms-device"),
                  "ZC1 refresh_token 按和原来同一段代码落盘");
            check(auth.loggedIn() && auth.playerName() == QStringLiteral("Alice") &&
                      TokenStore::readJson(TokenStore::minecraftKey())
                              .value(QStringLiteral("access_token"))
                              .toString() == QStringLiteral("mc-device"),
                  "ZC1 走完 Xbox/Minecraft 那条链，Minecraft 令牌与玩家名都落了盘");
            check(!auth.loginInFlight(), "ZC1 收尾之后不再处于等待状态");
        }

#ifdef Q_OS_LINUX
        {
            clearCachedCredentials();
            check(!AccountStore::hasAccountsToUnlock() && AccountStore::unlockSavedOnlineAccounts().isEmpty(),
                  "Fresh settings offer a new login without requiring saved accounts");
            const QByteArray unreadable =
                QByteArrayLiteral("WTFML-PROTECTED-1\nWTFML-GCM-1\n") + QByteArray(64, 'x');
            const QStringList keys{TokenStore::accountsKey(), TokenStore::microsoftKey(),
                                   TokenStore::minecraftKey()};
            for (const QString &key : keys) check(TokenStore::writeRaw(key, unreadable), "Seed unreadable saved credentials");
            const QString offlineName = QStringLiteral("OfflineFixture");
            check(AccountStore::addOffline(offlineName), "Keep an offline account active during recovery");
            check(AccountStore::hasAccountsToUnlock(), "Unreadable old accounts expose recovery");
            const auto stillOriginal = [&] {
                for (const QString &key : keys) {
                    if (TokenStore::rawValue(key) != unreadable) return false;
                }
                return QSettings().value(QStringLiteral("MicrosoftAccountRecovery")).toList().isEmpty();
            };

            mock.setTokenScript({pendingBody()}, {400});
            AuthManager::setEndpointOverridesForTest(mock.overrides(40, 40));
            {
                AuthManager auth;
                LoginProbe probe;
                probe.attach(auth);
                check(auth.loginMicrosoft() && probe.deviceCodes.size() == 1,
                      "Old unreadable credentials do not block opening the new authorization flow");
                auth.cancelLogin();
                check(stillOriginal() && probe.outcomes() == 0,
                      "Cancelling new authorization leaves previous credentials unchanged");
            }

            mock.profileStatus = 404;
            mock.setTokenScript({successBody("rt-recovery-attempt")}, {200});
            AuthManager::setEndpointOverridesForTest(mock.overrides(40, 40));
            {
                AuthManager auth;
                LoginProbe probe;
                probe.attach(auth);
                check(auth.loginMicrosoft() && probe.deviceCodes.size() == 1 && stillOriginal(),
                      "Unreadable old accounts do not block requesting a Microsoft device code");
                waitOneRound(auth, probe);
                check(probe.failed.size() == 1 && probe.succeeded.isEmpty() && stillOriginal() &&
                          AccountStore::activeUuid() == AccountStore::offlineUuidFor(offlineName),
                      "A failed game profile check leaves all previous credentials and identity intact");
            }

            mock.profileStatus = 200;
            mock.setTokenScript({successBody("rt-new-login")}, {200});
            {
                AuthManager auth;
                LoginProbe probe;
                probe.attach(auth);
                check(auth.loginMicrosoft() && probe.deviceCodes.size() == 1 && stillOriginal(),
                      "A subsequent new sign-in starts without changing the old ciphertext");
                waitOneRound(auth, probe);
                const QString uuid = QStringLiteral("11111111111111111111111111111111");
                check(probe.succeeded == QStringList{QStringLiteral("Alice")} && probe.failed.isEmpty() &&
                          auth.loggedIn() && AccountStore::activeUuid() == uuid &&
                          AccountStore::contains(uuid) &&
                          TokenStore::readJson(TokenStore::microsoftKey()).value(QStringLiteral("refresh_token")) ==
                              QStringLiteral("rt-new-login"),
                      "Completed new sign-in stores both credentials and makes the new Microsoft account current",
                      probe.failed.join(QLatin1Char(',')));
                auto backups = QSettings().value(QStringLiteral("MicrosoftAccountRecovery")).toList();
                const QVariantMap old = backups.value(0).toMap();
                check(backups.size() == 1 && std::all_of(keys.cbegin(), keys.cend(), [&](const QString &key) {
                          return old.value(key).toByteArray() == unreadable;
                      }), "All three original ciphertext values are archived byte-for-byte");
                check(AccountStore::hasAccountsToUnlock() && AccountStore::unlockSavedOnlineAccounts().isEmpty() &&
                          !AccountStore::restoreSavedOnlineAccounts().isEmpty() && AccountStore::activeUuid() == uuid,
                      "Still unreadable backups do not affect the new signed-in account");

                const QString otherUuid = QStringLiteral("22222222222222222222222222222222");
                const QJsonObject archivedList{
                    {QStringLiteral("accounts"), QJsonArray{QJsonObject{
                        {QStringLiteral("uuid"), otherUuid}, {QStringLiteral("name"), QStringLiteral("Bob")},
                        {QStringLiteral("microsoft"), TokenStore::readJson(TokenStore::microsoftKey())},
                        {QStringLiteral("minecraft"), QJsonObject{{QStringLiteral("uuid"), otherUuid},
                              {QStringLiteral("name"), QStringLiteral("Bob")}}}
                    }}}
                };
                backups.append(QVariantMap{{TokenStore::accountsKey(), TokenStore::encodeJson(archivedList)}});
                QSettings().setValue(QStringLiteral("MicrosoftAccountRecovery"), backups);
                AccountStore::restoreSavedOnlineAccounts();
                check(AccountStore::contains(otherUuid) && AccountStore::activeUuid() == uuid &&
                          QSettings().value(QStringLiteral("MicrosoftAccountRecovery")).toList() == QVariantList{old},
                      "A readable backup is merged into the list without changing the active account");
            }
            clearCachedCredentials();
        }
#endif

        // 2) slow_down：间隔按增量变长（RFC 8628 §3.5）
        {
            mock.tokenHits = 0;
            mock.tokenTimes.clear();
            mock.setTokenScript({oauthErrorBody("slow_down", "AADSTS70016: slow down"),
                                 successBody("rt-slow")},
                                {400, 200});
            AuthManager::setEndpointOverridesForTest(mock.overrides(50, 200));

            AuthManager auth;
            LoginProbe probe;
            probe.attach(auth);
            check(auth.loginMicrosoft(), "ZC2 slow_down 那一轮开得起来");
            waitOneRound(auth, probe);
            check(probe.succeeded.size() == 1 && probe.failed.isEmpty(),
                  "ZC2 slow_down 不是失败：等够之后照样成功");
            check(mock.tokenTimes.size() == 2, "ZC2 令牌端点被问到 2 次",
                  QString::number(mock.tokenTimes.size()));
            if (mock.tokenTimes.size() == 2) {
                const qint64 gap = mock.tokenTimes.at(1) - mock.tokenTimes.at(0);
                check(gap >= 180, "ZC2 slow_down 之后间隔至少加了一个增量（200ms）",
                      QStringLiteral("间隔 %1 ms").arg(gap));
            }
        }

        // 3) 拒绝授权 / 代码过期（服务端判的）/ 代码过期（本地到期）
        {
            struct Case {
                const char *label;
                QByteArray body;
                QString expected;
            };
            const QList<Case> cases{
                {"ZC3 用户拒绝授权", oauthErrorBody("authorization_declined", "declined"),
                 QStringLiteral("已拒绝授权，登录已取消。")},
                {"ZC4 代码过期（expired_token）",
                 oauthErrorBody("expired_token", "AADSTS70019: code expired"),
                 QStringLiteral("登录代码已过期，请重新登录。")},
                {"ZC4 代码过期（bad_verification_code）",
                 oauthErrorBody("bad_verification_code", "bad code"),
                 QStringLiteral("登录代码已过期，请重新登录。")},
            };
            for (const Case &item : cases) {
                mock.tokenHits = 0;
                mock.setTokenScript({item.body}, {400});
                AuthManager::setEndpointOverridesForTest(mock.overrides(40, 40));
                AuthManager auth;
                LoginProbe probe;
                probe.attach(auth);
                check(auth.loginMicrosoft(), QString::fromUtf8(item.label) + " 那一轮开得起来");
                waitOneRound(auth, probe);
                check(probe.succeeded.isEmpty() && probe.failed == QStringList{item.expected} &&
                          !auth.loginInFlight(),
                      QString::fromUtf8(item.label) + " 给出定稿那句话",
                      probe.failed.join(QLatin1Char(',')));
            }

            // 本地到期：服务端一直答 pending，代码自己过期之后就不再发请求
            mock.tokenHits = 0;
            mock.deviceCodeBody =
                QByteArrayLiteral("{\"device_code\":\"dc-short\",\"user_code\":\"SHORT-1\","
                                  "\"verification_uri\":\"https://example.invalid/device\","
                                  "\"expires_in\":1,\"interval\":1}");
            // 一路 pending 到底：这一轮该由**本地时钟**收尾，不是被脚本用光（脚本用光
            // 在下面是"网络错误"，会把结论换成另一句话）。
            setRepeatedTokenScript(mock, pendingBody(), 400, 40);
            AuthManager::setEndpointOverridesForTest(mock.overrides(100, 100));
            AuthManager auth;
            LoginProbe probe;
            probe.attach(auth);
            check(auth.loginMicrosoft() &&
                      probe.deviceCodes.first().endsWith(QStringLiteral("|1")),
                  "ZC5 有效期 1 秒那一轮开得起来");
            waitOneRound(auth, probe);
            check(probe.failed == QStringList{QStringLiteral("登录代码已过期，请重新登录。")},
                  "ZC5 超过 expires_in 之后不再轮询，直接说代码过期",
                  probe.failed.join(QLatin1Char(',')));
            check(mock.tokenHits > 0 && mock.tokenHits < 20,
                  "ZC5 过期之前按间隔问到过几次，过期之后停手",
                  QString::number(mock.tokenHits));
            mock.deviceCodeBody =
                QByteArrayLiteral("{\"device_code\":\"dc-1\",\"user_code\":\"ABCD-1234\","
                                  "\"verification_uri\":\"https://example.invalid/device\","
                                  "\"expires_in\":900,\"interval\":5}");
        }

        // 4) 安全拦截 / 账号被封
        {
            struct Case {
                const char *label;
                QByteArray body;
                QString expected;
            };
            const QList<Case> cases{
                {"ZC6 账号安全拦截",
                 oauthErrorBody("invalid_grant",
                                "AADSTS70000: Account security interrupt, contact support"),
                 QStringLiteral("该账号因安全原因无法登录，请前往微软账户页面查看详情。")},
                {"ZC7 账号被封（service abuse）",
                 oauthErrorBody("invalid_request", "service abuse detected"),
                 QStringLiteral("该账号已被微软封禁，无法登录。")},
            };
            for (const Case &item : cases) {
                mock.tokenHits = 0;
                mock.setTokenScript({item.body}, {400});
                AuthManager::setEndpointOverridesForTest(mock.overrides(40, 40));
                AuthManager auth;
                LoginProbe probe;
                probe.attach(auth);
                check(auth.loginMicrosoft(), QString::fromUtf8(item.label) + " 那一轮开得起来");
                waitOneRound(auth, probe);
                check(probe.succeeded.isEmpty() && probe.failed == QStringList{item.expected},
                      QString::fromUtf8(item.label) + " 给出定稿那句话",
                      probe.failed.join(QLatin1Char(',')));
            }
        }

        // 5) 取消：之后服务端再也收不到请求，也不发任何信号
        {
            mock.tokenHits = 0;
            setRepeatedTokenScript(mock, pendingBody(), 400, 40);
            AuthManager::setEndpointOverridesForTest(mock.overrides(50, 50));
            AuthManager auth;
            LoginProbe probe;
            probe.attach(auth);
            check(auth.loginMicrosoft(), "ZC8 取消那一轮开得起来");
            waitOneRound(auth, probe, 300);  // 让它先真的轮询几发
            check(mock.tokenHits > 0 && auth.loginInFlight(),
                  "ZC8 取消之前确实在轮询", QString::number(mock.tokenHits));
            const int hitsBeforeCancel = mock.tokenHits;
            const int outcomesBeforeCancel = probe.outcomes();
            auth.cancelLogin();
            check(!auth.loginInFlight(), "ZC8 取消之后立刻不再是等待状态");
            spinFor(250);
            check(mock.tokenHits == hitsBeforeCancel,
                  "ZC8 取消之后服务端再也收不到请求",
                  QStringLiteral("%1 → %2").arg(hitsBeforeCancel).arg(mock.tokenHits));
            check(probe.outcomes() == outcomesBeforeCancel,
                  "ZC8 取消之后不发成功也不发失败信号");
            auth.cancelLogin();
            check(!auth.loginInFlight() && probe.outcomes() == outcomesBeforeCancel,
                  "ZC8 重复取消是安全的，也不补发任何信号");
        }

        // 6) 网络错误：连续 3 次以内退避重试，第 4 次失败
        {
            mock.tokenHits = 0;
            mock.setTokenScript({QByteArray(), QByteArray(), QByteArray(), QByteArray(),
                                 successBody("rt-never")});
            AuthManager::setEndpointOverridesForTest(mock.overrides(30, 30));
            AuthManager auth;
            LoginProbe probe;
            probe.attach(auth);
            check(auth.loginMicrosoft(), "ZC9 网络错误那一轮开得起来");
            waitOneRound(auth, probe);
            check(mock.tokenHits == 4,
                  "ZC9 头一次失败之后重试 3 次（一共问了 4 次）", QString::number(mock.tokenHits));
            check(probe.succeeded.isEmpty() && probe.failed.size() == 1 &&
                      probe.failed.first().startsWith(QStringLiteral("无法连接微软登录服务：")),
                  "ZC9 第四次仍失败就发 loginFailed 并说明连不上",
                  probe.failed.join(QLatin1Char(',')));
            check(!auth.loginInFlight(), "ZC9 放弃之后不再是等待状态");
        }

        // 7) 登录中再调一次：只留新的一轮
        {
            mock.deviceCodeHits = 0;
            mock.tokenHits = 0;
            mock.tokenDeviceCodes.clear();
            setRepeatedTokenScript(mock, pendingBody(), 400, 40);
            AuthManager::setEndpointOverridesForTest(mock.overrides(50, 50));
            mock.deviceCodeBody =
                QByteArrayLiteral("{\"device_code\":\"dc-first\",\"user_code\":\"FIRST-1\","
                                  "\"verification_uri\":\"https://example.invalid/device\","
                                  "\"expires_in\":900,\"interval\":5}");
            AuthManager auth;
            LoginProbe probe;
            probe.attach(auth);
            check(auth.loginMicrosoft(), "ZC10 第一轮开得起来");
            spinFor(120);  // 让第一轮真的轮询几发
            check(mock.tokenHits > 0, "ZC10 第一轮已经在轮询", QString::number(mock.tokenHits));

            mock.deviceCodeBody =
                QByteArrayLiteral("{\"device_code\":\"dc-second\",\"user_code\":\"SECOND-2\","
                                  "\"verification_uri\":\"https://example.invalid/device\","
                                  "\"expires_in\":900,\"interval\":5}");
            const int hitsBeforeRestart = mock.tokenHits;
            check(auth.loginMicrosoft(), "ZC10 登录中再调一次登录也开得起来（旧的一轮让位）");
            check(mock.deviceCodeHits == 2 && probe.deviceCodes.size() == 2 &&
                      probe.started.size() == 2,
                  "ZC10 申请了第二组代码，界面收到第二条 deviceCodeReady",
                  QString::number(mock.deviceCodeHits));
            check(probe.outcomes() == 0, "ZC10 换轮时不把旧那一轮当成失败");
            spinFor(200);
            check(mock.tokenHits > hitsBeforeRestart, "ZC10 新一轮在轮询",
                  QString::number(mock.tokenHits));
            // 不从 hitsBeforeRestart 起算：旧一轮最后那发轮询可能已经发到线上，本机模拟服务端
            // 要到申请新代码的同步等待里才把它记下来，于是它落在计数之后。改成从第一发
            // dc-second 起算，只看换了轮之后新那组代码被怎么问。
            const QStringList &codes = mock.tokenDeviceCodes;
            const auto firstNew =
                std::find(codes.cbegin(), codes.cend(), QStringLiteral("dc-second"));
            const QStringList tail = firstNew == codes.cend()
                                         ? QStringList()
                                         : codes.mid(int(firstNew - codes.cbegin()));
            check(!tail.isEmpty() &&
                      std::all_of(tail.cbegin(), tail.cend(), [](const QString &code) {
                          return code == QStringLiteral("dc-second");
                      }),
                  "ZC10 换轮之后只问新那组 device_code", tail.join(QLatin1Char(',')));
            auth.cancelLogin();
            check(probe.outcomes() == 0 && !auth.loginInFlight(),
                  "ZC10 取消之后仍然一个结果都没发");
            mock.deviceCodeBody =
                QByteArrayLiteral("{\"device_code\":\"dc-1\",\"user_code\":\"ABCD-1234\","
                                  "\"verification_uri\":\"https://example.invalid/device\","
                                  "\"expires_in\":900,\"interval\":5}");
        }

        // 8) 申请代码那一发还在等的时候被取消：回来之后什么都不做
        //
        // 申请代码是**同步**等结果的（sendJson 里是内嵌事件循环），所以"等它的这 300 ms"
        // 里用户照样点得到取消。答复回来时这一轮已经作废：不许写 device_code、不许发
        // deviceCodeReady、不许排轮询，也不许发成功/失败。
        {
            mock.deviceCodeHits = 0;
            mock.tokenHits = 0;
            mock.deviceCodeDelayMs = 300;
            setRepeatedTokenScript(mock, pendingBody(), 400, 40);
            AuthManager::setEndpointOverridesForTest(mock.overrides(40, 40));

            AuthManager auth;
            LoginProbe probe;
            probe.attach(auth);
            // 50 ms 时取消：那时 devicecode 那一发还没回来（服务端 300 ms 后才答）。
            QTimer::singleShot(50, &auth, [&auth] { auth.cancelLogin(); });
            const bool started = auth.loginMicrosoft();
            check(!started, "ZC11 申请代码期间被取消：loginMicrosoft() 返回 false");
            check(mock.deviceCodeHits == 1 && mock.tokenHits == 0,
                  "ZC11 只问了那一发申请代码，令牌端点一次都没问",
                  QStringLiteral("devicecode=%1 token=%2")
                      .arg(mock.deviceCodeHits)
                      .arg(mock.tokenHits));
            check(probe.deviceCodes.isEmpty() && probe.failed.isEmpty() &&
                      probe.succeeded.isEmpty(),
                  "ZC11 取消之后不发 deviceCodeReady，也不发成功或失败",
                  probe.deviceCodes.join(QLatin1Char(',')) + QStringLiteral("|") +
                      probe.failed.join(QLatin1Char(',')));
            check(!auth.loginInFlight(), "ZC11 答复回来之后不再是等待状态");
            spinFor(200);  // 再等一会儿：万一有人偷偷排了轮询，这里会露出请求
            check(mock.tokenHits == 0, "ZC11 之后也没有任何轮询发出去",
                  QString::number(mock.tokenHits));
            mock.deviceCodeDelayMs = 0;
        }

        AuthManager::setEndpointOverridesForTest({});
        clearCachedCredentials();
    }
}
