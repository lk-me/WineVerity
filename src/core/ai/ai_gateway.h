#pragma once

#include "ai/privacy_guard.h"
#include "model/types.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "probe/control_probe.h"

#include <QHash>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <atomic>
#include <memory>

namespace wv {

struct AiProviderPreset {
    QString id;              // "deepseek", "openai", "dashscope", "zhipu", "moonshot", "siliconflow", "ollama", "custom"
    QString nameZh;
    QString nameEn;
    QString endpoint;
    QString defaultModel;
    QString defaultVisionModel;
    QStringList suggestedModels;
    QString defaultApiKeyEnvVar;
    bool requiresApiKey = true;
    bool supportsVisionByDefault = false;
};

struct AiConfig {
    bool enabled = false;
    QString providerId = QStringLiteral("custom");
    QString endpoint = QStringLiteral("http://127.0.0.1:11434/v1"); // OpenAI-compatible / DeepSeek / Ollama / vLLM
    QString model = QStringLiteral("qwen2.5:7b");
    QString visionModel; // defaults to `model` when empty & multimodal; leave empty for text-only DeepSeek
    QString apiKey;      // Direct API key (e.g. sk-...), never serialized into reports/logs
    QString apiKeyFile;  // Optional local file holding API key (e.g. for CLI --ai-api-key-file)
    QString apiKeyEnvVar = QStringLiteral("WINEVERITY_AI_API_KEY");
    bool allowVisionInput = true; // Set false (or use text-only model like deepseek-chat) to skip image_url
    int maxVisionCalls = 80;
    int maxTextCalls = 120;
    int maxExploreDepth = 6;
    int maxDynamicCases = 12;
    int perRequestTimeoutMs = 45000;
    bool enableDocDrivenAuthoring = true;
    int minPlannedCasesForKnownApp = 120;
    bool deepUiCrawl = true;
    int maxAuthoredUiCases = 3500;
    int maxExecDynamicCases = 30;

    // Hybrid Tutorial Knowledge Engine (Web Search + User Docs/Videos)
    bool enableWebTutorialSearch = true;                     // Hybrid mode default ON (gracefully degrades offline)
    QString webSearchProvider = QStringLiteral("auto");      // "auto" | "bocha" | "tavily" | "searxng" | "bing" | "public_docs" | "off"
    QString webSearchEndpoint;                               // Custom search endpoint (required for searxng)
    QString webSearchApiKey;                                 // Optional Search API key (bocha/tavily/bing), never serialized into reports/logs
    QString webSearchApiKeyEnvVar = QStringLiteral("WINEVERITY_SEARCH_API_KEY");
    int maxWebTutorialPages = 4;
    int maxVideoKeyframes = 10;

    QString resolveApiKey() const;
    QString maskedApiKey() const;
    bool hasApiKey() const;
    QString resolveWebSearchApiKey() const;
    QString maskedWebSearchApiKey() const;
    bool shouldSendVisionImage() const;

    static QList<AiProviderPreset> providerPresets();
    static bool findProviderPreset(const QString &providerId, AiProviderPreset *out);
    static QString inferProviderId(const QString &endpoint);
    static QString normalizeEndpointUrl(const QString &endpoint);
    static bool isLikelyTextOnlyModel(const QString &modelName);
    static bool isReasoningModel(const QString &modelName);

    // Secure user-local persistence (~/.config/WineVerity/ai_config.json with 0600 permissions)
    static QString defaultConfigPath();
    static bool loadFromFile(const QString &filePath, AiConfig *out, QString *errOut = nullptr);
    static bool saveToFile(const QString &filePath, const AiConfig &cfg, QString *errOut = nullptr);
    static AiConfig fromProviderPreset(const QString &providerId);
};

struct AiRawResponse {
    bool ok = false;
    int httpStatus = 0;
    bool visionUnsupported = false;
    QString content;
    QString errorCode; // "AI_UNAVAILABLE", "AI_TIMEOUT", "AI_HTTP_ERROR", "CANCELLED"
    QString errorDetail;
};

// Pluggable transport so real OpenAI/DeepSeek/Ollama HTTP calls and deterministic offline unit tests
// share the exact same PrivacyGuard, JSON schema validation, retry, budget, and cache logic.
class IAiTransport {
public:
    virtual ~IAiTransport() = default;

    virtual bool checkHealth(const AiConfig &cfg,
                             QString *detailOut,
                             const std::atomic<bool> *cancelFlag = nullptr) = 0;

    virtual bool listModels(const AiConfig &cfg,
                            QStringList *modelsOut,
                            QString *detailOut = nullptr,
                            const std::atomic<bool> *cancelFlag = nullptr) {
        if (modelsOut) modelsOut->clear();
        return checkHealth(cfg, detailOut, cancelFlag);
    }

    virtual AiRawResponse chatCompletion(const AiConfig &cfg,
                                         const QString &model,
                                         const QString &systemPrompt,
                                         const QString &userText,
                                         const QByteArray &pngImageBytes,
                                         const std::atomic<bool> *cancelFlag = nullptr) = 0;
};

// Real Qt5::Network OpenAI-compatible HTTP transport (/models + /chat/completions).
class HttpAiTransport : public IAiTransport {
public:
    bool checkHealth(const AiConfig &cfg,
                     QString *detailOut,
                     const std::atomic<bool> *cancelFlag = nullptr) override;

    bool listModels(const AiConfig &cfg,
                    QStringList *modelsOut,
                    QString *detailOut = nullptr,
                    const std::atomic<bool> *cancelFlag = nullptr) override;

    AiRawResponse chatCompletion(const AiConfig &cfg,
                                 const QString &model,
                                 const QString &systemPrompt,
                                 const QString &userText,
                                 const QByteArray &pngImageBytes,
                                 const std::atomic<bool> *cancelFlag = nullptr) override;
};

struct VisionProbeResult {
    bool supported = false;
    QString status = QStringLiteral("NOT_PROBED"); // "PROBED_SUPPORTED" | "PROBED_UNSUPPORTED" | "PROBE_FAILED_FALLBACK_TEXT_ONLY" | "DISABLED"
    QString model;
    qint64 latencyMs = -1;
    QString expectedCode;
    QString modelReply;
    QString detail;
};

struct AiPlanProposal {
    bool ok = false;
    QString reasonCode;
    QString detail;
    QString suggestedProfileId;
    QString suggestedLoginGate;
    QList<TestCaseSpec> candidateCases; // Validated against PlanCompiler + ActionRegistry
};

struct AiExploreProposal {
    bool ok = false;
    bool done = false;
    QString reasonCode;
    QString detail;
    QString caseName;
    int targetMarkId = -1;
    QString action; // "click", "hotkey", "assert_visible", "assert_window_responsive"
    QStringList keys;
    Severity suggestedSeverity = Severity::P2;
};

struct AiVisualTargetMatch {
    bool ok = false;
    bool found = false;
    int markId = -1;
    bool hasNormPoint = false;
    int xNorm = -1; // 0..1000 relative to frame width
    int yNorm = -1; // 0..1000 relative to frame height
    double confidence = 0.0;
    QString reasonCode;
    QString detail;
};

struct AiVisualTutorialNote {
    bool ok = false;
    QString timestampLabel;
    QString screenSummary;
    QStringList workflowSteps;
    QStringList visibleUiLabels;
    QStringList shortcuts;
    QString reasonCode;
    QString detail;
};

struct AiBootstrapAdvice {
    bool ok = false;
    QString state;  // "WORKSPACE" | "HUB_OR_START" | "OPTIONAL_OVERLAY" | "MANDATORY_LOGIN"
    QString action; // "none" | "click_mark" | "click_point" | "escape" | "close_overlay"
    int markId = -1;
    bool hasNormPoint = false;
    int xNorm = -1; // 0..1000 relative to window frame width
    int yNorm = -1; // 0..1000 relative to window frame height
    QString reasonCode;
    QString detail;
};

enum class PopupClassification {
    SafeOnboarding,
    Login,
    License,
    AppError,
    Unknown
};

struct AiPopupDecision {
    bool ok = false;
    PopupClassification classification = PopupClassification::Unknown;
    bool allowAutoDismiss = false;
    QString dismissAction; // "escape" | "return" | ""
    QString reasonCode;
    QString explanation;
};

struct AiVisualFinding {
    QString kind; // "garbled_text", "overlap", "dpi_blur", "black_box", "missing_icon", "other"
    QString description;
    QString confidence;
    QJsonObject toJson() const;
};

struct AiVisualReview {
    bool ok = false;
    QString reasonCode;
    QString detail;
    QList<AiVisualFinding> findings;
};

struct AiDiagnosticReport {
    bool ok = false;
    QString reasonCode;
    QString summary;
    QStringList probableCauses;
    QStringList troubleshootingSteps;
    QStringList citedEvidence;

    QJsonObject toJson() const;
};

// IP-5: Advisory cross-platform (Wine vs Windows / Wine A vs Wine B) diff analysis.
// Strictly read-only: NEVER overrides deterministic comparability, SSIM, or release-gate verdicts!
struct AiDiffAnalysis {
    bool ok = false;
    bool usedVision = false;
    bool advisoryOnly = true;
    QString modelUsed;
    QString analyzedCaseId;
    QString reasonCode;
    QString summary;
    QStringList environmentDifferences;
    QStringList layoutDifferences;
    QStringList suspectedCompatGaps;
    QStringList recommendedChecks;

    QJsonObject toJson() const;
};

// Central M2 AI Gateway enforcing PrivacyGuard, strict budgets, <=2 schema retries,
// scoped caching, and strict separation between AI proposals and deterministic engine verdicts.
class AiGateway {
public:
    AiGateway(AiConfig config, std::shared_ptr<IAiTransport> transport = nullptr);

    const AiConfig &config() const { return m_config; }
    int textCallsUsed() const { return m_textCallsUsed; }
    int visionCallsUsed() const { return m_visionCallsUsed; }
    bool isTextBudgetExhausted() const { return m_textCallsUsed >= m_config.maxTextCalls; }
    bool isVisionBudgetExhausted() const { return m_visionCallsUsed >= m_config.maxVisionCalls; }
    bool isExploreBudgetExhausted() const {
        return (m_config.shouldSendVisionImage() && !m_sessionVisionUnsupported)
                   ? isVisionBudgetExhausted()
                   : isTextBudgetExhausted();
    }

    bool checkHealth(QString *detailOut = nullptr,
                     const std::atomic<bool> *cancelFlag = nullptr);

    bool listModels(QStringList *modelsOut,
                    QString *detailOut = nullptr,
                    const std::atomic<bool> *cancelFlag = nullptr);

    // A3 active vision capability probe: sends a tiny 64x64 PNG with a random numeric code
    // and marks supported=true ONLY when the model accurately reads the code back.
    VisionProbeResult probeVisionCapability(const std::atomic<bool> *cancelFlag = nullptr);
    bool hasProbedVision() const { return m_visionProbed; }
    const VisionProbeResult &lastVisionProbe() const { return m_lastVisionProbe; }

    // IP-1: Propose classification & candidate cases from redacted AppManifest + fixed plan
    AiPlanProposal planCandidates(const AppManifest &manifest,
                                  const TestPlan &basePlan,
                                  const ActionRegistry &registry,
                                  const std::atomic<bool> *cancelFlag = nullptr);

    // IP-2: Propose next safe exploration action from redacted SoM screenshot & control list
    AiExploreProposal proposeExplorationStep(const QImage &somImage,
                                             const QString &windowTitle,
                                             const ControlTreeSnapshot &controls,
                                             const QHash<int, ControlNode> &markMap,
                                             const QStringList &alreadyExecutedSummary,
                                             int depth,
                                             const QString &scopeKey,
                                             const std::atomic<bool> *cancelFlag = nullptr);

    // U4: Dedicated visual UI target grounder (picks matching numbered SoM mark or normalized icon center)
    AiVisualTargetMatch locateTargetOnSomImage(const QImage &somImage,
                                               const QString &windowTitle,
                                               const QString &targetDescription,
                                               const ControlTreeSnapshot &controls,
                                               const QHash<int, ControlNode> &markMap,
                                               const std::atomic<bool> *cancelFlag = nullptr);

    // U2: Universal workspace bootstrap advisor (distinguishes main workspace vs hub/start/overlay)
    AiBootstrapAdvice adviseWorkspaceBootstrap(const QImage &somImage,
                                               const QString &windowTitle,
                                               const QString &appName,
                                               const ControlTreeSnapshot &controls,
                                               const QHash<int, ControlNode> &markMap,
                                               const std::atomic<bool> *cancelFlag = nullptr);

    // Tutorial Media Distiller: extracts actionable workflow steps, menu labels & shortcuts from a tutorial
    // screenshot or sampled video keyframe (enforces PrivacyGuard + vision budget).
    AiVisualTutorialNote extractTutorialFromImage(const QImage &frame,
                                                  const QString &appName,
                                                  const QString &timestampLabel,
                                                  const QString &subtitleContext = QString(),
                                                  const std::atomic<bool> *cancelFlag = nullptr);

    // IP-3: Classify unexpected popup (never dismisses login/license/error/unknown)
    AiPopupDecision classifyPopup(const QString &popupTitle,
                                  const QString &ocrText,
                                  const ControlTreeSnapshot *controls,
                                  const std::atomic<bool> *cancelFlag = nullptr);

    // IP-4: Advisory visual review of non-sensitive keyframes (does not alter deterministic verdicts)
    AiVisualReview reviewVisualKeyframe(const QImage &frame,
                                        const QString &windowTitle,
                                        const ControlTreeSnapshot *controls,
                                        const QString &contextTag,
                                        const std::atomic<bool> *cancelFlag = nullptr);

    // IP-5: Advisory cross-platform diff analysis on aligned side-by-side screenshot + diff heatmap + metrics
    AiDiffAnalysis analyzeCrossPlatformDiff(const QJsonObject &redactedComparisonSummary,
                                            const QImage &sideBySideDiffImage,
                                            const QString &caseId,
                                            const std::atomic<bool> *cancelFlag = nullptr);

    // IP-6: Fault diagnosis on failed runs (read-only advice, never executes repair commands)
    AiDiagnosticReport diagnoseFailures(const QJsonObject &redactedRunSummary,
                                        const QString &wineLogExcerpt,
                                        const std::atomic<bool> *cancelFlag = nullptr);

    // Budgeted & redacted text dialogue helper used by AppCaseAuthor & DeepUiCrawler
    AiRawResponse invokeTextDialogue(const QString &systemPrompt,
                                     const QString &userText,
                                     const std::atomic<bool> *cancelFlag = nullptr);

    static bool extractJsonObject(const QString &modelText, QJsonObject *out);

private:
    AiRawResponse invokeWithBudget(bool isVision,
                                   const QString &systemPrompt,
                                   const QString &userText,
                                   const QByteArray &pngBytes,
                                   const std::atomic<bool> *cancelFlag);

    AiConfig m_config;
    std::shared_ptr<IAiTransport> m_transport;
    int m_textCallsUsed = 0;
    int m_visionCallsUsed = 0;
    bool m_sessionVisionUnsupported = false;
    bool m_visionProbed = false;
    VisionProbeResult m_lastVisionProbe;
    QHash<QString, QJsonObject> m_scopedCache;
};

} // namespace wv
