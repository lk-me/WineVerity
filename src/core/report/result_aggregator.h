#pragma once

#include "model/types.h"
#include "plan/plan_compiler.h"

#include <QMap>

namespace wv {

struct CaseResult {
    QString caseId;
    QString name;
    CategoryId category = CategoryId::Lifecycle;
    Severity severity = Severity::P1;
    bool required = true;
    CaseSource source = CaseSource::Fixed;
    CaseStatus status = CaseStatus::Blocked;
    DispatchStatus dispatchStatus = DispatchStatus::NotRun;
    VerificationStatus verificationStatus = VerificationStatus::NotApplicable;
    FailureAttribution attribution = FailureAttribution::None;
    bool businessAssertionVerified = false;
    bool userExcluded = false;
    QString reasonCode;
    QString rootCauseCase;
    QString rootCauseStep;
    QString locatorUsed;
    double locatorConfidence = 0.0;
    QString detail;
    qint64 durationMs = 0;
    int assertionsPassed = 0;
    int assertionsFailed = 0;
    QStringList evidencePaths;

    QJsonObject toJson() const;
};

struct DefectRecord {
    QString defectId;
    Severity defectSeverity = Severity::P1;
    FailureAttribution attribution = FailureAttribution::App;
    QString reasonCode;
    QStringList caseIds;
    QString stepId;
    QString impact;
    QString severityReason;
    QString expected;
    QString observed;
    QString backtrace;
    QStringList evidencePaths;

    QJsonObject toJson() const;
};

struct BlockReasonRank {
    QString reasonCode;
    FailureAttribution attribution = FailureAttribution::None;
    QString rootCauseCase;
    int count = 0;

    QJsonObject toJson() const;
};

struct BucketCounts {
    int planned = 0;
    int applicable = 0; // planned - na
    int selected = 0;   // applicable - userExcluded (CANCELLED remains in selected)
    int userExcluded = 0;
    int executed = 0;   // pass + fail
    int pass = 0;
    int verifiedPass = 0;
    int fail = 0;
    int dispatchedUnverified = 0;
    int blocked = 0;
    int notSupported = 0;
    int envBlocked = 0;
    int skip = 0;
    int na = 0;

    QString execPassRateText() const;
    QString actualExecutionRateText() const;
    QString effectiveVerificationRateText() const;
    QJsonObject toJson() const;
};

struct AggregatedSummary {
    BucketCounts overallTotal;
    BucketCounts fixedTotal;       // Frozen plan aggregate (kept for backward compatibility)
    BucketCounts fixedSourceTotal; // Pure FIXED + MANUAL source bucket (F12 by_source.FIXED)
    BucketCounts aiPlannedTotal;   // Pure AI_PLANNED source bucket (F12 by_source.AI_PLANNED)
    BucketCounts dynamicTotal;     // Pure AI_RUNTIME_EXPANDED source bucket (F12 by_source.DYNAMIC)
    QMap<CategoryId, BucketCounts> fixedByCategory;
    QMap<Severity, BucketCounts> fixedBySeverity;
    QMap<CategoryId, BucketCounts> dynamicByCategory;
    QMap<Severity, BucketCounts> dynamicBySeverity;

    QMap<Severity, int> defectsBySeverity;
    QMap<FailureAttribution, int> defectsByAttribution;
    int totalUniqueDefects = 0;

    double lowCoverageVerdictThreshold = 0.50;
    int plannedCount = 0;
    int applicableCount = 0;
    int selectedCount = 0;
    int userExcludedCount = 0;
    int actualExecutionCount = 0;
    bool hasActualExecutionRate = false;
    double actualExecutionRate = 0.0;
    QString actualExecutionRateText;

    int effectiveVerificationCount = 0;
    bool hasEffectiveVerificationRate = false;
    double effectiveVerificationRate = 0.0;
    QString effectiveVerificationRateText;

    QList<BlockReasonRank> topBlockReasons;

    bool hasFixedExecPassRate = false;
    double fixedExecPassRate = 0.0;
    QString fixedExecPassRateText;

    bool hasFixedCoverageRate = false;
    double fixedCoverageRate = 0.0;
    QString fixedCoverageRateText;

    bool hasDynamicExecPassRate = false;
    double dynamicExecPassRate = 0.0;
    QString dynamicExecPassRateText;

    int requiredIncompleteCount = 0;
    int optionalIncompleteCount = 0;
    int totalExecutedCases = 0;

    Verdict verdict = Verdict::Incomplete;
    QString verdictReason;

    QJsonObject toJson() const;
};

struct TelemetryPhaseSummary {
    QString phaseName; // "steady_baseline" | "active_operation"
    int samplesCollected = 0;
    bool hasRss = false;
    double peakRssMiB = 0.0;
    bool hasPss = false;
    double peakPssMiB = 0.0;
    bool hasCpu = false;
    double peakCpuPercent = 0.0;
    QString memoryTrend = QStringLiteral("insufficient_samples");
    bool hasMemorySlope = false;
    double memorySlopeMiBPerMin = 0.0;
    bool highCpuObserved = false;

    QJsonObject toJson() const;
};

struct TelemetrySummary {
    qint64 templateSeedMs = -1;
    qint64 firstWindowMapMs = -1;
    qint64 firstReadyMs = -1;
    qint64 secondReadyMs = -1;
    qint64 gracefulExitMs = -1;
    int effectiveReadyTimeoutMs = 0;
    QString readyTimeoutSource; // "override" | "profile" | "step_default"

    bool hasPss = false;
    double peakPssMiB = 0.0;
    QString pssUnavailableReason;
    bool hasRss = false;
    double peakRssMiB = 0.0;
    QString memoryTrend = QStringLiteral("insufficient_samples"); // "stable", "suspected_growth", "insufficient_samples"
    bool hasMemorySlope = false;
    double memorySlopeMiBPerMin = 0.0;

    bool hasCpu = false;
    double peakCpuPercent = 0.0;
    bool highCpuObserved = false;
    bool anrDetected = false;

    int residualBusinessProcsBeforeCleanup = 0;
    int zombieProcsBeforeCleanup = 0;
    QString wineserverExitNote;
    QStringList observedBusinessProcesses;

    // F13: Two-stage telemetry separating post-ready steady baseline from active workload phase
    TelemetryPhaseSummary steadyBaseline;
    TelemetryPhaseSummary activeOperation;

    QJsonObject toJson() const;
};

struct RunResult {
    QString schemaVersion = QStringLiteral("0.3");
    QString runId;
    QString entryId;
    QString appName;
    QString appVersion;
    QString startedAtIso;
    QString finishedAtIso;
    qint64 durationMs = 0;

    QString displayMode = QStringLiteral("headless_xvfb");
    QString targetPlatform = QStringLiteral("WINE");
    Intensity intensity = Intensity::Low;
    QString executionMode = QStringLiteral("standard_low"); // "standard_low" | "standard_high" | "fixed_stress_replay" | "diagnostic_trace"
    bool traceEnabled = false;
    QStringList traceModules;
    QString wineCommit;
    QString wineBuildArgs;
    QString wineDllOverrides;
    QString prefixTemplateSha256;
    QStringList intentionalChanges;
    bool aiEnabled = false;
    QString aiModel;
    QString loginStrategy = QStringLiteral("skip");

    // Verification scope statuses (unpack / original_entry / functional / full_install)
    QJsonObject verificationScope;
    HostEnvironment hostEnv;
    AppManifest manifest;
    TestPlan plan;
    TelemetrySummary telemetry;

    RunStatus runStatus = RunStatus::Completed;
    CleanupStatus cleanupStatus = CleanupStatus::NotNeeded;
    QString cleanupDetail;
    bool appCrashed = false;
    bool missingRequiredEvidence = false;
    bool explorationStoppedEarly = false;
    QString explorationStopReason;

    QList<CaseResult> cases;
    QList<DefectRecord> defects;
    QStringList warnings;
    QString startupErrorLogExcerpt; // Redacted startup/Wine stderr error excerpt embedded directly in reports
    QString appStdoutExcerpt;       // Redacted app stdout excerpt on failed/unready runs
    QJsonObject evidenceIndex;
    QJsonObject aiDocAuthoring;     // Step-1 known/unknown classification, AI product doc & 100+ authored case summary
    QJsonObject aiExploration;
    QJsonObject aiDiagnostics;
    QList<TestCaseSpec> authoredUiCatalog; // Post-login discovered UI full catalog (3,000+ cases, kept separate from fixed plan denominator)
    QJsonArray stressStepResults;   // Phase 3: per-step load/recovery metrics for stress_result.json & stress_recipe.json
    QJsonArray executedDynamicCases; // R9: executed dynamic case specs persisted to replay_bundle/dynamic_cases.json
    QByteArray wineCallsJsonlBytes; // Phase 4: observed normalized wine_calls.jsonl (diagnostic runs)
    QJsonObject wineTestsDocument;  // Phase 4: replay_bundle/wine_tests.json

    // Schema 0.3 / Review-7 A2 & A5 extensions
    bool isLegacyReport = false;
    QString legacySchemaVersion;
    bool runAnomaly = false;
    QString runAnomalyReason;
    bool fatalEnvBlocked = false;
    QString fatalEnvReason;
    bool preflightBlocked = false;
    QString preflightBlockReason;
    FailureAttribution preflightBlockAttribution = FailureAttribution::None;
    QString packageDefectAdvice;
    double lowCoverageVerdictThreshold = 0.50;
    QJsonObject capabilityReport;
    QJsonObject planPhases;

    AggregatedSummary summary;

    QJsonObject toJson() const;
};

struct ApplicabilityResult {
    bool applicable = true;
    QString reasonCode;
    QString detail;
};

class ResultAggregator {
public:
    // Shared platform & lifecycle applicability rule used by both CaseExecutor and aggregation (R3).
    static ApplicabilityResult evaluateApplicability(const TestCaseSpec &spec,
                                                     const QString &targetPlatform,
                                                     LifecycleType lifecycle);

    // Aligns run->cases against the frozen run->plan.cases, deduplicating retries (preserving confirmed FAIL)
    // and backfilling any unexecuted planned cases with BLOCKED/SKIP/N/A according to run status & requiredness.
    static void reconcileWithFrozenPlan(RunResult *run);

    // Semantic anti-no-action-PASS guard (replaces 50ms heuristic):
    // Functional cases MUST have at least one DISPATCHED interaction AND >=1 VERIFIED business assertion.
    static bool isHealthOnlyAssertion(const QString &action);
    static bool specHasBusinessAssertion(const TestCaseSpec &spec);
    static bool requiresBusinessActionAndAssertion(const CaseResult &cr, const TestCaseSpec *spec = nullptr);
    static bool applySemanticPassGuard(CaseResult *cr, const TestCaseSpec *spec = nullptr, bool isLegacyReport = false);

    // Backward-compatible wrapper delegating to semantic pass guard (no longer relies on 50ms threshold).
    static bool applyFastPassNoEvidenceGuard(CaseResult *cr, bool requireEvidenceForFastRuntime = true);

    static AggregatedSummary aggregate(const RunResult &run);
};

} // namespace wv
