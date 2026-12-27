#pragma once

#include "ai/ai_gateway.h"
#include "display/display_driver.h"
#include "engine/mock_http_server.h"
#include "engine/run_health_monitor.h"
#include "engine/test_runner.h"
#include "monitor/telemetry_monitor.h"
#include "plan/action_registry.h"
#include "probe/capability_probe.h"
#include "probe/control_probe.h"
#include "sandbox/l1_sandbox.h"
#include "sandbox/prepared_package.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonObject>
#include <QProcess>
#include <QSet>

#include <memory>

namespace wv {

// Owns all per-run resources, frozen plan/registry snapshots, monotonic clock,
// target window/lifecycle state, and idempotent resource reclamation for one run_id.
class RunSession {
public:
    RunSession(RunOptions opts, TestRunner::DisplayFactory displayFactory);
    ~RunSession();

    RunSession(const RunSession &) = delete;
    RunSession &operator=(const RunSession &) = delete;

    // Monotonic clock & cancellation helpers
    bool isCancelled() const;
    qint64 elapsedMs() const;
    qint64 remainingBudgetMs(qint64 deadlineElapsedMs) const;
    int resolvedReadyTimeoutMs(int stepTimeoutMs) const;
    int resolvedStableWindowMs() const;
    int resolvedMaxAutoRelaunch() const;
    int resolvedExitTimeoutMs(int stepTimeoutMs) const;
    // Materializes effective runtime overrides (timeouts, sample durations, exit_action)
    // directly into the frozen TestPlan contract so archived replay & ParityComparator see exact rules (T3).
    void applyRuntimeOverridesToFrozenPlan();

    // Resource acquisition helpers
    bool createDisplayDriver(QString *errorOut);
    void refreshAvailableCapabilities();

    // Idempotent teardown of processes, sandbox, and display owned by this run_id.
    // Destructor invokes this as a fallback if finish() was not called.
    CleanupStatus reclaimResources();

    const RunOptions &options() const { return m_options; }
    RunOutcome &outcome() { return m_outcome; }
    const RunOutcome &outcome() const { return m_outcome; }
    RunResult &result() { return m_outcome.result; }
    const RunResult &result() const { return m_outcome.result; }

    L1Sandbox &sandbox() { return m_sandbox; }
    const L1Sandbox &sandbox() const { return m_sandbox; }
    TelemetryMonitor &telemetry() { return m_telemetry; }
    const TelemetryMonitor &telemetry() const { return m_telemetry; }
    IDisplayDriver *display() const { return m_display.get(); }
    QProcess &appProcess() { return m_appProc; }
    QProcess &secondProcess() { return m_secondProc; }
    QProcess &processForAttempt(int attempt) { return (attempt >= 2) ? m_secondProc : m_appProc; }

    ActionRegistry &actionRegistry() { return m_actionRegistry; }
    const ActionRegistry &actionRegistry() const { return m_actionRegistry; }

    MockHttpServer *ensureMockHttpServer(QString *errorOut = nullptr);
    MockHttpServer *mockHttpServer() const { return m_mockHttp.get(); }
    IControlProbe *controlProbe() const { return m_controlProbe.get(); }
    AiGateway *aiGateway() const { return m_aiGateway.get(); }
    void setAiGateway(std::unique_ptr<AiGateway> gw) { m_aiGateway = std::move(gw); }
    QString taskDocsDir() const;
    QString expandVariables(const QString &input) const;

    CandidateEntry selectedEntry;
    bool hasSelectedEntry = false;
    QString profilesDir;
    QString preparedRootfsDir;
    QString targetPlatform = QStringLiteral("WINE");

    LaunchCommand launchCmd;
    bool hasLaunchCmd = false;

    WindowInfo mainWindow;
    bool mainWindowReady = false;
    int currentLaunchAttempt = 1;
    QElapsedTimer launchAttemptTimer;
    bool wrapperExitedEarly = false;
    bool sawAnyMappedWindow = false;
    bool sawSplashWindow = false;
    bool sawOnlyBlankWindow = false;
    bool loginGateDetected = false;
    QString loginDialogTitle;
    bool inSensitiveTakeover = false;

    // Non-GUI lifecycle tracking (TRAY / SERVICE / CLI)
    bool trayOrServiceResidentReady = false;
    bool cliFinished = false;
    int cliExitCode = -1;
    QString cliStdoutPath;
    QString cliStderrPath;

    QSet<QString> availableCaps;
    QSet<QString> satisfiedPreconditions;
    QHash<QString, QString> runtimeVars;
    QJsonObject effectiveConfig;
    QJsonArray stressStepResults;
    QJsonArray executedDynamicCases; // R9: persisted to replay_bundle/dynamic_cases.json for parity contract comparison

    // Run-scoped verified locator memo: once a semantic target has been located & clicked successfully,
    // later cases reuse its screen position ONLY when a fresh pixel patch of that exact region still matches
    // (otherwise the full LocatorChain runs again). Avoids re-spending OCR/vision calls on identical menus.
    struct LocatorMemoEntry {
        QPoint clickPoint;
        QRect bounds;
        QRect windowGeometry;
        QImage patch;
        QString strategy;
        QString matchedName;
        int hits = 0;
    };
    QHash<QString, LocatorMemoEntry> locatorMemo;

    bool reportTreeReady = false;
    bool isolationPreflightPassed = false;
    bool sandboxPrepared = false;
    bool displayStarted = false;
    bool appLaunched = false;
    bool resourcesReclaimed = false;
    bool finalized = false;

    int functionalExecuted = 0;
    int functionalFailed = 0;

    // A1/A5/F2: Live session health, last action attribution, controlled relaunch & circuit breaker
    QString lastExecutedCaseId;
    QString lastExecutedStepId;
    QString lastExecutedAction;
    QJsonObject lastExecutedStepParams;
    qint64 lastActionMonoMs = -1;
    int autoRelaunchCount = 0;
    qint64 wineLogRelaunchOffset = 0;
    bool needsDocumentStateReset = false;
    bool sessionLostUnrecoverable = false;
    QString sessionLostRootCauseCase;
    QString sessionLostRootCauseStep;
    QString sessionLostReasonCode;
    FailureAttribution sessionLostAttribution = FailureAttribution::None;
    QStringList sessionLostEvidencePaths;
    RunHealthMonitor healthMonitor;

    // A3/A4/F9/F13: Runtime capability snapshot, xattr restore report & active-operation telemetry samples
    CapabilityReport runtimeCapabilities;
    XattrRestoreReport xattrReport;
    // Runtime UI archetype & window capability self-check (app-agnostic, zero per-app hardcoding)
    bool windowResizableProbed = false;
    bool windowResizable = true;
    QString detectedUiArchetype; // "native_hmenu" | "persistent_ribbon" | "custom_top_bar" | "borderless_alt_menu"
    QList<TelemetrySample> activeOperationSamples;

private:
    RunOptions m_options;
    TestRunner::DisplayFactory m_displayFactory;
    RunOutcome m_outcome;
    QElapsedTimer m_totalTimer;
    ActionRegistry m_actionRegistry;
    L1Sandbox m_sandbox;
    TelemetryMonitor m_telemetry;
    std::unique_ptr<IDisplayDriver> m_display;
    std::unique_ptr<MockHttpServer> m_mockHttp;
    std::unique_ptr<IControlProbe> m_controlProbe;
    std::unique_ptr<AiGateway> m_aiGateway;
    QProcess m_appProc;
    QProcess m_secondProc;
};

} // namespace wv
