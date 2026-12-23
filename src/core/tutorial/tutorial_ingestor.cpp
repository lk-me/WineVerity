#include "tutorial/tutorial_ingestor.h"

#include "ai/privacy_guard.h"
#include "parity/image_diff.h"
#include "util/qt_compat.h"

#include <QBuffer>
#include <QCollator>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QImage>
#include <QJsonDocument>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

#include <algorithm>
#include <cmath>

namespace wv {

namespace {

constexpr qint64 kMaxHttpBytes = 2 * 1024 * 1024;       // 2 MiB max web response
constexpr qint64 kMaxLocalDocBytes = 4 * 1024 * 1024;   // 4 MiB max local text/html doc
constexpr int kMaxCharsPerSource = 14000;
constexpr int kMaxCombinedChars = 36000;
constexpr qint64 kWebCacheTtlSecs = 7 * 24 * 3600;      // 7-day web search cache TTL

QString nowIsoUtc() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
}

QString sha256Hex(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QJsonArray toJsonStringArray(const QStringList &list) {
    QJsonArray arr;
    for (const QString &s : list) arr.append(s);
    return arr;
}

QStringList fromJsonStringArray(const QJsonArray &arr) {
    QStringList out;
    for (const QJsonValue &v : arr) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty()) out.append(s);
    }
    return out;
}

void appendUniqueCapped(QStringList &dst, const QString &val, int cap) {
    const QString t = val.trimmed();
    if (t.isEmpty() || dst.size() >= cap) return;
    for (const QString &ex : dst) {
        if (ex.compare(t, Qt::CaseInsensitive) == 0) return;
    }
    dst.append(t);
}

QString decodeHtmlEntities(QString text) {
    text.replace(QLatin1String("&nbsp;"), QLatin1String(" "));
    text.replace(QLatin1String("&amp;"), QLatin1String("&"));
    text.replace(QLatin1String("&lt;"), QLatin1String("<"));
    text.replace(QLatin1String("&gt;"), QLatin1String(">"));
    text.replace(QLatin1String("&quot;"), QLatin1String("\""));
    text.replace(QLatin1String("&#39;"), QLatin1String("'"));
    text.replace(QLatin1String("&apos;"), QLatin1String("'"));
    text.replace(QLatin1String("&rarr;"), QLatin1String(" > "));
    text.replace(QLatin1String("&gt;"), QLatin1String(">"));
    // Numeric decimal entities &#1234;
    static const QRegularExpression decRx(QStringLiteral("&#(\\d{2,6});"));
    QRegularExpressionMatchIterator it = decRx.globalMatch(text);
    QList<QPair<int, QPair<int, QString>>> reps;
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        bool ok = false;
        const uint cp = m.captured(1).toUInt(&ok);
        if (ok && cp >= 32 && cp <= 0xFFFFu) {
            reps.append({m.capturedStart(), {m.capturedLength(), QString(QChar(static_cast<ushort>(cp)))}});
        }
    }
    for (int i = reps.size() - 1; i >= 0; --i) {
        text.replace(reps[i].first, reps[i].second.first, reps[i].second.second);
    }
    return text;
}

QString normalizeCacheSlug(const QString &appName, const QString &appVersion) {
    QString s = (appName + QLatin1Char('_') + appVersion).toLower().trimmed();
    static const QRegularExpression badRx(QStringLiteral("[^a-z0-9\\x{4e00}-\\x{9fff}_-]+"));
    s.replace(badRx, QStringLiteral("_"));
    if (s.size() > 64) s = s.left(64);
    if (s.isEmpty() || s == QLatin1String("_")) s = QStringLiteral("app");
    return s + QLatin1Char('_') + sha256Hex((appName + QLatin1Char('|') + appVersion).toUtf8()).left(10);
}

QString resolveTesseractLangs(const QString &tessBin) {
    if (tessBin.isEmpty()) return QStringLiteral("eng");
    QProcess p;
    p.start(tessBin, {QStringLiteral("--list-langs")});
    if (p.waitForStarted(2000) && p.waitForFinished(3000)) {
        const QString out = QString::fromUtf8(p.readAllStandardOutput() + p.readAllStandardError());
        if (out.contains(QLatin1String("chi_sim"))) {
            return QStringLiteral("chi_sim+eng");
        }
    }
    return QStringLiteral("eng");
}

QString runLocalOcrOnImage(const QImage &img, const std::atomic<bool> *cancelFlag) {
    if (img.isNull() || (cancelFlag && cancelFlag->load())) return {};
    const QString tessBin = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
    if (tessBin.isEmpty()) return {};
    const QString langs = resolveTesseractLangs(tessBin);

    QByteArray pngBytes;
    QBuffer buf(&pngBytes);
    buf.open(QIODevice::WriteOnly);
    if (!img.save(&buf, "PNG") || pngBytes.isEmpty()) return {};

    QProcess p;
    p.start(tessBin, {QStringLiteral("stdin"), QStringLiteral("stdout"),
                      QStringLiteral("-l"), langs, QStringLiteral("--psm"), QStringLiteral("6")});
    if (!p.waitForStarted(2000)) return {};
    p.write(pngBytes);
    p.closeWriteChannel();
    if (!p.waitForFinished(8000) || p.exitCode() != 0) {
        p.kill();
        p.waitForFinished(500);
        return {};
    }
    return QString::fromUtf8(p.readAllStandardOutput()).trimmed();
}

QString extractDocxOrOdtXmlText(const QString &filePath, bool isOdt, QString *errOut) {
    if (errOut) errOut->clear();
    const QString unzipBin = QStandardPaths::findExecutable(QStringLiteral("unzip"));
    if (unzipBin.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("UNZIP_UNAVAILABLE: unzip command not found");
        return {};
    }
    const QString innerEntry = isOdt ? QStringLiteral("content.xml") : QStringLiteral("word/document.xml");
    QProcess p;
    p.start(unzipBin, {QStringLiteral("-p"), filePath, innerEntry});
    if (!p.waitForStarted(2000) || !p.waitForFinished(10000) || p.exitCode() != 0) {
        if (errOut) *errOut = QStringLiteral("Failed to unpack %1 from %2").arg(innerEntry, QFileInfo(filePath).fileName());
        return {};
    }
    QString xml = QString::fromUtf8(p.readAllStandardOutput().left(kMaxLocalDocBytes));
    // Preserve paragraph & line breaks before stripping XML tags
    xml.replace(QRegularExpression(QStringLiteral("</(w:p|text:p|text:h|w:tr)>")), QStringLiteral("\n"));
    xml.replace(QRegularExpression(QStringLiteral("<(w:tab|w:br|text:tab|text:line-break)[^>]*/?>")), QStringLiteral(" "));
    xml.replace(QRegularExpression(QStringLiteral("<[^>]+>")), QString());
    return decodeHtmlEntities(xml);
}

QString extractPdfText(const QString &filePath, QString *errOut) {
    if (errOut) errOut->clear();
    const QString pdfBin = QStandardPaths::findExecutable(QStringLiteral("pdftotext"));
    if (pdfBin.isEmpty()) {
        if (errOut) {
            *errOut = QStringLiteral("PDFTOTEXT_UNAVAILABLE: install poppler-utils (pdftotext) to parse PDF tutorials");
        }
        return {};
    }
    QProcess p;
    p.start(pdfBin, {QStringLiteral("-layout"), filePath, QStringLiteral("-")});
    if (!p.waitForStarted(2000) || !p.waitForFinished(15000) || p.exitCode() != 0) {
        p.kill();
        p.waitForFinished(500);
        if (errOut) *errOut = QStringLiteral("pdftotext failed on %1").arg(QFileInfo(filePath).fileName());
        return {};
    }
    return QString::fromUtf8(p.readAllStandardOutput().left(kMaxLocalDocBytes));
}

QString formatSecondsClock(double secs) {
    const int total = std::max(0, static_cast<int>(std::floor(secs + 0.5)));
    const int hh = total / 3600;
    const int mm = (total % 3600) / 60;
    const int ss = total % 60;
    if (hh > 0) {
        return QStringLiteral("%1:%2:%3")
            .arg(hh, 2, 10, QLatin1Char('0'))
            .arg(mm, 2, 10, QLatin1Char('0'))
            .arg(ss, 2, 10, QLatin1Char('0'));
    }
    return QStringLiteral("%1:%2")
        .arg(mm, 2, 10, QLatin1Char('0'))
        .arg(ss, 2, 10, QLatin1Char('0'));
}

double probeVideoDurationSeconds(const QString &ffprobeBin, const QString &videoPath) {
    if (ffprobeBin.isEmpty()) return -1.0;
    QProcess p;
    p.start(ffprobeBin, {
        QStringLiteral("-v"), QStringLiteral("error"),
        QStringLiteral("-show_entries"), QStringLiteral("format=duration"),
        QStringLiteral("-of"), QStringLiteral("default=noprint_wrappers=1:nokey=1"),
        videoPath
    });
    if (!p.waitForStarted(2000) || !p.waitForFinished(6000) || p.exitCode() != 0) {
        p.kill();
        p.waitForFinished(500);
        return -1.0;
    }
    bool ok = false;
    const double d = QString::fromUtf8(p.readAllStandardOutput()).trimmed().toDouble(&ok);
    return (ok && d > 0.1 && std::isfinite(d)) ? d : -1.0;
}

QString findSidecarSubtitleFile(const QString &videoPath) {
    const QFileInfo fi(videoPath);
    const QDir dir = fi.dir();
    const QString stem = fi.completeBaseName();
    const QStringList candidates = {
        stem + QStringLiteral(".srt"),
        stem + QStringLiteral(".vtt"),
        stem + QStringLiteral(".zh.srt"),
        stem + QStringLiteral(".zh-CN.srt"),
        stem + QStringLiteral(".zh.vtt"),
        stem + QStringLiteral(".en.srt"),
        stem + QStringLiteral(".en.vtt"),
    };
    for (const QString &c : candidates) {
        const QString p = dir.filePath(c);
        if (QFileInfo(p).isFile()) return p;
    }
    return {};
}

QString extractEmbeddedSubtitleSrt(const QString &ffmpegBin, const QString &videoPath) {
    if (ffmpegBin.isEmpty()) return {};
    QProcess p;
    p.start(ffmpegBin, {
        QStringLiteral("-v"), QStringLiteral("error"),
        QStringLiteral("-i"), videoPath,
        QStringLiteral("-map"), QStringLiteral("0:s:0"),
        QStringLiteral("-f"), QStringLiteral("srt"),
        QStringLiteral("-")
    });
    if (!p.waitForStarted(2000) || !p.waitForFinished(8000) || p.exitCode() != 0) {
        p.kill();
        p.waitForFinished(500);
        return {};
    }
    return QString::fromUtf8(p.readAllStandardOutput().left(1024 * 1024));
}

void applyEnvProxy(QNetworkAccessManager &nam, const QUrl &targetUrl) {
    const QString host = targetUrl.host().trimmed().toLower();
    if (host.isEmpty() || host == QLatin1String("localhost") || host == QLatin1String("127.0.0.1") || host == QLatin1String("::1")) {
        return;
    }
    const QString noProxy = QString::fromUtf8(qgetenv("NO_PROXY").isEmpty() ? qgetenv("no_proxy") : qgetenv("NO_PROXY"));
    if (!noProxy.trimmed().isEmpty()) {
        for (const QString &entryRaw : noProxy.split(QLatin1Char(','), wv::kSkipEmptyParts)) {
            const QString e = entryRaw.trimmed().toLower();
            if (e == QLatin1String("*") || host == e || (e.startsWith(QLatin1Char('.')) && host.endsWith(e))
                || (!e.isEmpty() && host.endsWith(QLatin1Char('.') + e))) {
                return;
            }
        }
    }
    QString rawProxy;
    if (targetUrl.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0) {
        rawProxy = QString::fromUtf8(qgetenv("https_proxy").isEmpty() ? qgetenv("HTTPS_PROXY") : qgetenv("https_proxy"));
    } else {
        rawProxy = QString::fromUtf8(qgetenv("http_proxy").isEmpty() ? qgetenv("HTTP_PROXY") : qgetenv("http_proxy"));
    }
    if (rawProxy.trimmed().isEmpty()) {
        rawProxy = QString::fromUtf8(qgetenv("all_proxy").isEmpty() ? qgetenv("ALL_PROXY") : qgetenv("all_proxy"));
    }
    rawProxy = rawProxy.trimmed();
    if (rawProxy.isEmpty()) return;

    // Qt5 QUrl parses socks5h:// cleanly; normalize to QNetworkProxy::Socks5Proxy (Qt5 resolves hostnames over SOCKS5)
    const QUrl pu = QUrl::fromUserInput(rawProxy);
    if (!pu.isValid() || pu.host().isEmpty() || pu.port() <= 0) return;
    const QString ps = pu.scheme().toLower();
    QNetworkProxy::ProxyType ptype = QNetworkProxy::HttpProxy;
    if (ps == QLatin1String("socks5") || ps == QLatin1String("socks5h") || ps == QLatin1String("socks")) {
        ptype = QNetworkProxy::Socks5Proxy;
    }
    QNetworkProxy proxy(ptype, pu.host(), static_cast<quint16>(pu.port()), pu.userName(), pu.password());
    nam.setProxy(proxy);
}

WebFetchResponse executeQtNetworkRequest(const QString &method,
                                         const QString &urlStr,
                                         const QByteArray &jsonBody,
                                         const QHash<QString, QString> &headers,
                                         int timeoutMs,
                                         bool allowLoopback,
                                         const std::atomic<bool> *cancelFlag) {
    WebFetchResponse out;
    QString urlReason;
    if (!TutorialIngestor::isSafeHttpUrl(urlStr, allowLoopback, &urlReason)) {
        out.errorCode = QStringLiteral("BLOCKED_URL");
        out.errorDetail = urlReason;
        return out;
    }
    if (cancelFlag && cancelFlag->load()) {
        out.errorCode = QStringLiteral("CANCELLED");
        out.errorDetail = QStringLiteral("Web fetch cancelled");
        return out;
    }

    const QUrl targetUrl(urlStr.trimmed());
    QNetworkAccessManager nam;
    applyEnvProxy(nam, targetUrl);
    QNetworkRequest req(targetUrl);
    req.setRawHeader("User-Agent", "WineVerity/0.2.0 (Automated Desktop QA Tutorial Fetcher)");
    req.setRawHeader("Accept", "application/json, text/markdown, text/plain, text/html;q=0.9");
#if QT_VERSION >= QT_VERSION_CHECK(5, 9, 0)
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
#else
    req.setAttribute(QNetworkRequest::FollowRedirectsAttribute, true);
#endif
    req.setMaximumRedirectsAllowed(4);

    for (auto it = headers.constBegin(); it != headers.constEnd(); ++it) {
        req.setRawHeader(it.key().toUtf8(), it.value().toUtf8());
    }
    if (method == QLatin1String("POST")) {
        if (!headers.contains(QStringLiteral("Content-Type"))) {
            req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
        }
    }

    QNetworkReply *reply = (method == QLatin1String("POST"))
        ? nam.post(req, jsonBody)
        : nam.get(req);

    QEventLoop loop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    QTimer cancelPoll;
    cancelPoll.setInterval(80);

    bool timedOut = false;
    bool cancelled = false;
    bool truncated = false;
    QByteArray acc;

    QObject::connect(reply, &QNetworkReply::readyRead, &loop, [&]() {
        if (acc.size() < kMaxHttpBytes) {
            const qint64 room = kMaxHttpBytes - acc.size();
            acc.append(reply->read(room));
            if (acc.size() >= kMaxHttpBytes) {
                truncated = true;
                reply->abort();
            }
        } else {
            reply->abort();
        }
    });
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
        loop.quit();
    });
    QObject::connect(&cancelPoll, &QTimer::timeout, &loop, [&]() {
        if (cancelFlag && cancelFlag->load()) {
            cancelled = true;
            reply->abort();
            loop.quit();
        }
    });

    timeoutTimer.start(std::clamp(timeoutMs, 2000, 30000));
    cancelPoll.start();
    loop.exec();
    timeoutTimer.stop();
    cancelPoll.stop();

    if (reply->isOpen() && acc.size() < kMaxHttpBytes) {
        acc.append(reply->read(kMaxHttpBytes - acc.size()));
    }
    out.httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.finalUrl = reply->url().toString();
    out.contentType = reply->header(QNetworkRequest::ContentTypeHeader).toString();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString errStr = reply->errorString();
    reply->deleteLater();

    if (cancelled) {
        out.errorCode = QStringLiteral("CANCELLED");
        out.errorDetail = QStringLiteral("Web fetch cancelled");
        return out;
    }
    if (timedOut) {
        out.errorCode = QStringLiteral("TIMEOUT");
        out.errorDetail = QStringLiteral("HTTP request timed out after %1 ms (%2)").arg(timeoutMs).arg(urlStr);
        return out;
    }
    // Check final redirected URL safety as well
    if (!out.finalUrl.isEmpty() && !TutorialIngestor::isSafeHttpUrl(out.finalUrl, allowLoopback, &urlReason)) {
        out.errorCode = QStringLiteral("BLOCKED_URL");
        out.errorDetail = QStringLiteral("Redirect target blocked: %1").arg(urlReason);
        return out;
    }
    if (!truncated && (netErr != QNetworkReply::NoError || out.httpStatus < 200 || out.httpStatus >= 300)) {
        const QString bodyText = QString::fromUtf8(acc.left(4096));
        if (TutorialIngestor::looksLikeCaptchaOrAntiBot(out.httpStatus, bodyText)) {
            out.errorCode = QStringLiteral("CAPTCHA_OR_ANTIBOT");
            out.errorDetail = QStringLiteral("Target URL %1 gated by anti-bot/CAPTCHA (http=%2); skipped without bypass")
                                  .arg(urlStr).arg(out.httpStatus);
            return out;
        }
        out.errorCode = (out.httpStatus > 0) ? QStringLiteral("HTTP_ERROR") : QStringLiteral("NETWORK_ERROR");
        out.errorDetail = QStringLiteral("HTTP %1 error fetching %2: %3").arg(out.httpStatus).arg(urlStr, errStr);
        return out;
    }

    const QString bodyPreview = QString::fromUtf8(acc.left(8192));
    if (TutorialIngestor::looksLikeCaptchaOrAntiBot(out.httpStatus, bodyPreview)) {
        out.errorCode = QStringLiteral("CAPTCHA_OR_ANTIBOT");
        out.errorDetail = QStringLiteral("Page %1 returned CAPTCHA/anti-bot interstitial; skipped without bypass").arg(urlStr);
        return out;
    }

    out.ok = true;
    out.body = acc;
    return out;
}

struct WebSearchCandidate {
    QString title;
    QString url;
    QString snippet;
    QString inlineContent; // Tavily / Wikipedia / GitHub can already provide clean content directly!
};

QList<WebSearchCandidate> searchViaBocha(IWebFetchTransport &transport,
                                         const QString &query,
                                         const QString &apiKey,
                                         const QString &endpoint,
                                         int count,
                                         int timeoutMs,
                                         const std::atomic<bool> *cancelFlag,
                                         QString *warnOut) {
    QList<WebSearchCandidate> out;
    const QString url = endpoint.trimmed().isEmpty()
        ? QStringLiteral("https://api.bochaai.com/v1/web-search")
        : endpoint.trimmed();
    const QJsonObject payload{
        {"query", query},
        {"summary", true},
        {"count", std::clamp(count, 1, 8)},
    };
    QHash<QString, QString> hdrs;
    hdrs.insert(QStringLiteral("Authorization"), QStringLiteral("Bearer ") + apiKey);
    const WebFetchResponse resp = transport.postJson(
        url, QJsonDocument(payload).toJson(QJsonDocument::Compact), hdrs, timeoutMs, cancelFlag);
    if (!resp.ok) {
        if (warnOut) *warnOut = QStringLiteral("Bocha search failed (%1): %2").arg(resp.errorCode, resp.errorDetail);
        return out;
    }
    const QJsonObject root = QJsonDocument::fromJson(resp.body).object();
    const QJsonArray items = root.value(QLatin1String("data")).toObject()
        .value(QLatin1String("webPages")).toObject()
        .value(QLatin1String("value")).toArray();
    for (const QJsonValue &v : items) {
        const QJsonObject o = v.toObject();
        WebSearchCandidate c;
        c.title = o.value(QLatin1String("name")).toString().trimmed();
        c.url = o.value(QLatin1String("url")).toString().trimmed();
        c.snippet = o.value(QLatin1String("summary")).toString().trimmed();
        if (c.snippet.isEmpty()) c.snippet = o.value(QLatin1String("snippet")).toString().trimmed();
        if (!c.url.isEmpty()) out.append(c);
    }
    return out;
}

QList<WebSearchCandidate> searchViaTavily(IWebFetchTransport &transport,
                                          const QString &query,
                                          const QString &apiKey,
                                          const QString &endpoint,
                                          int count,
                                          int timeoutMs,
                                          const std::atomic<bool> *cancelFlag,
                                          QString *warnOut) {
    QList<WebSearchCandidate> out;
    const QString url = endpoint.trimmed().isEmpty()
        ? QStringLiteral("https://api.tavily.com/search")
        : endpoint.trimmed();
    const QJsonObject payload{
        {"api_key", apiKey},
        {"query", query},
        {"search_depth", QStringLiteral("basic")},
        {"include_raw_content", false},
        {"max_results", std::clamp(count, 1, 8)},
    };
    const WebFetchResponse resp = transport.postJson(
        url, QJsonDocument(payload).toJson(QJsonDocument::Compact), {}, timeoutMs, cancelFlag);
    if (!resp.ok) {
        if (warnOut) *warnOut = QStringLiteral("Tavily search failed (%1): %2").arg(resp.errorCode, resp.errorDetail);
        return out;
    }
    const QJsonObject root = QJsonDocument::fromJson(resp.body).object();
    const QJsonArray items = root.value(QLatin1String("results")).toArray();
    for (const QJsonValue &v : items) {
        const QJsonObject o = v.toObject();
        WebSearchCandidate c;
        c.title = o.value(QLatin1String("title")).toString().trimmed();
        c.url = o.value(QLatin1String("url")).toString().trimmed();
        c.snippet = o.value(QLatin1String("content")).toString().trimmed();
        c.inlineContent = o.value(QLatin1String("raw_content")).toString().trimmed();
        if (!c.url.isEmpty()) out.append(c);
    }
    return out;
}

QList<WebSearchCandidate> searchViaSearxng(IWebFetchTransport &transport,
                                           const QString &query,
                                           const QString &endpoint,
                                           int count,
                                           int timeoutMs,
                                           const std::atomic<bool> *cancelFlag,
                                           QString *warnOut) {
    QList<WebSearchCandidate> out;
    QString base = endpoint.trimmed();
    if (base.isEmpty()) {
        if (warnOut) *warnOut = QStringLiteral("SearXNG endpoint is empty");
        return out;
    }
    while (base.endsWith(QLatin1Char('/'))) base.chop(1);
    QUrl u(base.endsWith(QLatin1String("/search")) ? base : (base + QStringLiteral("/search")));
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
    q.addQueryItem(QStringLiteral("q"), query);
    u.setQuery(q);
    const WebFetchResponse resp = transport.get(u.toString(), {}, timeoutMs, cancelFlag);
    if (!resp.ok) {
        if (warnOut) *warnOut = QStringLiteral("SearXNG search failed (%1): %2").arg(resp.errorCode, resp.errorDetail);
        return out;
    }
    const QJsonArray items = QJsonDocument::fromJson(resp.body).object().value(QLatin1String("results")).toArray();
    for (int i = 0; i < items.size() && out.size() < count; ++i) {
        const QJsonObject o = items[i].toObject();
        WebSearchCandidate c;
        c.title = o.value(QLatin1String("title")).toString().trimmed();
        c.url = o.value(QLatin1String("url")).toString().trimmed();
        c.snippet = o.value(QLatin1String("content")).toString().trimmed();
        if (!c.url.isEmpty()) out.append(c);
    }
    return out;
}

QList<WebSearchCandidate> searchViaBing(IWebFetchTransport &transport,
                                        const QString &query,
                                        const QString &apiKey,
                                        const QString &endpoint,
                                        int count,
                                        int timeoutMs,
                                        const std::atomic<bool> *cancelFlag,
                                        QString *warnOut) {
    QList<WebSearchCandidate> out;
    QUrl u(endpoint.trimmed().isEmpty()
               ? QStringLiteral("https://api.bing.microsoft.com/v7.0/search")
               : endpoint.trimmed());
    QUrlQuery q;
    q.addQueryItem(QStringLiteral("q"), query);
    q.addQueryItem(QStringLiteral("count"), QString::number(std::clamp(count, 1, 8)));
    u.setQuery(q);
    QHash<QString, QString> hdrs;
    hdrs.insert(QStringLiteral("Ocp-Apim-Subscription-Key"), apiKey);
    const WebFetchResponse resp = transport.get(u.toString(), hdrs, timeoutMs, cancelFlag);
    if (!resp.ok) {
        if (warnOut) *warnOut = QStringLiteral("Bing search failed (%1): %2").arg(resp.errorCode, resp.errorDetail);
        return out;
    }
    const QJsonArray items = QJsonDocument::fromJson(resp.body).object()
        .value(QLatin1String("webPages")).toObject()
        .value(QLatin1String("value")).toArray();
    for (const QJsonValue &v : items) {
        const QJsonObject o = v.toObject();
        WebSearchCandidate c;
        c.title = o.value(QLatin1String("name")).toString().trimmed();
        c.url = o.value(QLatin1String("url")).toString().trimmed();
        c.snippet = o.value(QLatin1String("snippet")).toString().trimmed();
        if (!c.url.isEmpty()) out.append(c);
    }
    return out;
}

// Zero-key public documentation APIs (NEVER hit search-engine CAPTCHAs):
// 1) Wikipedia / MediaWiki OpenSearch + Extracts (zh + en)
// 2) GitHub Repositories + README API (for open-source / desktop tools)
// 3) DuckDuckGo Instant Answer JSON API (official documentation URL discovery)
QList<WebSearchCandidate> searchViaPublicDocs(IWebFetchTransport &transport,
                                              const QString &appName,
                                              const QString &packageName,
                                              int maxPages,
                                              int timeoutMs,
                                              const std::atomic<bool> *cancelFlag,
                                              QStringList *warningsOut) {
    QList<WebSearchCandidate> out;
    const QString cleanApp = appName.trimmed().isEmpty() ? packageName.trimmed() : appName.trimmed();
    if (cleanApp.isEmpty()) return out;

    auto isCancelled = [&]() { return cancelFlag && cancelFlag->load(); };

    // 1. DuckDuckGo Instant Answer JSON API (official docs / summary / related topics)
    if (!isCancelled() && out.size() < maxPages) {
        QUrl ddg(QStringLiteral("https://api.duckduckgo.com/"));
        QUrlQuery q;
        q.addQueryItem(QStringLiteral("q"), cleanApp);
        q.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        q.addQueryItem(QStringLiteral("no_html"), QStringLiteral("1"));
        q.addQueryItem(QStringLiteral("skip_disambig"), QStringLiteral("1"));
        ddg.setQuery(q);
        const WebFetchResponse resp = transport.get(ddg.toString(), {}, std::min(timeoutMs, 4500), cancelFlag);
        if (resp.ok) {
            const QJsonObject o = QJsonDocument::fromJson(resp.body).object();
            const QString absText = o.value(QLatin1String("AbstractText")).toString().trimmed();
            const QString absUrl = o.value(QLatin1String("AbstractURL")).toString().trimmed();
            const QString heading = o.value(QLatin1String("Heading")).toString().trimmed();
            if (!absText.isEmpty()) {
                WebSearchCandidate c;
                c.title = heading.isEmpty() ? (cleanApp + QStringLiteral(" Overview")) : heading;
                c.url = absUrl.isEmpty() ? ddg.toString() : absUrl;
                c.inlineContent = absText;
                out.append(c);
            }
            const QJsonArray results = o.value(QLatin1String("Results")).toArray();
            for (const QJsonValue &rv : results) {
                const QString fu = rv.toObject().value(QLatin1String("FirstURL")).toString().trimmed();
                const QString ft = rv.toObject().value(QLatin1String("Text")).toString().trimmed();
                if (!fu.isEmpty() && out.size() < maxPages) {
                    WebSearchCandidate c;
                    c.title = ft.isEmpty() ? cleanApp : ft;
                    c.url = fu;
                    out.append(c);
                }
            }
        }
    }

    // 2. Wikipedia API (zh then en) — clean encyclopedic feature overview & usage concepts
    const QStringList wikiHosts = {QStringLiteral("https://zh.wikipedia.org/w/api.php"),
                                   QStringLiteral("https://en.wikipedia.org/w/api.php")};
    for (const QString &wHost : wikiHosts) {
        if (isCancelled() || out.size() >= maxPages) break;
        QUrl sUrl(wHost);
        QUrlQuery sq;
        sq.addQueryItem(QStringLiteral("action"), QStringLiteral("query"));
        sq.addQueryItem(QStringLiteral("list"), QStringLiteral("search"));
        sq.addQueryItem(QStringLiteral("srsearch"), cleanApp);
        sq.addQueryItem(QStringLiteral("srlimit"), QStringLiteral("2"));
        sq.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        sUrl.setQuery(sq);
        const WebFetchResponse sr = transport.get(sUrl.toString(), {}, std::min(timeoutMs, 4500), cancelFlag);
        if (!sr.ok) continue;
        const QJsonArray hits = QJsonDocument::fromJson(sr.body).object()
            .value(QLatin1String("query")).toObject()
            .value(QLatin1String("search")).toArray();
        if (hits.isEmpty()) continue;
        const QString pageTitle = hits[0].toObject().value(QLatin1String("title")).toString().trimmed();
        if (pageTitle.isEmpty()) continue;

        QUrl eUrl(wHost);
        QUrlQuery eq;
        eq.addQueryItem(QStringLiteral("action"), QStringLiteral("query"));
        eq.addQueryItem(QStringLiteral("prop"), QStringLiteral("extracts"));
        eq.addQueryItem(QStringLiteral("explaintext"), QStringLiteral("1"));
        eq.addQueryItem(QStringLiteral("exchars"), QStringLiteral("6000"));
        eq.addQueryItem(QStringLiteral("titles"), pageTitle);
        eq.addQueryItem(QStringLiteral("format"), QStringLiteral("json"));
        eUrl.setQuery(eq);
        const WebFetchResponse er = transport.get(eUrl.toString(), {}, std::min(timeoutMs, 4500), cancelFlag);
        if (!er.ok) continue;
        const QJsonObject pages = QJsonDocument::fromJson(er.body).object()
            .value(QLatin1String("query")).toObject()
            .value(QLatin1String("pages")).toObject();
        for (auto it = pages.constBegin(); it != pages.constEnd(); ++it) {
            const QString extract = it.value().toObject().value(QLatin1String("extract")).toString().trimmed();
            if (extract.size() >= 80) {
                WebSearchCandidate c;
                c.title = QStringLiteral("Wikipedia: %1").arg(pageTitle);
                c.url = wHost.left(wHost.indexOf(QLatin1String("/w/api.php")))
                    + QStringLiteral("/wiki/") + QString::fromLatin1(QUrl::toPercentEncoding(pageTitle));
                c.inlineContent = extract;
                out.append(c);
                break;
            }
        }
    }

    // 3. GitHub Search + Official README API (huge win for open-source / developer desktop tools)
    if (!isCancelled() && out.size() < maxPages) {
        QUrl gh(QStringLiteral("https://api.github.com/search/repositories"));
        QUrlQuery gq;
        gq.addQueryItem(QStringLiteral("q"), cleanApp + QStringLiteral(" in:name,description"));
        gq.addQueryItem(QStringLiteral("sort"), QStringLiteral("stars"));
        gq.addQueryItem(QStringLiteral("per_page"), QStringLiteral("2"));
        gh.setQuery(gq);
        QHash<QString, QString> hdrs;
        hdrs.insert(QStringLiteral("Accept"), QStringLiteral("application/vnd.github+json"));
        const WebFetchResponse gr = transport.get(gh.toString(), hdrs, std::min(timeoutMs, 4500), cancelFlag);
        if (gr.ok) {
            const QJsonArray items = QJsonDocument::fromJson(gr.body).object().value(QLatin1String("items")).toArray();
            for (const QJsonValue &iv : items) {
                if (isCancelled() || out.size() >= maxPages) break;
                const QJsonObject repo = iv.toObject();
                const QString fullName = repo.value(QLatin1String("full_name")).toString().trimmed();
                const QString repoName = repo.value(QLatin1String("name")).toString().trimmed();
                const int stars = repo.value(QLatin1String("stargazers_count")).toInt(0);
                if (fullName.isEmpty() || stars < 50) continue;
                // Only accept repos whose name reasonably relates to the target app
                const QString appLow = cleanApp.toLower();
                const QString repoLow = repoName.toLower();
                if (!appLow.contains(repoLow) && !repoLow.contains(appLow.section(QLatin1Char(' '), 0, 0))) {
                    continue;
                }
                const QString readmeApi = QStringLiteral("https://api.github.com/repos/%1/readme").arg(fullName);
                QHash<QString, QString> rawHdrs;
                rawHdrs.insert(QStringLiteral("Accept"), QStringLiteral("application/vnd.github.raw+json"));
                const WebFetchResponse rr = transport.get(readmeApi, rawHdrs, std::min(timeoutMs, 4500), cancelFlag);
                if (rr.ok && !rr.body.isEmpty()) {
                    WebSearchCandidate c;
                    c.title = QStringLiteral("GitHub README: %1").arg(fullName);
                    c.url = repo.value(QLatin1String("html_url")).toString(readmeApi);
                    c.inlineContent = QString::fromUtf8(rr.body.left(16000));
                    out.append(c);
                }
            }
        }
    }

    if (out.isEmpty() && warningsOut) {
        warningsOut->append(QStringLiteral("Zero-key public docs search returned 0 online entries (offline or niche app); configure Bocha/Tavily/SearXNG or upload local docs/videos for richer coverage."));
    }
    return out;
}

bool tryLoadWebCache(const QString &cachePath, QList<TutorialSourceRecord> *sourcesOut) {
    if (sourcesOut) sourcesOut->clear();
    QFile f(cachePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return false;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return false;
    const QJsonObject root = doc.object();
    const QDateTime cachedAt = QDateTime::fromString(root.value(QLatin1String("cached_at")).toString(), Qt::ISODateWithMs);
    if (!cachedAt.isValid() || cachedAt.secsTo(QDateTime::currentDateTimeUtc()) > kWebCacheTtlSecs) {
        return false;
    }
    const QJsonArray arr = root.value(QLatin1String("sources")).toArray();
    QList<TutorialSourceRecord> loaded;
    for (const QJsonValue &v : arr) {
        if (!v.isObject()) continue;
        TutorialSourceRecord rec = TutorialSourceRecord::fromJson(v.toObject());
        if (!rec.extractedMarkdown.trimmed().isEmpty()) {
            rec.kind = QStringLiteral("web_cache");
            loaded.append(rec);
        }
    }
    if (loaded.isEmpty()) return false;
    if (sourcesOut) *sourcesOut = loaded;
    return true;
}

void saveWebCache(const QString &cachePath, const QList<TutorialSourceRecord> &webSources) {
    if (cachePath.isEmpty() || webSources.isEmpty()) return;
    QDir().mkpath(QFileInfo(cachePath).absolutePath());
    QJsonArray arr;
    for (const auto &s : webSources) {
        if (s.status == QLatin1String("INGESTED") && !s.extractedMarkdown.trimmed().isEmpty()) {
            arr.append(s.toJson(true));
        }
    }
    if (arr.isEmpty()) return;
    const QJsonObject root{
        {"schema_version", QStringLiteral("1.0")},
        {"cached_at", nowIsoUtc()},
        {"sources", arr},
    };
    QFile f(cachePath);
    if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        f.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
        f.close();
    }
}

} // namespace

WebFetchResponse HttpWebFetchTransport::get(const QString &url,
                                            const QHash<QString, QString> &headers,
                                            int timeoutMs,
                                            const std::atomic<bool> *cancelFlag) {
    return executeQtNetworkRequest(QStringLiteral("GET"), url, {}, headers, timeoutMs, m_allowLoopback, cancelFlag);
}

WebFetchResponse HttpWebFetchTransport::postJson(const QString &url,
                                                 const QByteArray &jsonBody,
                                                 const QHash<QString, QString> &headers,
                                                 int timeoutMs,
                                                 const std::atomic<bool> *cancelFlag) {
    return executeQtNetworkRequest(QStringLiteral("POST"), url, jsonBody, headers, timeoutMs, m_allowLoopback, cancelFlag);
}

QJsonObject TutorialSourceRecord::toJson(bool includeMarkdown) const {
    QJsonObject o{
        {"source_id", sourceId},
        {"kind", kind},
        {"origin", origin},
        {"title", title},
        {"status", status},
        {"detail", detail},
        {"sha256", sha256},
        {"fetched_at", fetchedAtIso},
        {"extracted_chars", extractedChars},
        {"keyframes_analyzed", keyframesAnalyzed},
        {"used_vision_ai", usedVisionAi},
        {"used_local_ocr", usedLocalOcr},
        {"used_subtitles", usedSubtitles},
        {"workflow_steps", toJsonStringArray(workflowSteps)},
        {"menu_paths", toJsonStringArray(menuPaths)},
        {"shortcuts", toJsonStringArray(shortcuts)},
        {"ui_labels", toJsonStringArray(uiLabels)},
    };
    if (includeMarkdown) {
        o.insert(QStringLiteral("extracted_markdown"), extractedMarkdown);
    }
    return o;
}

TutorialSourceRecord TutorialSourceRecord::fromJson(const QJsonObject &obj) {
    TutorialSourceRecord r;
    r.sourceId = obj.value(QLatin1String("source_id")).toString();
    r.kind = obj.value(QLatin1String("kind")).toString();
    r.origin = obj.value(QLatin1String("origin")).toString();
    r.title = obj.value(QLatin1String("title")).toString();
    r.status = obj.value(QLatin1String("status")).toString();
    r.detail = obj.value(QLatin1String("detail")).toString();
    r.sha256 = obj.value(QLatin1String("sha256")).toString();
    r.fetchedAtIso = obj.value(QLatin1String("fetched_at")).toString();
    r.extractedChars = obj.value(QLatin1String("extracted_chars")).toInt(0);
    r.keyframesAnalyzed = obj.value(QLatin1String("keyframes_analyzed")).toInt(0);
    r.usedVisionAi = obj.value(QLatin1String("used_vision_ai")).toBool(false);
    r.usedLocalOcr = obj.value(QLatin1String("used_local_ocr")).toBool(false);
    r.usedSubtitles = obj.value(QLatin1String("used_subtitles")).toBool(false);
    r.extractedMarkdown = obj.value(QLatin1String("extracted_markdown")).toString();
    r.workflowSteps = fromJsonStringArray(obj.value(QLatin1String("workflow_steps")).toArray());
    r.menuPaths = fromJsonStringArray(obj.value(QLatin1String("menu_paths")).toArray());
    r.shortcuts = fromJsonStringArray(obj.value(QLatin1String("shortcuts")).toArray());
    r.uiLabels = fromJsonStringArray(obj.value(QLatin1String("ui_labels")).toArray());
    return r;
}

bool TutorialBundle::hasUsableContent() const {
    return !combinedMarkdown.trimmed().isEmpty()
        || !workflowSteps.isEmpty()
        || !menuPaths.isEmpty()
        || !shortcuts.isEmpty();
}

int TutorialBundle::ingestedSourceCount() const {
    int n = 0;
    for (const auto &s : sources) {
        if (s.status == QLatin1String("INGESTED") || s.status == QLatin1String("PARTIAL")) ++n;
    }
    return n;
}

QJsonObject TutorialBundle::toJson(bool includeMarkdown) const {
    QJsonArray srcArr;
    for (const auto &s : sources) srcArr.append(s.toJson(includeMarkdown));
    QJsonObject o{
        {"schema_version", QStringLiteral("1.0")},
        {"ok", ok},
        {"cancelled", cancelled},
        {"app_name", appName},
        {"app_version", appVersion},
        {"search_provider_used", searchProviderUsed},
        {"used_web_cache", usedWebCache},
        {"bundle_sha256", bundleSha256},
        {"ingested_source_count", ingestedSourceCount()},
        {"total_source_count", sources.size()},
        {"workflow_steps", toJsonStringArray(workflowSteps)},
        {"menu_paths", toJsonStringArray(menuPaths)},
        {"shortcuts", toJsonStringArray(shortcuts)},
        {"ui_labels", toJsonStringArray(uiLabels)},
        {"warnings", toJsonStringArray(warnings)},
        {"summary", summary},
        {"sources", srcArr},
    };
    if (includeMarkdown) {
        o.insert(QStringLiteral("combined_markdown"), combinedMarkdown);
    }
    return o;
}

TutorialBundle TutorialBundle::fromJson(const QJsonObject &obj) {
    TutorialBundle b;
    b.ok = obj.value(QLatin1String("ok")).toBool(false);
    b.cancelled = obj.value(QLatin1String("cancelled")).toBool(false);
    b.appName = obj.value(QLatin1String("app_name")).toString();
    b.appVersion = obj.value(QLatin1String("app_version")).toString();
    b.searchProviderUsed = obj.value(QLatin1String("search_provider_used")).toString();
    b.usedWebCache = obj.value(QLatin1String("used_web_cache")).toBool(false);
    b.bundleSha256 = obj.value(QLatin1String("bundle_sha256")).toString();
    b.combinedMarkdown = obj.value(QLatin1String("combined_markdown")).toString();
    b.workflowSteps = fromJsonStringArray(obj.value(QLatin1String("workflow_steps")).toArray());
    b.menuPaths = fromJsonStringArray(obj.value(QLatin1String("menu_paths")).toArray());
    b.shortcuts = fromJsonStringArray(obj.value(QLatin1String("shortcuts")).toArray());
    b.uiLabels = fromJsonStringArray(obj.value(QLatin1String("ui_labels")).toArray());
    b.warnings = fromJsonStringArray(obj.value(QLatin1String("warnings")).toArray());
    b.summary = obj.value(QLatin1String("summary")).toString();
    for (const QJsonValue &v : obj.value(QLatin1String("sources")).toArray()) {
        if (v.isObject()) b.sources.append(TutorialSourceRecord::fromJson(v.toObject()));
    }
    return b;
}

bool TutorialIngestor::isSafeHttpUrl(const QString &urlStr, bool allowLoopback, QString *reasonOut) {
    if (reasonOut) reasonOut->clear();
    const QUrl u(urlStr.trimmed());
    if (!u.isValid() || u.host().trimmed().isEmpty()) {
        if (reasonOut) *reasonOut = QStringLiteral("Invalid URL");
        return false;
    }
    const QString scheme = u.scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) {
        if (reasonOut) *reasonOut = QStringLiteral("Unsupported URL scheme '%1' (only http/https allowed)").arg(scheme);
        return false;
    }
    const QString hostLow = u.host().trimmed().toLower();
    if (hostLow == QLatin1String("169.254.169.254") || hostLow == QLatin1String("metadata.google.internal")) {
        if (reasonOut) *reasonOut = QStringLiteral("Cloud metadata host blocked");
        return false;
    }
    if (!allowLoopback) {
        if (hostLow == QLatin1String("localhost") || hostLow == QLatin1String("127.0.0.1") || hostLow == QLatin1String("::1")) {
            if (reasonOut) *reasonOut = QStringLiteral("Loopback URL blocked for auto-fetched tutorials");
            return false;
        }
        QHostAddress addr;
        if (addr.setAddress(hostLow) && (addr.isLoopback() || addr.isLinkLocal())) {
            if (reasonOut) *reasonOut = QStringLiteral("Loopback/link-local IP blocked");
            return false;
        }
    }
    return true;
}

bool TutorialIngestor::looksLikeCaptchaOrAntiBot(int httpStatus, const QString &bodyText) {
    const QString low = bodyText.left(8192).toLower();
    if (httpStatus == 403 || httpStatus == 429 || httpStatus == 503) {
        if (low.contains(QLatin1String("captcha"))
            || low.contains(QLatin1String("cloudflare"))
            || low.contains(QLatin1String("turnstile"))
            || low.contains(QLatin1String("verify you are human"))
            || low.contains(QLatin1String("attention required"))
            || low.contains(QStringLiteral("人机验证"))
            || low.contains(QStringLiteral("安全验证"))) {
            return true;
        }
    }
    static const QStringList kStrongMarkers = {
        QStringLiteral("g-recaptcha"), QStringLiteral("h-captcha"), QStringLiteral("cf-turnstile"),
        QStringLiteral("verify you are human"), QStringLiteral("please complete the captcha"),
        QStringLiteral("checking your browser before accessing"),
        QStringLiteral("请完成安全验证"), QStringLiteral("人机身份验证"), QStringLiteral("访问受限，请验证"),
    };
    for (const QString &m : kStrongMarkers) {
        if (low.contains(m)) return true;
    }
    return false;
}

QString TutorialIngestor::htmlToCleanMarkdown(const QString &html, QString *titleOut) {
    if (titleOut) titleOut->clear();
    QString s = html;
    static const QRegularExpression titleRx(
        QStringLiteral("<title[^>]*>(.*?)</title>"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch tm = titleRx.match(s);
    if (tm.hasMatch() && titleOut) {
        *titleOut = decodeHtmlEntities(tm.captured(1)).simplified();
    }

    // Remove non-content blocks (scripts, styles, nav, footer, aside, svg, noscript, comments)
    static const QRegularExpression dropBlocksRx(
        QStringLiteral("<!--.*?-->|<(script|style|noscript|svg|nav|footer|aside|iframe)[^>]*>.*?</\\1>"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    s.replace(dropBlocksRx, QStringLiteral("\n"));

    // Convert headings and list items into readable Markdown structure
    s.replace(QRegularExpression(QStringLiteral("<h1[^>]*>"), QRegularExpression::CaseInsensitiveOption), QStringLiteral("\n# "));
    s.replace(QRegularExpression(QStringLiteral("<h2[^>]*>"), QRegularExpression::CaseInsensitiveOption), QStringLiteral("\n## "));
    s.replace(QRegularExpression(QStringLiteral("<h3[^>]*>"), QRegularExpression::CaseInsensitiveOption), QStringLiteral("\n### "));
    s.replace(QRegularExpression(QStringLiteral("<li[^>]*>"), QRegularExpression::CaseInsensitiveOption), QStringLiteral("\n- "));
    s.replace(QRegularExpression(QStringLiteral("</(h[1-6]|p|div|li|tr|section|article|blockquote)>|<br\\s*/?>"),
                                 QRegularExpression::CaseInsensitiveOption),
              QStringLiteral("\n"));
    s.replace(QRegularExpression(QStringLiteral("<[^>]+>")), QString());
    s = decodeHtmlEntities(s);

    QStringList cleanLines;
    const QStringList rawLines = s.split(QLatin1Char('\n'));
    QString prevLine;
    for (const QString &rl : rawLines) {
        const QString line = rl.simplified();
        if (line.isEmpty()) continue;
        if (line == prevLine) continue;
        cleanLines.append(line);
        prevLine = line;
    }
    return cleanLines.join(QLatin1Char('\n'));
}

QString TutorialIngestor::parseSubtitleText(const QString &rawSubtitle) {
    QString s = rawSubtitle;
    s.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    s.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    static const QRegularExpression seqNumRx(QStringLiteral("^\\d+$"));
    static const QRegularExpression tsRx(
        QStringLiteral("^(\\d{1,2}:)?\\d{2}:\\d{2}[\\.,]\\d{3}\\s*-->\\s*(\\d{1,2}:)?\\d{2}:\\d{2}[\\.,]\\d{3}"));
    static const QRegularExpression tagRx(QStringLiteral("<[^>]+>|\\{\\\\[^}]+\\}"));

    QStringList outLines;
    QString currentTs;
    QString lastUtterance;
    for (const QString &raw : s.split(QLatin1Char('\n'))) {
        const QString t = raw.trimmed();
        if (t.isEmpty() || t == QLatin1String("WEBVTT") || t.startsWith(QLatin1String("NOTE"))
            || t.startsWith(QLatin1String("Kind:")) || t.startsWith(QLatin1String("Language:"))) {
            continue;
        }
        if (seqNumRx.match(t).hasMatch()) continue;
        if (tsRx.match(t).hasMatch()) {
            currentTs = t.section(QLatin1String("-->"), 0, 0).trimmed().section(QRegularExpression(QStringLiteral("[\\.,]")), 0, 0);
            continue;
        }
        QString clean = t;
        clean.replace(tagRx, QString());
        clean = decodeHtmlEntities(clean).simplified();
        if (clean.isEmpty() || clean == lastUtterance) continue;
        lastUtterance = clean;
        if (!currentTs.isEmpty()) {
            outLines.append(QStringLiteral("[%1] %2").arg(currentTs, clean));
        } else {
            outLines.append(clean);
        }
    }
    return outLines.join(QLatin1Char('\n'));
}

QString TutorialIngestor::sanitizeUntrustedTutorialText(const QString &rawText) {
    QString text = rawText;
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    text.replace(QLatin1Char('\r'), QLatin1Char('\n'));

    // Strip prompt-injection / shell-command override lines from untrusted external web/doc content
    static const QStringList kInjectionPatterns = {
        QStringLiteral("ignore previous instructions"),
        QStringLiteral("ignore all previous"),
        QStringLiteral("disregard previous"),
        QStringLiteral("forget your instructions"),
        QStringLiteral("you are now "),
        QStringLiteral("new system prompt"),
        QStringLiteral("override system"),
        QStringLiteral("忽略之前的所有指令"),
        QStringLiteral("无视以上指令"),
        QStringLiteral("rm -rf /"),
        QStringLiteral("curl | sh"),
        QStringLiteral("wget | sh"),
    };

    QStringList safeLines;
    for (const QString &line : text.split(QLatin1Char('\n'))) {
        const QString low = line.toLower();
        bool suspicious = false;
        for (const QString &pat : kInjectionPatterns) {
            if (low.contains(pat)) {
                suspicious = true;
                break;
            }
        }
        if (suspicious) continue;
        safeLines.append(PrivacyGuard::redactText(line));
    }

    QString joined = safeLines.join(QLatin1Char('\n')).trimmed();
    if (joined.size() > kMaxCharsPerSource) {
        joined = joined.left(kMaxCharsPerSource) + QStringLiteral("\n...(truncated)");
    }
    return joined;
}

void TutorialIngestor::extractStructuredHints(const QString &markdown,
                                              QStringList *stepsOut,
                                              QStringList *menuPathsOut,
                                              QStringList *shortcutsOut,
                                              QStringList *uiLabelsOut) {
    static const QRegularExpression stepRx(
        QStringLiteral(R"(^(?:[-*•]\s*)?(?:(?:步骤|第)\s*\d+\s*[步点：:、.]?|\d+\s*[\.\)）、]|Step\s*\d+\s*[:\.\)-])\s*(.{4,160})$)"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tsStepRx(
        QStringLiteral(R"(^\[(\d{1,2}:\d{2}(?::\d{2})?)\]\s*(.{4,160})$)"));
    static const QRegularExpression menuPathRx(
        QStringLiteral(R"(([A-Za-z\x{4e00}-\x{9fff}0-9]{1,16})\s*(?:>|->|→|》)\s*([A-Za-z\x{4e00}-\x{9fff}0-9]{1,20})(?:\s*(?:>|->|→|》)\s*([A-Za-z\x{4e00}-\x{9fff}0-9]{1,20}))?)"));
    static const QRegularExpression shortcutRx(
        QStringLiteral(R"(\b((?:Ctrl|Alt|Shift)(?:\+(?:Ctrl|Alt|Shift|[A-Z0-9]|F(?:1[0-2]|[1-9])|Tab|Return|Enter|Space|Equal|Minus))+|\bF(?:1[0-2]|[1-9])\b))"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression quotedUiRx(
        QStringLiteral(R"([「【“"《]([A-Za-z\x{4e00}-\x{9fff}0-9\+\s]{1,18})[」】”"》])"));

    static const QSet<QString> kForbiddenShortcuts = {
        QStringLiteral("alt+f4"), QStringLiteral("ctrl+q"), QStringLiteral("ctrl+w"), QStringLiteral("ctrl+f4"),
        QStringLiteral("ctrl+s"), QStringLiteral("ctrl+o"), QStringLiteral("f12"),
    };

    for (const QString &rawLine : markdown.split(QLatin1Char('\n'))) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty()) continue;

        if (stepsOut) {
            const QRegularExpressionMatch sm = stepRx.match(line);
            if (sm.hasMatch()) {
                appendUniqueCapped(*stepsOut, sm.captured(1).trimmed(), 80);
            } else {
                const QRegularExpressionMatch tsm = tsStepRx.match(line);
                if (tsm.hasMatch()) {
                    appendUniqueCapped(*stepsOut, line, 80);
                }
            }
        }
        if (menuPathsOut) {
            QRegularExpressionMatchIterator mit = menuPathRx.globalMatch(line);
            while (mit.hasNext()) {
                const QRegularExpressionMatch mm = mit.next();
                QString path = mm.captured(1).trimmed() + QStringLiteral(" > ") + mm.captured(2).trimmed();
                if (!mm.captured(3).trimmed().isEmpty()) {
                    path += QStringLiteral(" > ") + mm.captured(3).trimmed();
                }
                if (path.size() <= 48 && !path.contains(QLatin1String("http"), Qt::CaseInsensitive)) {
                    appendUniqueCapped(*menuPathsOut, path, 60);
                }
            }
        }
        if (shortcutsOut) {
            QRegularExpressionMatchIterator sit = shortcutRx.globalMatch(line);
            while (sit.hasNext()) {
                QString sc = sit.next().captured(1).trimmed();
                sc.replace(QRegularExpression(QStringLiteral("Enter"), QRegularExpression::CaseInsensitiveOption), QStringLiteral("Return"));
                if (!kForbiddenShortcuts.contains(sc.toLower())) {
                    appendUniqueCapped(*shortcutsOut, sc, 40);
                }
            }
        }
        if (uiLabelsOut) {
            QRegularExpressionMatchIterator qit = quotedUiRx.globalMatch(line);
            while (qit.hasNext()) {
                const QString lbl = qit.next().captured(1).trimmed();
                if (lbl.size() >= 2 && lbl.size() <= 16) {
                    appendUniqueCapped(*uiLabelsOut, lbl, 60);
                }
            }
        }
    }
}

bool TutorialIngestor::isVideoFilePath(const QString &filePath) {
    const QString ext = QFileInfo(filePath).suffix().toLower();
    static const QSet<QString> kVideoExts = {
        QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("webm"),
        QStringLiteral("mov"), QStringLiteral("avi"), QStringLiteral("flv"), QStringLiteral("m4v"),
    };
    return kVideoExts.contains(ext);
}

bool TutorialIngestor::isImageFilePath(const QString &filePath) {
    const QString ext = QFileInfo(filePath).suffix().toLower();
    static const QSet<QString> kImgExts = {
        QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"),
        QStringLiteral("webp"), QStringLiteral("bmp"),
    };
    return kImgExts.contains(ext);
}

bool TutorialIngestor::isSupportedTutorialFilePath(const QString &filePath) {
    if (isVideoFilePath(filePath) || isImageFilePath(filePath)) return true;
    const QString ext = QFileInfo(filePath).suffix().toLower();
    static const QSet<QString> kDocExts = {
        QStringLiteral("md"), QStringLiteral("markdown"), QStringLiteral("txt"), QStringLiteral("rst"),
        QStringLiteral("html"), QStringLiteral("htm"), QStringLiteral("pdf"),
        QStringLiteral("docx"), QStringLiteral("odt"), QStringLiteral("srt"), QStringLiteral("vtt"),
    };
    return kDocExts.contains(ext);
}

void TutorialIngestor::expandInputPaths(const QStringList &rawDocPaths,
                                        const QStringList &rawVideoPaths,
                                        QStringList *docsOut,
                                        QStringList *videosOut,
                                        QStringList *warningsOut) {
    if (docsOut) docsOut->clear();
    if (videosOut) videosOut->clear();

    constexpr int kMaxDocs = 24;
    constexpr int kMaxVideos = 20;
    constexpr int kMaxFolderScanEntries = 600;
    constexpr int kMaxFolderDepth = 5;

    QStringList allInputs;
    for (const QString &p : rawDocPaths) {
        const QString t = p.trimmed();
        if (!t.isEmpty()) allInputs.append(t);
    }
    for (const QString &p : rawVideoPaths) {
        const QString t = p.trimmed();
        if (!t.isEmpty()) allInputs.append(t);
    }

    QStringList collectedFiles;
    QSet<QString> seenPaths;
    auto pushUniqueFile = [&](const QString &path) {
        const QString key = QFileInfo(path).exists() ? QFileInfo(path).canonicalFilePath() : path;
        if (key.isEmpty() || seenPaths.contains(key)) return;
        seenPaths.insert(key);
        collectedFiles.append(path);
    };

    for (const QString &rawPath : allInputs) {
        const QFileInfo fi(rawPath);
        if (fi.exists() && fi.isDir()) {
            const QString rootAbs = fi.canonicalFilePath();
            QStringList dirMatches;
            int scanned = 0;
            // Never follow symlinks to prevent directory loops or path escapes
            QDirIterator it(rootAbs, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString fp = it.next();
                if (++scanned > kMaxFolderScanEntries) {
                    if (warningsOut) {
                        warningsOut->append(QStringLiteral("Tutorial folder '%1' exceeded %2 scanned files; truncated remaining entries.")
                                                .arg(fi.fileName()).arg(kMaxFolderScanEntries));
                    }
                    break;
                }
                const QFileInfo cfi(fp);
                if (cfi.isSymLink()) continue;
                // Enforce relative depth cap
                const QString rel = QDir(rootAbs).relativeFilePath(fp);
                if (rel.count(QLatin1Char('/')) > kMaxFolderDepth) continue;
                if (isSupportedTutorialFilePath(fp)) {
                    dirMatches.append(fp);
                }
            }
            // Sort naturally (so "02_插入.mp4" precedes "10_导出.mp4"!)
            QCollator coll;
            coll.setNumericMode(true);
            coll.setCaseSensitivity(Qt::CaseInsensitive);
            std::sort(dirMatches.begin(), dirMatches.end(), [&coll](const QString &a, const QString &b) {
                return coll.compare(a, b) < 0;
            });
            if (dirMatches.isEmpty() && warningsOut) {
                warningsOut->append(QStringLiteral("Tutorial folder '%1' contains no supported docs or videos.").arg(rawPath));
            }
            for (const QString &m : dirMatches) {
                pushUniqueFile(m);
            }
        } else {
            // Preserve non-existent file paths as-is so caller records an explicit FAILED source entry
            pushUniqueFile(rawPath);
        }
    }

    // Partition into videos vs docs, and collect paired sidecar subtitles so a video's .srt/.vtt
    // in the same folder is NOT ingested twice (once as sidecar and once as standalone doc).
    QStringList vids;
    QSet<QString> pairedSubtitles;
    for (const QString &fp : collectedFiles) {
        if (isVideoFilePath(fp)) {
            if (vids.size() < kMaxVideos) {
                vids.append(fp);
                const QString sidecar = findSidecarSubtitleFile(fp);
                if (!sidecar.isEmpty()) {
                    pairedSubtitles.insert(QFileInfo(sidecar).canonicalFilePath());
                }
            } else if (warningsOut) {
                warningsOut->append(QStringLiteral("Tutorial video limit (%1) reached; skipped '%2'.").arg(kMaxVideos).arg(QFileInfo(fp).fileName()));
            }
        }
    }

    QStringList docs;
    for (const QString &fp : collectedFiles) {
        if (isVideoFilePath(fp)) continue;
        const QString canon = QFileInfo(fp).exists() ? QFileInfo(fp).canonicalFilePath() : fp;
        if (!canon.isEmpty() && pairedSubtitles.contains(canon)) {
            continue; // Already paired as sidecar subtitle for an ingested video in the same folder
        }
        if (docs.size() < kMaxDocs) {
            docs.append(fp);
        } else if (warningsOut) {
            warningsOut->append(QStringLiteral("Tutorial document limit (%1) reached; skipped '%2'.").arg(kMaxDocs).arg(QFileInfo(fp).fileName()));
        }
    }

    if (docsOut) *docsOut = docs;
    if (videosOut) *videosOut = vids;
}

QString TutorialIngestor::defaultCacheDir() {
    QString base = QString::fromUtf8(qgetenv("XDG_CACHE_HOME")).trimmed();
    if (base.isEmpty()) base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty()) base = QDir::homePath() + QStringLiteral("/.cache");
    return QDir::cleanPath(base + QStringLiteral("/WineVerity/tutorials"));
}

bool TutorialIngestor::exportArtifacts(const TutorialBundle &bundle,
                                       const QString &outputDir,
                                       QString *sourcesJsonPathOut,
                                       QString *distilledMdPathOut,
                                       QString *errorOut) {
    if (sourcesJsonPathOut) sourcesJsonPathOut->clear();
    if (distilledMdPathOut) distilledMdPathOut->clear();
    if (errorOut) errorOut->clear();

    QDir dir(outputDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to create tutorial artifact directory: %1").arg(outputDir);
        return false;
    }

    const QString srcPath = dir.filePath(QStringLiteral("tutorial_sources.json"));
    const QString mdPath = dir.filePath(QStringLiteral("tutorial_distilled.md"));

    {
        QFile f(srcPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to write %1: %2").arg(srcPath, f.errorString());
            return false;
        }
        f.write(QJsonDocument(bundle.toJson(false)).toJson(QJsonDocument::Indented));
        f.close();
    }
    {
        QFile f(mdPath);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to write %1: %2").arg(mdPath, f.errorString());
            return false;
        }
        f.write(bundle.combinedMarkdown.toUtf8());
        f.close();
    }

    if (sourcesJsonPathOut) *sourcesJsonPathOut = srcPath;
    if (distilledMdPathOut) *distilledMdPathOut = mdPath;
    return true;
}

TutorialBundle TutorialIngestor::ingest(const TutorialIngestOptions &opts,
                                        AiGateway *aiGateway,
                                        std::shared_ptr<IWebFetchTransport> transport,
                                        ProgressCallback onProgress,
                                        const std::atomic<bool> *cancelFlag) {
    TutorialBundle bundle;
    bundle.appName = opts.appName.trimmed();
    bundle.appVersion = opts.appVersion.trimmed();

    auto isCancelled = [&]() -> bool {
        return cancelFlag && cancelFlag->load();
    };
    auto report = [&](int pct, const QString &stage, const QString &detail) {
        if (onProgress) onProgress(TutorialIngestProgress{pct, stage, detail});
    };

    if (!transport) {
        const bool allowLoop = opts.allowLoopbackForTesting
            || opts.webSearchProvider.trimmed().toLower() == QLatin1String("searxng");
        transport = std::make_shared<HttpWebFetchTransport>(allowLoop);
    }

    const bool visionReady = aiGateway && aiGateway->config().enabled
        && aiGateway->config().shouldSendVisionImage()
        && (!aiGateway->hasProbedVision() || aiGateway->lastVisionProbe().supported);

    int nextSrcIdx = 0;
    auto nextId = [&]() { return QStringLiteral("TUT-%1").arg(++nextSrcIdx, 2, 10, QLatin1Char('0')); };

    // Expand mixed file/folder inputs recursively (natural numeric order, paired sidecar .srt deduplicated)
    QStringList docFiles;
    QStringList videoFiles;
    expandInputPaths(opts.localDocFiles, opts.localVideoFiles, &docFiles, &videoFiles, &bundle.warnings);

    // -------------------------------------------------------------------------
    // Channel A: User-Uploaded Local Documents & Tutorial Screenshots
    // -------------------------------------------------------------------------
    for (int i = 0; i < docFiles.size(); ++i) {
        if (isCancelled()) { bundle.cancelled = true; return bundle; }
        const QString path = docFiles[i];
        const QFileInfo fi(path);
        report(10 + (20 * i) / std::max(1, docFiles.size()),
               QStringLiteral("local_doc"),
               QStringLiteral("正在解析上传的入门文档：%1").arg(fi.fileName()));

        TutorialSourceRecord rec;
        rec.sourceId = nextId();
        rec.kind = isImageFilePath(path) ? QStringLiteral("local_image") : QStringLiteral("local_doc");
        rec.origin = fi.absoluteFilePath();
        rec.title = fi.fileName();
        rec.fetchedAtIso = nowIsoUtc();

        if (!fi.exists() || !fi.isFile()) {
            rec.status = QStringLiteral("FAILED");
            rec.detail = QStringLiteral("Tutorial document file not found: %1").arg(path);
            bundle.warnings.append(rec.detail);
            bundle.sources.append(rec);
            continue;
        }

        const QString ext = fi.suffix().toLower();
        QString rawText;
        QString extractErr;

        if (isImageFilePath(path)) {
            QImage img(path);
            if (img.isNull()) {
                rec.status = QStringLiteral("FAILED");
                rec.detail = QStringLiteral("Failed to decode tutorial image: %1").arg(fi.fileName());
                bundle.warnings.append(rec.detail);
                bundle.sources.append(rec);
                continue;
            }
            QFile hf(path);
            if (hf.open(QIODevice::ReadOnly)) rec.sha256 = sha256Hex(hf.read(kMaxLocalDocBytes));

            QStringList imgMd;
            if (visionReady && !aiGateway->isVisionBudgetExhausted()) {
                const AiVisualTutorialNote vn = aiGateway->extractTutorialFromImage(
                    img, bundle.appName, fi.fileName(), QString(), cancelFlag);
                if (vn.ok) {
                    rec.usedVisionAi = true;
                    rec.keyframesAnalyzed = 1;
                    if (!vn.screenSummary.isEmpty()) imgMd.append(QStringLiteral("### 截图概述\n%1").arg(vn.screenSummary));
                    for (const QString &st : vn.workflowSteps) {
                        appendUniqueCapped(rec.workflowSteps, st, 30);
                        imgMd.append(QStringLiteral("- %1").arg(st));
                    }
                    for (const QString &lbl : vn.visibleUiLabels) appendUniqueCapped(rec.uiLabels, lbl, 30);
                    for (const QString &sc : vn.shortcuts) appendUniqueCapped(rec.shortcuts, sc, 20);
                }
            }
            const QString ocrTxt = runLocalOcrOnImage(img, cancelFlag);
            if (!ocrTxt.isEmpty()) {
                rec.usedLocalOcr = true;
                imgMd.append(QStringLiteral("### OCR 文本\n%1").arg(ocrTxt));
            }
            rawText = imgMd.join(QStringLiteral("\n\n"));
            if (rawText.trimmed().isEmpty()) {
                rec.status = QStringLiteral("UNAVAILABLE");
                rec.detail = QStringLiteral("Image tutorial '%1' yielded no text (enable Vision AI or install tesseract-ocr)").arg(fi.fileName());
                bundle.warnings.append(rec.detail);
                bundle.sources.append(rec);
                continue;
            }
        } else if (ext == QLatin1String("pdf")) {
            QFile hf(path);
            if (hf.open(QIODevice::ReadOnly)) rec.sha256 = sha256Hex(hf.read(kMaxLocalDocBytes));
            rawText = extractPdfText(path, &extractErr);
        } else if (ext == QLatin1String("docx") || ext == QLatin1String("odt")) {
            QFile hf(path);
            if (hf.open(QIODevice::ReadOnly)) rec.sha256 = sha256Hex(hf.read(kMaxLocalDocBytes));
            rawText = extractDocxOrOdtXmlText(path, ext == QLatin1String("odt"), &extractErr);
        } else {
            QFile f(path);
            if (!f.open(QIODevice::ReadOnly)) {
                extractErr = QStringLiteral("Failed to read %1: %2").arg(fi.fileName(), f.errorString());
            } else {
                const QByteArray bytes = f.read(kMaxLocalDocBytes);
                rec.sha256 = sha256Hex(bytes);
                const QString rawStr = QString::fromUtf8(bytes);
                if (ext == QLatin1String("html") || ext == QLatin1String("htm")) {
                    QString htmlTitle;
                    rawText = htmlToCleanMarkdown(rawStr, &htmlTitle);
                    if (!htmlTitle.isEmpty()) rec.title = htmlTitle;
                } else if (ext == QLatin1String("srt") || ext == QLatin1String("vtt")) {
                    rec.usedSubtitles = true;
                    rawText = parseSubtitleText(rawStr);
                } else {
                    rawText = rawStr;
                }
            }
        }

        if (!extractErr.isEmpty() || rawText.trimmed().isEmpty()) {
            rec.status = extractErr.contains(QLatin1String("UNAVAILABLE")) ? QStringLiteral("UNAVAILABLE") : QStringLiteral("FAILED");
            rec.detail = !extractErr.isEmpty() ? extractErr : QStringLiteral("No readable text extracted from %1").arg(fi.fileName());
            bundle.warnings.append(rec.detail);
            bundle.sources.append(rec);
            continue;
        }

        rec.extractedMarkdown = sanitizeUntrustedTutorialText(rawText);
        rec.extractedChars = rec.extractedMarkdown.size();
        extractStructuredHints(rec.extractedMarkdown, &rec.workflowSteps, &rec.menuPaths, &rec.shortcuts, &rec.uiLabels);
        rec.status = QStringLiteral("INGESTED");
        rec.detail = QStringLiteral("Parsed %1 (%2 chars, %3 steps, %4 shortcuts)")
                         .arg(fi.fileName()).arg(rec.extractedChars)
                         .arg(rec.workflowSteps.size()).arg(rec.shortcuts.size());
        bundle.sources.append(rec);
    }

    // -------------------------------------------------------------------------
    // Channel B: User-Uploaded Tutorial Videos (Subtitles + ffmpeg Keyframes + VLM/OCR)
    // -------------------------------------------------------------------------
    const QString ffmpegBin = QStandardPaths::findExecutable(QStringLiteral("ffmpeg"));
    const QString ffprobeBin = QStandardPaths::findExecutable(QStringLiteral("ffprobe"));
    const int baseMaxKf = std::clamp(opts.maxVideoKeyframes, 1, 20);
    // When a tutorial video folder contains many lesson videos, distribute a bounded total keyframe
    // budget evenly so every lesson video gets sampled without exhausting Vision AI budget on Video #1!
    const int totalKfBudget = std::max(baseMaxKf, 24);
    const int maxKf = (videoFiles.size() <= 1)
        ? baseMaxKf
        : std::clamp(totalKfBudget / videoFiles.size(), 2, baseMaxKf);

    for (int i = 0; i < videoFiles.size(); ++i) {
        if (isCancelled()) { bundle.cancelled = true; return bundle; }
        const QString vPath = videoFiles[i];
        const QFileInfo fi(vPath);
        report(32 + (28 * i) / std::max(1, videoFiles.size()),
               QStringLiteral("local_video"),
               QStringLiteral("正在分析入门视频教程：%1").arg(fi.fileName()));

        TutorialSourceRecord rec;
        rec.sourceId = nextId();
        rec.kind = QStringLiteral("local_video");
        rec.origin = fi.absoluteFilePath();
        rec.title = fi.fileName();
        rec.fetchedAtIso = nowIsoUtc();

        if (!fi.exists() || !fi.isFile()) {
            rec.status = QStringLiteral("FAILED");
            rec.detail = QStringLiteral("Tutorial video file not found: %1").arg(vPath);
            bundle.warnings.append(rec.detail);
            bundle.sources.append(rec);
            continue;
        }
        {
            // Hash head 2 MiB + file size for fast deterministic fingerprint even on large MP4s
            QFile hf(vPath);
            if (hf.open(QIODevice::ReadOnly)) {
                QByteArray head = hf.read(2 * 1024 * 1024);
                head.append(QByteArray::number(fi.size()));
                rec.sha256 = sha256Hex(head);
            }
        }

        QStringList sections;

        // B1. Sidecar or embedded subtitle extraction (works even without VLM or ffmpeg for sidecar SRT/VTT!)
        QString subtitleText;
        const QString sidecar = findSidecarSubtitleFile(vPath);
        if (!sidecar.isEmpty()) {
            QFile sf(sidecar);
            if (sf.open(QIODevice::ReadOnly)) {
                subtitleText = parseSubtitleText(QString::fromUtf8(sf.read(1024 * 1024)));
            }
        }
        if (subtitleText.isEmpty() && !ffmpegBin.isEmpty()) {
            const QString emb = extractEmbeddedSubtitleSrt(ffmpegBin, vPath);
            if (!emb.isEmpty()) subtitleText = parseSubtitleText(emb);
        }
        if (!subtitleText.isEmpty()) {
            rec.usedSubtitles = true;
            sections.append(QStringLiteral("### 视频字幕 / 讲解步骤\n%1").arg(subtitleText.left(8000)));
        }

        // B2. Keyframe extraction via ffmpeg (bounded, deduplicated)
        if (!ffmpegBin.isEmpty()) {
            QTemporaryDir kfDir;
            if (kfDir.isValid()) {
                const double durSec = probeVideoDurationSeconds(ffprobeBin, vPath);
                const QString outPat = kfDir.filePath(QStringLiteral("kf_%03d.png"));
                QStringList ffArgs = {QStringLiteral("-v"), QStringLiteral("error"), QStringLiteral("-y"), QStringLiteral("-i"), vPath};
                // Choose smart uniform sampling cadence across duration (with slight head/tail coverage)
                double intervalSec = 4.0;
                if (durSec > 1.0) {
                    intervalSec = std::max(1.0, durSec / static_cast<double>(std::max(1, maxKf)));
                }
                const QString fpsExpr = QStringLiteral("fps=1/%1,scale='min(1024,iw)':-2").arg(intervalSec, 0, 'f', 2);
                ffArgs << QStringLiteral("-vf") << fpsExpr
                       << QStringLiteral("-frames:v") << QString::number(maxKf)
                       << outPat;

                QProcess fp;
                fp.start(ffmpegBin, ffArgs);
                if (fp.waitForStarted(3000) && fp.waitForFinished(45000)) {
                    QStringList pngFiles = QDir(kfDir.path()).entryList({QStringLiteral("kf_*.png")}, QDir::Files, QDir::Name);
                    QImage prevKept;
                    QStringList kfNotes;
                    for (int k = 0; k < pngFiles.size() && !isCancelled(); ++k) {
                        const QImage img(kfDir.filePath(pngFiles[k]));
                        if (img.isNull()) continue;
                        if (!prevKept.isNull()) {
                            const ImageDiffResult dr = ImageDiff::compare(prevKept, img, QRect(), 8);
                            if (dr.comparable && dr.pixelDiffRatio < 0.015) {
                                continue; // Deduplicate near-identical static video frames
                            }
                        }
                        prevKept = img;
                        const QString tsLabel = formatSecondsClock(k * intervalSec);
                        ++rec.keyframesAnalyzed;

                        bool gotVlm = false;
                        if (visionReady && !aiGateway->isVisionBudgetExhausted()) {
                            const AiVisualTutorialNote vn = aiGateway->extractTutorialFromImage(
                                img, bundle.appName, tsLabel, subtitleText.left(600), cancelFlag);
                            if (vn.ok) {
                                gotVlm = true;
                                rec.usedVisionAi = true;
                                if (!vn.screenSummary.isEmpty()) {
                                    kfNotes.append(QStringLiteral("- [%1] %2").arg(tsLabel, vn.screenSummary));
                                }
                                for (const QString &st : vn.workflowSteps) {
                                    const QString entry = QStringLiteral("[%1] %2").arg(tsLabel, st);
                                    appendUniqueCapped(rec.workflowSteps, entry, 40);
                                    kfNotes.append(QStringLiteral("  - %1").arg(st));
                                }
                                for (const QString &lbl : vn.visibleUiLabels) appendUniqueCapped(rec.uiLabels, lbl, 40);
                                for (const QString &sc : vn.shortcuts) appendUniqueCapped(rec.shortcuts, sc, 25);
                            }
                        }
                        if (!gotVlm) {
                            const QString ocrTxt = runLocalOcrOnImage(img, cancelFlag);
                            if (!ocrTxt.isEmpty()) {
                                rec.usedLocalOcr = true;
                                const QString compact = ocrTxt.simplified().left(260);
                                kfNotes.append(QStringLiteral("- [%1] (OCR) %2").arg(tsLabel, compact));
                            }
                        }
                    }
                    if (!kfNotes.isEmpty()) {
                        sections.append(QStringLiteral("### 视频关键帧画面分析（%1 帧）\n%2")
                                            .arg(rec.keyframesAnalyzed).arg(kfNotes.join(QLatin1Char('\n'))));
                    }
                } else {
                    fp.kill();
                    fp.waitForFinished(500);
                    bundle.warnings.append(QStringLiteral("ffmpeg timed out extracting keyframes from %1").arg(fi.fileName()));
                }
            }
        } else {
            bundle.warnings.append(QStringLiteral("FFMPEG_UNAVAILABLE: ffmpeg not installed on host; video '%1' keyframe sampling skipped (sidecar .srt/.vtt subtitles are still supported).").arg(fi.fileName()));
        }

        const QString combinedVideo = sections.join(QStringLiteral("\n\n"));
        if (combinedVideo.trimmed().isEmpty()) {
            rec.status = ffmpegBin.isEmpty() ? QStringLiteral("UNAVAILABLE") : QStringLiteral("FAILED");
            rec.detail = ffmpegBin.isEmpty()
                ? QStringLiteral("FFMPEG_UNAVAILABLE and no sidecar .srt/.vtt subtitle found for %1").arg(fi.fileName())
                : QStringLiteral("No visual steps or subtitles extracted from video %1").arg(fi.fileName());
            bundle.sources.append(rec);
            continue;
        }

        rec.extractedMarkdown = sanitizeUntrustedTutorialText(combinedVideo);
        rec.extractedChars = rec.extractedMarkdown.size();
        extractStructuredHints(rec.extractedMarkdown, &rec.workflowSteps, &rec.menuPaths, &rec.shortcuts, &rec.uiLabels);
        rec.status = (ffmpegBin.isEmpty() && rec.usedSubtitles) ? QStringLiteral("PARTIAL") : QStringLiteral("INGESTED");
        rec.detail = QStringLiteral("Analyzed video %1 (keyframes=%2, vision=%3, ocr=%4, subtitles=%5, steps=%6)")
                         .arg(fi.fileName()).arg(rec.keyframesAnalyzed)
                         .arg(rec.usedVisionAi ? QStringLiteral("yes") : QStringLiteral("no"))
                         .arg(rec.usedLocalOcr ? QStringLiteral("yes") : QStringLiteral("no"))
                         .arg(rec.usedSubtitles ? QStringLiteral("yes") : QStringLiteral("no"))
                         .arg(rec.workflowSteps.size());
        bundle.sources.append(rec);
    }

    // -------------------------------------------------------------------------
    // Channel C: User-Provided Tutorial URLs
    // -------------------------------------------------------------------------
    for (int i = 0; i < opts.userUrls.size(); ++i) {
        if (isCancelled()) { bundle.cancelled = true; return bundle; }
        const QString urlStr = opts.userUrls[i].trimmed();
        if (urlStr.isEmpty()) continue;
        report(62 + (12 * i) / std::max(1, opts.userUrls.size()),
               QStringLiteral("user_url"),
               QStringLiteral("正在抓取指定教程链接：%1").arg(urlStr.left(80)));

        TutorialSourceRecord rec;
        rec.sourceId = nextId();
        rec.kind = QStringLiteral("user_url");
        rec.origin = urlStr;
        rec.title = urlStr;
        rec.fetchedAtIso = nowIsoUtc();

        const WebFetchResponse resp = transport->get(urlStr, {}, opts.httpTimeoutMs, cancelFlag);
        if (!resp.ok) {
            rec.status = (resp.errorCode == QLatin1String("CAPTCHA_OR_ANTIBOT"))
                ? QStringLiteral("SKIPPED_ANTIBOT_OR_CAPTCHA")
                : QStringLiteral("FAILED");
            rec.detail = resp.errorDetail;
            bundle.warnings.append(rec.detail);
            bundle.sources.append(rec);
            continue;
        }
        rec.sha256 = sha256Hex(resp.body);
        const QString rawBody = QString::fromUtf8(resp.body);
        QString pageTitle;
        const bool isHtml = resp.contentType.contains(QLatin1String("html"), Qt::CaseInsensitive)
            || rawBody.left(512).contains(QLatin1String("<html"), Qt::CaseInsensitive)
            || rawBody.left(512).contains(QLatin1String("<!doctype"), Qt::CaseInsensitive);
        const QString cleanMd = isHtml ? htmlToCleanMarkdown(rawBody, &pageTitle) : rawBody;
        if (!pageTitle.isEmpty()) rec.title = pageTitle;

        rec.extractedMarkdown = sanitizeUntrustedTutorialText(cleanMd);
        rec.extractedChars = rec.extractedMarkdown.size();
        extractStructuredHints(rec.extractedMarkdown, &rec.workflowSteps, &rec.menuPaths, &rec.shortcuts, &rec.uiLabels);
        rec.status = rec.extractedChars > 0 ? QStringLiteral("INGESTED") : QStringLiteral("FAILED");
        rec.detail = QStringLiteral("Fetched URL (%1 chars, %2 steps)").arg(rec.extractedChars).arg(rec.workflowSteps.size());
        bundle.sources.append(rec);
    }

    // -------------------------------------------------------------------------
    // Channel D: Hybrid Automatic Web Tutorial Search (with 7-day local cache)
    // -------------------------------------------------------------------------
    const QString provReq = opts.webSearchProvider.trimmed().toLower();
    if (opts.enableWebSearch && provReq != QLatin1String("off") && !isCancelled()) {
        const QString cacheDir = opts.cacheDirOverride.isEmpty() ? defaultCacheDir() : opts.cacheDirOverride;
        const QString cachePath = QDir(cacheDir).filePath(normalizeCacheSlug(bundle.appName, bundle.appVersion) + QStringLiteral(".json"));

        QList<TutorialSourceRecord> cachedWeb;
        if (!opts.disableCache && tryLoadWebCache(cachePath, &cachedWeb)) {
            bundle.usedWebCache = true;
            bundle.searchProviderUsed = QStringLiteral("cache");
            for (TutorialSourceRecord rec : cachedWeb) {
                rec.sourceId = nextId();
                bundle.sources.append(rec);
            }
        } else {
            report(76, QStringLiteral("web_search"),
                   QStringLiteral("正在联网检索「%1 %2」入门教程与官方文档...").arg(bundle.appName, bundle.appVersion));

            const QString query = QStringLiteral("%1 %2 入门教程 使用指南 quick start tutorial")
                .arg(bundle.appName, bundle.appVersion.section(QLatin1Char('.'), 0, 0)).simplified();
            const int maxPages = std::clamp(opts.maxWebPages, 1, 8);
            const QString apiKey = opts.webSearchApiKey.trimmed();

            QList<WebSearchCandidate> candidates;
            QString searchWarn;
            if (provReq == QLatin1String("bocha") && !apiKey.isEmpty()) {
                bundle.searchProviderUsed = QStringLiteral("bocha");
                candidates = searchViaBocha(*transport, query, apiKey, opts.webSearchEndpoint, maxPages, opts.httpTimeoutMs, cancelFlag, &searchWarn);
            } else if (provReq == QLatin1String("tavily") && !apiKey.isEmpty()) {
                bundle.searchProviderUsed = QStringLiteral("tavily");
                candidates = searchViaTavily(*transport, query, apiKey, opts.webSearchEndpoint, maxPages, opts.httpTimeoutMs, cancelFlag, &searchWarn);
            } else if (provReq == QLatin1String("searxng") && !opts.webSearchEndpoint.trimmed().isEmpty()) {
                bundle.searchProviderUsed = QStringLiteral("searxng");
                candidates = searchViaSearxng(*transport, query, opts.webSearchEndpoint, maxPages, opts.httpTimeoutMs, cancelFlag, &searchWarn);
            } else if (provReq == QLatin1String("bing") && !apiKey.isEmpty()) {
                bundle.searchProviderUsed = QStringLiteral("bing");
                candidates = searchViaBing(*transport, query, apiKey, opts.webSearchEndpoint, maxPages, opts.httpTimeoutMs, cancelFlag, &searchWarn);
            } else if (provReq == QLatin1String("auto")) {
                if (!opts.webSearchEndpoint.trimmed().isEmpty() && apiKey.isEmpty()) {
                    bundle.searchProviderUsed = QStringLiteral("searxng");
                    candidates = searchViaSearxng(*transport, query, opts.webSearchEndpoint, maxPages, opts.httpTimeoutMs, cancelFlag, &searchWarn);
                } else if (!apiKey.isEmpty()) {
                    if (apiKey.startsWith(QLatin1String("tvly-"))) {
                        bundle.searchProviderUsed = QStringLiteral("tavily");
                        candidates = searchViaTavily(*transport, query, apiKey, opts.webSearchEndpoint, maxPages, opts.httpTimeoutMs, cancelFlag, &searchWarn);
                    } else {
                        bundle.searchProviderUsed = QStringLiteral("bocha");
                        candidates = searchViaBocha(*transport, query, apiKey, opts.webSearchEndpoint, maxPages, opts.httpTimeoutMs, cancelFlag, &searchWarn);
                    }
                }
                if (candidates.isEmpty() && !isCancelled()) {
                    bundle.searchProviderUsed = QStringLiteral("public_docs");
                    candidates = searchViaPublicDocs(*transport, bundle.appName, opts.packageName, maxPages, opts.httpTimeoutMs, cancelFlag, &bundle.warnings);
                }
            } else {
                bundle.searchProviderUsed = QStringLiteral("public_docs");
                candidates = searchViaPublicDocs(*transport, bundle.appName, opts.packageName, maxPages, opts.httpTimeoutMs, cancelFlag, &bundle.warnings);
            }

            if (!searchWarn.isEmpty()) bundle.warnings.append(searchWarn);

            QList<TutorialSourceRecord> newlyFetchedWeb;
            QSet<QString> seenUrls;
            for (int ci = 0; ci < candidates.size() && newlyFetchedWeb.size() < maxPages && !isCancelled(); ++ci) {
                const WebSearchCandidate &cand = candidates[ci];
                if (seenUrls.contains(cand.url)) continue;
                seenUrls.insert(cand.url);

                TutorialSourceRecord rec;
                rec.sourceId = nextId();
                rec.kind = QStringLiteral("web_search");
                rec.origin = cand.url;
                rec.title = cand.title.isEmpty() ? cand.url : cand.title;
                rec.fetchedAtIso = nowIsoUtc();

                QString rawMd;
                if (!cand.inlineContent.trimmed().isEmpty()) {
                    rawMd = cand.inlineContent;
                    rec.sha256 = sha256Hex(rawMd.toUtf8());
                } else {
                    const WebFetchResponse pr = transport->get(cand.url, {}, opts.httpTimeoutMs, cancelFlag);
                    if (pr.ok) {
                        rec.sha256 = sha256Hex(pr.body);
                        const QString bodyStr = QString::fromUtf8(pr.body);
                        QString htmlTitle;
                        const bool isHtml = pr.contentType.contains(QLatin1String("html"), Qt::CaseInsensitive)
                            || bodyStr.left(512).contains(QLatin1String("<html"), Qt::CaseInsensitive);
                        rawMd = isHtml ? htmlToCleanMarkdown(bodyStr, &htmlTitle) : bodyStr;
                        if (!htmlTitle.isEmpty() && rec.title == cand.url) rec.title = htmlTitle;
                    } else if (pr.errorCode == QLatin1String("CAPTCHA_OR_ANTIBOT")) {
                        if (!cand.snippet.isEmpty()) {
                            rawMd = cand.snippet;
                            rec.sha256 = sha256Hex(rawMd.toUtf8());
                            rec.detail = QStringLiteral("Page gated by anti-bot/CAPTCHA; retained search snippet only");
                        } else {
                            rec.status = QStringLiteral("SKIPPED_ANTIBOT_OR_CAPTCHA");
                            rec.detail = pr.errorDetail;
                            bundle.warnings.append(pr.errorDetail);
                            bundle.sources.append(rec);
                            continue;
                        }
                    } else if (!cand.snippet.isEmpty()) {
                        rawMd = cand.snippet;
                        rec.sha256 = sha256Hex(rawMd.toUtf8());
                    } else {
                        rec.status = QStringLiteral("FAILED");
                        rec.detail = pr.errorDetail;
                        bundle.sources.append(rec);
                        continue;
                    }
                }

                rec.extractedMarkdown = sanitizeUntrustedTutorialText(rawMd);
                rec.extractedChars = rec.extractedMarkdown.size();
                extractStructuredHints(rec.extractedMarkdown, &rec.workflowSteps, &rec.menuPaths, &rec.shortcuts, &rec.uiLabels);
                rec.status = rec.extractedChars > 0 ? QStringLiteral("INGESTED") : QStringLiteral("FAILED");
                if (rec.detail.isEmpty()) {
                    rec.detail = QStringLiteral("Web tutorial (%1 chars, %2 steps)").arg(rec.extractedChars).arg(rec.workflowSteps.size());
                }
                newlyFetchedWeb.append(rec);
                bundle.sources.append(rec);
            }

            if (!opts.disableCache && !newlyFetchedWeb.isEmpty()) {
                saveWebCache(cachePath, newlyFetchedWeb);
            }
        }
    }

    if (isCancelled()) {
        bundle.cancelled = true;
        return bundle;
    }

    // -------------------------------------------------------------------------
    // Aggregate sanitized Markdown & structured workflow hints into TutorialBundle
    // -------------------------------------------------------------------------
    report(92, QStringLiteral("distill"), QStringLiteral("正在汇总并清洗多源入门教程知识..."));
    QStringList mdParts;
    int totalChars = 0;
    for (const auto &s : bundle.sources) {
        if (s.status != QLatin1String("INGESTED") && s.status != QLatin1String("PARTIAL")) continue;
        for (const QString &st : s.workflowSteps) appendUniqueCapped(bundle.workflowSteps, st, 100);
        for (const QString &mp : s.menuPaths) appendUniqueCapped(bundle.menuPaths, mp, 80);
        for (const QString &sc : s.shortcuts) appendUniqueCapped(bundle.shortcuts, sc, 50);
        for (const QString &ul : s.uiLabels) appendUniqueCapped(bundle.uiLabels, ul, 80);

        if (!s.extractedMarkdown.trimmed().isEmpty() && totalChars < kMaxCombinedChars) {
            const int remain = kMaxCombinedChars - totalChars;
            const QString body = s.extractedMarkdown.left(remain);
            const QString block = QStringLiteral("## [%1] (%2) %3\n来源：%4\n\n%5")
                .arg(s.sourceId, s.kind, s.title, s.origin, body);
            mdParts.append(block);
            totalChars += block.size();
        }
    }

    bundle.combinedMarkdown = mdParts.join(QStringLiteral("\n\n---\n\n"));
    bundle.bundleSha256 = sha256Hex(bundle.combinedMarkdown.toUtf8());
    bundle.ok = bundle.hasUsableContent() || bundle.sources.isEmpty();

    int docCnt = 0, vidCnt = 0, urlCnt = 0, webCnt = 0;
    for (const auto &s : bundle.sources) {
        if (s.status != QLatin1String("INGESTED") && s.status != QLatin1String("PARTIAL")) continue;
        if (s.kind == QLatin1String("local_doc") || s.kind == QLatin1String("local_image")) ++docCnt;
        else if (s.kind == QLatin1String("local_video")) ++vidCnt;
        else if (s.kind == QLatin1String("user_url")) ++urlCnt;
        else ++webCnt;
    }
    bundle.summary = QStringLiteral("教程资料汇总完成：文档 %1 份、视频 %2 个、指定链接 %3 个、联网检索 %4 篇（提取步骤 %5 条、菜单路径 %6 条、快捷键 %7 个）")
        .arg(docCnt).arg(vidCnt).arg(urlCnt).arg(webCnt)
        .arg(bundle.workflowSteps.size()).arg(bundle.menuPaths.size()).arg(bundle.shortcuts.size());
    report(100, QStringLiteral("done"), bundle.summary);
    return bundle;
}

} // namespace wv
