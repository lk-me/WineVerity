#pragma once

#include "model/types.h"

#include <QJsonArray>
#include <QJsonObject>

namespace wv {

struct ValidationError {
    QString caseId;
    QString stepId;
    QString fieldPath;
    QString message;

    QString format() const;
    QJsonObject toJson() const;
};

struct StepSpec {
    QString id;
    QString action;
    QJsonObject params; // full raw step object for execution & replay
};

struct TestCaseSpec {
    QString caseId;
    QString name;
    CategoryId category = CategoryId::Lifecycle;
    Severity severity = Severity::P1;
    bool required = true;
    Intensity intensity = Intensity::Low;
    CaseSource source = CaseSource::Fixed;
    qint64 parentEventId = -1;
    QStringList dependsOn;
    QStringList platforms;
    QStringList requiresCaps;
    QStringList preconditions;
    QStringList requirementIds;
    QString caseOrigin;          // "fixed" | "ai_parsed" | "doc_derived" | "dynamic_crawl"
    bool planNotSupported = false;
    QString planNotSupportedReason;
    QString planNotSupportedDetail;
    FailureAttribution planNotSupportedAttribution = FailureAttribution::Env;
    bool hasStressProfile = false;
    QJsonObject stressProfile;
    QList<StepSpec> steps;

    QJsonObject toJson() const;
};

struct ProfileThresholds {
    int readyTimeoutMs = 30000;
    int crossArchReadyTimeoutMs = 60000;
    int gracefulExitTimeoutMs = 15000;
    int anrTimeoutMs = 10000;
    double idleCpuWarnPercent = 90.0;
    int idleCpuWarnDurationMs = 15000;
    int telemetryIntervalMs = 1000;
    int stressTelemetryIntervalMs = 200;
    int memoryWarmupMs = 5000;
    int memoryMinSamples = 10;
    int stableWindowMs = 0;      // F3: continuous stable main window requirement (e.g. 3000ms for Office)
    int maxAutoRelaunch = 1;     // F2: controlled session recovery relaunch budget (default 1, Office 2-3)
    int minMainWidth = 0;        // Optional profile minimum business window width (e.g. 420 for Office to reject 329x96 recovery dialogs)
    int minMainHeight = 0;       // Optional profile minimum business window height (e.g. 260 for Office)

    QJsonObject toJson() const;
};

struct TestPlan {
    QString schemaVersion = QStringLiteral("0.2");
    QString suiteId;
    QString entryId;
    QString appProfile;
    QString profileDisplayName;
    QString templateVersion = QStringLiteral("0.2");
    LifecycleType lifecycle = LifecycleType::Gui;
    Intensity intensity = Intensity::Low;
    bool aiEnabled = false;
    QString loginStrategy = QStringLiteral("skip"); // "skip", "manual_takeover", "credentials"
    ProfileThresholds thresholds;
    QJsonObject effectiveOverrides;                 // T3: frozen runtime overrides (timeouts, sample durations, exit_action)
    QJsonObject requirementsCoverage;               // Phase 2: product spec / version / expected behavior coverage summary
    QJsonObject keytipsMap;                         // A4: optional profile-declared KeyTips map (office_version, supported_languages, bindings)
    QList<TestCaseSpec> cases;

    QJsonObject toJson() const;
};

struct ProfileMatchResult {
    QString profileId;
    QString displayName;
    LifecycleType defaultLifecycle = LifecycleType::Gui;
    QString loginGateHint = QStringLiteral("NONE");
    int score = 0;
    QStringList matchedSignals;
};

class ActionRegistry;
struct CapabilityReport;

struct DynamicPlanResolution {
    QList<TestCaseSpec> resolvedCases;
    QList<TestCaseSpec> executableCases;
    QList<TestCaseSpec> notSupportedCases;
    QList<TestCaseSpec> rejectedDestructiveCases;
    int aiParsedCaseCount = 0;
    int docDerivedCaseCount = 0;
    int notSupportedFilteredCount = 0;
    QString staticPlanSha256;
    QString dynamicPlanSha256;

    QJsonObject toPlanPhasesJson(int staticCaseCount) const;
};

class PlanCompiler {
public:
    static bool parseCaseJson(const QJsonObject &obj,
                              TestCaseSpec *out,
                              QList<ValidationError> *errorsOut);

    static bool parseCaseJson(const QJsonObject &obj,
                              TestCaseSpec *out,
                              QList<ValidationError> *errorsOut,
                              const ActionRegistry *registry);

    static bool validateCases(const QList<TestCaseSpec> &cases,
                              QList<ValidationError> *errorsOut);

    static bool validatePlan(const TestPlan &plan,
                             QList<ValidationError> *errorsOut);

    // F6: Lists CAT_RENDER case IDs that lack assert_visual_match / reference_image (advisory audit)
    static QStringList findRenderCasesWithoutVisualReference(const TestPlan &plan);

    // Deterministic execution stage assignment & stable intra-stage topological sort (T6)
    static int caseExecutionStage(const QString &caseId);
    static QList<const TestCaseSpec *> sortStageCasesTopologically(
        const QList<const TestCaseSpec *> &stageCases);

    static ProfileMatchResult classifyEntry(const CandidateEntry &entry,
                                            const QString &profilesDir);

    static bool compile(const CandidateEntry &entry,
                        const QString &profilesDir,
                        const QString &explicitProfileId,
                        Intensity intensity,
                        bool aiEnabled,
                        const QString &loginStrategy,
                        TestPlan *planOut,
                        QList<ValidationError> *errorsOut,
                        QString *blockReasonCodeOut,
                        QString *blockMessageOut);

    static bool compile(const CandidateEntry &entry,
                        const QString &profilesDir,
                        const QString &explicitProfileId,
                        Intensity intensity,
                        bool aiEnabled,
                        const QString &loginStrategy,
                        const ActionRegistry *registry,
                        TestPlan *planOut,
                        QList<ValidationError> *errorsOut,
                        QString *blockReasonCodeOut,
                        QString *blockMessageOut);

    // A3 Stage-2 dynamic plan resolution: rejects unguarded session-destructive AI cases,
    // resolves semantic click cases against CapabilityReport (marking unlocatable cases
    // NOT_SUPPORTED / CAPABILITY_MISSING at plan time), and computes dual plan SHA-256 digests.
    static QString computePlanSha256(const TestPlan &plan);
    static DynamicPlanResolution resolveDynamicPlan(const TestPlan &staticPlan,
                                                    const QList<TestCaseSpec> &candidateDynamicCases,
                                                    const CapabilityReport &caps,
                                                    const QJsonObject &keytipsMap = QJsonObject(),
                                                    const QStringList &discoveredOcrLabels = QStringList());
};

} // namespace wv
