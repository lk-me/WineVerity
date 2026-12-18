#pragma once

#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "report/result_aggregator.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace wv {

struct SemanticControlTarget {
    QString name;
    QString role;
    QString className;
    int plannedCount = 0;

    QJsonObject toJson() const;
    static SemanticControlTarget fromJson(const QJsonObject &obj);
};

struct StressRecipeStep {
    QString caseId;
    QString caseName;
    QString stepId;
    QString action; // "stress_approved_controls" | "stress_hotkey_burst"
    Severity severity = Severity::P0;
    bool required = false;
    QStringList dependsOn;
    QStringList requiresCaps;
    QStringList preconditions;
    int stepTimeoutMs = 10000;
    QJsonObject rawStressProfile; // Exact frozen stress_profile from source run for R2 comparability
    QString targetNameFilter;     // Optional source step filter params preserved for R2 comparability
    QString targetRoleFilter;
    QString targetClassFilter;
    QList<SemanticControlTarget> semanticTargets;
    QList<QStringList> hotkeyCombos;
    int rateHz = 10;
    int durationMs = 3000;
    int plannedCount = 30;
    int minRequiredCount = 15;
    double minLoadRatio = 0.5;
    int cooldownObserveMs = 5000;
    bool stopOnFocusLoss = true;
    QList<StepSpec> postStressSteps; // process alive, responsive, business edit/undo/readback assertions

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, StressRecipeStep *out, QString *errOut = nullptr);
};

struct StressRecipe {
    QString schemaVersion = QStringLiteral("0.2");
    QString recipeId;
    QString appId;
    QString entryId;
    QString appBuild;
    QString appProfile;
    QString sourceRunId;
    QString staticPlanSha256;
    QString dynamicPlanSha256;
    QStringList approvedScopeCaseIds;
    QString auditStatus = QStringLiteral("candidate_stress_recipe"); // "candidate_stress_recipe" | "approved_fixed_recipe" | "audited_fixed_recipe"
    QString recipeSha256;
    bool allowOfflineReplay = true;
    bool aiGenerationForbidden = true;
    quint64 seed = 0;
    QStringList setupPreconditions;
    QJsonObject cleanupPolicy;
    QList<StressRecipeStep> steps;

    QJsonObject toJson(bool includeDigest = true) const;
    QString computeCanonicalSha256() const;
    static bool fromJson(const QJsonObject &obj, StressRecipe *out, QString *errOut = nullptr);
};

struct RegressionArchiveInfo {
    QString appId;
    QString entryId;
    QString appBuild;
    QString runId;
    QString archivedRunDir;
    QString manifestPath;
    QString stressRecipePath;
    QString stressResultPath;
    QString verdict;
    QString runStatus;
    QString baselineStatus; // "candidate" | "approved" | "rejected"
    bool preservedExistingApprovedBaseline = false;
    QString existingApprovedRunId;

    QJsonObject toJson() const;
};

struct StressReplayAuditOptions {
    QString targetAppId;
    QString targetEntryId;
    QString targetAppBuild;
    QString expectedRecipeSha256;
    QString expectedSourceRunId;
    QString expectedStaticPlanSha256;
    QString expectedDynamicPlanSha256;
    bool allowCandidateRecipe = false;
    bool allowTargetOverride = false;
};

struct BaselineApprovalOptions {
    bool acceptPartialScope = false; // Review-7 #7: explicit opt-in for NOT_SUPPORTED partial-scope baselines
};

class RegressionPack {
public:
    static QString sanitizeSegment(const QString &raw, const QString &fallback = QStringLiteral("unknown"));

    // Builds replay_bundle/regression_manifest.json from a finalized RunResult.
    static QJsonObject buildRegressionManifest(const RunResult &run,
                                               const QString &baselineStatus = QStringLiteral("candidate"));

    // Builds replay_bundle/stress_recipe.json (candidate status until explicitly approved).
    // Returns false if the run has no stress cases/steps.
    static bool buildStressRecipe(const RunResult &run, StressRecipe *out);

    // Builds replay_bundle/stress_result.json combining per-step load/recovery metrics,
    // telemetry CPU/PSS/RSS/residuals, and business verification outcomes.
    static QJsonObject buildStressResult(const RunResult &run);

    // Loads & strictly audits a stress_recipe.json for FixedStressReplay mode (R1/R5):
    // Checks allow_offline_replay, approval status, canonical SHA-256 digest, app_id/entry_id binding,
    // allowed actions, bounded budgets, and post-stress assertions BEFORE launching anything.
    static bool loadAndAuditStressRecipe(const QString &recipePath,
                                         const ActionRegistry *registry,
                                         StressRecipe *out,
                                         QString *reasonCodeOut,
                                         QString *errorOut,
                                         const StressReplayAuditOptions &auditOpts = StressReplayAuditOptions{});

    // Compiles an audited StressRecipe into a FixedStressReplay TestPlan preserving the exact
    // frozen stress contract (required, depends_on, requires, stress_profile, timeout_ms, all targets)
    // so FixedStressReplay stays strictly comparable with the source run & recipe baseline (R2/R5).
    static bool compileFixedStressPlan(const StressRecipe &recipe,
                                       const CandidateEntry &entry,
                                       const QString &profilesDir,
                                       const QString &loginStrategy,
                                       const ActionRegistry *registry,
                                       TestPlan *planOut,
                                       QString *reasonCodeOut,
                                       QString *errorOut);

    // Archives a published report directory into:
    //   <repoRoot>/<app_id>/<entry_id>/<app_build>/<run_id>/
    // Preserves original PASS/FAIL/INCOMPLETE/CANCELLED status and NEVER overwrites approved baselines!
    static bool archiveRun(const QString &reportDir,
                           const QString &repoRoot,
                           const QStringList &intentionalChanges,
                           RegressionArchiveInfo *infoOut,
                           QString *errorOut);

    // Explicitly approves ONLY a complete, non-diagnostic COMPLETED/PASS run (R1):
    // Verifies every planned stress step's recipe & result (non-corrupt, load met, recovered, PASS),
    // promotes stress_recipe.json to approved_fixed_recipe with canonical SHA-256,
    // and atomically updates approved_baseline.json + regression_index.json.
    static bool approveBaseline(const QString &repoRoot,
                                const QString &archivedRunDir,
                                const QString &approverNote,
                                QString *errorOut,
                                const BaselineApprovalOptions &approvalOpts = BaselineApprovalOptions{});
};

} // namespace wv
