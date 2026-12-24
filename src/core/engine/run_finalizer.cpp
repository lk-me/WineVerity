#include "engine/run_finalizer.h"

#include "report/report_writer.h"
#include "report/result_aggregator.h"
#include "wine_trace/wine_call_index.h"

#include <QDateTime>
#include <QFile>
#include <QHash>
#include <QJsonArray>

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
        // Phase 4: Collect observed Wine API calls BEFORE sandbox wine log is deleted.
        // Normal runs (traceEnabled=false) NEVER fabricate API calls; they record explicit not_collected metadata.
        QList<WineCallRecord> wineCalls;
        QByteArray callsJsonl;
        RelayParseStats relayStats;
        const QString wineLog = m_session.sandbox().paths().wineLogPath;
        const QString eventsLog = outcome.reportDir + QStringLiteral("/events.jsonl");
        if (WineCallIndex::parseWineRelayLog(
                wineLog, eventsLog, res.traceEnabled, res.traceModules, &wineCalls, &callsJsonl, nullptr, &relayStats)) {
            res.wineCallsJsonlBytes = callsJsonl;
            res.wineTestsDocument = WineCallIndex::buildWineTestsDocument(res, wineCalls, {}, {}, &relayStats);
        }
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
    res.stressStepResults = m_session.stressStepResults;
    res.executedDynamicCases = m_session.executedDynamicCases;
    if (res.wineDllOverrides.isEmpty()) {
        res.wineDllOverrides = qEnvironmentVariable("WINEDLLOVERRIDES");
    }
    ResultAggregator::reconcileWithFrozenPlan(&res);

    // R8: Distinguish planned_linked_ids from actually executed_passed_ids after case reconciliation
    if (res.plan.requirementsCoverage.value(QLatin1String("spec_loaded")).toBool()) {
        QHash<QString, CaseStatus> caseStatusById;
        for (const auto &cr : res.cases) {
            caseStatusById.insert(cr.caseId, cr.status);
        }
        QHash<QString, QStringList> reqToPlanCases;
        for (const auto &tc : res.plan.cases) {
            for (const QString &rid : tc.requirementIds) {
                if (!rid.trimmed().isEmpty()) {
                    reqToPlanCases[rid].append(tc.caseId);
                }
            }
        }
        QJsonArray execPassedArr;
        for (const QJsonValue &rv : res.plan.requirementsCoverage.value(QLatin1String("confirmed_covered_ids")).toArray()) {
            const QString rid = rv.toString();
            const QStringList linked = reqToPlanCases.value(rid);
            if (linked.isEmpty()) continue;
            bool allPassed = true;
            int executedCount = 0;
            for (const QString &cid : linked) {
                if (!caseStatusById.contains(cid)) {
                    allPassed = false;
                    break;
                }
                const CaseStatus st = caseStatusById.value(cid);
                if (st == CaseStatus::Pass) {
                    executedCount += 1;
                } else {
                    allPassed = false;
                    break;
                }
            }
            if (allPassed && executedCount > 0) {
                execPassedArr.append(rid);
            }
        }
        res.plan.requirementsCoverage.insert(QStringLiteral("executed_passed_ids"), execPassedArr);
    }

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
        // Build a compact bounded diagnostic payload so large 3,500+ case runs NEVER overflow LLM context limits!
        QJsonArray sampleDefects;
        for (int i = 0; i < res.defects.size() && sampleDefects.size() < 20; ++i) {
            const DefectRecord &d = res.defects[i];
            QJsonArray cids;
            for (int ci = 0; ci < d.caseIds.size() && ci < 5; ++ci) cids.append(d.caseIds[ci]);
            sampleDefects.append(QJsonObject{
                {"defect_id", d.defectId},
                {"severity", toString(d.defectSeverity)},
                {"attribution", toString(d.attribution)},
                {"reason_code", d.reasonCode},
                {"case_ids", cids},
                {"impact", d.impact.left(240)},
                {"observed", d.observed.left(320)},
                {"backtrace", d.backtrace.left(1200)},
            });
        }
        QJsonArray sampleCases;
        QHash<QString, int> blockedPerReason;
        for (const CaseResult &cr : res.cases) {
            if (sampleCases.size() >= 25) break;
            if (cr.status == CaseStatus::Fail) {
                sampleCases.append(QJsonObject{
                    {"case_id", cr.caseId},
                    {"name", cr.name.left(120)},
                    {"status", toString(cr.status)},
                    {"attribution", toString(cr.attribution)},
                    {"reason_code", cr.reasonCode},
                    {"detail", cr.detail.left(260)},
                });
            }
        }
        for (const CaseResult &cr : res.cases) {
            if (sampleCases.size() >= 25) break;
            if (cr.status == CaseStatus::Blocked || cr.status == CaseStatus::DispatchedUnverified) {
                const QString rcKey = cr.reasonCode.isEmpty() ? toString(cr.status) : cr.reasonCode;
                if (blockedPerReason.value(rcKey, 0) >= 3) continue;
                blockedPerReason.insert(rcKey, blockedPerReason.value(rcKey, 0) + 1);
                sampleCases.append(QJsonObject{
                    {"case_id", cr.caseId},
                    {"name", cr.name.left(120)},
                    {"status", toString(cr.status)},
                    {"attribution", toString(cr.attribution)},
                    {"reason_code", cr.reasonCode},
                    {"root_cause_case", cr.rootCauseCase},
                    {"detail", cr.detail.left(260)},
                });
            }
        }
        const QJsonObject compactSummary{
            {"run_id", res.runId},
            {"app_name", res.appName},
            {"app_version", res.appVersion},
            {"intensity", toString(res.intensity)},
            {"verdict", toString(res.summary.verdict)},
            {"run_status", toString(res.runStatus)},
            {"duration_ms", res.durationMs},
            {"run_anomaly", res.runAnomaly},
            {"run_anomaly_reason", res.runAnomalyReason},
            {"host_env", res.hostEnv.toJson()},
            {"capability_report", res.capabilityReport},
            {"summary", res.summary.toJson()},
            {"startup_error_log_excerpt", res.startupErrorLogExcerpt.left(2000)},
            {"total_cases_count", res.cases.size()},
            {"sample_defects", sampleDefects},
            {"sample_non_pass_cases", sampleCases},
        };
        const AiDiagnosticReport diag = m_session.aiGateway()->diagnoseFailures(
            compactSummary, wineLogExcerpt, m_session.options().cancelFlag);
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
