#pragma once

#include "ai/ai_gateway.h"
#include "display/display_driver.h"
#include "probe/control_probe.h"
#include "report/result_aggregator.h"
#include "tutorial/tutorial_ingestor.h"

#include <QImage>
#include <QRect>
#include <atomic>
#include <functional>
#include <memory>

namespace wv {

class IReportStorage;
enum class TakeoverOutcome;
struct VncTakeoverInfo;

struct HudEvent {
    QString caseId;
    QString caption;
    QRect highlightRect;
    bool isClick = false;
};

struct RunProgressCallbacks {
    std::function<void(const QString &stage, const QString &detail)> onStage;
    std::function<void(int percent, const QString &stage, const QString &detail)> onProgress;
    std::function<void(const QList<TestCaseSpec> &addedCases)> onPlanUpdated;
    std::function<void(const TestCaseSpec &spec)> onCaseStarted;
    std::function<void(const CaseResult &cr)> onCaseUpdated;
    std::function<void(const QImage &frame, const HudEvent &hud)> onFrame;
};

struct RunOptions {
    using AiTransportFactory = std::function<std::shared_ptr<IAiTransport>()>;
    using WebFetchTransportFactory = std::function<std::shared_ptr<IWebFetchTransport>()>;
    using ControlProbeFactory = std::function<IControlProbe *()>;
    using TakeoverCallback = std::function<TakeoverOutcome(const VncTakeoverInfo &)>;

    QString inputPath;
    QString entryId;              // optional when package has single valid entry
    QString explicitProfileId;    // optional domain profile override
    QString requirementsPath;     // optional explicit product requirements.json
    bool fixedStressReplay = false; // Phase 3: audited offline fixed stress replay (no AI generation)
    QString stressRecipePath;       // Phase 3: audited stress_recipe.json for FixedStressReplay
    bool allowCandidateRecipe = false;      // R5: default false; requires approved_fixed_recipe unless explicitly opted in
    bool allowRecipeTargetOverride = false; // R5: explicit override when testing a new app/version with an old recipe
    QString expectedRecipeSha256;           // R5: optional expected SHA-256 of approved stress_recipe.json
    QStringList intentionalChanges; // Phase 3: annotated intentional test variable changes
    bool traceWineApi = false;      // Phase 4: bounded diagnostic +relay run (separated from perf baselines)
    QStringList traceModules;       // Phase 4: DLL module allowlist for bounded Wine API tracing
    QString profilesDir;
    QString reportBaseDir;
    Intensity intensity = Intensity::Low;
    bool aiEnabled = false;
    QString aiModel;
    AiConfig aiConfig;                               // M2 AI endpoint/model/budget settings
    bool enableAiDocAuthoring = false;               // Step-1 built-in AI product doc + 100+ case authoring / unknown-app universal suite
    bool deepUiCrawl = false;                        // Post-login deep recursive UI/submenu crawler & 3,000+ case authoring
    bool executeGeneratedDynamicCases = true;        // If false, Phase 1 catalogs deep-crawl cases without executing them yet (user triggers Phase 2)
    bool dynamicCatalogReplayMode = false;           // Phase 2: execute previously generated dynamic UI cases directly after BASE-01/BASE-02
    QList<TestCaseSpec> dynamicReplayCases;          // Selected dynamic UI cases for Phase 2 retest
    QList<TestCaseSpec> extraPlannedCases;           // Pre-authored cases from GUI AI Studio or CLI profile (validated & merged)
    QJsonObject precomputedAiAuthoringSummary;       // Optional summary metadata from GUI AI Studio
    QString precomputedProductDocMarkdown;           // Optional product usage doc from GUI AI Studio
    // Hybrid Getting-Started Tutorial Knowledge Ingestion (Web Search + Uploaded Docs/Videos/URLs)
    QStringList tutorialFiles;                       // Uploaded tutorial docs/images (.md .txt .html .pdf .docx .odt .png .jpg)
    QStringList tutorialVideos;                      // Uploaded tutorial videos (.mp4 .mkv .webm .mov .avi + sidecar .srt/.vtt)
    QStringList tutorialUrls;                        // Explicit user-provided tutorial URLs
    bool enableWebTutorialSearch = false;            // Enable automatic web tutorial search (hybrid mode)
    bool webTutorialSearchExplicit = false;          // True when caller explicitly set enableWebTutorialSearch
    bool disableTutorialCache = false;               // Skip ~/.cache/WineVerity/tutorials cache
    TutorialBundle precomputedTutorialBundle;        // Optional pre-ingested tutorial bundle from GUI AI Studio
    QString exportDynamicProfilePath;                // optional path to export HIGH exploration cases as LOW profile
    QString loginStrategy = QStringLiteral("skip");  // "skip" | "manual_takeover" | "interactive"
    int vncTakeoverTimeoutMs = 180000;
    bool retainSandbox = false;
    bool useInstalledAppRoot = false;                // F9: --use-installed-opt controlled ro-bind of host installed appRoot
    bool verifySecondLaunch = false;
    QString exitAction = QStringLiteral("wm_close"); // "wm_close" or "return_key"
    QStringList fileArgs;                            // expanded into %f/%F
    int readyTimeoutMsOverride = 0;                  // 0 -> use profile threshold
    int stableWindowMsOverride = -1;                 // -1 -> use profile threshold (F3)
    int maxAutoRelaunchOverride = -1;                // -1 -> use profile threshold (F2: default 1, Office 2)
    int gracefulExitTimeoutMsOverride = 0;           // 0 -> use profile threshold
    int steadySampleMsOverride = 0;                  // 0 -> default 4000ms
    bool simulateIsolationUnavailable = false;       // for A03 preflight acceptance test
    bool disableProcessTelemetry = false;            // for B02 visual-only driver capability boundary test
    AppManifest precomputedManifest;                 // optional already-analyzed manifest (reused when file size+mtime match)
    qint64 precomputedFileSize = -1;
    qint64 precomputedMtimeMs = -1;
    std::atomic<bool> *cancelFlag = nullptr;
    IReportStorage *reportStorage = nullptr;         // optional injectable report storage for deterministic G3 failure tests
    AiTransportFactory aiTransportFactory;           // optional injectable AI transport (defaults to HttpAiTransport)
    WebFetchTransportFactory webFetchTransportFactory; // optional injectable HTTP transport for web tutorial search
    ControlProbeFactory controlProbeFactory;         // optional injectable Win32/MSAA control probe
    TakeoverCallback takeoverCallback;               // optional VNC manual login takeover handler
    RunProgressCallbacks callbacks;
};

struct RunOutcome {
    RunResult result;
    QString reportDir;
    bool published = false;
    QString publishError;
    QString sandboxRootPath; // populated for debugging / A01 verification when retained
};

class TestRunner {
public:
    using DisplayFactory = std::function<IDisplayDriver *(const QString &workDir)>;

    explicit TestRunner(DisplayFactory displayFactory);

    RunOutcome run(const RunOptions &opts);

private:
    DisplayFactory m_displayFactory;
};

} // namespace wv
