/**
 * @file HttpClient.cpp
 * @brief 同步 HTTP 的实现（见 .hpp）。
 */

#include "HttpClient.hpp"
#include "RequestBudget.hpp"

#include <QDateTime>
#include <QEventLoop>
#include <QElapsedTimer>
#include <QPointer>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QThread>
#include <QTimer>

#include <algorithm>

namespace {
QByteArray headerValue(const QList<QPair<QByteArray, QByteArray>> &headers,
                       const char *name) {
    const QByteArray wanted(name);
    for (const auto &header : headers) {
        if (header.first.trimmed().compare(wanted, Qt::CaseInsensitive) == 0) {
            return header.second.trimmed();
        }
    }
    return QByteArray();
}

bool transientHttpReply(const HttpClient::Reply &reply) {
    // 取消及传输超时停在当前尝试。HTTP 408/504 仍按服务端状态码处理。
    if (reply.errorCode == QNetworkReply::OperationCanceledError ||
        (reply.status < 400 && reply.errorCode == QNetworkReply::TimeoutError)) {
        return false;
    }
    if (HttpClient::transientError(reply.errorCode, reply.status)) return true;
    return reply.errorCode == QNetworkReply::SslHandshakeFailedError &&
           HttpClient::sslHandshakeTransient(reply.networkError.toUtf8());
}
} // namespace

HttpClient::Reply HttpClient::send(QNetworkAccessManager *manager, const QUrl &url, Verb verb,
                                   const QByteArray &body, const QByteArray &contentType,
                                   const QByteArray &bearer, int timeoutMs,
                                   const QList<QPair<QByteArray, QByteArray>> &extraHeaders,
                                   int maxBodyBytes, ResponseFormat format) {
    Reply result;
    QElapsedTimer elapsed;
    elapsed.start();
    QPointer<QNetworkAccessManager> alive(manager);
    auto lease = RequestBudget::tryAcquire(RequestBudget::Lane::Control);
    if (!lease && alive && timeoutMs > 0) {
        QEventLoop waiting;
        QTimer poll;
        poll.setInterval(25);
        QObject::connect(&poll, &QTimer::timeout, &waiting, [&] {
            lease = RequestBudget::tryAcquire(RequestBudget::Lane::Control);
            if (lease || !alive || elapsed.elapsed() >= timeoutMs) waiting.quit();
        });
        QObject::connect(manager, &QObject::destroyed, &waiting, &QEventLoop::quit);
        poll.start();
        waiting.exec();
    }
    if (!alive || !lease || elapsed.elapsed() >= timeoutMs) {
        result.networkError = QObject::tr("等待网络请求超时或请求已取消。");
        return result;
    }
    QNetworkRequest request{url};
    // 凭据/API Key 只允许留在原源；跨源重定向由 Qt 直接拒绝，避免把 Authorization、
    // x-api-key 和 POST 正文（密码、refresh_token、device_code）转发到另一台主机。
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::SameOriginRedirectPolicy);
    if (!contentType.isEmpty()) {
        request.setHeader(QNetworkRequest::ContentTypeHeader, QString::fromLatin1(contentType));
    }
    request.setRawHeader("Accept", "application/json");
    if (!bearer.isEmpty()) {
        request.setRawHeader("Authorization", QByteArray("Bearer ") + bearer);
    }
    // 额外的头放在最后设置：调用方明确给了什么就照原样盖上去（上面那几个是默认值）。
    for (const QPair<QByteArray, QByteArray> &header : extraHeaders) {
        request.setRawHeader(header.first, header.second);
    }

    QNetworkReply *reply = nullptr;
    switch (verb) {
        case Verb::Get:
            reply = manager->get(request);
            break;
        case Verb::Post:
            reply = manager->post(request, body);
            break;
        case Verb::Put:
            reply = manager->put(request, body);
            break;
        case Verb::Delete:
            // 这几种接口的 DELETE 都是"取消某种状态"，没有正文。
            reply = manager->sendCustomRequest(request, QByteArrayLiteral("DELETE"), QByteArray());
            break;
    }

    RequestBudget::attach(reply, lease);
    const QPointer<QNetworkReply> pending(reply);
    QEventLoop loop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    // 解压后的长度和分块响应都不能靠 Content-Length 判。多留一个字节区分
    // 「恰好收满」与「仍有下文」，收尾也用同一条判据。
    constexpr qint64 chunkSize = 64 * 1024;
    const qint64 limit = qMax(0, maxBodyBytes);
    reply->setReadBufferSize(qMin(chunkSize, limit + 1));
    const auto drain = [&] {
        while (!result.bodyTooLarge && pending && pending->isReadable() && pending->bytesAvailable() > 0) {
            const qint64 remaining = limit - result.raw.size();
            const QByteArray chunk = pending->read(qMin(chunkSize, remaining + 1));
            if (chunk.isEmpty()) break;
            if (chunk.size() > remaining) {
                result.bodyTooLarge = true;
                loop.quit();
                break;
            }
            result.raw += chunk;
        }
    };
    QObject::connect(reply, &QNetworkReply::readyRead, &loop, drain);
    QObject::connect(reply, &QObject::destroyed, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, &QEventLoop::quit);
    timeoutTimer.start(qMax(1, timeoutMs - int(elapsed.elapsed())));
    drain();
    if (pending && !pending->isFinished() && !result.bodyTooLarge) loop.exec();
    if (pending && pending->isFinished()) drain();

    if (result.bodyTooLarge || !pending || !pending->isFinished()) {
        if (pending && !pending->isFinished()) pending->abort();
        if (pending) pending->deleteLater();
        result.raw.clear();
        if (result.bodyTooLarge) {
            result.networkError = QObject::tr("服务器响应超过 %1 字节上限，已停止读取。").arg(limit);
        } else {
            result.networkError = pending ? QObject::tr("连接超时。")
                                          : QObject::tr("等待网络请求超时或请求已取消。");
        }
        return result;
    }

    result.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    // 原始响应头。第三方认证（`X-Authlib-Injector-API-Location`）要按头做发现，
    // 而这里原本只有状态码和正文 —— 加这一行比在别处再写一套 GET 省一份超时与预算的重复。
    result.headers = reply->rawHeaderPairs();
    result.errorCode = int(reply->error());
    const bool incomplete = result.status >= 200 && result.status < 300 && !result.ok();
    if (incomplete) result.raw.clear();
    if (format == ResponseFormat::Json) result.json = QJsonDocument::fromJson(result.raw).object();
    // 保留 HTTP 失败响应的正文。成功状态也可能在正文收完前断开。
    if (result.status <= 0 || incomplete) {
        result.networkError = reply->errorString();
    }
    reply->deleteLater();
    return result;
}

HttpClient::Reply HttpClient::sendRetrying(QNetworkAccessManager *manager, const QUrl &url,
                                          Verb verb, const QByteArray &body,
                                          const QByteArray &contentType, const QByteArray &bearer,
                                          int timeoutMs,
                                          const QList<QPair<QByteArray, QByteArray>> &extraHeaders,
                                          int maxBodyBytes, ResponseFormat format,
                                          int maxAttempts) {
    Reply result;
    QElapsedTimer elapsed;
    elapsed.start();
    const int attempts = qMax(1, maxAttempts);
    for (int attempt = 0; attempt < attempts; ++attempt) {
        const int remaining = timeoutMs > 0 ? timeoutMs - int(elapsed.elapsed()) : timeoutMs;
        if (timeoutMs > 0 && remaining <= 0) {
            if (result.networkError.isEmpty()) {
                result.networkError = QObject::tr("等待网络请求超时或请求已取消。");
            }
            return result;
        }
        result = send(manager, url, verb, body, contentType, bearer, remaining, extraHeaders,
                      maxBodyBytes, format);
        if (result.ok() || attempt + 1 >= attempts) return result;
        if (result.status == kStatusTooManyRequests || !transientHttpReply(result)) return result;
        const int delay = retryDelayMs(attempt, headerValue(result.headers, "Retry-After"));
        if (delay < 0) return result;
        if (timeoutMs > 0 && timeoutMs - int(elapsed.elapsed()) <= delay + 100) return result;
        QThread::msleep(static_cast<unsigned long>(delay));
    }
    return result;
}

QString HttpClient::throttledText(const QString &what) {
    // NOTE: 官方 429 的正文长这样：
    // {"path":"…","errorType":"TOO_MANY_REQUESTS","error":"TOO_MANY_REQUESTS","status":429}
    // 那个大写下划线的错误码**不端给用户**（和 401/403/404 那几句同一个口径：
    // 能照着做的那句话才给用户看）。用户要知道的只有两件事：现在先别再试了，
    // 以及这**不是**他的账号或者网络出了问题 —— 不然他会去换账号、重登，
    // 那两件事都不会让服务器少挡一会儿。
    return QObject::tr("%1：请求频率过高，服务器已暂时限制访问（HTTP 429）。\n请等待一两分钟后重试。")
        .arg(what);
}
