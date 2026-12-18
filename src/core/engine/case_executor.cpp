#include "engine/case_executor.h"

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

    // 2. Check cancellation BEFORE starting case (R4)
    if (session.isCancelled()) {
        session.result().runStatus = RunStatus::Cancelled;
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, CaseStatus::Skip, QStringLiteral("CANCELLED"),
            QStringLiteral("Skipped due to user cancellation"), 0, 0, 0));
        return CaseStatus::Skip;
    }

    // 3. Check upstream dependencies
    for (const QString &dep : spec.dependsOn) {
        const CaseStatus depSt = recorder.caseStatuses().value(dep, CaseStatus::Blocked);
        if (depSt != CaseStatus::Pass) {
            recorder.recordCaseResult(buildBaseCaseResult(
                spec, CaseStatus::Blocked, QStringLiteral("UPSTREAM_FAILED"),
                QStringLiteral("Blocked because dependency '%1' did not pass").arg(dep), 0, 0, 0));
            return CaseStatus::Blocked;
        }
    }

    // 4. Login gate & strict positive runtime preconditions (R2 / F5)
    const bool loginGateActive = session.loginGateDetected
        && !session.satisfiedPreconditions.contains(QStringLiteral("LOGIN_COMPLETED"));

    if (spec.requiresCaps.contains(QStringLiteral("login_session"))
        && session.options().loginStrategy == QLatin1String("skip")) {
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
        const CaseStatus st = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
        const bool isLoginRelatedPre = (pre == QLatin1String("LOGIN_COMPLETED")
                                        || pre == QLatin1String("OFFLINE_OR_LOGGED_IN")
                                        || pre == QLatin1String("STANDARD_FILE_MENU")
                                        || pre == QLatin1String("NEW_DOC_OPENED"));
        if (pre == QLatin1String("LOGIN_COMPLETED") || (loginGateActive && isLoginRelatedPre)) {
            recorder.recordCaseResult(buildBaseCaseResult(
                spec, st, QStringLiteral("LOGIN_REQUIRED"),
                QStringLiteral("Login dialog '%1' is active; precondition '%2' not satisfied under login_strategy=%3")
                    .arg(session.loginDialogTitle, pre, session.options().loginStrategy),
                0, 0, 0));
            return st;
        }
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, st, QStringLiteral("PRECONDITION_NOT_MET"),
            QStringLiteral("Required runtime precondition '%1' is not satisfied").arg(pre),
            0, 0, 0));
        return st;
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

    // 5. Case-level capability check
    QStringList missingCaps;
    for (const QString &cap : spec.requiresCaps) {
        if (!session.availableCaps.contains(cap) && !missingCaps.contains(cap)) {
            missingCaps.append(cap);
        }
    }
    if (!missingCaps.isEmpty()) {
        const CaseStatus st = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, st, QStringLiteral("CAPABILITY_MISSING"),
            QStringLiteral("Missing required capabilities: %1").arg(missingCaps.join(QStringLiteral(", "))),
            0, 0, 0));
        return st;
    }

    // 6. Pre-step action registry, implementation, and capability check BEFORE side effects (G1.1)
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
            const CaseStatus cst = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
            recorder.recordCaseResult(buildBaseCaseResult(spec, cst, sr.reasonCode, sr.observed, 0, 0, 0));
            return cst;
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
            const CaseStatus cst = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
            recorder.recordCaseResult(buildBaseCaseResult(spec, cst, sr.reasonCode, sr.observed, 0, 0, 0));
            return cst;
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
            const CaseStatus cst = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
            recorder.recordCaseResult(buildBaseCaseResult(spec, cst, sr.reasonCode, sr.observed, 0, 0, 0));
            return cst;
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
    QString failStepId, failRc, failExpected, failObserved, failMsg;
    QString lastSuccessObserved;

    for (const StepSpec &st : spec.steps) {
        const StepResult sr = m_stepExecutor.execute(st, ctx, session, recorder);
        recorder.recordStepResult(stage, spec.caseId, sr, spec.required);

        if (sr.isAssertion && sr.assertionExecuted) {
            if (sr.outcome == StepOutcome::Pass) {
                assertionsPassed += 1;
            } else if (sr.outcome == StepOutcome::Fail) {
                assertionsFailed += 1;
            }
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
        const CaseStatus cst = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, cst, failRc, failMsg, durMs, assertionsPassed, assertionsFailed, ctx.caseEvidence));
        return cst;
    }

    if (stepFailed) {
        if (!isBaselineCaseId(spec.caseId)) {
            session.functionalExecuted += 1;
            session.functionalFailed += 1;
        }
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, CaseStatus::Fail, failRc, failMsg, durMs, assertionsPassed, assertionsFailed, ctx.caseEvidence));
        recorder.recordDefect(spec.severity, spec.caseId, failStepId, failMsg, failExpected, failObserved, ctx.caseEvidence);
        return CaseStatus::Fail;
    }

    if (assertionsPassed <= 0) {
        const CaseStatus cst = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
        recorder.recordCaseResult(buildBaseCaseResult(
            spec, cst, QStringLiteral("NO_VERIFIED_ASSERTION"),
            QStringLiteral("No registered assertion was executed"), durMs, 0, 0, ctx.caseEvidence));
        return cst;
    }

    if (!isBaselineCaseId(spec.caseId)) {
        session.functionalExecuted += 1;
    }
    const QString passDetail = lastSuccessObserved.isEmpty()
        ? QStringLiteral("All %1 assertion(s) passed").arg(assertionsPassed)
        : QStringLiteral("%1 (%2 assertion(s) passed)").arg(lastSuccessObserved).arg(assertionsPassed);
    recorder.recordCaseResult(buildBaseCaseResult(
        spec, CaseStatus::Pass, {}, passDetail, durMs, assertionsPassed, assertionsFailed, ctx.caseEvidence));
    return CaseStatus::Pass;
}

} // namespace wv
