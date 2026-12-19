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
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "probe/capability_probe.h"
#include "regression/regression_pack.h"
#include "sandbox/l1_sandbox.h"
#include "sandbox/prepared_package.h"
#include "spec/requirements_spec.h"
#include "util/qt_compat.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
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

    auto emitProgress = [&](int pct, const QString &stage, const QString &detail) {
        if (opts.callbacks.onProgress) {
            opts.callbacks.onProgress(pct, stage, detail);
        }
    };

    // 1. Static package analysis & content-addressed rootfs preparation (PreparedPackage)
    recorder.recordEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("START"), {}, opts.inputPath);
    emitProgress(2, QStringLiteral("parse"), QFileInfo(opts.inputPath).fileName());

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
            emitProgress(2 + (ap.percent * 33) / 100, ap.stage, ap.detail);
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
    emitProgress(38, QStringLiteral("plan"),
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
    res.traceEnabled = opts.traceWineApi;
    res.traceModules = opts.traceModules;
    res.intentionalChanges = opts.intentionalChanges;
    session.sandbox().setWineApiTrace(opts.traceWineApi, opts.traceModules);
    if (isFixedStressReplay) {
        res.executionMode = QStringLiteral("fixed_stress_replay");
        res.intensity = Intensity::High;
        res.aiEnabled = false;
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

    bool aiHealthy = false;
    if (!isFixedStressReplay && opts.aiEnabled) {
        AiConfig effAi = opts.aiConfig;
        effAi.enabled = true;
        if (!opts.aiModel.isEmpty()) {
            effAi.model = opts.aiModel;
        }
        if (res.aiModel.isEmpty()) {
            res.aiModel = effAi.model;
        }
        std::shared_ptr<IAiTransport> transport = opts.aiTransportFactory ? opts.aiTransportFactory() : nullptr;
        auto gw = std::make_unique<AiGateway>(effAi, std::move(transport));
        QString healthDetail;
        aiHealthy = gw->checkHealth(&healthDetail, opts.cancelFlag);
        if (!aiHealthy) {
            if (opts.intensity == Intensity::High) {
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
            recorder.recordWarning(QStringLiteral("AI unavailable in LOW mode (%1); continuing with fixed plan only").arg(healthDetail));
        } else {
            // Collect AI-authored candidate cases into Stage-2 pending queue (resolved against CapabilityReport post-launch)
            if (!opts.extraPlannedCases.isEmpty()) {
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
                AiAuthoringOptions aOpts;
                aOpts.targetMinCasesKnown = std::max(100, effAi.minPlannedCasesForKnownApp);
                aOpts.intensity = res.plan.intensity;
                auto authProgress = [&](const AiAuthoringProgress &ap) {
                    emitProgress(38 + (std::clamp(ap.percent, 0, 100) * 4) / 100,
                                 QStringLiteral("ai_plan"),
                                 ap.detail);
                };
                const AiAuthoringResult ar = AppCaseAuthor::authorCasesWithAiDialogue(
                    gw.get(), res.manifest, selected, res.plan, session.actionRegistry(),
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
    } else if (!isFixedStressReplay && !opts.extraPlannedCases.isEmpty()) {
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
    } else if (!isFixedStressReplay && opts.enableAiDocAuthoring && !opts.aiEnabled) {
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
    int totalPlannedCases = std::max(1, res.plan.cases.size() + pendingDynamicCases.size());
    int executedCasesCount = 0;
    auto reportCaseProgress = [&](const TestCaseSpec &sp) {
        ++executedCasesCount;
        const int pct = std::min(90, 42 + (executedCasesCount * 48) / std::max(1, totalPlannedCases));
        emitProgress(pct,
                     QStringLiteral("execute"),
                     QStringLiteral("[%1/%2] %3 · %4")
                         .arg(executedCasesCount)
                         .arg(totalPlannedCases)
                         .arg(sp.caseId, sp.name));
    };

    // Stage 1: Prepare sandbox & display (BASE-01)
    if (hasBase01) {
        reportCaseProgress(base01Spec);
        const CaseStatus st = caseExecutor.executeCase(base01Spec, QStringLiteral("prepare"), session, recorder);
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
        reportCaseProgress(base02Spec);
        base02Status = caseExecutor.executeCase(base02Spec, QStringLiteral("launch"), session, recorder);
    }

    // Stage 2b: Optional localhost VNC manual login takeover when login dialog detected (M2 Section 5.3.2)
    if (session.loginGateDetected
        && !session.isCancelled()
        && (opts.loginStrategy == QLatin1String("manual_takeover")
            || opts.loginStrategy == QLatin1String("interactive"))) {
        emitProgress(60, QStringLiteral("login_takeover"), QStringLiteral("Waiting for manual VNC login takeover..."));
        const VncTakeoverResult tk = VncTakeoverManager::performTakeover(session, recorder);
        if (tk.outcome != TakeoverOutcome::Completed && !tk.detail.isEmpty()) {
            recorder.recordWarning(tk.detail);
        }
    }

    // Stage 2c: Enter Office / productivity blank workspace automatically if app landed on Start/Backstage screen
    if (!isFixedStressReplay
        && session.mainWindowReady
        && !session.isCancelled()
        && (res.plan.appProfile == QLatin1String("PROFILE_OFFICE") || opts.deepUiCrawl)
        && session.display()
        && session.controlProbe()
        && session.controlProbe()->isAvailable()) {
        (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
        const ControlTreeSnapshot startTree = session.controlProbe()->probe(session, 5000);
        if (startTree.valid) {
            static const QStringList kBlankCardLabels = {
                QStringLiteral("空白工作簿"), QStringLiteral("空白文档"), QStringLiteral("空白演示文稿"),
                QStringLiteral("新建空白文档"), QStringLiteral("新建空白表格"),
                QStringLiteral("Blank workbook"), QStringLiteral("Blank document"), QStringLiteral("Blank presentation"),
            };
            ControlNode blankCard;
            bool foundBlankCard = false;
            for (const auto &w : startTree.windows) {
                for (const auto &c : w.controls) {
                    if (!c.isSafeInteractive()) continue;
                    const QString nm = c.name.trimmed();
                    for (const QString &lbl : kBlankCardLabels) {
                        if (nm.compare(lbl, Qt::CaseInsensitive) == 0 || nm.contains(lbl, Qt::CaseInsensitive)) {
                            blankCard = c;
                            foundBlankCard = true;
                            break;
                        }
                    }
                    if (foundBlankCard) break;
                }
                if (foundBlankCard) break;
            }
            if (foundBlankCard) {
                (void)session.display()->activateWindow(session.mainWindow.windowId);
                (void)session.display()->sendClick(blankCard.rect.center().x(), blankCard.rect.center().y(), 1);
                QThread::msleep(1200);
                (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
                recorder.recordEvent(QStringLiteral("lifecycle"), {}, {}, QStringLiteral("START_SCREEN_ENTERED"), {},
                                     QStringLiteral("Clicked start-screen card '%1' to enter main workspace")
                                         .arg(blankCard.name));
            }
        }
        // Item #10: Wait until the app stably reaches AppState::Document BEFORE running CapabilityProbe!
        // If Office is still on StartScreen without clickable Win32 blank card, press Return to open blank doc.
        StateSignatures docSigs;
        QElapsedTimer docWait;
        docWait.start();
        QElapsedTimer stableDocTimer;
        bool stableDocRunning = false;
        bool sentStartReturn = false;
        while (docWait.elapsed() < 8000 && !session.isCancelled()) {
            (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
            const QList<WindowInfo> wins = session.display()->listWindows();
            const QImage fr = (session.mainWindow.windowId != 0)
                ? session.display()->captureWindow(session.mainWindow.windowId)
                : QImage();
            const FrameBlankAnalysis ba = IDisplayDriver::analyzeBlankness(fr);
            const StateObservation obs = StateKeeper::detectState(
                wins, session.mainWindow.windowId, session.display()->activeWindow(),
                true, ba.valid && !ba.isBlank, {}, docSigs);
            if (obs.state == AppState::Document) {
                if (!stableDocRunning) {
                    stableDocRunning = true;
                    stableDocTimer.start();
                } else if (stableDocTimer.elapsed() >= 900) {
                    break;
                }
            } else {
                stableDocRunning = false;
                if (obs.state == AppState::StartScreen && !sentStartReturn && docWait.elapsed() >= 800) {
                    sentStartReturn = true;
                    (void)session.display()->activateWindow(session.mainWindow.windowId);
                    (void)session.display()->sendKeyCombo({QStringLiteral("Return")}, session.mainWindow.windowId, opts.cancelFlag);
                }
            }
            QThread::msleep(250);
        }
    }

    // Stage 2d: A3 Runtime Capability Discovery & Stage-2 Dynamic Plan Resolution!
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

        if (!pendingDynamicCases.isEmpty()) {
            const DynamicPlanResolution dynRes = PlanCompiler::resolveDynamicPlan(
                res.plan, pendingDynamicCases, caps, res.plan.keytipsMap);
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
                recorder.recordEvent(QStringLiteral("plan"), {}, {}, QStringLiteral("DYNAMIC_FROZEN"), {},
                                     QStringLiteral("Stage-2 resolved %1 case(s) (ai_parsed=%2, doc_derived=%3, not_supported=%4, sha256=%5)")
                                         .arg(dynRes.resolvedCases.size())
                                         .arg(dynRes.aiParsedCaseCount)
                                         .arg(dynRes.docDerivedCaseCount)
                                         .arg(dynRes.notSupportedFilteredCount)
                                         .arg(dynRes.dynamicPlanSha256.left(12)));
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
        const bool winMapped = GuiLifecycle::ensureLiveMainWindow(session, &recorder);
        bool frameNonBlank = false;
        if (winMapped && session.mainWindow.windowId != 0) {
            const QImage curFrame = session.display()->captureWindow(session.mainWindow.windowId);
            const FrameBlankAnalysis ba = IDisplayDriver::analyzeBlankness(curFrame);
            frameNonBlank = (ba.valid && !ba.isBlank);
            // Multi-window SDI apps (e.g. Excel Ctrl+N -> "工作簿5 - Excel" occluding "工作簿2 - Excel"):
            // under non-composited Xvfb, capturing an occluded older workbook returns blank even if
            // activeWindow still points to it. Probe activeWindow first, then scan sibling SDI windows
            // from newest/topmost backwards and rebind to the first visible non-blank workbook!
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
                        && !StateKeeper::isWineCrashDialogWindow(w)) {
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
            // Non-masking state reset between functional cases: if the previous functional case left the app
            // stuck inside Office Backstage ("文件") or a test-opened expected dialog/submenu, send Escape to
            // return cleanly to AppState::Document so downstream cases are not poisoned (NEVER touch crash/error dialogs!).
            if (session.needsDocumentStateReset
                && !upcomingCaseId.startsWith(QLatin1String("BASE-"))
                && session.display() && session.mainWindow.windowId != 0) {
                session.needsDocumentStateReset = false;
                bool blockedByUnexpectedDialog = false;
                const quint64 actId = session.display()->activeWindow();
                if (actId != 0 && actId != session.mainWindow.windowId) {
                    for (const WindowInfo &w : session.display()->listWindows()) {
                        if (w.windowId != actId) continue;
                        if (StateKeeper::isWineCrashDialogWindow(w)) {
                            blockedByUnexpectedDialog = true;
                        } else {
                            const DialogObservation dob = StateKeeper::inspectDialogNonMasking(
                                w, QString(), QString(), session.lastExecutedAction, 1000, StateSignatures{});
                            if (!dob.safeToAutoDismiss) {
                                // Only auto-escape harmless same-app dialogs/backstage; never mask error dialogs
                                if (dob.reasonCode == QLatin1String("UNEXPECTED_APP_ERROR_DIALOG")
                                    || dob.reasonCode == QLatin1String("UNEXPECTED_ENV_DIALOG")) {
                                    blockedByUnexpectedDialog = true;
                                }
                            }
                        }
                        break;
                    }
                }
                if (!blockedByUnexpectedDialog) {
                    (void)session.display()->activateWindow(session.mainWindow.windowId);
                    (void)session.display()->sendKeyCombo({QStringLiteral("Escape")}, session.mainWindow.windowId, opts.cancelFlag);
                    QThread::msleep(150);
                    (void)session.display()->sendKeyCombo({QStringLiteral("Escape")}, session.mainWindow.windowId, opts.cancelFlag);
                    QThread::msleep(150);
                    recorder.recordEvent(
                        QStringLiteral("lifecycle"), upcomingCaseId, {},
                        QStringLiteral("STATE_RESET_TO_DOCUMENT"), {},
                        QStringLiteral("Sent non-masking Escape to clear leftover Backstage/menu state before %1").arg(upcomingCaseId));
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
        const qint64 msSinceLast = (session.lastActionMonoMs >= 0)
            ? std::max<qint64>(0, session.elapsedMs() - session.lastActionMonoMs)
            : -1;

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

    auto executeMiddleCaseWithGuards = [&](const TestCaseSpec &sp) {
        reportCaseProgress(sp);
        const bool isBusinessWorkloadCase = !sp.caseId.startsWith(QLatin1String("BASE-"));
        if (!sp.planNotSupported) {
            ensureSessionHealthyOrRecover(sp.caseId);
        }
        if (isBusinessWorkloadCase && !sp.planNotSupported) {
            sampleActiveOpPoint();
        }
        (void)caseExecutor.executeCase(sp, QStringLiteral("execute"), session, recorder);
        if (isBusinessWorkloadCase && !sp.planNotSupported) {
            sampleActiveOpPoint();
        }

        // A5 RunHealthMonitor circuit breaker check (excludes dependency chains, NOT_SUPPORTED, SKIP/CANCELLED)
        if (!res.cases.isEmpty() && res.cases.last().caseId == sp.caseId && !session.sessionLostUnrecoverable) {
            const CaseResult &lastCr = res.cases.last();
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
                                && session.mainWindowReady
                                && !session.isCancelled()
                                && ((opts.intensity == Intensity::High && opts.aiEnabled && session.aiGateway())
                                    || opts.deepUiCrawl);
    auto executeHighExplorePhase = [&](int progressPct) {
        emitProgress(progressPct, QStringLiteral("ai_explore"),
                     opts.deepUiCrawl
                         ? QStringLiteral("正在执行登录后全界面按钮与子菜单深度发现及 3000+ 用例自动编排...")
                         : QStringLiteral("Running AI-guided runtime exploration..."));
        AiConfig fallbackCfg = opts.aiConfig;
        fallbackCfg.enabled = false;
        AiGateway offlineFallbackGw(fallbackCfg);
        AiGateway &effectiveGw = session.aiGateway() ? *session.aiGateway() : offlineFallbackGw;
        const ExplorationSummary exp = HighIntensityExplorer::explore(
            session, recorder, caseExecutor, effectiveGw);
        res.aiExploration = exp.toJson();
        if (exp.stoppedEarly) {
            res.explorationStoppedEarly = true;
            res.explorationStopReason = exp.stoppedReason;
        }
    };

    if (runHighExplore && opts.deepUiCrawl) {
        QList<const TestCaseSpec *> steadySpecs;
        QList<const TestCaseSpec *> domainSpecs;
        for (const TestCaseSpec *sp : orderedMiddle) {
            if (sp->caseId == QLatin1String("BASE-03")
                || sp->caseId == QLatin1String("BASE-04")
                || sp->caseId == QLatin1String("BASE-05")) {
                steadySpecs.append(sp);
            } else {
                domainSpecs.append(sp);
            }
        }
        for (const TestCaseSpec *sp : steadySpecs) {
            executeMiddleCaseWithGuards(*sp);
        }
        if (session.mainWindowReady && !session.isCancelled() && !session.sessionLostUnrecoverable) {
            (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
            executeHighExplorePhase(62);
            (void)GuiLifecycle::ensureLiveMainWindow(session, &recorder);
        }
        for (const TestCaseSpec *sp : domainSpecs) {
            executeMiddleCaseWithGuards(*sp);
        }
    } else {
        for (const TestCaseSpec *sp : orderedMiddle) {
            executeMiddleCaseWithGuards(*sp);
        }
        if (runHighExplore && !session.sessionLostUnrecoverable) {
            executeHighExplorePhase(91);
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
        reportCaseProgress(base06Spec);
        (void)caseExecutor.executeCase(base06Spec, QStringLiteral("execute"), session, recorder);
    }

    // Stage 5: Optional second launch reusing same isolated task prefix (9.2 / A01 / T1)
    if (hasBase02Reuse) {
        reportCaseProgress(base02ReuseSpec);
        (void)caseExecutor.executeCase(base02ReuseSpec, QStringLiteral("execute"), session, recorder);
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
