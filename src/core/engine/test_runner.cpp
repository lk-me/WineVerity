#include "engine/test_runner.h"

#include "ai/ai_gateway.h"
#include "analyzer/package_analyzer.h"
#include "engine/case_executor.h"
#include "engine/gui_lifecycle.h"
#include "engine/high_explorer.h"
#include "engine/run_finalizer.h"
#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "engine/step_executor.h"
#include "engine/vnc_takeover.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "sandbox/l1_sandbox.h"
#include "sandbox/prepared_package.h"

#include <QFileInfo>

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

    // 1. Static package analysis & content-addressed rootfs preparation (PreparedPackage)
    recorder.recordEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("START"), {}, opts.inputPath);
    QString parseErr;
    PreparedPackage prepared;
    if (!PreparedPackage::acquire(opts.inputPath, &prepared, &parseErr)) {
        res.runStatus = RunStatus::Blocked;
        res.cleanupStatus = CleanupStatus::NotNeeded;
        recorder.recordWarning(parseErr);
        recorder.recordEvent(QStringLiteral("parse"), {}, {}, QStringLiteral("BLOCKED"),
                             QStringLiteral("ANALYZE_FAILED"), parseErr);
        return finalizer.finish(true);
    }
    res.manifest = prepared.manifest;
    session.preparedRootfsDir = prepared.readOnlyRootfsDir;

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

    QList<ValidationError> planErrs;
    QString blockRc, blockMsg;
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

    if (opts.verifySecondLaunch) {
        (void)GuiLifecycle::appendSecondLaunchCase(&res.plan);
    }

    // 2b. Initialize AI Gateway & preflight model health when AI mode is enabled (M2 Section 5.2)
    bool aiHealthy = false;
    if (opts.aiEnabled) {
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
                res.runStatus = RunStatus::Blocked;
                res.cleanupStatus = CleanupStatus::NotNeeded;
                const QString msg = healthDetail.isEmpty()
                    ? QStringLiteral("AI model unreachable during HIGH preflight")
                    : healthDetail;
                recorder.recordWarning(msg);
                recorder.recordEvent(QStringLiteral("preflight"), {}, {}, QStringLiteral("BLOCKED"),
                                     QStringLiteral("AI_UNAVAILABLE"), msg);
                return finalizer.finish(true);
            }
            recorder.recordWarning(QStringLiteral("AI unavailable in LOW mode (%1); continuing with fixed plan only").arg(healthDetail));
        } else {
            // IP-1: Request AI-planned candidate cases and merge ONLY schema-valid additions
            const AiPlanProposal ip1 = gw->planCandidates(res.manifest, res.plan, session.actionRegistry(), opts.cancelFlag);
            if (ip1.ok && !ip1.candidateCases.isEmpty()) {
                for (const TestCaseSpec &cand : ip1.candidateCases) {
                    res.plan.cases.append(cand);
                }
                QList<ValidationError> mergedErrs;
                if (!PlanCompiler::validatePlan(res.plan, &mergedErrs)) {
                    // Roll back invalid AI-planned additions so base plan remains pristine
                    for (int k = 0; k < ip1.candidateCases.size(); ++k) {
                        res.plan.cases.removeLast();
                    }
                    recorder.recordWarning(QStringLiteral("IP-1 candidate cases failed merged plan validation; discarded"));
                } else {
                    recorder.recordEvent(QStringLiteral("ai_plan"), {}, {}, QStringLiteral("MERGED"), {}, ip1.detail);
                }
            }
            session.setAiGateway(std::move(gw));
        }
    }

    recorder.recordEvent(QStringLiteral("plan"), {}, {}, QStringLiteral("FROZEN"), {},
                         QStringLiteral("%1 (%2 cases)").arg(res.plan.appProfile).arg(res.plan.cases.size()));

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

    // 4. Partition frozen plan cases into deterministic execution phases:
    //    BASE-01 (prepare) -> BASE-02 (launch/ready) -> steady & domain cases -> BASE-06 (graceful exit) -> optional BASE-02-REUSE
    const TestCaseSpec *base01Spec = nullptr;
    const TestCaseSpec *base02Spec = nullptr;
    const TestCaseSpec *base06Spec = nullptr;
    const TestCaseSpec *base02ReuseSpec = nullptr;
    QList<const TestCaseSpec *> middleSpecs;
    for (const TestCaseSpec &c : res.plan.cases) {
        if (c.caseId == QLatin1String("BASE-01")) base01Spec = &c;
        else if (c.caseId == QLatin1String("BASE-02")) base02Spec = &c;
        else if (c.caseId == QLatin1String("BASE-06")) base06Spec = &c;
        else if (c.caseId == QLatin1String("BASE-02-REUSE")) base02ReuseSpec = &c;
        else middleSpecs.append(&c);
    }

    const StepExecutor stepExecutor = StepExecutor::createDefault();
    const CaseExecutor caseExecutor(stepExecutor);

    // Stage 1: Prepare sandbox & display (BASE-01)
    if (base01Spec) {
        const CaseStatus st = caseExecutor.executeCase(*base01Spec, QStringLiteral("prepare"), session, recorder);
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
    if (base02Spec) {
        (void)caseExecutor.executeCase(*base02Spec, QStringLiteral("launch"), session, recorder);
    }

    // Stage 2b: Optional localhost VNC manual login takeover when login dialog detected (M2 Section 5.3.2)
    if (session.loginGateDetected
        && !session.isCancelled()
        && (opts.loginStrategy == QLatin1String("manual_takeover")
            || opts.loginStrategy == QLatin1String("interactive"))) {
        const VncTakeoverResult tk = VncTakeoverManager::performTakeover(session, recorder);
        if (tk.outcome != TakeoverOutcome::Completed && !tk.detail.isEmpty()) {
            recorder.recordWarning(tk.detail);
        }
    }

    // Stage 3: Execute steady baseline & domain cases in stable intra-stage topological order (T6)
    const QList<const TestCaseSpec *> orderedMiddle = PlanCompiler::sortStageCasesTopologically(middleSpecs);
    for (const TestCaseSpec *sp : orderedMiddle) {
        (void)caseExecutor.executeCase(*sp, QStringLiteral("execute"), session, recorder);
    }

    // Stage 3b: HIGH-intensity AI-guided dynamic exploration & LOW-replay persistence (M2 IP-2/IP-3/IP-4)
    if (opts.intensity == Intensity::High
        && opts.aiEnabled
        && session.aiGateway()
        && session.mainWindowReady
        && !session.isCancelled()) {
        const ExplorationSummary exp = HighIntensityExplorer::explore(
            session, recorder, caseExecutor, *session.aiGateway());
        res.aiExploration = exp.toJson();
        if (exp.stoppedEarly) {
            res.explorationStoppedEarly = true;
            res.explorationStopReason = exp.stoppedReason;
        }
    }

    if (session.functionalExecuted > 0) {
        res.verificationScope.insert(QStringLiteral("functional"),
                                     session.functionalFailed == 0 ? QStringLiteral("pass") : QStringLiteral("fail"));
    }

    // Stage 4: Graceful exit & residual/zombie check BEFORE forced cleanup (BASE-06)
    if (base06Spec) {
        (void)caseExecutor.executeCase(*base06Spec, QStringLiteral("execute"), session, recorder);
    }

    // Stage 5: Optional second launch reusing same isolated task prefix (9.2 / A01 / T1)
    if (base02ReuseSpec) {
        (void)caseExecutor.executeCase(*base02ReuseSpec, QStringLiteral("execute"), session, recorder);
    }

    // Verify package template directory inside rootfs was never mutated (A01)
    if (session.sandboxPrepared && !session.sandbox().verifyTemplateUntouched(selected)) {
        recorder.recordWarning(QStringLiteral("Template directory inside rootfs was unexpectedly modified"));
    }

    // Unified evidence archiving, resource reclamation, frozen-plan reconciliation, aggregation & single publish
    return finalizer.finish(true);
}

} // namespace wv
