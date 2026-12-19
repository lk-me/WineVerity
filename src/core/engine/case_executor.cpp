#include "engine/case_executor.h"

#include "engine/failure_attributor.h"
#include "engine/state_keeper.h"
#include "report/result_aggregator.h"

#include <QElapsedTimer>

namespace wv {

namespace {

CaseResult buildBaseCaseResult(const TestCaseSpec &spec,
                               CaseStatus st,
                               const QString &reasonCode,
                               const QString &detail,
                               qint64 durationMs,
                               int assertionsPassed,
                               int assertionsFailed,
                               const QStringList &evidence = {}) {
    CaseResult cr;
    cr.caseId = spec.caseId;
    cr.name = spec.name;
    cr.category = spec.category;
    cr.severity = spec.severity;
    cr.required = spec.required;
    cr.source = spec.source;
    cr.status = st;
    cr.reasonCode = reasonCode;
    cr.detail = detail;
    cr.durationMs = durationMs;
    cr.assertionsPassed = assertionsPassed;
    cr.assertionsFailed = assertionsFailed;
    cr.evidencePaths = evidence;
    if (st != CaseStatus::Pass && st != CaseStatus::NotApplicable && st != CaseStatus::Skip) {
        cr.attribution = FailureAttributor::classifyFailure(reasonCode, detail).attribution;
    }
    return cr;
}

bool isBaselineCaseId(const QString &caseId) {
    return caseId.startsWith(QLatin1String("BASE-"));
}

bool isBusinessInputAction(const QString &action) {
    static const QSet<QString> kInputActions = {
        QStringLiteral("hotkey"),
        QStringLiteral("click"),
        QStringLiteral("type_text"),
        QStringLiteral("type_unique_token"),
        QStringLiteral("save_document_to_task_dir"),
        QStringLiteral("close_and_reopen_document"),
        QStringLiteral("export_secondary_format"),
        QStringLiteral("stress_hotkey_burst"),
        QStringLiteral("stress_approved_controls"),
    };
    return kInputActions.contains(action);
}

bool isLivenessOnlyAssertion(const QString &action) {
    return ResultAggregator::isHealthOnlyAssertion(action);
}

void appendUniqueEvidence(QStringList *dst, const QStringList &src) {
    if (!dst) return;
    for (const QString &p : src) {
        if (!p.isEmpty() && !dst->contains(p)) {
            dst->append(p);
        }
    }
}

} // namespace

CaseExecutor::CaseExecutor(const StepExecutor &stepExecutor)
    : m_stepExecutor(stepExecutor) {}

CaseStatus CaseExecutor::executeCase(const TestCaseSpec &spec,
                                     const QString &stage,
                                     RunSession &session,
                                     RunRecorder &recorder) const {
    // 1. Shared platform & lifecycle applicability check FIRST (R3):
    // non-applicable cases NEVER execute actions, take screenshots, or enter the applicable denominator.
    const ApplicabilityResult app = ResultAggregator::evaluateApplicability(
        spec, session.targetPlatform, session.result().plan.lifecycle);
    if (!app.applicable) {
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, CaseStatus::NotApplicable, app.reasonCode, app.detail, 0, 0, 0));
        return CaseStatus::NotApplicable;
    }

    // 1b. A3 Plan-time NOT_SUPPORTED resolution: do NOT dispatch unlocatable cases at runtime!
    if (spec.planNotSupported) {
        CaseResult cr = buildBaseCaseResult(
            spec,
            CaseStatus::NotSupported,
            spec.planNotSupportedReason.isEmpty() ? QStringLiteral("CAPABILITY_MISSING") : spec.planNotSupportedReason,
            spec.planNotSupportedDetail.isEmpty()
                ? QStringLiteral("Marked NOT_SUPPORTED during A3 runtime capability resolution")
                : spec.planNotSupportedDetail,
            0, 0, 0);
        cr.dispatchStatus = DispatchStatus::BlockedPrecheck;
        cr.verificationStatus = VerificationStatus::NotApplicable;
        cr.attribution = (spec.planNotSupportedAttribution != FailureAttribution::None)
            ? spec.planNotSupportedAttribution
            : FailureAttribution::Env;
        recorder.recordCaseResult(cr);
        return CaseStatus::NotSupported;
    }

    // 2. Check cancellation BEFORE starting case (R4)
    if (session.isCancelled()) {
        session.result().runStatus = RunStatus::Cancelled;
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, CaseStatus::Skip, QStringLiteral("CANCELLED"),
            QStringLiteral("Skipped due to user cancellation"), 0, 0, 0));
        return CaseStatus::Skip;
    }

    // 2b. F2 / A5 Single root-cause short-circuit when session is unrecoverably lost or circuit is open
    if (session.sessionLostUnrecoverable
        && spec.caseId != QLatin1String("BASE-01")
        && spec.caseId != QLatin1String("BASE-02")
        && spec.caseId != QLatin1String("BASE-06")
        && spec.caseId != QLatin1String("BASE-02-REUSE")) {
        const QString rc = session.sessionLostReasonCode.isEmpty()
            ? QStringLiteral("APP_SESSION_LOST")
            : session.sessionLostReasonCode;
        const QString detail = session.sessionLostRootCauseCase.isEmpty()
            ? QStringLiteral("Short-circuited due to unrecoverable session loss (%1)").arg(rc)
            : QStringLiteral("Short-circuited due to %1 (root_cause=%2/%3)")
                  .arg(rc, session.sessionLostRootCauseCase, session.sessionLostRootCauseStep);
        CaseResult cr = buildBaseCaseResult(
            spec, CaseStatus::Blocked, rc, detail, 0, 0, 0, session.sessionLostEvidencePaths);
        cr.dispatchStatus = DispatchStatus::BlockedPrecheck;
        cr.verificationStatus = VerificationStatus::NotApplicable;
        cr.rootCauseCase = session.sessionLostRootCauseCase;
        cr.rootCauseStep = session.sessionLostRootCauseStep;
        cr.attribution = (session.sessionLostAttribution != FailureAttribution::None)
            ? session.sessionLostAttribution
            : FailureAttributor::classifyFailure(rc, detail).attribution;
        recorder.recordCaseResult(cr);
        return CaseStatus::Blocked;
    }

    // 3. Check upstream dependencies
    for (const QString &dep : spec.dependsOn) {
        const CaseStatus depSt = recorder.caseStatuses().value(dep, CaseStatus::Blocked);
        if (depSt != CaseStatus::Pass) {
            CaseResult cr = buildBaseCaseResult(
                spec, CaseStatus::Blocked, QStringLiteral("UPSTREAM_FAILED"),
                QStringLiteral("Blocked because dependency '%1' did not pass").arg(dep), 0, 0, 0);
            cr.rootCauseCase = dep;
            cr.attribution = FailureAttribution::None;
            recorder.recordCaseResult(cr);
            return CaseStatus::Blocked;
        }
    }

    // 4. Login gate & strict positive runtime preconditions (R2 / F5)
    const bool loginGateActive = session.loginGateDetected
        && !session.satisfiedPreconditions.contains(QStringLiteral("LOGIN_COMPLETED"));

    if (spec.requiresCaps.contains(QStringLiteral("login_session"))
        && session.options().loginStrategy == QLatin1String("skip")) {
        // Planned policy exclusion for optional login cases under login_strategy=skip
        const CaseStatus st = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, st, QStringLiteral("LOGIN_REQUIRED"),
            QStringLiteral("Login tests skipped per login_strategy=skip"), 0, 0, 0));
        return st;
    }

    for (const QString &pre : spec.preconditions) {
        if (session.satisfiedPreconditions.contains(pre)) {
            continue;
        }
        const bool isLoginRelatedPre = (pre == QLatin1String("LOGIN_COMPLETED")
                                        || pre == QLatin1String("OFFLINE_OR_LOGGED_IN")
                                        || pre == QLatin1String("STANDARD_FILE_MENU")
                                        || pre == QLatin1String("NEW_DOC_OPENED"));
        if (pre == QLatin1String("LOGIN_COMPLETED") || (loginGateActive && isLoginRelatedPre)) {
            const CaseStatus st = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
            recorder.recordCaseResult(buildBaseCaseResult(
                spec, st, QStringLiteral("LOGIN_REQUIRED"),
                QStringLiteral("Login dialog '%1' is active; precondition '%2' not satisfied under login_strategy=%3")
                    .arg(session.loginDialogTitle, pre, session.options().loginStrategy),
                0, 0, 0));
            return st;
        }
        // F1: Runtime unmet precondition is ALWAYS BLOCKED (never rewritten to SKIP!)
        CaseResult cr = buildBaseCaseResult(
            spec, CaseStatus::Blocked, QStringLiteral("PRECONDITION_NOT_MET"),
            QStringLiteral("Required runtime precondition '%1' is not satisfied").arg(pre),
            0, 0, 0);
        recorder.recordCaseResult(cr);
        return CaseStatus::Blocked;
    }

    // F5: While a login dialog is active and unauthenticated, forbid dispatching business input
    // actions to non-baseline cases unless the case explicitly opts into PRELOGIN_VISIBLE.
    if (loginGateActive && !isBaselineCaseId(spec.caseId)
        && !spec.preconditions.contains(QStringLiteral("PRELOGIN_VISIBLE"))) {
        for (const StepSpec &stepSpec : spec.steps) {
            if (isBusinessInputAction(stepSpec.action)) {
                const CaseStatus st = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
                recorder.recordCaseResult(buildBaseCaseResult(
                    spec, st, QStringLiteral("LOGIN_REQUIRED"),
                    QStringLiteral("Login dialog '%1' is active; refusing business input action '%2' before login")
                        .arg(session.loginDialogTitle, stepSpec.action),
                    0, 0, 0));
                return st;
            }
        }
    }

    // 5. Case-level capability check (F1: runtime capability inability is BLOCKED, never SKIP)
    QStringList missingCaps;
    for (const QString &cap : spec.requiresCaps) {
        if (!session.availableCaps.contains(cap) && !missingCaps.contains(cap)) {
            missingCaps.append(cap);
        }
    }
    if (!missingCaps.isEmpty()) {
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, CaseStatus::Blocked, QStringLiteral("CAPABILITY_MISSING"),
            QStringLiteral("Missing required capabilities: %1").arg(missingCaps.join(QStringLiteral(", "))),
            0, 0, 0));
        return CaseStatus::Blocked;
    }

    // 6. Pre-step action registry, implementation, and capability check BEFORE side effects (G1.1 / F1)
    for (const StepSpec &st : spec.steps) {
        const ActionSpec *as = session.actionRegistry().find(st.action);
        if (!as) {
            StepResult sr;
            sr.stepId = st.id;
            sr.action = st.action;
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("UNREGISTERED_ACTION");
            sr.expected = QStringLiteral("Action registered in ActionRegistry");
            sr.observed = QStringLiteral("Step %1 uses unregistered action '%2'").arg(st.id, st.action);
            recorder.recordStepResult(stage, spec.caseId, sr, spec.required);
            recorder.recordCaseResult(buildBaseCaseResult(spec, CaseStatus::Blocked, sr.reasonCode, sr.observed, 0, 0, 0));
            return CaseStatus::Blocked;
        }
        if (!as->implemented || !m_stepExecutor.hasHandler(st.action)) {
            StepResult sr;
            sr.stepId = st.id;
            sr.action = st.action;
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("ACTION_NOT_IMPLEMENTED");
            sr.expected = QStringLiteral("Implemented action handler");
            sr.observed = QStringLiteral("Step %1 action '%2' is registered but not implemented in current backend")
                              .arg(st.id, st.action);
            recorder.recordStepResult(stage, spec.caseId, sr, spec.required);
            recorder.recordCaseResult(buildBaseCaseResult(spec, CaseStatus::Blocked, sr.reasonCode, sr.observed, 0, 0, 0));
            return CaseStatus::Blocked;
        }
        QStringList reqCaps = as->requiredCapabilities;
        const LifecycleType lc = session.result().plan.lifecycle;
        const bool isLifecycleAction = (as->name == QLatin1String("wait_business_ready")
                                        || as->name == QLatin1String("assert_window_ready")
                                        || as->name == QLatin1String("request_graceful_exit"));
        if (isLifecycleAction && (lc == LifecycleType::Service || lc == LifecycleType::Cli)) {
            reqCaps = QStringList{QStringLiteral("process_monitor")};
        } else if (lc == LifecycleType::Tray && as->name == QLatin1String("request_graceful_exit")) {
            reqCaps = QStringList{QStringLiteral("process_monitor")};
        }
        QStringList stepMissing;
        for (const QString &cap : reqCaps) {
            if (!session.availableCaps.contains(cap)) stepMissing.append(cap);
        }
        if (!stepMissing.isEmpty()) {
            StepResult sr;
            sr.stepId = st.id;
            sr.action = st.action;
            sr.outcome = StepOutcome::Blocked;
            sr.reasonCode = QStringLiteral("CAPABILITY_MISSING");
            sr.expected = QStringLiteral("Required capabilities present");
            sr.observed = QStringLiteral("Step %1 (%2) missing capabilities: %3")
                              .arg(st.id, st.action, stepMissing.join(QStringLiteral(", ")));
            recorder.recordStepResult(stage, spec.caseId, sr, spec.required);
            recorder.recordCaseResult(buildBaseCaseResult(spec, CaseStatus::Blocked, sr.reasonCode, sr.observed, 0, 0, 0));
            return CaseStatus::Blocked;
        }
    }

    // 7. Execute frozen steps with a fresh per-case StepExecutionContext (zero cross-case leakage!)
    QElapsedTimer caseTimer;
    caseTimer.start();

    StepExecutionContext ctx;
    ctx.caseId = spec.caseId;
    ctx.requiredCase = spec.required;
    ctx.currentCase = &spec;

    int assertionsPassed = 0;
    int assertionsFailed = 0;
    bool stepCancelled = false;
    bool stepBlocked = false;
    bool stepFailed = false;
    bool anyDispatched = false;
    QString failStepId, failRc, failExpected, failObserved, failMsg;
    QString lastSuccessObserved;

    bool sawDestructiveStepInCase = false;
    for (const StepSpec &st : spec.steps) {
        // Track last executed action for A1/F2 session-loss root-cause attribution.
        // Never allow a trailing post-action health assertion in the SAME case to overwrite a just-executed
        // session-destructive action (e.g. s1=Alt+F4 followed by s2=assert_window_responsive)!
        const bool isDestructive = FailureAttributor::isSessionDestructiveAction(st.action, st.params);
        if (isDestructive || !sawDestructiveStepInCase || !isLivenessOnlyAssertion(st.action)) {
            session.lastExecutedCaseId = spec.caseId;
            session.lastExecutedStepId = st.id;
            session.lastExecutedAction = st.action;
            session.lastExecutedStepParams = st.params;
            session.lastActionMonoMs = session.elapsedMs();
            if (isDestructive) {
                sawDestructiveStepInCase = true;
            }
        }

        const StepResult sr = m_stepExecutor.execute(st, ctx, session, recorder);
        recorder.recordStepResult(stage, spec.caseId, sr, spec.required);

        if (sr.dispatchStatus == DispatchStatus::Dispatched) {
            anyDispatched = true;
        }
        if (sr.isAssertion && sr.assertionExecuted) {
            if (sr.outcome == StepOutcome::Pass) {
                assertionsPassed += 1;
                if (!isLivenessOnlyAssertion(sr.action)) {
                    if (sr.action == QLatin1String("assert_visible")
                        && st.params.value(QLatin1String("reference_image")).toString().trimmed().isEmpty()) {
                        // Plain assert_visible without reference_image is health-only non-blankness check
                    } else {
                        ctx.hadNonLivenessAssertion = true;
                        ctx.hadBusinessAssertionVerified = true;
                    }
                }
            } else if (sr.outcome == StepOutcome::Fail) {
                assertionsFailed += 1;
            }
        }
        if (sr.outcome == StepOutcome::Pass && ctx.hadObservableBusinessEffect) {
            ctx.hadBusinessAssertionVerified = true;
        }

        if (sr.outcome == StepOutcome::Pass) {
            if (!sr.observed.isEmpty()) {
                lastSuccessObserved = sr.observed;
            }
            continue;
        }

        if (sr.outcome == StepOutcome::Cancelled) {
            stepCancelled = true;
            failStepId = sr.stepId;
            failRc = QStringLiteral("CANCELLED");
            failMsg = sr.observed;
            break;
        }
        if (sr.outcome == StepOutcome::Blocked || sr.outcome == StepOutcome::Skip) {
            stepBlocked = true;
            failStepId = sr.stepId;
            failRc = sr.reasonCode.isEmpty() ? QStringLiteral("STEP_BLOCKED") : sr.reasonCode;
            failMsg = QStringLiteral("Step %1 (%2) blocked: %3").arg(sr.stepId, sr.action, sr.observed);
            break;
        }

        // StepOutcome::Fail
        stepFailed = true;
        failStepId = sr.stepId;
        failRc = sr.reasonCode.isEmpty() ? QStringLiteral("ASSERTION_FAILED") : sr.reasonCode;
        failExpected = sr.expected;
        failObserved = sr.observed;
        failMsg = QStringLiteral("Step %1 (%2) failed: %3").arg(sr.stepId, sr.action, sr.observed);
        break;
    }

    const qint64 durMs = caseTimer.elapsed();
    if (stepCancelled) {
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, CaseStatus::Skip, QStringLiteral("CANCELLED"),
            failMsg.isEmpty() ? QStringLiteral("Cancelled during step execution") : failMsg,
            durMs, assertionsPassed, assertionsFailed, ctx.caseEvidence));
        return CaseStatus::Skip;
    }

    if (stepBlocked) {
        // Item #3: Check whether a Wine crash dialog (winedbg) caused this step block; if so, promote to APP_CRASH!
        if (session.display() && session.display()->isRunning()) {
            const QList<ProcessSnapshot> curProcs = session.options().disableProcessTelemetry
                ? QList<ProcessSnapshot>{}
                : session.telemetry().scanTaskProcesses();
            WineCrashObservation crash = StateKeeper::detectWineCrash(
                session.display()->listWindows(), curProcs,
                session.sandbox().paths().wineLogPath, session.wineLogRelaunchOffset);
            if (crash.detected) {
                crash.backtraceText = StateKeeper::waitForCompleteWineBacktrace(
                    session.sandbox().paths().wineLogPath,
                    crash.backtraceText,
                    crash.hasWineDbgProcess || crash.hasWineDbgWindow,
                    8000,
                    session.options().cancelFlag,
                    session.wineLogRelaunchOffset);
                stepBlocked = false;
                stepFailed = true;
                failRc = QStringLiteral("APP_CRASH");
                failExpected = QStringLiteral("Application remains stable without crashing");
                failObserved = crash.summary;
                failMsg = QStringLiteral("Step %1 (%2) crashed: %3").arg(failStepId, spec.caseId, crash.summary);
                session.result().appCrashed = true;
                if (!crash.backtraceText.isEmpty()) {
                    ctx.crashBacktrace = crash.backtraceText;
                    const QString btRel = recorder.saveCrashBacktrace(
                        QStringLiteral("%1_%2_crash").arg(spec.caseId, failStepId), crash.backtraceText);
                    if (!btRel.isEmpty()) appendUniqueEvidence(&ctx.caseEvidence, {btRel});
                }
            }
        }
    }

    if (stepBlocked) {
        // F8: Automatically capture root fullscreen + windows.json + processes.json on first non-PASS per case
        appendUniqueEvidence(&ctx.caseEvidence,
                             recorder.captureFailureEvidenceTrio(QStringLiteral("%1_%2_blocked").arg(spec.caseId, failStepId)));
        // F1: Runtime step block is ALWAYS CaseStatus::Blocked (or ENV_BLOCKED if attributed to ENV/PACKAGE)
        const AttributionDecision attrDec = FailureAttributor::classifyFailure(failRc, failMsg);
        const CaseStatus blkStatus = (attrDec.attribution == FailureAttribution::Env
                                      || attrDec.attribution == FailureAttribution::Package)
            ? CaseStatus::EnvBlocked
            : CaseStatus::Blocked;
        CaseResult cr = buildBaseCaseResult(
            spec, blkStatus, failRc, failMsg, durMs, assertionsPassed, assertionsFailed, ctx.caseEvidence);
        cr.dispatchStatus = anyDispatched ? DispatchStatus::Dispatched : DispatchStatus::DispatchFailed;
        cr.verificationStatus = VerificationStatus::NotApplicable;
        cr.locatorUsed = ctx.lastLocatorUsed;
        cr.locatorConfidence = ctx.lastLocatorConfidence;
        if (blkStatus == CaseStatus::EnvBlocked && spec.required) {
            session.result().fatalEnvBlocked = true;
            session.result().fatalEnvReason = failMsg;
        }
        recorder.recordCaseResult(cr);
        return blkStatus;
    }

    if (stepFailed) {
        // Item #3: If winedbg crash dialog or Wine backtrace is present, classify as APP_CRASH (NEVER DOCUMENT_SAVE_FAILED!)
        if (failRc != QLatin1String("APP_CRASH") && session.display() && session.display()->isRunning()) {
            const QList<ProcessSnapshot> curProcs = session.options().disableProcessTelemetry
                ? QList<ProcessSnapshot>{}
                : session.telemetry().scanTaskProcesses();
            WineCrashObservation crash = StateKeeper::detectWineCrash(
                session.display()->listWindows(), curProcs,
                session.sandbox().paths().wineLogPath, session.wineLogRelaunchOffset);
            if (crash.detected) {
                crash.backtraceText = StateKeeper::waitForCompleteWineBacktrace(
                    session.sandbox().paths().wineLogPath,
                    crash.backtraceText,
                    crash.hasWineDbgProcess || crash.hasWineDbgWindow,
                    8000,
                    session.options().cancelFlag,
                    session.wineLogRelaunchOffset);
                failRc = QStringLiteral("APP_CRASH");
                session.result().appCrashed = true;
                if (!crash.summary.isEmpty()) {
                    failObserved = crash.summary + QStringLiteral(" (original: ") + failObserved + QLatin1Char(')');
                    failMsg = QStringLiteral("Step %1 crashed: %2").arg(failStepId, crash.summary);
                }
                if (!crash.backtraceText.isEmpty() && ctx.crashBacktrace.isEmpty()) {
                    ctx.crashBacktrace = crash.backtraceText;
                    const QString btRel = recorder.saveCrashBacktrace(
                        QStringLiteral("%1_%2_crash").arg(spec.caseId, failStepId), crash.backtraceText);
                    if (!btRel.isEmpty()) appendUniqueEvidence(&ctx.caseEvidence, {btRel});
                }
            }
        }
        if (failRc == QLatin1String("APP_CRASH")) {
            session.result().appCrashed = true;
        }

        // F8: Automatically capture failure evidence trio on FAIL/ENV_BLOCKED
        appendUniqueEvidence(&ctx.caseEvidence,
                             recorder.captureFailureEvidenceTrio(QStringLiteral("%1_%2_failed").arg(spec.caseId, failStepId)));

        const AttributionDecision attrDec = FailureAttributor::classifyFailure(failRc, failMsg);
        // F9 / Item #9: Environment or ExeHarbor packaging failures (e.g. WINE_REPARSE_XATTR_MISSING -> PACKAGE)
        // MUST record ENV_BLOCKED and non-APP defect ONLY — NEVER an APP P0 application defect!
        if (attrDec.attribution == FailureAttribution::Env || attrDec.attribution == FailureAttribution::Package) {
            CaseResult cr = buildBaseCaseResult(
                spec, CaseStatus::EnvBlocked, failRc, failMsg, durMs, assertionsPassed, assertionsFailed, ctx.caseEvidence);
            cr.dispatchStatus = anyDispatched ? DispatchStatus::Dispatched : DispatchStatus::DispatchFailed;
            cr.verificationStatus = VerificationStatus::NotApplicable;
            cr.attribution = attrDec.attribution;
            cr.locatorUsed = ctx.lastLocatorUsed;
            cr.locatorConfidence = ctx.lastLocatorConfidence;
            recorder.recordCaseResult(cr);
            recorder.recordDefect(spec.severity, spec.caseId, failStepId, failMsg, failExpected, failObserved,
                                  ctx.caseEvidence, attrDec.attribution, failRc);
            if (attrDec.attribution == FailureAttribution::Package && !attrDec.fixSuggestion.isEmpty()) {
                session.result().packageDefectAdvice = attrDec.fixSuggestion;
            }
            if (spec.required || spec.caseId == QLatin1String("BASE-01") || spec.caseId == QLatin1String("BASE-02")) {
                session.result().fatalEnvBlocked = true;
                session.result().fatalEnvReason = failMsg;
            }
            return CaseStatus::EnvBlocked;
        }

        if (!isBaselineCaseId(spec.caseId)) {
            session.functionalExecuted += 1;
            session.functionalFailed += 1;
        }
        CaseResult cr = buildBaseCaseResult(
            spec, CaseStatus::Fail, failRc, failMsg, durMs, assertionsPassed, assertionsFailed, ctx.caseEvidence);
        cr.dispatchStatus = anyDispatched ? DispatchStatus::Dispatched : DispatchStatus::DispatchFailed;
        cr.verificationStatus = VerificationStatus::Contradicted;
        cr.locatorUsed = ctx.lastLocatorUsed;
        cr.locatorConfidence = ctx.lastLocatorConfidence;
        recorder.recordCaseResult(cr);
        const FailureAttribution defAttr = (cr.attribution != FailureAttribution::None)
            ? cr.attribution
            : FailureAttribution::App;
        recorder.recordDefect(spec.severity, spec.caseId, failStepId, failMsg, failExpected, failObserved,
                              ctx.caseEvidence, defAttr, failRc, ctx.crashBacktrace);
        return CaseStatus::Fail;
    }

    // Item #2 (F6): Visual-baseline render case (TC-OFF-004 or AI render case) MUST NOT pass without visual baseline!
    if ((spec.caseId == QLatin1String("TC-OFF-004")
         || (spec.category == CategoryId::Render && spec.source == CaseSource::AiPlanned))
        && !ctx.hadVisualBaselineAssertion) {
        CaseResult cr = buildBaseCaseResult(
            spec, CaseStatus::Blocked, QStringLiteral("REFERENCE_IMAGE_MISSING"),
            QStringLiteral("Render verification case requires a sample document and visual baseline comparison (non-blank alone is insufficient)"),
            durMs, assertionsPassed, assertionsFailed, ctx.caseEvidence);
        cr.dispatchStatus = anyDispatched ? DispatchStatus::Dispatched : DispatchStatus::NotRun;
        cr.verificationStatus = VerificationStatus::NotApplicable;
        cr.attribution = FailureAttribution::TestDesign;
        recorder.recordCaseResult(cr);
        return CaseStatus::Blocked;
    }

    // Item #1: Ban "no-action PASS" & health-only PASS on functional cases (replaces 50ms heuristic)!
    // Functional cases MUST have BOTH >=1 DISPATCHED interaction AND >=1 VERIFIED business assertion!
    CaseResult probeCr;
    probeCr.caseId = spec.caseId;
    probeCr.category = spec.category;
    probeCr.source = spec.source;
    const bool needsBiz = ResultAggregator::requiresBusinessActionAndAssertion(probeCr, &spec);
    const bool dispatchedAny = (ctx.hadInteractiveAction || anyDispatched);
    const bool verifiedBiz = (ctx.hadBusinessAssertionVerified || ctx.hadObservableBusinessEffect || ctx.hadNonLivenessAssertion);

    if (needsBiz && (!dispatchedAny || !verifiedBiz)) {
        const QString rc = !dispatchedAny ? QStringLiteral("NO_ACTION_DISPATCHED") : QStringLiteral("NO_BUSINESS_ASSERTION");
        const QString msg = !dispatchedAny
            ? QStringLiteral("Functional case executed zero interactive actions (health-only check cannot PASS)")
            : QStringLiteral("Interactive action(s) dispatched with health check only and no verified business assertion");
        CaseResult cr = buildBaseCaseResult(
            spec, CaseStatus::DispatchedUnverified, rc, msg,
            durMs, assertionsPassed, assertionsFailed, ctx.caseEvidence);
        cr.dispatchStatus = dispatchedAny ? DispatchStatus::Dispatched : DispatchStatus::NotRun;
        cr.verificationStatus = VerificationStatus::Unverified;
        cr.businessAssertionVerified = false;
        cr.attribution = FailureAttribution::TestDesign;
        cr.locatorUsed = ctx.lastLocatorUsed;
        cr.locatorConfidence = ctx.lastLocatorConfidence;
        recorder.recordCaseResult(cr);
        return CaseStatus::DispatchedUnverified;
    }

    if (assertionsPassed <= 0 && !verifiedBiz) {
        if (dispatchedAny) {
            CaseResult cr = buildBaseCaseResult(
                spec, CaseStatus::DispatchedUnverified, QStringLiteral("NO_VERIFIED_ASSERTION"),
                QStringLiteral("Action(s) dispatched without any executed business assertion"),
                durMs, 0, 0, ctx.caseEvidence);
            cr.dispatchStatus = DispatchStatus::Dispatched;
            cr.verificationStatus = VerificationStatus::Unverified;
            cr.businessAssertionVerified = false;
            cr.attribution = FailureAttribution::TestDesign;
            recorder.recordCaseResult(cr);
            return CaseStatus::DispatchedUnverified;
        }
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, CaseStatus::Blocked, QStringLiteral("NO_VERIFIED_ASSERTION"),
            QStringLiteral("No registered assertion was executed"), durMs, 0, 0, ctx.caseEvidence));
        return CaseStatus::Blocked;
    }

    if (!isBaselineCaseId(spec.caseId)) {
        session.functionalExecuted += 1;
    }
    const int effAssertionsPassed = std::max(assertionsPassed, verifiedBiz ? 1 : 0);
    const QString passDetail = lastSuccessObserved.isEmpty()
        ? QStringLiteral("All %1 assertion(s) passed").arg(effAssertionsPassed)
        : QStringLiteral("%1 (%2 assertion(s) passed)").arg(lastSuccessObserved).arg(effAssertionsPassed);
    CaseResult passCr = buildBaseCaseResult(
        spec, CaseStatus::Pass, {}, passDetail, durMs, effAssertionsPassed, assertionsFailed, ctx.caseEvidence);
    passCr.dispatchStatus = dispatchedAny
        ? DispatchStatus::Dispatched
        : DispatchStatus::NotRun;
    passCr.verificationStatus = VerificationStatus::Verified;
    passCr.businessAssertionVerified = verifiedBiz;
    passCr.locatorUsed = ctx.lastLocatorUsed;
    passCr.locatorConfidence = ctx.lastLocatorConfidence;
    (void)ResultAggregator::applySemanticPassGuard(&passCr, &spec, false);
    recorder.recordCaseResult(passCr);
    return passCr.status;
}

} // namespace wv
