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

struct AiConfig {
    bool enabled = false;
    QString endpoint = QStringLiteral("http://127.0.0.1:11434/v1"); // OpenAI-compatible / Ollama / vLLM
    QString model = QStringLiteral("qwen2.5:7b");
    QString visionModel; // defaults to `model` when empty
    QString apiKeyEnvVar = QStringLiteral("WINEVERITY_AI_API_KEY");
    int maxVisionCalls = 80;
    int maxTextCalls = 40;
    int maxExploreDepth = 4;
    int maxDynamicCases = 12;
    int perRequestTimeoutMs = 20000;
};

struct AiRawResponse {
    bool ok = false;
    int httpStatus = 0;
    QString content;
    QString errorCode; // "AI_UNAVAILABLE", "AI_TIMEOUT", "AI_HTTP_ERROR", "CANCELLED"
    QString errorDetail;
};

// Pluggable transport so real OpenAI/Ollama HTTP calls and deterministic offline unit tests
// share the exact same PrivacyGuard, JSON schema validation, retry, budget, and cache logic.
class IAiTransport {
public:
    virtual ~IAiTransport() = default;

    virtual bool checkHealth(const AiConfig &cfg,
                             QString *detailOut,
                             const std::atomic<bool> *cancelFlag = nullptr) = 0;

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

    AiRawResponse chatCompletion(const AiConfig &cfg,
                                 const QString &model,
                                 const QString &systemPrompt,
                                 const QString &userText,
                                 const QByteArray &pngImageBytes,
                                 const std::atomic<bool> *cancelFlag = nullptr) override;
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

    bool checkHealth(QString *detailOut = nullptr,
                     const std::atomic<bool> *cancelFlag = nullptr);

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

    // IP-6: Fault diagnosis on failed runs (read-only advice, never executes repair commands)
    AiDiagnosticReport diagnoseFailures(const QJsonObject &redactedRunSummary,
                                        const QString &wineLogExcerpt,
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
    QHash<QString, QJsonObject> m_scopedCache;
};

} // namespace wv
