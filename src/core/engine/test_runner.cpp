#include "engine/test_runner.h"

#include "ai/ai_gateway.h"
#include "ai/app_case_author.h"
#include "analyzer/package_analyzer.h"
#include "arch/arch_probe.h"
#include "engine/case_executor.h"
#include "engine/failure_attributor.h"
#include "engine/gui_lifecycle.h"
#include "engine/high_explorer.h"
#include "engine/run_finalizer.h"
#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "engine/state_keeper.h"
#include "engine/step_executor.h"
#include "engine/vnc_takeover.h"
#include "engine/workspace_bootstrap.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "probe/capability_probe.h"
#include "probe/locator_chain.h"
#include "regression/regression_pack.h"
#include "sandbox/l1_sandbox.h"
#include "sandbox/prepared_package.h"
#include "spec/requirements_spec.h"
#include "tutorial/tutorial_ingestor.h"
#include "util/qt_compat.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QThread>

#include <algorithm>

namespace wv {

namespace {

bool selectCandidateEntry(const RunOptions &opts,
                          const AppManifest &manifest,
                          CandidateEntry *selectedOut,
                          QString *reasonCodeOut,
                          QString *messageOut) {
    if (selectedOut) *selectedOut = CandidateEntry{};
    if (reasonCodeOut) reasonCodeOut->clear();
    if (messageOut) messageOut->clear();

    if (!opts.entryId.isEmpty()) {
        for (const auto &e : manifest.entries) {
            if (e.entryId == opts.entryId) {
                if (selectedOut) *selectedOut = e;
                return true;
            }
        }
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("ENTRY_NOT_FOUND");
        if (messageOut) *messageOut = QStringLiteral("Requested entry_id '%1' not found").arg(opts.entryId);
        return false;
    }

    if (manifest.entries.size() == 1) {
        if (selectedOut) *selectedOut = manifest.entries.first();
        return true;
    }

    if (reasonCodeOut) *reasonCodeOut = QStringLiteral("LAUNCH_PLAN_REQUIRED");
    if (messageOut) {
        *messageOut = manifest.entries.isEmpty()
            ? QStringLiteral("No candidate entries discovered; explicit LaunchPlan required")
            : QStringLiteral("Multiple entries (%1) found; specify --entry <entry_id>").arg(manifest.entries.size());
    }
    return false;
}

} // namespace

TestRunner::TestRunner(DisplayFactory displayFactory)
    : m_displayFactory(std::move(displayFactory)) {}

RunOutcome TestRunner::run(const RunOptions &opts) {
    RunSession session(opts, m_displayFactory);
    RunRecorder recorder(session);
    RunFinalizer finalizer(session, recorder);
    RunResult &res = session.result();

    // 0. Pre-check output directory BEFORE launching anything (G3.1)
    if (!recorder.ensureReportTree()) {
        res.runStatus = RunStatus::Error;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        return finalizer.finish(false);
    }

    // 0b. Check cancellation BEFORE analysis, display, or app startup (R4)
    if (session.isCancelled()) {
        res.runStatus = RunStatus::Cancelled;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        recorder.recordEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("CANCELLED"),
                             QStringLiteral("CANCELLED"), QStringLiteral("Run cancelled before startup"));
        return finalizer.finish(true);
    }

    int progressHighWater = 0;
    auto emitProgress = [&](int pct, const QString &stage, const QString &detail) {
        if (pct >= 0) {
            pct = std::clamp(pct, progressHighWater, 100);
            progressHighWater = pct;
        }
        if (opts.callbacks.onProgress) {
            opts.callbacks.onProgress(pct, stage, detail);
        }
    };

    // 1. Static package analysis & content-addressed rootfs preparation (PreparedPackage)
    recorder.recordEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("START"), {}, opts.inputPath);
    emitProgress(1, QStringLiteral("parse"), QFileInfo(opts.inputPath).fileName());

    const QFileInfo inputFi(opts.inputPath);
    const AppManifest *reusableManifest = nullptr;
    if (!opts.precomputedManifest.entries.isEmpty()
        && !opts.precomputedManifest.inputSha256.isEmpty()
        && opts.precomputedManifest.inputPath == inputFi.absoluteFilePath()
        && opts.precomputedFileSize >= 0
        && inputFi.exists()
        && inputFi.size() == opts.precomputedFileSize
        && inputFi.lastModified().toMSecsSinceEpoch() == opts.precomputedMtimeMs) {
        reusableManifest = &opts.precomputedManifest;
    }

    auto prepProgressCb = [&](const AnalyzeProgress &ap) {
        if (ap.percent >= 0) {
            emitProgress(1 + (std::clamp(ap.percent, 0, 100) * 5) / 100, ap.stage, ap.detail);
        } else {
            emitProgress(-1, ap.stage, ap.detail);
        }
    };

    QString parseErr;
    PreparedPackage prepared;
    if (!PreparedPackage::acquire(opts.inputPath,
                                  &prepared,
                                  &parseErr,
                                  QString(),
                                  prepProgressCb,
                                  opts.cancelFlag,
                                  reusableManifest)) {
        if (session.isCancelled()) {
            res.runStatus = RunStatus::Cancelled;
            res.cleanupStatus = CleanupStatus::NotNeeded;
            recorder.recordEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("CANCELLED"),
                                 QStringLiteral("CANCELLED"), parseErr);
            return finalizer.finish(true);
        }
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        recorder.recordWarning(parseErr);
        recorder.recordEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("BLOCKED"),
                             QStringLiteral("ANALYZE_FAILED"), parseErr);
        return finalizer.finish(true);
    }
    res.manifest = prepared.manifest;
    for (const QString &mw : res.manifest.warnings) {
        recorder.recordWarning(mw);
    }
    session.preparedRootfsDir = prepared.readOnlyRootfsDir;
    session.xattrReport = prepared.xattrReport;
    if (prepared.xattrReport.isPackageDefect && !prepared.xattrReport.postinstAdvice.isEmpty()) {
        res.packageDefectAdvice = prepared.xattrReport.postinstAdvice;
    }
    if (prepared.xattrReport.restoredCount > 0 || prepared.xattrReport.failedCount > 0
        || prepared.xattrReport.orphanedReparseStubCount > 0) {
        recorder.recordEvent(QStringLiteral("prepare"), {}, {},
                             QStringLiteral("XATTR_") + prepared.xattrReport.health, {},
                             prepared.xattrReport.detail);
    }
    emitProgress(6, QStringLiteral("plan"),
                 prepared.fromCache
                     ? QStringLiteral("Using cached read-only rootfs")
                     : QStringLiteral("Package rootfs prepared"));

    const QString baseSlug = QFileInfo(opts.inputPath).completeBaseName();
    res.appName = !res.manifest.debPackage.isEmpty() ? res.manifest.debPackage : baseSlug;
    res.appVersion = res.manifest.debVersion;

    QString selRc, selMsg;
    if (!selectCandidateEntry(opts, res.manifest, &session.selectedEntry, &selRc, &selMsg)) {
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        recorder.recordWarning(selMsg);
        recorder.recordEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("BLOCKED"), selRc, selMsg);
        return finalizer.finish(true);
    }
    session.hasSelectedEntry = true;

    // F11: Pre-resolve effective runtime Wine from manifest/launcher before launch (refined again post-launch from /proc/<pid>/exe)
    {
        const EffectiveWineInfo preWine = ArchProbe::resolveEffectiveWine(
            session.selectedEntry, session.preparedRootfsDir, {}, res.hostEnv, opts.useInstalledAppRoot);
        res.hostEnv.effectiveWinePath = preWine.winePath;
        res.hostEnv.effectiveWineVersion = preWine.wineVersion;
        res.hostEnv.effectiveWineSource = preWine.source;
    }

    const CandidateEntry &selected = session.selectedEntry;
    res.entryId = selected.entryId;
    if (!selected.displayName.isEmpty()) res.appName = selected.displayName;
    if (!selected.pe.productVersion.isEmpty()) res.appVersion = selected.pe.productVersion;
    else if (!selected.registry.displayVersion.isEmpty()) res.appVersion = selected.registry.displayVersion;

    if (!selected.valid) {
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        const QString rc = selected.reasonCode.isEmpty() ? QStringLiteral("INVALID_ENTRY") : selected.reasonCode;
        recorder.recordWarning(selected.invalidReason);
        recorder.recordEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("BLOCKED"), rc, selected.invalidReason);
        return finalizer.finish(true);
    }

    // 2. Load single frozen ActionRegistry snapshot & compile TestPlan
    QString regErr;
    session.actionRegistry() = ActionRegistry::loadForProfilesDir(session.profilesDir, &regErr);
    if (!session.actionRegistry().isLoaded()) {
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        const QString msg = regErr.isEmpty()
            ? QStringLiteral("Failed to load ActionRegistry from %1").arg(session.profilesDir)
            : regErr;
        recorder.recordWarning(msg);
        recorder.recordEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("BLOCKED"),
                             QStringLiteral("ACTION_REGISTRY_LOAD_FAILED"), msg);
        return finalizer.finish(true);
    }

    const bool isFixedStressReplay = opts.fixedStressReplay || !opts.stressRecipePath.isEmpty();
    const bool isDynamicCatalogReplay = !isFixedStressReplay && opts.dynamicCatalogReplayMode && !opts.dynamicReplayCases.isEmpty();
    res.traceEnabled = opts.traceWineApi;
    res.traceModules = opts.traceModules;
    res.intentionalChanges = opts.intentionalChanges;
    session.sandbox().setWineApiTrace(opts.traceWineApi, opts.traceModules);
    if (isFixedStressReplay) {
        res.executionMode = QStringLiteral("fixed_stress_replay");
        res.intensity = Intensity::High;
        res.aiEnabled = false;
    } else if (isDynamicCatalogReplay) {
        res.executionMode = QStringLiteral("dynamic_catalog_retest");
    } else if (opts.traceWineApi) {
        res.executionMode = QStringLiteral("diagnostic_trace");
    } else {
        res.executionMode = (opts.intensity == Intensity::High)
            ? QStringLiteral("standard_high")
            : QStringLiteral("standard_low");
    }

    QList<ValidationError> planErrs;
    QString blockRc, blockMsg;
    if (isFixedStressReplay) {
        if (opts.aiEnabled) {
            recorder.recordWarning(QStringLiteral("FixedStressReplay disables new AI action generation; running audited recipe only"));
        }
        StressReplayAuditOptions auditOpts;
        auditOpts.targetAppId = !res.manifest.debPackage.isEmpty() ? res.manifest.debPackage : res.appName;
        auditOpts.targetEntryId = selected.entryId;
        auditOpts.targetAppBuild = !res.appVersion.isEmpty() ? res.appVersion : res.manifest.debVersion;
        auditOpts.expectedRecipeSha256 = opts.expectedRecipeSha256;
        auditOpts.allowCandidateRecipe = opts.allowCandidateRecipe;
        auditOpts.allowTargetOverride = opts.allowRecipeTargetOverride;

        StressRecipe stressRecipe;
        if (!RegressionPack::loadAndAuditStressRecipe(
                opts.stressRecipePath, &session.actionRegistry(), &stressRecipe, &blockRc, &blockMsg, auditOpts)) {
            res.runStatus = RunStatus::Blocked;
            res.cleanupStatus = CleanupStatus::NotNeeded;
            recorder.recordWarning(blockMsg);
            recorder.recordEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("BLOCKED"), blockRc, blockMsg);
            return finalizer.finish(true);
        }
        if (opts.allowRecipeTargetOverride) {
            const QString targetNote = QStringLiteral("recipe_target_override:%1/%2/%3->%4/%5/%6")
                                           .arg(stressRecipe.appId, stressRecipe.entryId, stressRecipe.appBuild,
                                                auditOpts.targetAppId, auditOpts.targetEntryId, auditOpts.targetAppBuild);
            if (!res.intentionalChanges.contains(targetNote)) {
                res.intentionalChanges.append(targetNote);
            }
        }
        if (!RegressionPack::compileFixedStressPlan(
                stressRecipe, selected, session.profilesDir, opts.loginStrategy,
                &session.actionRegistry(), &res.plan, &blockRc, &blockMsg)) {
            res.runStatus = RunStatus::Blocked;
            res.cleanupStatus = CleanupStatus::NotNeeded;
            recorder.recordWarning(blockMsg);
            recorder.recordEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("BLOCKED"), blockRc, blockMsg);
            return finalizer.finish(true);
        }
        recorder.recordEvent(QStringLiteral("fixed_stress_replay"), {}, {}, QStringLiteral("AUDITED"),
                             {}, QStringLiteral("Loaded audited recipe '%1' (%2 step(s), seed=%3, sha256=%4)")
                                     .arg(stressRecipe.recipeId).arg(stressRecipe.steps.size())
                                     .arg(stressRecipe.seed).arg(stressRecipe.recipeSha256.left(12)));
    } else {
        if (!PlanCompiler::compile(selected, session.profilesDir, opts.explicitProfileId,
                                   opts.intensity, opts.aiEnabled, opts.loginStrategy,
                                   &session.actionRegistry(),
                                   &res.plan, &planErrs, &blockRc, &blockMsg)) {
            res.runStatus = RunStatus::Blocked;
            res.cleanupStatus = CleanupStatus::NotNeeded;
            recorder.recordWarning(blockMsg);
            recorder.recordEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("BLOCKED"), blockRc, blockMsg);
            return finalizer.finish(true);
        }
    }

    if (isDynamicCatalogReplay) {
        // Phase 2 dynamic catalog retest: keep ONLY lifecycle setup/teardown (BASE-01, BASE-02, BASE-06)
        // in static plan so we immediately execute the user-approved generated dynamic UI cases!
        QList<TestCaseSpec> lifecycleOnly;
        for (const TestCaseSpec &c : res.plan.cases) {
            if (c.caseId == QLatin1String("BASE-01")
                || c.caseId == QLatin1String("BASE-02")
                || c.caseId == QLatin1String("BASE-06")) {
                lifecycleOnly.append(c);
            }
        }
        res.plan.cases = lifecycleOnly;
    }

    if (opts.verifySecondLaunch) {
        (void)GuiLifecycle::appendSecondLaunchCase(&res.plan);
    }

    // Materialize runtime overrides into the frozen TestPlan contract BEFORE execution/publishing (T3)
    session.applyRuntimeOverridesToFrozenPlan();

    // 2a. Attach reviewed product requirements.json (explicit or auto-discovered) & evaluate coverage (Phase 2)
    {
        QString reqPath = opts.requirementsPath.trimmed();
        if (reqPath.isEmpty()) {
            reqPath = RequirementsSpecManager::discoverForEntry(
                session.profilesDir, res.manifest, selected, res.plan.appProfile);
        }
        ProductRequirementsSpec reqSpec;
        bool loaded = false;
        if (!reqPath.isEmpty()) {
            QString reqErr;
            if (RequirementsSpecManager::loadFromFile(reqPath, &reqSpec, &reqErr)) {
                loaded = true;
            } else {
                recorder.recordWarning(QStringLiteral("Failed to load requirements spec '%1': %2").arg(reqPath, reqErr));
            }
        }
        const RequirementCoverageSummary cov = RequirementsSpecManager::evaluatePlanCoverage(
            loaded ? &reqSpec : nullptr, res.plan, res.manifest, selected);
        if (loaded) {
            const QSet<QString> confirmedSet = wv::toQSet(cov.confirmedCoveredIds);
            for (const ProductRequirement &req : reqSpec.requirements) {
                if (!confirmedSet.contains(req.reqId)) continue;
                for (TestCaseSpec &tc : res.plan.cases) {
                    if (req.mappedCaseIds.contains(tc.caseId) && !tc.requirementIds.contains(req.reqId)) {
                        tc.requirementIds.append(req.reqId);
                    }
                }
            }
        }
        res.plan.requirementsCoverage = cov.toJson();
        for (const QString &w : cov.warnings) {
            recorder.recordWarning(QStringLiteral("RequirementsSpec: %1").arg(w));
        }
        recorder.recordEvent(
            QStringLiteral("requirements"), {}, {},
            loaded ? QStringLiteral("LOADED") : QStringLiteral("UNATTACHED"),
            {},
            loaded ? QStringLiteral("Spec '%1' (sha256=%2): confirmed_covered=%3, pending=%4, conflict=%5, uncovered=%6")
                         .arg(QFileInfo(cov.specPath).fileName(), cov.specSha256.left(12))
                         .arg(cov.confirmedCoveredIds.size())
                         .arg(cov.pendingReviewIds.size())
                         .arg(cov.conflictIds.size())
                         .arg(cov.uncoveredBusinessScope.size())
                   : QStringLiteral("No reviewed requirements.json found; generic baseline/profile only (uncovered=%1)")
                         .arg(cov.uncoveredBusinessScope.size()));
    }

    // 2b. A3 Stage-1 static plan freeze BEFORE launching app; collect candidate AI / doc-derived
    //     dynamic cases separately for Stage-2 capability resolution AFTER BASE-02!
    const int staticCaseCount = res.plan.cases.size();
    const QString staticPlanSha256 = PlanCompiler::computePlanSha256(res.plan);
    QList<TestCaseSpec> pendingDynamicCases;
    if (isDynamicCatalogReplay) {
        for (TestCaseSpec cand : opts.dynamicReplayCases) {
            if (cand.caseId.startsWith(QLatin1String("BASE-"))) continue;
            if (cand.caseOrigin.isEmpty()) cand.caseOrigin = QStringLiteral("dynamic_catalog");
            pendingDynamicCases.append(cand);
        }
    }

    bool aiHealthy = false;
    bool deferGroundedAiAuthoring = false;
    AiConfig effectiveAiCfg = opts.aiConfig;
    if (!isFixedStressReplay && opts.aiEnabled) {
        AiConfig effAi = opts.aiConfig;
        effAi.enabled = true;
        if (!opts.aiModel.isEmpty()) {
            effAi.model = opts.aiModel;
        }
        effectiveAiCfg = effAi;
        if (res.aiModel.isEmpty()) {
            res.aiModel = effAi.model;
        }
        std::shared_ptr<IAiTransport> transport = opts.aiTransportFactory ? opts.aiTransportFactory() : nullptr;
        auto gw = std::make_unique<AiGateway>(effAi, std::move(transport));
        QString healthDetail;
        aiHealthy = gw->checkHealth(&healthDetail, opts.cancelFlag);
        if (!aiHealthy) {
            if (opts.intensity == Intensity::High && !isDynamicCatalogReplay) {
                // Item #7: AI preflight failure (401 -> CONFIG, timeout/unreachable -> ENV) yields PREFLIGHT_BLOCKED
                // without expanding into 11 BLOCKED cases!
                const QString msg = healthDetail.isEmpty()
                    ? QStringLiteral("AI model unreachable during HIGH preflight")
                    : healthDetail;
                const AttributionDecision preAttr = FailureAttributor::classifyFailure(
                    QStringLiteral("AI_UNAVAILABLE"), msg);
                const FailureAttribution effAttr = (preAttr.attribution == FailureAttribution::Config)
                    ? FailureAttribution::Config
                    : FailureAttribution::Env;
                res.preflightBlocked = true;
                res.preflightBlockReason = msg;
                res.preflightBlockAttribution = effAttr;
                res.runStatus = RunStatus::Blocked;
                res.cleanupStatus = CleanupStatus::NotNeeded;
                recorder.recordWarning(msg);
                recorder.recordEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("PREFLIGHT_BLOCKED"),
                                     effAttr == FailureAttribution::Config
                                         ? QStringLiteral("AI_AUTH_FAILED")
                                         : QStringLiteral("AI_UNAVAILABLE"),
                                     QStringLiteral("[%1] %2").arg(toString(effAttr), msg));
                return finalizer.finish(true);
            }
            recorder.recordWarning(QStringLiteral("AI unavailable (%1); continuing without remote vision/AI calls").arg(healthDetail));
        } else {
            // Collect pre-authored GUI cases into Stage-2 pending queue; when AI doc authoring is enabled
            // without pre-authored cases, defer authoring until AFTER BASE-02 + WorkspaceBootstrap + CapabilityProbe
            // so the AI grounds every case in the ACTUAL live workspace UI & probed runtime locators (U3)!
            if (isDynamicCatalogReplay) {
                // Phase 2 already loaded pendingDynamicCases from opts.dynamicReplayCases; skip Stage-1/2 authoring.
            } else if (!opts.extraPlannedCases.isEmpty()) {
                for (TestCaseSpec cand : opts.extraPlannedCases) {
                    if (cand.caseId.startsWith(QLatin1String("BASE-"))) continue;
                    if (res.plan.intensity == Intensity::Low && (cand.intensity == Intensity::High || cand.hasStressProfile)) {
                        cand.intensity = Intensity::Low;
                        cand.hasStressProfile = false;
                        cand.stressProfile = QJsonObject{};
                    }
                    pendingDynamicCases.append(cand);
                }
                if (!opts.precomputedAiAuthoringSummary.isEmpty()) {
                    res.aiDocAuthoring = opts.precomputedAiAuthoringSummary;
                }
                if (!opts.precomputedProductDocMarkdown.isEmpty()) {
                    const QString docOut = session.outcome().reportDir + QStringLiteral("/replay_bundle/ai_product_doc.md");
                    QFile df(docOut);
                    if (df.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        df.write(opts.precomputedProductDocMarkdown.toUtf8());
                        df.close();
                        res.evidenceIndex.insert(QStringLiteral("ai_product_doc"), QStringLiteral("replay_bundle/ai_product_doc.md"));
                    }
                }
            } else if (opts.enableAiDocAuthoring) {
                deferGroundedAiAuthoring = true;
            } else {
                const AiPlanProposal ip1 = gw->planCandidates(res.manifest, res.plan, session.actionRegistry(), opts.cancelFlag);
                if (ip1.ok && !ip1.candidateCases.isEmpty()) {
                    for (TestCaseSpec cand : ip1.candidateCases) {
                        if (cand.caseOrigin.isEmpty()) cand.caseOrigin = QStringLiteral("ai_parsed");
                        pendingDynamicCases.append(cand);
                    }
                    recorder.recordEvent(QStringLiteral("ai_plan"), {}, {}, QStringLiteral("STAGED_FOR_STAGE2"), {}, ip1.detail);
                }
            }
            session.setAiGateway(std::move(gw));
        }
    } else if (!isFixedStressReplay && !isDynamicCatalogReplay && !opts.extraPlannedCases.isEmpty()) {
        for (TestCaseSpec cand : opts.extraPlannedCases) {
            if (cand.caseId.startsWith(QLatin1String("BASE-"))) continue;
            if (res.plan.intensity == Intensity::Low && (cand.intensity == Intensity::High || cand.hasStressProfile)) {
                cand.intensity = Intensity::Low;
                cand.hasStressProfile = false;
                cand.stressProfile = QJsonObject{};
            }
            pendingDynamicCases.append(cand);
        }
        if (!opts.precomputedAiAuthoringSummary.isEmpty()) {
            res.aiDocAuthoring = opts.precomputedAiAuthoringSummary;
        }
    } else if (!isFixedStressReplay && !isDynamicCatalogReplay && opts.enableAiDocAuthoring && !opts.aiEnabled) {
        const SoftwareRecognition rec = AppCaseAuthor::classifySoftware(res.manifest, selected, res.plan.appProfile);
        if (!rec.isKnownMajorApp) {
            auto uni = AppCaseAuthor::buildUniversalCasesForUnknownApp(
                selected, res.plan, session.actionRegistry(), res.plan.intensity);
            for (auto &u : uni) u.caseOrigin = QStringLiteral("doc_derived");
            pendingDynamicCases.append(uni);
            if (!uni.isEmpty()) {
                res.aiDocAuthoring = QJsonObject{
                    {"used_ai_dialogue", false},
                    {"recognition", rec.toJson()},
                    {"authored_cases_count", uni.size()},
                    {"ai_parsed_case_count", 0},
                    {"doc_derived_case_count", uni.size()},
                    {"summary", QStringLiteral("未知软件已自动加载 %1 条通用化测试用例").arg(uni.size())},
                };
            }
        }
    }

    res.planPhases = QJsonObject{
        {"static_plan_sha256", staticPlanSha256},
        {"static_case_count", staticCaseCount},
        {"dynamic_plan_sha256", staticPlanSha256},
        {"dynamic_added_count", 0},
        {"ai_parsed_case_count", 0},
        {"doc_derived_case_count", 0},
        {"not_supported_filtered_count", 0},
    };
    recorder.recordEvent(QStringLiteral("plan"), {}, {}, QStringLiteral("STATIC_FROZEN"), {},
                         QStringLiteral("%1 (%2 static cases, %3 pending dynamic, sha256=%4)")
                             .arg(res.plan.appProfile).arg(staticCaseCount)
                             .arg(pendingDynamicCases.size()).arg(staticPlanSha256.left(12)));

    // Check cancellation after plan freeze and BEFORE allocating sandbox/display (R4)
    if (session.isCancelled()) {
        res.runStatus = RunStatus::Cancelled;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        recorder.recordEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("CANCELLED"),
                             QStringLiteral("CANCELLED"), QStringLiteral("Run cancelled after plan freeze before startup"));
        return finalizer.finish(true);
    }

    // 3. Isolation & lifecycle preflight
    QString isoRc, isoErr;
    if (opts.simulateIsolationUnavailable || !L1Sandbox::preflightIsolation(&isoRc, &isoErr)) {
        if (opts.simulateIsolationUnavailable) {
            isoRc = QStringLiteral("ISOLATION_UNAVAILABLE");
            isoErr = QStringLiteral("Simulated isolation preflight unavailability (A03)");
        }
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        recorder.recordWarning(isoErr);
        recorder.recordEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("BLOCKED"), isoRc, isoErr);
        return finalizer.finish(true);
    }

    session.isolationPreflightPassed = true;
    session.satisfiedPreconditions.insert(QStringLiteral("PREFLIGHT_PASSED"));
    session.refreshAvailableCapabilities();

    // 4. Copy lifecycle boundary specs by value so Stage-2 plan expansion NEVER invalidates pointers!
    bool hasBase01 = false, hasBase02 = false, hasBase06 = false, hasBase02Reuse = false;
    TestCaseSpec base01Spec, base02Spec, base06Spec, base02ReuseSpec;
    QList<TestCaseSpec> staticMiddleSpecs;
    for (const TestCaseSpec &c : res.plan.cases) {
        if (c.caseId == QLatin1String("BASE-01")) { base01Spec = c; hasBase01 = true; }
        else if (c.caseId == QLatin1String("BASE-02")) { base02Spec = c; hasBase02 = true; }
        else if (c.caseId == QLatin1String("BASE-06")) { base06Spec = c; hasBase06 = true; }
        else if (c.caseId == QLatin1String("BASE-02-REUSE")) { base02ReuseSpec = c; hasBase02Reuse = true; }
        else staticMiddleSpecs.append(c);
    }

    const StepExecutor stepExecutor = StepExecutor::createDefault();
    const CaseExecutor caseExecutor(stepExecutor);
    const bool expectExplorePhase = !isFixedStressReplay && !isDynamicCatalogReplay
        && ((opts.intensity == Intensity::High && opts.aiEnabled) || opts.deepUiCrawl);
    const int caseStartPct = 10;
    const int caseEndPct = expectExplorePhase ? 84 : 94;
    int totalPlannedCases = std::max(1, res.plan.cases.size() + pendingDynamicCases.size());
    int completedCasesCount = 0;

    auto computeCasePct = [&](int completed) -> int {
        const int span = std::max(1, caseEndPct - caseStartPct);
        return std::min(caseEndPct, caseStartPct + (completed * span) / std::max(1, totalPlannedCases));
    };
    auto reportCaseStart = [&](const TestCaseSpec &sp) {
        if (opts.callbacks.onCaseStarted) {
            opts.callbacks.onCaseStarted(sp);
        }
        const int idxDisplay = std::min(totalPlannedCases, completedCasesCount + 1);
        emitProgress(computeCasePct(completedCasesCount),
                     QStringLiteral("execute"),
                     QStringLiteral("[%1/%2] %3 · %4")
                         .arg(idxDisplay)
                         .arg(totalPlannedCases)
                         .arg(sp.caseId, sp.name));
    };
    auto reportCaseDone = [&](const TestCaseSpec &sp) {
        ++completedCasesCount;
        emitProgress(computeCasePct(completedCasesCount),
                     QStringLiteral("execute"),
                     QStringLiteral("[%1/%2] %3 · %4")
                         .arg(std::min(totalPlannedCases, completedCasesCount))
                         .arg(totalPlannedCases)
                         .arg(sp.caseId, sp.name));
    };

    // Stage 1: Prepare sandbox & display (BASE-01)
    if (hasBase01) {
        reportCaseStart(base01Spec);
        const CaseStatus st = caseExecutor.executeCase(base01Spec, QStringLiteral("prepare"), session, recorder);
        reportCaseDone(base01Spec);
        if (st != CaseStatus::Pass) {
            if (session.isCancelled()) res.runStatus = RunStatus::Cancelled;
            else if (st == CaseStatus::Blocked) res.runStatus = RunStatus::Blocked;
            return finalizer.finish(true);
        }
    }

    // Visual-only driver (B02): never fabricate zeroed process metrics when process_monitor is absent
    if (opts.disableProcessTelemetry) {
        res.telemetry.hasRss = false;
        res.telemetry.hasPss = false;
        res.telemetry.pssUnavailableReason = QStringLiteral("process_monitor_not_available_on_driver");
        res.telemetry.hasCpu = false;
    }

    // Stage 2: Launch original entry & verify readiness (BASE-02)
    CaseStatus base02Status = CaseStatus::Blocked;
    if (hasBase02) {
        reportCaseStart(base02Spec);
        base02Status = caseExecutor.executeCase(base02Spec, QStringLiteral("launch"), session, recorder);
        reportCaseDone(base02Spec);
    }

    // Stage 2b: Optional localhost VNC manual login takeover when login dialog detected (M2 Section 5.3.2)
    if (session.loginGateDetected
        && !session.isCancelled()
        && (opts.loginStrategy == QLatin1String("manual_takeover")
            || opts.loginStrategy == QLatin1String("interactive"))) {
        emitProgress(progressHighWater, QStringLiteral("login_takeover"), QStringLiteral("Waiting for manual VNC login takeover..."));
        const VncTakeoverResult tk = VncTakeoverManager::performTakeover(session, recorder);
        if (tk.outcome != TakeoverOutcome::Completed && !tk.detail.isEmpty()) {
            recorder.recordWarning(tk.detail);
        }
    }

    // Helper: U2 Universal Workspace Bootstrap (navigates past optional overlays/hubs/start screens
    // into the real interactive workspace after initial launch OR controlled relaunch).
    auto bootstrapWorkspaceIfNeeded = [&]() -> WorkspaceBootstrapResult {
        if (isFixedStressReplay || !session.mainWindowReady || session.isCancelled() || !session.display()) {
            return {};
        }
        // Probe synthetic 64x64 vision capability once beforehand so unknown-app VLM bootstrap advice is ready
        if (session.aiGateway() && session.aiGateway()->config().enabled && !session.aiGateway()->hasProbedVision()) {
            (void)session.aiGateway()->probeVisionCapability(opts.cancelFlag);
        }
        const WorkspaceBootstrapResult boot = WorkspaceBootstrap::enterInteractiveWorkspace(
            session, recorder, session.aiGateway());
        // If WorkspaceBootstrap uncovered a genuine mandatory login screen and user chose manual_takeover,
        // invoke VNC login takeover now and re-bootstrap once completed!
        if (boot.mandatoryLoginGateDetected
            && session.loginGateDetected
            && !session.isCancelled()
            && (opts.loginStrategy == QLatin1String("manual_takeover")
                || opts.loginStrategy == QLatin1String("interactive"))) {
            emitProgress(progressHighWater, QStringLiteral("login_takeover"), QStringLiteral("Waiting for manual VNC login takeover..."));
            const VncTakeoverResult tk = VncTakeoverManager::performTakeover(session, recorder);
            if (tk.outcome == TakeoverOutcome::Completed) {
                return WorkspaceBootstrap::enterInteractiveWorkspace(session, recorder, session.aiGateway());
            } else if (!tk.detail.isEmpty()) {
                recorder.recordWarning(tk.detail);
            }
        }
        return boot;
    };

    // Stage 2c: Universal Workspace Bootstrap (WPS Hub / MS Office Start Screen / Optional Overlays / Unknown Apps)
    const WorkspaceBootstrapResult bootRes = bootstrapWorkspaceIfNeeded();

    // Stage 2d: U1 Runtime Capability Discovery + U3 Grounded Live-UI Authoring + Stage-2 Resolution!
    QList<TestCaseSpec> stage2DynamicSpecs;
    if (!isFixedStressReplay && !session.isCancelled()) {
        const CapabilityReport caps = CapabilityProbe::probeRuntime(
            session, session.aiGateway(), opts.cancelFlag);
        session.runtimeCapabilities = caps;
        res.capabilityReport = caps.toJson();
        {
            const QString capPath = session.outcome().reportDir + QStringLiteral("/replay_bundle/capability_report.json");
            QFile cf(capPath);
            if (cf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                cf.write(QJsonDocument(res.capabilityReport).toJson(QJsonDocument::Indented));
                cf.close();
            }
        }

        // U3: Grounded "See-First, Then Author" + Hybrid Tutorial Knowledge Ingestion (Docs/Videos/URLs/Web Search)
        const bool hasManualTutorialInputs = !opts.tutorialFiles.isEmpty()
                                             || !opts.tutorialVideos.isEmpty()
                                             || !opts.tutorialUrls.isEmpty()
                                             || opts.precomputedTutorialBundle.hasUsableContent();
        const bool effectiveWebSearch = opts.webTutorialSearchExplicit
            ? opts.enableWebTutorialSearch
            : (effectiveAiCfg.enableWebTutorialSearch
               && effectiveAiCfg.webSearchProvider.trimmed().toLower() != QLatin1String("off")
               && (!opts.aiTransportFactory || opts.webFetchTransportFactory != nullptr)
               && !qEnvironmentVariableIsSet("WINEVERITY_DISABLE_WEB_TUTORIAL"));

        TutorialBundle activeTutorialBundle = opts.precomputedTutorialBundle;
        const bool shouldRunTutorialIngest = !isDynamicCatalogReplay
            && !activeTutorialBundle.hasUsableContent()
            && base02Status == CaseStatus::Pass
            && !session.loginGateDetected
            && (hasManualTutorialInputs || (deferGroundedAiAuthoring && effectiveWebSearch));

        if (shouldRunTutorialIngest) {
            TutorialIngestOptions tOpts;
            tOpts.appName = !selected.displayName.trimmed().isEmpty() ? selected.displayName : res.appName;
            tOpts.appVersion = res.appVersion;
            tOpts.packageName = res.manifest.debPackage;
            tOpts.domainHint = res.plan.appProfile;
            tOpts.localDocFiles = opts.tutorialFiles;
            tOpts.localVideoFiles = opts.tutorialVideos;
            tOpts.userUrls = opts.tutorialUrls;
            tOpts.enableWebSearch = effectiveWebSearch;
            tOpts.webSearchProvider = effectiveAiCfg.webSearchProvider;
            tOpts.webSearchEndpoint = effectiveAiCfg.webSearchEndpoint;
            tOpts.webSearchApiKey = effectiveAiCfg.resolveWebSearchApiKey();
            tOpts.maxWebPages = effectiveAiCfg.maxWebTutorialPages;
            tOpts.maxVideoKeyframes = effectiveAiCfg.maxVideoKeyframes;
            tOpts.disableCache = opts.disableTutorialCache;
            std::shared_ptr<IWebFetchTransport> webTx = opts.webFetchTransportFactory
                ? opts.webFetchTransportFactory()
                : nullptr;
            activeTutorialBundle = TutorialIngestor::ingest(
                tOpts,
                session.aiGateway(),
                std::move(webTx),
                [&](const TutorialIngestProgress &tp) {
                    emitProgress(progressHighWater, QStringLiteral("ai_plan"), tp.detail);
                },
                opts.cancelFlag);
            if (activeTutorialBundle.cancelled) {
                res.runStatus = RunStatus::Cancelled;
                res.cleanupStatus = CleanupStatus::NotNeeded;
                recorder.recordEvent(QStringLiteral("ai_plan"), {}, {}, QStringLiteral("CANCELLED"),
                                     QStringLiteral("CANCELLED"), QStringLiteral("Tutorial ingestion cancelled"));
                return finalizer.finish(true);
            }
            for (const QString &tw : activeTutorialBundle.warnings) {
                recorder.recordWarning(QStringLiteral("[Tutorial] %1").arg(tw));
            }
        }

        if (activeTutorialBundle.hasUsableContent() || !activeTutorialBundle.sources.isEmpty()) {
            const QString replayDir = session.outcome().reportDir + QStringLiteral("/replay_bundle");
            QString tSrcP, tMdP, tErr;
            if (TutorialIngestor::exportArtifacts(activeTutorialBundle, replayDir, &tSrcP, &tMdP, &tErr)) {
                res.evidenceIndex.insert(QStringLiteral("tutorial_sources"), QStringLiteral("replay_bundle/tutorial_sources.json"));
                res.evidenceIndex.insert(QStringLiteral("tutorial_distilled"), QStringLiteral("replay_bundle/tutorial_distilled.md"));
            }
            recorder.recordEvent(QStringLiteral("ai_plan"), {}, {}, QStringLiteral("TUTORIAL_INGESTED"), {},
                                 QStringLiteral("%1 (sha256=%2)")
                                     .arg(activeTutorialBundle.summary, activeTutorialBundle.bundleSha256.left(12)));
        }

        // Run AI case authoring AFTER entering the real live workspace and ingesting tutorials,
        // passing live visible UI labels, exact runtime capabilities, and distilled tutorial knowledge!
        const bool runTutorialAuthorOffline = !deferGroundedAiAuthoring
            && !session.aiGateway()
            && activeTutorialBundle.hasUsableContent()
            && opts.extraPlannedCases.isEmpty()
            && base02Status == CaseStatus::Pass
            && !session.loginGateDetected;

        if (((deferGroundedAiAuthoring && session.aiGateway()) || runTutorialAuthorOffline)
            && base02Status == CaseStatus::Pass && !session.loginGateDetected) {
            AiAuthoringOptions aOpts;
            aOpts.targetMinCasesKnown = std::max(100, effectiveAiCfg.minPlannedCasesForKnownApp);
            aOpts.intensity = res.plan.intensity;
            aOpts.liveUi.available = true;
            aOpts.liveUi.windowTitle = !bootRes.finalWindowTitle.isEmpty() ? bootRes.finalWindowTitle : session.mainWindow.title;
            aOpts.liveUi.visibleLabels = bootRes.visibleLabels;
            aOpts.liveUi.keytipsAvailable = caps.keytipsAvailable;
            aOpts.liveUi.controlTreeUsable = caps.controlTreeUsable;
            aOpts.liveUi.offlineOcrAvailable = caps.offlineOcrAvailable;
            aOpts.liveUi.visionModelAvailable = caps.visionModelAvailable;
            aOpts.tutorialBundle = activeTutorialBundle;

            const int authBasePct = progressHighWater;
            const int authSpanPct = std::max(1, std::min(16, caseStartPct + 8) - authBasePct);
            auto authProgress = [&](const AiAuthoringProgress &ap) {
                emitProgress(authBasePct + (std::clamp(ap.percent, 0, 100) * authSpanPct) / 100,
                             QStringLiteral("ai_plan"),
                             ap.detail);
            };
            const AiAuthoringResult ar = AppCaseAuthor::authorCasesWithAiDialogue(
                session.aiGateway(), res.manifest, selected, res.plan, session.actionRegistry(),
                aOpts, authProgress, opts.cancelFlag);
            if (ar.cancelled) {
                res.runStatus = RunStatus::Cancelled;
                res.cleanupStatus = CleanupStatus::NotNeeded;
                recorder.recordEvent(QStringLiteral("ai_plan"), {}, {}, QStringLiteral("CANCELLED"),
                                     QStringLiteral("CANCELLED"), QStringLiteral("AI doc authoring cancelled"));
                return finalizer.finish(true);
            }
            if (ar.ok && !ar.authoredCases.isEmpty()) {
                pendingDynamicCases.append(ar.authoredCases);
                QString docP, casesP, txP, expErr;
                const QString replayDir = session.outcome().reportDir + QStringLiteral("/replay_bundle");
                if (AppCaseAuthor::exportAuthoredArtifacts(ar, replayDir, &docP, &casesP, &txP, &expErr)) {
                    res.evidenceIndex.insert(QStringLiteral("ai_product_doc"), QStringLiteral("replay_bundle/ai_product_doc.md"));
                    res.evidenceIndex.insert(QStringLiteral("ai_planned_cases"), QStringLiteral("replay_bundle/ai_planned_cases.json"));
                    res.evidenceIndex.insert(QStringLiteral("ai_dialogue_transcript"), QStringLiteral("replay_bundle/ai_dialogue_transcript.json"));
                }
                QJsonObject sumObj = ar.toJson();
                sumObj.remove(QStringLiteral("cases"));
                sumObj.remove(QStringLiteral("transcript"));
                res.aiDocAuthoring = sumObj;
                recorder.recordEvent(QStringLiteral("ai_plan"), {}, {}, QStringLiteral("STAGED_FOR_STAGE2"), {}, ar.summary);
            }
        }

        if (!pendingDynamicCases.isEmpty()) {
            if (isDynamicCatalogReplay) {
                // Phase 2 dynamic catalog retest: cases were already validated against ActionRegistry during Phase 1!
                const int beforeMerge = res.plan.cases.size();
                for (const TestCaseSpec &rc : pendingDynamicCases) {
                    res.plan.cases.append(rc);
                }
                QList<ValidationError> dynErrs;
                if (!PlanCompiler::validatePlan(res.plan, &dynErrs)) {
                    while (res.plan.cases.size() > beforeMerge) res.plan.cases.removeLast();
                    recorder.recordWarning(QStringLiteral("Phase-2 dynamic replay cases failed plan validation; discarded"));
                } else {
                    stage2DynamicSpecs = pendingDynamicCases;
                    if (opts.callbacks.onPlanUpdated && !stage2DynamicSpecs.isEmpty()) {
                        opts.callbacks.onPlanUpdated(stage2DynamicSpecs);
                    }
                    res.planPhases.insert(QStringLiteral("dynamic_plan_sha256"), PlanCompiler::computePlanSha256(res.plan));
                    res.planPhases.insert(QStringLiteral("dynamic_added_count"), stage2DynamicSpecs.size());
                    recorder.recordEvent(QStringLiteral("plan"), {}, {}, QStringLiteral("DYNAMIC_REPLAY_LOADED"), {},
                                         QStringLiteral("Phase-2 loaded %1 generated dynamic UI case(s) for live retest")
                                             .arg(stage2DynamicSpecs.size()));
                }
            } else {
                const DynamicPlanResolution dynRes = PlanCompiler::resolveDynamicPlan(
                    res.plan, pendingDynamicCases, caps, res.plan.keytipsMap, bootRes.visibleLabels);
                res.planPhases = dynRes.toPlanPhasesJson(staticCaseCount);
                if (!dynRes.rejectedDestructiveCases.isEmpty()) {
                    recorder.recordWarning(QStringLiteral("Rejected %1 unguarded session-destructive AI case(s) at Stage-2 planning")
                                               .arg(dynRes.rejectedDestructiveCases.size()));
                }
                const int beforeMerge = res.plan.cases.size();
                for (const TestCaseSpec &rc : dynRes.resolvedCases) {
                    res.plan.cases.append(rc);
                }
                QList<ValidationError> dynErrs;
                if (!dynRes.resolvedCases.isEmpty() && !PlanCompiler::validatePlan(res.plan, &dynErrs)) {
                    while (res.plan.cases.size() > beforeMerge) res.plan.cases.removeLast();
                    recorder.recordWarning(QStringLiteral("Stage-2 dynamic cases failed merged plan validation; discarded"));
                } else {
                    stage2DynamicSpecs = dynRes.resolvedCases;
                    if (opts.callbacks.onPlanUpdated && !stage2DynamicSpecs.isEmpty()) {
                        opts.callbacks.onPlanUpdated(stage2DynamicSpecs);
                    }
                    recorder.recordEvent(QStringLiteral("plan"), {}, {}, QStringLiteral("DYNAMIC_FROZEN"), {},
                                         QStringLiteral("Stage-2 resolved %1 case(s) (ai_parsed=%2, doc_derived=%3, not_supported=%4, sha256=%5)")
                                             .arg(dynRes.resolvedCases.size())
                                             .arg(dynRes.aiParsedCaseCount)
                                             .arg(dynRes.docDerivedCaseCount)
                                             .arg(dynRes.notSupportedFilteredCount)
                                             .arg(dynRes.dynamicPlanSha256.left(12)));
                }
            }
        } else {
            res.planPhases.insert(QStringLiteral("dynamic_plan_sha256"), PlanCompiler::computePlanSha256(res.plan));
        }
    }
    totalPlannedCases = std::max(1, res.plan.cases.size());

    // Helper: A1 / F2 Pre-case 3-point live session guard with anti-masking crash attribution & controlled relaunch
    auto tryControlledRelaunch = [&]() -> bool {
        if (!hasBase02 || session.isCancelled()) return false;
        session.autoRelaunchCount += 1;
        QProcess &appProc = session.appProcess();
        if (appProc.state() != QProcess::NotRunning) {
            appProc.kill();
            appProc.waitForFinished(1500);
        }
        // Clean up any lingering crashed/winedbg task processes before controlled relaunch
        // so BASE-02 binds strictly to the freshly launched application window.
        (void)TelemetryMonitor::terminateTaskProcesses(session.result().runId, 1500);
        // Rotate previous crash backtrace log and advance wine_stderr crash-scan offset
        // so post-relaunch checks NEVER re-trigger on pre-relaunch crash output!
        const QString btLog = session.sandbox().paths().crashBacktraceLogPath;
        if (!btLog.isEmpty() && QFileInfo::exists(btLog)) {
            const QString rotated = session.sandbox().paths().logsDir
                + QStringLiteral("/winedbg_backtrace_before_relaunch_%1.log").arg(session.autoRelaunchCount);
            QFile::remove(rotated);
            (void)QFile::rename(btLog, rotated);
        }
        const QString wineLog = session.sandbox().paths().wineLogPath;
        if (!wineLog.isEmpty() && QFileInfo::exists(wineLog)) {
            session.wineLogRelaunchOffset = QFileInfo(wineLog).size();
        }
        session.mainWindow = WindowInfo{};
        session.mainWindowReady = false;
        StepExecutionContext relaunchCtx;
        relaunchCtx.caseId = QStringLiteral("RELAUNCH-%1").arg(session.autoRelaunchCount);
        relaunchCtx.requiredCase = true;
        relaunchCtx.currentCase = &base02Spec;
        bool allOk = true;
        for (const StepSpec &st : base02Spec.steps) {
            const StepResult sr = stepExecutor.execute(st, relaunchCtx, session, recorder);
            recorder.recordStepResult(QStringLiteral("relaunch"), relaunchCtx.caseId, sr, true);
            if (sr.outcome != StepOutcome::Pass) {
                allOk = false;
                break;
            }
        }
        if (allOk && session.mainWindowReady) {
            recorder.recordEvent(QStringLiteral("lifecycle"), relaunchCtx.caseId, {},
                                 QStringLiteral("APP_SESSION_RELAUNCHED"), {},
                                 QStringLiteral("Controlled session relaunch #%1/%2 passed BASE-02 readiness")
                                     .arg(session.autoRelaunchCount)
                                     .arg(session.resolvedMaxAutoRelaunch()));
            (void)bootstrapWorkspaceIfNeeded();
            session.healthMonitor.resetAfterRecovery();
            return true;
        }
        return false;
    };

    auto ensureSessionHealthyOrRecover = [&](const QString &upcomingCaseId) {
        if (session.result().plan.lifecycle != LifecycleType::Gui
            || !session.appLaunched
            || base02Status != CaseStatus::Pass
            || session.sessionLostUnrecoverable
            || session.isCancelled()
            || !session.display()) {
            return;
        }
        if (upcomingCaseId == QLatin1String("BASE-03")
            || upcomingCaseId == QLatin1String("BASE-04")
            || upcomingCaseId == QLatin1String("BASE-05")) {
            return;
        }

        // 3-point health check: (1) business process alive, (2) main window mapped, (3) frame non-blank
        bool bizAlive = true;
        if (!opts.disableProcessTelemetry) {
            if (session.appProcess().state() != QProcess::NotRunning) {
                (void)session.appProcess().waitForFinished(50);
            }
            int aliveCount = 0;
            for (const auto &p : session.telemetry().scanTaskProcesses()) {
                if (p.role == ProcessRole::Business && p.state != 'Z') ++aliveCount;
            }
            if (aliveCount == 0) {
                bizAlive = false;
            }
        }
        // Snapshot elapsed time since last executed action BEFORE any transient rebind wait so
        // destructive-action timing attribution (<= 2000ms) is never skewed by the rebind poll!
        const qint64 msSinceLast = (session.lastActionMonoMs >= 0)
            ? std::max<qint64>(0, session.elapsedMs() - session.lastActionMonoMs)
            : -1;
        const bool lastActionWasDestructive = FailureAttributor::isSessionDestructiveAction(
            session.lastExecutedAction, session.lastExecutedStepParams);

        bool winMapped = GuiLifecycle::ensureLiveMainWindow(session, &recorder);
        // Transient window-transition tolerance: when the business process is alive after a NON-destructive action
        // (e.g. an Office dialog just closed while the successor main window is still mapping), poll briefly before
        // declaring SESSION_UNOBSERVABLE.
        if (bizAlive && !winMapped && !lastActionWasDestructive && !session.isCancelled()) {
            QElapsedTimer rebindWait;
            rebindWait.start();
            while (rebindWait.elapsed() < 2500 && !session.isCancelled()) {
                QThread::msleep(250);
                winMapped = GuiLifecycle::ensureLiveMainWindow(session, &recorder);
                if (winMapped) break;
            }
        }
        bool frameNonBlank = false;
        if (winMapped && session.mainWindow.windowId != 0) {
            // 0) External helper window cleanup (non-masking): Help/About/Online-Resource menu items in
            //    Windows apps (Photoshop/Office/WPS) often invoke winebrowser -> Linux Firefox/Chromium/Evince,
            //    which maps fullscreen on top of mainWindow and causes non-composited Xvfb captureWindow(mainWindow)
            //    to return blank (false SESSION_UNOBSERVABLE). Close only confirmed external helper windows
            //    (different class & pid, never the target app, never Wine crash dialogs, never when testing a browser).
            if (!upcomingCaseId.startsWith(QLatin1String("BASE-"))
                && res.plan.appProfile != QLatin1String("PROFILE_BROWSER_NET")) {
                auto isExternalHelperWindow = [&](const WindowInfo &w) -> bool {
                    if (w.windowId == 0 || w.windowId == session.mainWindow.windowId) return false;
                    if (StateKeeper::isWineCrashDialogWindow(w)) return false;
                    const bool sameClass = !session.mainWindow.wmClass.isEmpty()
                        && w.wmClass.compare(session.mainWindow.wmClass, Qt::CaseInsensitive) == 0;
                    const bool samePid = (session.mainWindow.pid > 0 && w.pid > 0 && w.pid == session.mainWindow.pid);
                    if (sameClass || samePid) return false;
                    const QString hay = (w.wmClass + QLatin1Char(' ') + w.title).toLower();
                    static const QStringList kExternalHelpers = {
                        QStringLiteral("firefox"), QStringLiteral("mozilla"), QStringLiteral("navigator"),
                        QStringLiteral("chromium"), QStringLiteral("google-chrome"), QStringLiteral("chrome"),
                        QStringLiteral("winebrowser"), QStringLiteral("iexplore"), QStringLiteral("msedge"),
                        QStringLiteral("epiphany"), QStringLiteral("evince"), QStringLiteral("okular"),
                    };
                    for (const QString &tok : kExternalHelpers) {
                        if (hay.contains(tok)) return true;
                    }
                    return false;
                };
                QStringList closedHelpers;
                for (const WindowInfo &w : session.display()->listWindows()) {
                    if (isExternalHelperWindow(w)) {
                        closedHelpers.append(QStringLiteral("'%1'[%2](0x%3)")
                                                 .arg(w.title, w.wmClass)
                                                 .arg(w.windowId, 0, 16));
                        (void)session.display()->closeWindow(w.windowId);
                    }
                }
                if (!closedHelpers.isEmpty()) {
                    QThread::msleep(260);
                    (void)session.display()->activateWindow(session.mainWindow.windowId);
                    QThread::msleep(220);
                    recorder.recordEvent(
                        QStringLiteral("lifecycle"), upcomingCaseId, {},
                        QStringLiteral("EXTERNAL_HELPER_WINDOW_CLOSED"), {},
                        QStringLiteral("Closed app-spawned external helper window(s) [%1] occluding main window before %2")
                            .arg(closedHelpers.join(QStringLiteral(", ")), upcomingCaseId));
                }
            }

            // 0b) Dismiss leftover test-opened modal/utility dialogs (e.g. "输出为OFD", "输出为PDF", "AI校对",
            //     "查找和替换") ONLY when a dialog actually stole focus OR is occluding mainWindow (making
            //     captureWindow(mainWindow) return blank under non-composited Xvfb) — NEVER touch passive
            //     non-occluding floating tool palettes while mainWindow is active and visible!
            //     Non-masking: NEVER touch Wine crash dialogs or UNEXPECTED_APP_ERROR/ENV dialogs.
            if (!upcomingCaseId.startsWith(QLatin1String("BASE-"))) {
                const quint64 initialActId = session.display()->activeWindow();
                const QImage preFrame = session.display()->captureWindow(session.mainWindow.windowId);
                const FrameBlankAnalysis preBa = IDisplayDriver::analyzeBlankness(preFrame);
                const bool mainCurrentlyOccluded = !(preBa.valid && !preBa.isBlank);
                const bool otherWindowActive = (initialActId != 0 && initialActId != session.mainWindow.windowId);
                QStringList dismissedPre;
                if (otherWindowActive || mainCurrentlyOccluded) {
                for (int attempt = 0; attempt < 4 && !session.isCancelled(); ++attempt) {
                    const QList<WindowInfo> curWins = session.display()->listWindows();
                    const quint64 actId = session.display()->activeWindow();
                    WindowInfo modalTarget;
                    bool hasModal = false;
                    auto considerModal = [&](const WindowInfo &w) -> bool {
                        if (w.windowId == 0 || w.windowId == session.mainWindow.windowId) return false;
                        if (StateKeeper::isWineCrashDialogWindow(w)) return false;
                        const bool sameClass = !session.mainWindow.wmClass.isEmpty()
                            && w.wmClass.compare(session.mainWindow.wmClass, Qt::CaseInsensitive) == 0;
                        const bool samePid = (session.mainWindow.pid > 0 && w.pid > 0 && w.pid == session.mainWindow.pid);
                        if (!sameClass && !samePid && w.windowId != actId) return false;
                        if (!GuiLifecycle::isLikelyModalOrUtilityDialog(w, session.mainWindow)) return false;
                        const DialogObservation dob = StateKeeper::inspectDialogNonMasking(
                            w, QString(), QString(), session.lastExecutedAction, 1000, StateSignatures{});
                        if (dob.reasonCode == QLatin1String("UNEXPECTED_APP_ERROR_DIALOG")
                            || dob.reasonCode == QLatin1String("UNEXPECTED_ENV_DIALOG")) {
                            return false;
                        }
                        modalTarget = w;
                        return true;
                    };
                    if (actId != 0 && actId != session.mainWindow.windowId) {
                        for (const WindowInfo &w : curWins) {
                            if (w.windowId == actId && considerModal(w)) {
                                hasModal = true;
                                break;
                            }
                        }
                    }
                    if (!hasModal && mainCurrentlyOccluded) {
                        for (int wi = curWins.size() - 1; wi >= 0; --wi) {
                            if (considerModal(curWins.at(wi))) {
                                hasModal = true;
                                break;
                            }
                        }
                    }
                    if (!hasModal) break;
                    const QString tag = QStringLiteral("'%1'(0x%2)").arg(modalTarget.title).arg(modalTarget.windowId, 0, 16);
                    if (!dismissedPre.contains(tag)) dismissedPre.append(tag);
                    if (attempt == 0) {
                        (void)session.display()->sendKeyCombo({QStringLiteral("Escape")}, modalTarget.windowId, opts.cancelFlag);
                        QThread::msleep(180);
                    } else if (attempt == 1) {
                        (void)session.display()->closeWindow(modalTarget.windowId);
                        QThread::msleep(220);
                    } else if (attempt == 2) {
                        // Win32 MB_YESNO dialogs ignore both Escape and WM_DELETE_WINDOW; 'N' safely declines ("No")
                        (void)session.display()->sendKeyCombo({QStringLiteral("N")}, modalTarget.windowId, opts.cancelFlag);
                        QThread::msleep(200);
                    } else {
                        // Some harmless [OK]-only startup info dialogs (e.g. Qt font notice) ignore Escape & WM_DELETE_WINDOW
                        (void)session.display()->sendKeyCombo({QStringLiteral("Return")}, modalTarget.windowId, opts.cancelFlag);
                        QThread::msleep(220);
                    }
                }
                }
                if (!dismissedPre.isEmpty()) {
                    (void)session.display()->activateWindow(session.mainWindow.windowId);
                    QThread::msleep(200);
                    recorder.recordEvent(
                        QStringLiteral("lifecycle"), upcomingCaseId, {},
                        QStringLiteral("STATE_RESET_MODAL_DISMISSED"), {},
                        QStringLiteral("Dismissed leftover test-opened modal dialog(s) [%1] before %2")
                            .arg(dismissedPre.join(QStringLiteral(", ")), upcomingCaseId));
                }
            }

            const QImage curFrame = session.display()->captureWindow(session.mainWindow.windowId);
            const FrameBlankAnalysis ba = IDisplayDriver::analyzeBlankness(curFrame);
            frameNonBlank = (ba.valid && !ba.isBlank);
            // Multi-window SDI apps (e.g. Excel Ctrl+N -> "工作簿5 - Excel" occluding "工作簿2 - Excel"):
            // under non-composited Xvfb, capturing an occluded older workbook returns blank even if
            // activeWindow still points to it. Probe activeWindow first, then scan sibling SDI windows
            // from newest/topmost backwards and rebind to the first visible non-blank workbook — NEVER to a modal dialog!
            if (!frameNonBlank) {
                const QList<WindowInfo> allWins = session.display()->listWindows();
                const quint64 actId = session.display()->activeWindow();
                QList<WindowInfo> candidates;
                for (const WindowInfo &w : allWins) {
                    if (w.windowId == actId && w.windowId != session.mainWindow.windowId) {
                        candidates.append(w);
                    }
                }
                for (int wi = allWins.size() - 1; wi >= 0; --wi) {
                    const WindowInfo &w = allWins.at(wi);
                    if (w.windowId == session.mainWindow.windowId || w.windowId == actId) continue;
                    candidates.append(w);
                }
                for (const WindowInfo &w : candidates) {
                    const bool sameClass = !session.mainWindow.wmClass.isEmpty()
                        && w.wmClass.compare(session.mainWindow.wmClass, Qt::CaseInsensitive) == 0;
                    const bool samePid = (session.mainWindow.pid > 0 && w.pid == session.mainWindow.pid);
                    if ((sameClass || samePid)
                        && w.geometry.width() >= 500 && w.geometry.height() >= 360
                        && !StateKeeper::isWineCrashDialogWindow(w)
                        && !GuiLifecycle::isLikelyModalOrUtilityDialog(w, session.mainWindow)) {
                        const QImage sibFrame = session.display()->captureWindow(w.windowId);
                        const FrameBlankAnalysis sba = IDisplayDriver::analyzeBlankness(sibFrame);
                        if (sba.valid && !sba.isBlank) {
                            const quint64 oldId = session.mainWindow.windowId;
                            session.mainWindow = w;
                            frameNonBlank = true;
                            (void)session.display()->activateWindow(w.windowId);
                            recorder.recordEvent(
                                QStringLiteral("lifecycle"), {}, {}, QStringLiteral("WINDOW_REBOUND"), {},
                                QStringLiteral("Window 0x%1 occluded by visible same-app SDI window '%2' (0x%3); rebound")
                                    .arg(oldId, 0, 16)
                                    .arg(w.title)
                                    .arg(w.windowId, 0, 16));
                            break;
                        }
                    }
                }
                // Under non-composited Xvfb, any temporary overlapping non-crash window makes captureWindow(mainWindow)
                // return blank until mainWindow is raised back to front; attempt one safe raise & re-capture.
                if (!frameNonBlank) {
                    bool anyCrashDialog = false;
                    for (const WindowInfo &w : allWins) {
                        if (StateKeeper::isWineCrashDialogWindow(w)) {
                            anyCrashDialog = true;
                            break;
                        }
                    }
                    if (!anyCrashDialog && session.display()->activateWindow(session.mainWindow.windowId)) {
                        QThread::msleep(240);
                        const QImage raisedFrame = session.display()->captureWindow(session.mainWindow.windowId);
                        const FrameBlankAnalysis rba = IDisplayDriver::analyzeBlankness(raisedFrame);
                        if (rba.valid && !rba.isBlank) {
                            frameNonBlank = true;
                            recorder.recordEvent(
                                QStringLiteral("lifecycle"), upcomingCaseId, {},
                                QStringLiteral("WINDOW_RECOVERED_FROM_OCCLUSION"), {},
                                QStringLiteral("Raised occluded main window 0x%1 back to front before %2")
                                    .arg(session.mainWindow.windowId, 0, 16)
                                    .arg(upcomingCaseId));
                        }
                    }
                }
            }
        }
        bool hasWineDbgWin = false;
        if (session.display() && session.display()->isRunning()) {
            for (const WindowInfo &w : session.display()->listWindows()) {
                if (StateKeeper::isWineCrashDialogWindow(w)) {
                    hasWineDbgWin = true;
                    break;
                }
            }
        }
        const QString dedicatedCrashBt = StateKeeper::extractWineBacktraceFromLog(
            session.sandbox().paths().crashBacktraceLogPath);
        const bool hasCrashBt = !dedicatedCrashBt.isEmpty();

        if (bizAlive && winMapped && frameNonBlank && !hasWineDbgWin && !hasCrashBt) {
            // Non-masking state reset between functional cases:
            // 1) If ANY harmless modal dialog opened by a prior test case (e.g. "Excel 选项", "插入函数", "保护工作表")
            //    is still active and blocking mainWindow, dismiss it by targeting the ACTIVE modal dialog directly
            //    (Escape x2 -> closeWindow(actId)) before restoring focus to mainWindow.
            //    NEVER touch Wine crash dialogs or UNEXPECTED_APP_ERROR/ENV dialogs!
            if (!upcomingCaseId.startsWith(QLatin1String("BASE-"))
                && session.display() && session.mainWindow.windowId != 0) {
                static const QRegularExpression kPrimaryDocTitleRx(
                    QStringLiteral(R"((工作簿\d+|Workbook\d+|文档\d+|Document\d+|演示文稿\d+|Presentation\d+))"),
                    QRegularExpression::CaseInsensitiveOption);
                bool blockedByUnexpectedDialog = false;
                bool dismissedModal = false;
                QString dismissedTitles;
                for (int attempt = 0; attempt < 4 && !session.isCancelled(); ++attempt) {
                    const quint64 actId = session.display()->activeWindow();
                    if (actId == 0 || actId == session.mainWindow.windowId) {
                        break;
                    }
                    WindowInfo actWin;
                    bool foundAct = false;
                    for (const WindowInfo &w : session.display()->listWindows()) {
                        if (w.windowId == actId) {
                            actWin = w;
                            foundAct = true;
                            break;
                        }
                    }
                    if (!foundAct) break;
                    if (StateKeeper::isWineCrashDialogWindow(actWin)) {
                        blockedByUnexpectedDialog = true;
                        break;
                    }
                    const DialogObservation dob = StateKeeper::inspectDialogNonMasking(
                        actWin, QString(), QString(), session.lastExecutedAction, 1000, StateSignatures{});
                    if (dob.reasonCode == QLatin1String("UNEXPECTED_APP_ERROR_DIALOG")
                        || dob.reasonCode == QLatin1String("UNEXPECTED_ENV_DIALOG")) {
                        blockedByUnexpectedDialog = true;
                        break;
                    }
                    // If the active window is a non-modal sibling document window and mainWindow can simply be focused,
                    // just re-focus mainWindow instead of closing the sibling document.
                    if (kPrimaryDocTitleRx.match(actWin.title).hasMatch()
                        && session.display()->activateWindow(session.mainWindow.windowId)
                        && session.display()->activeWindow() == session.mainWindow.windowId) {
                        break;
                    }
                    if (!dismissedTitles.isEmpty()) dismissedTitles += QStringLiteral(", ");
                    dismissedTitles += QStringLiteral("'%1'(0x%2)").arg(actWin.title).arg(actId, 0, 16);
                    if (attempt < 2) {
                        (void)session.display()->sendKeyCombo({QStringLiteral("Escape")}, actId, opts.cancelFlag);
                        QThread::msleep(180);
                    } else if (attempt == 2) {
                        (void)session.display()->closeWindow(actId);
                        QThread::msleep(220);
                    } else {
                        (void)session.display()->sendKeyCombo({QStringLiteral("N")}, actId, opts.cancelFlag);
                        QThread::msleep(200);
                    }
                    dismissedModal = true;
                }
                if (dismissedModal) {
                    (void)session.display()->activateWindow(session.mainWindow.windowId);
                    QThread::msleep(100);
                    recorder.recordEvent(
                        QStringLiteral("lifecycle"), upcomingCaseId, {},
                        QStringLiteral("STATE_RESET_MODAL_DISMISSED"), {},
                        QStringLiteral("Dismissed leftover test-opened modal dialog(s) [%1] before %2")
                            .arg(dismissedTitles, upcomingCaseId));
                }

                // 2) If previous case flagged Backstage/Ribbon reset and mainWindow is now focusable, send Escape to clear it.
                if (session.needsDocumentStateReset) {
                    session.needsDocumentStateReset = false;
                    if (!blockedByUnexpectedDialog) {
                        const quint64 curAct = session.display()->activeWindow();
                        const quint64 escTarget = (curAct != 0 && curAct != session.mainWindow.windowId)
                            ? curAct
                            : session.mainWindow.windowId;
                        (void)session.display()->activateWindow(escTarget);
                        (void)session.display()->sendKeyCombo({QStringLiteral("Escape")}, escTarget, opts.cancelFlag);
                        QThread::msleep(140);
                        (void)session.display()->sendKeyCombo({QStringLiteral("Escape")}, session.mainWindow.windowId, opts.cancelFlag);
                        QThread::msleep(140);
                        recorder.recordEvent(
                            QStringLiteral("lifecycle"), upcomingCaseId, {},
                            QStringLiteral("STATE_RESET_TO_DOCUMENT"), {},
                            QStringLiteral("Sent non-masking Escape to clear leftover Backstage/menu state before %1").arg(upcomingCaseId));
                    }
                }
            }
            return;
        }

        // Session lost or crashed! Gather exit code & Wine log tail for anti-masking crash attribution
        const int exitCode = (session.appProcess().state() == QProcess::NotRunning)
            ? session.appProcess().exitCode()
            : -1;
        QString wineLogTail;
        {
            QFile wf(session.sandbox().paths().wineLogPath);
            if (wf.open(QIODevice::ReadOnly)) {
                const qint64 fsz = wf.size();
                if (fsz > session.wineLogRelaunchOffset) {
                    const qint64 startPos = std::max<qint64>(session.wineLogRelaunchOffset, std::max<qint64>(0, fsz - 8192));
                    if (startPos > 0) wf.seek(startPos);
                    wineLogTail = QString::fromUtf8(wf.readAll());
                }
            }
        }
        if (hasCrashBt) {
            wineLogTail += QLatin1Char('\n') + dedicatedCrashBt.left(4096);
        }

        const SessionHealthDecision dec = StateKeeper::evaluateSessionHealth(
            bizAlive, winMapped, frameNonBlank,
            session.lastExecutedCaseId, session.lastExecutedStepId,
            session.lastExecutedAction, session.lastExecutedStepParams,
            msSinceLast, exitCode, wineLogTail,
            session.autoRelaunchCount, session.resolvedMaxAutoRelaunch(),
            hasWineDbgWin);

        if (dec.healthy) return;

        const QString dedupKey = QStringLiteral("session_lost_%1_%2")
                                     .arg(dec.rootCauseCase, QString::number(session.autoRelaunchCount));
        const QStringList trio = recorder.captureFailureEvidenceTrio(
            QStringLiteral("session_lost_%1").arg(dec.rootCauseCase.isEmpty() ? upcomingCaseId : dec.rootCauseCase),
            dedupKey);

        recorder.recordEvent(QStringLiteral("lifecycle"), dec.rootCauseCase, dec.rootCauseStep,
                             dec.preserveScene ? QStringLiteral("SESSION_UNOBSERVABLE") : QStringLiteral("APP_SESSION_LOST"),
                             dec.reasonCode, dec.detail,
                             trio.isEmpty() ? QString() : trio.first());

        // Anti-masking (F2) + Item #3/#4: Confirmed crash/exit records APP defect BEFORE relaunch;
        // SESSION_UNOBSERVABLE (alive process, no winedbg, exitCode=-1) preserves scene and NEVER records APP P0!
        if (dec.recordAppCrashDefect) {
            bool alreadyHasAppDefect = false;
            for (const auto &d : res.defects) {
                if (d.attribution == FailureAttribution::App && d.caseIds.contains(dec.rootCauseCase)) {
                    alreadyHasAppDefect = true;
                    break;
                }
            }
            if (!alreadyHasAppDefect) {
                const QString initialBt = StateKeeper::extractWineBacktraceFromLog(
                    session.sandbox().paths().wineLogPath, session.wineLogRelaunchOffset);
                const QString bt = StateKeeper::waitForCompleteWineBacktrace(
                    session.sandbox().paths().wineLogPath,
                    initialBt,
                    hasWineDbgWin || hasCrashBt || dec.reasonCode == QLatin1String("APP_CRASH"),
                    8000,
                    opts.cancelFlag,
                    session.wineLogRelaunchOffset);
                QStringList evWithBt = trio;
                if (!bt.isEmpty()) {
                    const QString btRel = recorder.saveCrashBacktrace(
                        QStringLiteral("session_crash_%1").arg(dec.rootCauseCase.isEmpty() ? upcomingCaseId : dec.rootCauseCase), bt);
                    if (!btRel.isEmpty()) evWithBt.append(btRel);
                }
                const QString defRc = (dec.reasonCode == QLatin1String("APP_CRASH"))
                    ? QStringLiteral("APP_CRASH")
                    : QStringLiteral("APP_UNEXPECTED_CRASH");
                if (defRc == QLatin1String("APP_CRASH")) {
                    res.appCrashed = true;
                }
                recorder.recordDefect(
                    Severity::P0,
                    dec.rootCauseCase.isEmpty() ? upcomingCaseId : dec.rootCauseCase,
                    dec.rootCauseStep,
                    dec.detail,
                    QStringLiteral("Application remains alive and responsive"),
                    dec.detail,
                    evWithBt,
                    FailureAttribution::App,
                    defRc,
                    bt);
            }
        }

        if (dec.shouldRelaunch && tryControlledRelaunch()) {
            return;
        }

        // Unrecoverable session loss: latch single root cause so remaining cases short-circuit cleanly
        session.sessionLostUnrecoverable = true;
        session.sessionLostRootCauseCase = dec.rootCauseCase;
        session.sessionLostRootCauseStep = dec.rootCauseStep;
        session.sessionLostReasonCode = dec.reasonCode.isEmpty() ? QStringLiteral("APP_SESSION_LOST") : dec.reasonCode;
        session.sessionLostAttribution = dec.attribution;
        session.sessionLostEvidencePaths = trio;
    };

    auto sampleActiveOpPoint = [&]() {
        if (opts.disableProcessTelemetry || session.isCancelled() || !session.appLaunched) {
            return;
        }
        const TelemetrySample smp = session.telemetry().sampleNow(session.elapsedMs());
        session.activeOperationSamples.append(smp);
        auto &tel = res.telemetry;
        auto &act = tel.activeOperation;
        act.phaseName = QStringLiteral("active_operation");
        act.samplesCollected = session.activeOperationSamples.size();
        if (smp.hasRss) {
            act.hasRss = true;
            if (smp.totalRssMiB > act.peakRssMiB) act.peakRssMiB = smp.totalRssMiB;
            tel.hasRss = true;
            if (smp.totalRssMiB > tel.peakRssMiB) tel.peakRssMiB = smp.totalRssMiB;
        }
        if (smp.hasPss) {
            act.hasPss = true;
            if (smp.totalPssMiB > act.peakPssMiB) act.peakPssMiB = smp.totalPssMiB;
            tel.hasPss = true;
            if (smp.totalPssMiB > tel.peakPssMiB) tel.peakPssMiB = smp.totalPssMiB;
        }
        if (smp.hasCpu) {
            act.hasCpu = true;
            if (smp.totalCpuPercent > act.peakCpuPercent) act.peakCpuPercent = smp.totalCpuPercent;
            tel.hasCpu = true;
            if (smp.totalCpuPercent > tel.peakCpuPercent) tel.peakCpuPercent = smp.totalCpuPercent;
        }
    };

    QHash<QString, int> replayConsecutiveRootMisses;
    QHash<QString, QString> replayUnlocatableRootCause;
    QSet<QString> replayRootEverLocated;
    const QRect replayBaselineGeom = session.mainWindow.geometry;
    auto replayFirstClickRootKey = [](const TestCaseSpec &tc) -> QString {
        for (const StepSpec &st : tc.steps) {
            if (st.action == QLatin1String("click")) {
                const QString tn = st.params.value(QLatin1String("target_name")).toString().trimmed();
                if (!tn.isEmpty()) return tn.toLower();
                const QString tp = st.params.value(QLatin1String("target_path")).toString().trimmed();
                if (!tp.isEmpty()) return tp.toLower();
                return {};
            }
        }
        return {};
    };
    auto replayHasResizeStep = [](const TestCaseSpec &tc) -> bool {
        if (tc.caseId.startsWith(QLatin1String("TC-UI-RSZ-"))) return true;
        for (const StepSpec &st : tc.steps) {
            if (st.action == QLatin1String("resize_window")) return true;
        }
        return false;
    };

    auto executeMiddleCaseWithGuards = [&](const TestCaseSpec &sp) {
        const bool isBusinessWorkloadCase = !sp.caseId.startsWith(QLatin1String("BASE-"));
        // Phase-2 dynamic catalog replay: apply the same honest 3-miss Step-1 root-target fast-block
        // pruning so broken root targets don't burn hours repeating identical misses.
        const QString replayRootKey = (isDynamicCatalogReplay && isBusinessWorkloadCase)
            ? replayFirstClickRootKey(sp)
            : QString();
        if (!replayRootKey.isEmpty() && replayUnlocatableRootCause.contains(replayRootKey)) {
            reportCaseStart(sp);
            CaseResult cr;
            cr.caseId = sp.caseId;
            cr.name = sp.name;
            cr.category = sp.category;
            cr.severity = sp.severity;
            cr.required = sp.required;
            cr.source = sp.source;
            cr.status = CaseStatus::Blocked;
            cr.dispatchStatus = DispatchStatus::NotRun;
            cr.verificationStatus = VerificationStatus::NotApplicable;
            cr.attribution = FailureAttribution::Framework;
            cr.reasonCode = QStringLiteral("UPSTREAM_TARGET_UNLOCATABLE");
            cr.rootCauseCase = replayUnlocatableRootCause.value(replayRootKey);
            cr.detail = QStringLiteral("Skipped redundant retry: Step-1 target '%1' genuinely failed CLICK_TARGET_NOT_FOUND repeatedly after recovery (root_cause=%2)")
                            .arg(replayRootKey, cr.rootCauseCase);
            cr.durationMs = 0;
            recorder.recordCaseResult(cr);
            reportCaseDone(sp);
            return;
        }

        reportCaseStart(sp);
        if (!sp.planNotSupported) {
            ensureSessionHealthyOrRecover(sp.caseId);
        }
        // Dynamic replay cases are independent: close any genuine dropdown/popup menu left open by the previous
        // case so a top-level menu click opens it instead of toggling an already-open menu closed.
        if (isDynamicCatalogReplay && isBusinessWorkloadCase && session.display()
            && session.display()->supportsPopupObservation() && session.mainWindow.windowId != 0) {
            auto hasGenuineMenuPopup = [&]() -> bool {
                for (const PopupWindowInfo &p : session.display()->listOverrideRedirectPopups()) {
                    if (ControlTreeSnapshot::isLikelyPopupMenuWindow(p, session.mainWindow.geometry)) {
                        return true;
                    }
                }
                return false;
            };
            for (int esc = 0; esc < 3 && hasGenuineMenuPopup(); ++esc) {
                (void)session.display()->sendKeyCombo({QStringLiteral("Escape")}, session.mainWindow.windowId,
                                                      session.options().cancelFlag);
                QThread::msleep(120);
            }
        }
        if (isBusinessWorkloadCase && !sp.planNotSupported) {
            sampleActiveOpPoint();
        }
        (void)caseExecutor.executeCase(sp, QStringLiteral("execute"), session, recorder);
        reportCaseDone(sp);
        if (isDynamicCatalogReplay && replayHasResizeStep(sp) && session.display()
            && session.mainWindow.windowId != 0 && replayBaselineGeom.isValid()
            && replayBaselineGeom.width() >= 200 && replayBaselineGeom.height() >= 150) {
            (void)session.display()->resizeWindow(
                session.mainWindow.windowId, replayBaselineGeom.width(), replayBaselineGeom.height());
            session.mainWindow.geometry.setSize(replayBaselineGeom.size());
        }
        if (isBusinessWorkloadCase && !sp.planNotSupported) {
            sampleActiveOpPoint();
        }

        // A5 RunHealthMonitor circuit breaker check (excludes dependency chains, NOT_SUPPORTED, SKIP/CANCELLED)
        if (!res.cases.isEmpty() && res.cases.last().caseId == sp.caseId && !session.sessionLostUnrecoverable) {
            const CaseResult &lastCr = res.cases.last();
            if (!replayRootKey.isEmpty()) {
                if (lastCr.status == CaseStatus::Pass || lastCr.dispatchStatus == DispatchStatus::Dispatched) {
                    replayConsecutiveRootMisses.insert(replayRootKey, 0);
                    replayRootEverLocated.insert(replayRootKey);
                } else if (lastCr.status == CaseStatus::Blocked
                           && lastCr.reasonCode == QLatin1String("CLICK_TARGET_NOT_FOUND")
                           && !LocatorChain::isTransientLocatorResourceFailure(lastCr.detail)) {
                    // Only genuine Step-1 "target absent on screen" misses while mainWindow is unobstructed
                    // may condemn a root family. Step-2+ child misses or misses caused by an active modal dialog
                    // MUST NOT prune the parent root tab/menu!
                    const bool failedAtLaterStep = lastCr.detail.contains(QLatin1String("Step s2"))
                        || lastCr.detail.contains(QLatin1String("Step s3"))
                        || lastCr.detail.contains(QLatin1String("Step s4"))
                        || lastCr.detail.contains(QLatin1String("Step s5"));
                    const quint64 curActWin = session.display() ? session.display()->activeWindow() : 0;
                    const bool occludedByOtherWin = (curActWin != 0 && session.mainWindow.windowId != 0
                                                     && curActWin != session.mainWindow.windowId);
                    if (!failedAtLaterStep && !occludedByOtherWin) {
                        // A root that was already located successfully in this run needs far more evidence.
                        const int threshold = replayRootEverLocated.contains(replayRootKey) ? 10 : 3;
                        const int misses = replayConsecutiveRootMisses.value(replayRootKey, 0) + 1;
                        replayConsecutiveRootMisses.insert(replayRootKey, misses);
                        if (misses >= threshold) {
                            replayUnlocatableRootCause.insert(replayRootKey, sp.caseId);
                            recorder.recordEvent(
                                QStringLiteral("dynamic_replay"), sp.caseId, {},
                                QStringLiteral("ROOT_TARGET_PRUNED"),
                                QStringLiteral("UPSTREAM_TARGET_UNLOCATABLE"),
                                QStringLiteral("Step-1 target '%1' genuinely missed %2 consecutive times (ever_located=%3); fast-blocking remaining same-root cases")
                                    .arg(replayRootKey).arg(misses)
                                    .arg(replayRootEverLocated.contains(replayRootKey) ? QStringLiteral("true") : QStringLiteral("false")));
                        }
                    }
                }
            }
            if (isBusinessWorkloadCase
                && (lastCr.status == CaseStatus::Fail
                    || lastCr.status == CaseStatus::Blocked
                    || lastCr.status == CaseStatus::DispatchedUnverified)
                && lastCr.dispatchStatus == DispatchStatus::Dispatched) {
                session.needsDocumentStateReset = true;
            } else if (isBusinessWorkloadCase
                       && sp.source != CaseSource::Fixed
                       && session.display() && session.mainWindow.windowId != 0
                       && session.display()->activeWindow() != 0
                       && session.display()->activeWindow() != session.mainWindow.windowId) {
                // An AI/doc-derived case opened a modal dialog (e.g. Ctrl+1 Format Cells) and passed;
                // reset back to Document before the next independent case (non-masking check still applies).
                session.needsDocumentStateReset = true;
            }
            const bool isDep = FailureAttributor::isDependencyChainBlock(lastCr.reasonCode, lastCr.detail);
            const HealthCheckResult hc = session.healthMonitor.recordCaseOutcome(lastCr, session.elapsedMs(), isDep);
            if (hc.circuitOpen) {
                const QStringList trio = recorder.captureFailureEvidenceTrio(
                    QStringLiteral("circuit_open_%1").arg(sp.caseId),
                    QStringLiteral("circuit_open_") + hc.triggerCode);
                recorder.recordEvent(QStringLiteral("health"), sp.caseId, {},
                                     QStringLiteral("CIRCUIT_BREAKER_TRIPPED"), hc.triggerCode, hc.triggerReason,
                                     trio.isEmpty() ? QString() : trio.first());
                if (session.autoRelaunchCount < session.resolvedMaxAutoRelaunch() && tryControlledRelaunch()) {
                    recorder.recordEvent(QStringLiteral("health"), sp.caseId, {},
                                         QStringLiteral("CIRCUIT_BREAKER_RECOVERED"), {},
                                         QStringLiteral("Recovered via controlled relaunch after %1").arg(hc.triggerCode));
                } else {
                    res.runAnomaly = true;
                    res.runAnomalyReason = QStringLiteral("%1: %2").arg(hc.triggerCode, hc.triggerReason);
                    session.sessionLostUnrecoverable = true;
                    session.sessionLostRootCauseCase = sp.caseId;
                    session.sessionLostReasonCode = QStringLiteral("RUN_ANOMALY_CIRCUIT_OPEN");
                    session.sessionLostAttribution = FailureAttribution::Framework;
                    session.sessionLostEvidencePaths = trio;
                }
            }
        }
    };

    // Stage 3: Execute steady baseline & domain cases in stable intra-stage topological order (T6).
    QList<TestCaseSpec> allMiddleSpecs = staticMiddleSpecs;
    allMiddleSpecs.append(stage2DynamicSpecs);
    QList<const TestCaseSpec *> middlePtrs;
    middlePtrs.reserve(allMiddleSpecs.size());
    for (const TestCaseSpec &c : allMiddleSpecs) middlePtrs.append(&c);
    const QList<const TestCaseSpec *> orderedMiddle = PlanCompiler::sortStageCasesTopologically(middlePtrs);

    const bool runHighExplore = !isFixedStressReplay
                                && !isDynamicCatalogReplay
                                && session.mainWindowReady
                                && !session.isCancelled()
                                && ((opts.intensity == Intensity::High && opts.aiEnabled && session.aiGateway())
                                    || opts.deepUiCrawl);
    auto executeHighExplorePhase = [&]() {
        const int exploreStartPct = std::max(progressHighWater, caseEndPct);
        const int exploreEndPct = 94;
        emitProgress(exploreStartPct, QStringLiteral("ai_explore"),
                     opts.deepUiCrawl
                         ? QStringLiteral("正在执行登录后全界面按钮与子菜单深度发现及 3000+ 用例自动编排...")
                         : QStringLiteral("Running AI-guided runtime exploration..."));
        AiConfig fallbackCfg = opts.aiConfig;
        fallbackCfg.enabled = false;
        AiGateway offlineFallbackGw(fallbackCfg);
        AiGateway &effectiveGw = session.aiGateway() ? *session.aiGateway() : offlineFallbackGw;
        auto exploreProgressCb = [&](int pct, const QString &detail) {
            const int mapped = exploreStartPct
                + (std::clamp(pct, 0, 100) * std::max(1, exploreEndPct - exploreStartPct)) / 100;
            emitProgress(mapped, QStringLiteral("ai_explore"), detail);
        };
        const ExplorationSummary exp = HighIntensityExplorer::explore(
            session, recorder, caseExecutor, effectiveGw, exploreProgressCb);
        res.aiExploration = exp.toJson();
        if (exp.stoppedEarly) {
            res.explorationStoppedEarly = true;
            res.explorationStopReason = exp.stoppedReason;
        }
    };

    // Always execute planned functional & AI/doc cases BEFORE exploratory deep UI crawling so an exploratory
    // click on an exotic Ribbon sub-item cannot crash the process and short-circuit 160+ planned cases!
    // Moreover, when Office already entered a blank Document (NEW_DOC_OPENED) AND dynamic AI/doc cases exist,
    // run non-file-dialog functional cases before TC-OFF-001/TC-OFF-003 (which exercise Win32 Save-As dialogs)
    // so all functional cases run on the healthy workspace while TC-OFF-001 still reports any save crash honestly.
    QList<const TestCaseSpec *> steadySpecs;
    QList<const TestCaseSpec *> primaryDomainSpecs;
    QList<const TestCaseSpec *> deferredFileDialogSpecs;
    const bool deferOfficeSaveRoundtrip = !stage2DynamicSpecs.isEmpty()
        && res.plan.appProfile == QLatin1String("PROFILE_OFFICE")
        && session.satisfiedPreconditions.contains(QStringLiteral("NEW_DOC_OPENED"));

    for (const TestCaseSpec *sp : orderedMiddle) {
        if (sp->caseId == QLatin1String("BASE-03")
            || sp->caseId == QLatin1String("BASE-04")
            || sp->caseId == QLatin1String("BASE-05")) {
            steadySpecs.append(sp);
        } else if (deferOfficeSaveRoundtrip
                   && (sp->caseId == QLatin1String("TC-OFF-001")
                       || sp->caseId == QLatin1String("TC-OFF-003"))) {
            deferredFileDialogSpecs.append(sp);
        } else {
            primaryDomainSpecs.append(sp);
        }
    }

    for (const TestCaseSpec *sp : steadySpecs) {
        executeMiddleCaseWithGuards(*sp);
    }
    for (const TestCaseSpec *sp : primaryDomainSpecs) {
        executeMiddleCaseWithGuards(*sp);
    }
    for (const TestCaseSpec *sp : deferredFileDialogSpecs) {
        executeMiddleCaseWithGuards(*sp);
    }
    if (runHighExplore && !session.isCancelled() && !session.sessionLostUnrecoverable) {
        ensureSessionHealthyOrRecover(QStringLiteral("DEEP_UI_CRAWL"));
        if (session.mainWindowReady && !session.sessionLostUnrecoverable) {
            (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
            executeHighExplorePhase();
            (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
        }
    }

    // F13: Finalize active_operation phase telemetry trend & sustained high-CPU summary before BASE-06 exit
    if (!session.activeOperationSamples.isEmpty()) {
        auto &act = res.telemetry.activeOperation;
        act.phaseName = QStringLiteral("active_operation");
        act.samplesCollected = session.activeOperationSamples.size();
        const qint64 activeStartMs = session.activeOperationSamples.first().elapsedMs;
        const auto actTrend = TelemetryMonitor::evaluateMemoryTrend(
            session.activeOperationSamples, activeStartMs, 2, 32.0);
        act.memoryTrend = actTrend.trend;
        act.hasMemorySlope = actTrend.hasSlope;
        act.memorySlopeMiBPerMin = actTrend.slopeMiBPerMin;
        const auto actCpu = TelemetryMonitor::evaluateSustainedHighCpu(
            session.activeOperationSamples,
            activeStartMs,
            res.plan.thresholds.idleCpuWarnPercent,
            res.plan.thresholds.idleCpuWarnDurationMs);
        act.highCpuObserved = actCpu.highCpuSustained;
    }

    if (session.functionalExecuted > 0) {
        res.verificationScope.insert(QStringLiteral("functional"),
                                     session.functionalFailed == 0 ? QStringLiteral("pass") : QStringLiteral("fail"));
    }

    // Stage 4: Graceful exit & residual/zombie check BEFORE forced cleanup (BASE-06)
    if (hasBase06) {
        reportCaseStart(base06Spec);
        (void)caseExecutor.executeCase(base06Spec, QStringLiteral("execute"), session, recorder);
        reportCaseDone(base06Spec);
    }

    // Stage 5: Optional second launch reusing same isolated task prefix (9.2 / A01 / T1)
    if (hasBase02Reuse) {
        reportCaseStart(base02ReuseSpec);
        (void)caseExecutor.executeCase(base02ReuseSpec, QStringLiteral("execute"), session, recorder);
        reportCaseDone(base02ReuseSpec);
    }

    // Verify package template directory inside rootfs was never mutated (A01)
    if (session.sandboxPrepared && !session.sandbox().verifyTemplateUntouched(selected)) {
        recorder.recordWarning(QStringLiteral("Template directory inside rootfs was unexpectedly modified"));
    }

    emitProgress(96, QStringLiteral("finalize"), QStringLiteral("Archiving evidence, cleaning sandbox & publishing report..."));
    // Unified evidence archiving, resource reclamation, frozen-plan reconciliation, aggregation & single publish
    RunOutcome finalOut = finalizer.finish(true);
    emitProgress(100, QStringLiteral("done"), QStringLiteral("Finished"));
    return finalOut;
}

} // namespace wv
