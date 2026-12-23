#pragma once

#include "ai/ai_gateway.h"

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>
#include <memory>

namespace wv {

struct WebFetchResponse {
    bool ok = false;
    int httpStatus = 0;
    QString finalUrl;
    QString contentType;
    QByteArray body;
    QString errorCode; // "NETWORK_ERROR" | "HTTP_ERROR" | "TIMEOUT" | "CANCELLED" | "BLOCKED_URL" | "CAPTCHA_OR_ANTIBOT"
    QString errorDetail;
};

// Pluggable HTTP transport for web tutorial search & page fetch so live QNetworkAccessManager
// calls (respecting system http_proxy/https_proxy/ALL_PROXY) and offline deterministic unit tests
// share the exact same sanitization, anti-bot guard, caching, and parsing logic.
class IWebFetchTransport {
public:
    virtual ~IWebFetchTransport() = default;

    virtual WebFetchResponse get(const QString &url,
                                 const QHash<QString, QString> &headers = {},
                                 int timeoutMs = 15000,
                                 const std::atomic<bool> *cancelFlag = nullptr) = 0;

    virtual WebFetchResponse postJson(const QString &url,
                                      const QByteArray &jsonBody,
                                      const QHash<QString, QString> &headers = {},
                                      int timeoutMs = 15000,
                                      const std::atomic<bool> *cancelFlag = nullptr) = 0;
};

class HttpWebFetchTransport : public IWebFetchTransport {
public:
    explicit HttpWebFetchTransport(bool allowLoopback = false) : m_allowLoopback(allowLoopback) {}

    WebFetchResponse get(const QString &url,
                         const QHash<QString, QString> &headers = {},
                         int timeoutMs = 15000,
                         const std::atomic<bool> *cancelFlag = nullptr) override;

    WebFetchResponse postJson(const QString &url,
                              const QByteArray &jsonBody,
                              const QHash<QString, QString> &headers = {},
                              int timeoutMs = 15000,
                              const std::atomic<bool> *cancelFlag = nullptr) override;

private:
    bool m_allowLoopback = false;
};

struct TutorialSourceRecord {
    QString sourceId;      // "SRC-01", "SRC-02", ...
    QString kind;          // "local_doc" | "local_image" | "local_video" | "user_url" | "web_search" | "web_cache"
    QString origin;        // absolute local path or sanitized URL
    QString title;
    QString status;        // "INGESTED" | "PARTIAL" | "SKIPPED_ANTIBOT_OR_CAPTCHA" | "FAILED" | "UNAVAILABLE"
    QString detail;
    QString sha256;
    QString fetchedAtIso;
    int extractedChars = 0;
    int keyframesAnalyzed = 0;
    bool usedVisionAi = false;
    bool usedLocalOcr = false;
    bool usedSubtitles = false;
    QString extractedMarkdown;
    QStringList workflowSteps;
    QStringList menuPaths;
    QStringList shortcuts;
    QStringList uiLabels;

    QJsonObject toJson(bool includeMarkdown = false) const;
    static TutorialSourceRecord fromJson(const QJsonObject &obj);
};

struct TutorialBundle {
    bool ok = false;
    bool cancelled = false;
    QString appName;
    QString appVersion;
    QString searchProviderUsed;
    bool usedWebCache = false;
    QString bundleSha256;
    QString combinedMarkdown;
    QList<TutorialSourceRecord> sources;
    QStringList workflowSteps;
    QStringList menuPaths;
    QStringList shortcuts;
    QStringList uiLabels;
    QStringList warnings;
    QString summary;

    bool hasUsableContent() const;
    int ingestedSourceCount() const;
    QJsonObject toJson(bool includeMarkdown = false) const;
    static TutorialBundle fromJson(const QJsonObject &obj);
};

struct TutorialIngestOptions {
    QString appName;
    QString appVersion;
    QString packageName;
    QString domainHint;
    QStringList localDocFiles;    // .md .txt .html .htm .pdf .docx .odt .png .jpg .jpeg .webp .srt .vtt
    QStringList localVideoFiles;  // .mp4 .mkv .webm .mov .avi .flv .m4v
    QStringList userUrls;         // explicit user-provided tutorial URLs
    bool enableWebSearch = true;  // hybrid mode: search web tutorials automatically (gracefully no-ops offline)
    QString webSearchProvider = QStringLiteral("auto"); // "auto"|"bocha"|"tavily"|"searxng"|"bing"|"public_docs"|"off"
    QString webSearchEndpoint;
    QString webSearchApiKey;
    int maxWebPages = 4;
    int maxVideoKeyframes = 10;
    int httpTimeoutMs = 15000;
    bool disableCache = false;
    bool allowLoopbackForTesting = false;
    QString cacheDirOverride;
};

struct TutorialIngestProgress {
    int percent = 0;
    QString stage; // "local_doc" | "local_video" | "user_url" | "web_search" | "distill" | "done"
    QString detail;
};

// Hybrid Getting-Started Tutorial Ingestion Engine:
// Combines (1) user-uploaded docs (MD/TXT/HTML/PDF/DOCX/ODT/images),
// (2) user-uploaded tutorial videos (sidecar/embedded SRT/VTT subtitles + ffmpeg keyframes + VLM/OCR),
// (3) user-pasted tutorial URLs, and
// (4) hybrid web search (Bocha / Tavily / SearXNG / Bing / zero-key public docs fallback with local cache)
// into a sanitized, SHA-256 traceable TutorialBundle for AppCaseAuthor & replay_bundle archival.
class TutorialIngestor {
public:
    using ProgressCallback = std::function<void(const TutorialIngestProgress &)>;

    static TutorialBundle ingest(const TutorialIngestOptions &opts,
                                 AiGateway *aiGateway = nullptr,
                                 std::shared_ptr<IWebFetchTransport> transport = nullptr,
                                 ProgressCallback onProgress = nullptr,
                                 const std::atomic<bool> *cancelFlag = nullptr);

    // Individual parsing & sanitization utilities (public for unit testing & standalone inspection)
    static QString htmlToCleanMarkdown(const QString &html, QString *titleOut = nullptr);
    static QString parseSubtitleText(const QString &rawSubtitle);
    static QString sanitizeUntrustedTutorialText(const QString &rawText);
    static bool looksLikeCaptchaOrAntiBot(int httpStatus, const QString &bodyText);
    static bool isSafeHttpUrl(const QString &url, bool allowLoopback = false, QString *reasonOut = nullptr);
    static void extractStructuredHints(const QString &markdown,
                                       QStringList *stepsOut,
                                       QStringList *menuPathsOut,
                                       QStringList *shortcutsOut,
                                       QStringList *uiLabelsOut);

    static bool isVideoFilePath(const QString &filePath);
    static bool isImageFilePath(const QString &filePath);
    static bool isSupportedTutorialFilePath(const QString &filePath);
    // Recursively expands mixed file/directory inputs (natural numeric filename order,
    // no symlink traversal, companion .srt/.vtt deduplicated against paired video files).
    static void expandInputPaths(const QStringList &rawDocPaths,
                                 const QStringList &rawVideoPaths,
                                 QStringList *docsOut,
                                 QStringList *videosOut,
                                 QStringList *warningsOut = nullptr);

    static QString defaultCacheDir();
    static bool exportArtifacts(const TutorialBundle &bundle,
                                const QString &outputDir,
                                QString *sourcesJsonPathOut = nullptr,
                                QString *distilledMdPathOut = nullptr,
                                QString *errorOut = nullptr);
};

} // namespace wv
