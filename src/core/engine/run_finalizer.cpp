#include "engine/run_finalizer.h"

#include "report/report_writer.h"
#include "report/result_aggregator.h"

#include <QDateTime>
#include <QFile>

namespace wv {

RunFinalizer::RunFinalizer(RunSession &session, RunRecorder &recorder)
    : m_session(session), m_recorder(recorder) {}

RunOutcome RunFinalizer::finish(bool attemptPublish) {
    // Idempotent guard: repeated calls MUST return finalized outcome without duplicate publish/cleanup/events
    if (m_session.finalized) {
        return m_session.outcome();
    }
    m_session.finalized = true;

    RunOutcome &outcome = m_session.outcome();
    RunResult &res = outcome.result;

    // 1. Archive evidence (telemetry CSV, wine error excerpt) BEFORE forced sandbox reclamation
    if (m_session.sandbox().hasAllocatedResources() && m_session.reportTreeReady) {
        m_recorder.archiveEvidenceBeforeCleanup();
    }

    // 2. Reclaim all task-owned resources (even on partial initialization failures)
    const bool hadSandboxResources = m_session.sandbox().hasAllocatedResources();
    (void)m_session.reclaimResources();
    if (m_session.reportTreeReady && hadSandboxResources) {
        m_recorder.recordEvent(QStringLiteral("cleanup"), {}, {},
                               toString(res.cleanupStatus), {}, res.cleanupDetail);
    }

    // 3. Finalize timestamps and reconcile cases against the frozen plan (G2 / R3)
    if (m_session.isCancelled() && res.runStatus == RunStatus::Completed) {
        res.runStatus = RunStatus::Cancelled;
    }
    res.finishedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs);
    res.durationMs = m_session.elapsedMs();
    ResultAggregator::reconcileWithFrozenPlan(&res);

    // 4. If required event/evidence write already failed, mark ERROR & refuse partial publish (G3)
    if (m_recorder.hasIoWriteFailure()) {
        res.runStatus = RunStatus::Error;
        res.missingRequiredEvidence = true;
        outcome.published = false;
        if (outcome.publishError.isEmpty()) {
            outcome.publishError = m_recorder.ioFailureSummary();
        }
        IReportStorage &st = m_session.options().reportStorage
            ? *m_session.options().reportStorage
            : ReportWriter::defaultStorage();
        (void)st.removeFile(outcome.reportDir + QStringLiteral("/.published"));
        (void)st.removeFile(outcome.reportDir + QStringLiteral("/result.json"));
        res.summary = ResultAggregator::aggregate(res);
        return outcome;
    }

    // 5. Compute summary, run optional IP-6 read-only fault diagnosis on FAIL, and publish at most once
    res.summary = ResultAggregator::aggregate(res);

    if (res.summary.verdict == Verdict::Fail
        && m_session.options().aiEnabled
        && m_session.aiGateway()
        && !m_session.isCancelled()) {
        QString wineLogExcerpt;
        QFile lf(outcome.reportDir + QStringLiteral("/assets/wine_error_excerpt.log"));
        if (lf.open(QIODevice::ReadOnly)) {
            wineLogExcerpt = QString::fromUtf8(lf.read(8192));
        }
        const AiDiagnosticReport diag = m_session.aiGateway()->diagnoseFailures(
            res.toJson(), wineLogExcerpt, m_session.options().cancelFlag);
        res.aiDiagnostics = diag.toJson();
        if (m_session.reportTreeReady) {
            m_recorder.recordEvent(QStringLiteral("ai_diagnose"), {}, {},
                                   diag.ok ? QStringLiteral("PASS") : QStringLiteral("SKIP"),
                                   diag.reasonCode, diag.summary);
        }
    }

    if (attemptPublish && m_session.reportTreeReady) {
        m_publishAttempts += 1;
        outcome.published = ReportWriter::publish(outcome.reportDir,
                                                  res,
                                                  &outcome.publishError,
                                                  m_session.options().reportStorage);
    } else {
        outcome.published = false;
    }

    if (!outcome.published) {
        res.runStatus = RunStatus::Error;
        res.missingRequiredEvidence = true;
        if (!outcome.publishError.isEmpty()) {
            m_recorder.recordWarning(QStringLiteral("Report publish error: ") + outcome.publishError);
        }
        // Recompute final verdict after publish failure: keep confirmed app FAIL, otherwise INCOMPLETE.
        // Framework publish failure must NEVER append an app DefectRecord.
        res.summary = ResultAggregator::aggregate(res);
    }

    return outcome;
}

} // namespace wv
