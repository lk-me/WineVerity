#include "engine/run_recorder.h"

#include "report/report_writer.h"

#include <QDateTime>
#include <QFile>
#include <QJsonDocument>

namespace wv {

namespace {

QString extractWineErrorExcerpt(const QString &logPath, bool *foundCrashOut) {
    if (foundCrashOut) *foundCrashOut = false;
    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    const QString text = QString::fromUtf8(f.read(512 * 1024));
    QStringList kept;
    for (const QString &line : text.split('\n')) {
        const QString low = line.toLower();
        if (low.contains(QLatin1String("page fault"))
            || low.contains(QLatin1String("unhandled exception"))
            || low.contains(QLatin1String("access violation"))
            || low.contains(QLatin1String("segmentation fault"))) {
            if (foundCrashOut) *foundCrashOut = true;
            kept.append(line);
        } else if (low.contains(QLatin1String("err:")) || low.contains(QLatin1String("import_dll"))) {
            if (kept.size() < 200) kept.append(line);
        }
    }
    return kept.join('\n');
}

} // namespace

RunRecorder::RunRecorder(RunSession &session)
    : m_session(session) {}

bool RunRecorder::ensureReportTree(QString *errorOut) {
    if (errorOut) errorOut->clear();
    QString treeErr;
    if (!ReportWriter::ensureReportTree(m_session.outcome().reportDir,
                                        &treeErr,
                                        m_session.options().reportStorage)) {
        recordIoFailure(m_session.outcome().reportDir, treeErr);
        m_session.outcome().publishError = treeErr;
        if (errorOut) *errorOut = treeErr;
        return false;
    }
    m_session.reportTreeReady = true;
    return true;
}

void RunRecorder::recordIoFailure(const QString &filePath, const QString &err) {
    m_ioWriteFailed = true;
    m_session.result().missingRequiredEvidence = true;
    const QString msg = QStringLiteral("%1: %2").arg(filePath, err);
    if (!m_ioWriteErrors.contains(msg)) {
        m_ioWriteErrors.append(msg);
        recordWarning(QStringLiteral("Report/evidence I/O failure (%1)").arg(msg));
    }
}

void RunRecorder::recordWarning(const QString &warning) {
    if (warning.isEmpty()) return;
    if (!m_session.result().warnings.contains(warning)) {
        m_session.result().warnings.append(warning);
    }
}

void RunRecorder::recordEvent(const QString &stage,
                              const QString &caseId,
                              const QString &stepId,
                              const QString &status,
                              const QString &reasonCode,
                              const QString &detail,
                              const QString &evidence) {
    QJsonObject ev{
        {"seq", ++m_eventSeq},
        {"ts", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"stage", stage},
        {"case_id", caseId},
        {"step_id", stepId},
        {"status", status},
        {"reason_code", reasonCode},
        {"detail", detail},
    };
    if (!evidence.isEmpty()) {
        ev.insert(QStringLiteral("evidence"), evidence);
    }
    if (m_session.reportTreeReady) {
        QString evErr;
        if (!ReportWriter::appendEvent(m_session.outcome().reportDir,
                                       ev,
                                       &evErr,
                                       m_session.options().reportStorage)) {
            recordIoFailure(m_session.outcome().reportDir + QStringLiteral("/events.jsonl"), evErr);
        }
    }
    if (m_session.options().callbacks.onStage) {
        m_session.options().callbacks.onStage(stage, detail.isEmpty() ? status : detail);
    }
}

void RunRecorder::recordStepResult(const QString &stage,
                                   const QString &caseId,
                                   const StepResult &sr,
                                   bool requiredCase) {
    QString statusStr = toString(sr.outcome);
    if (sr.outcome == StepOutcome::Blocked && !requiredCase) {
        statusStr = QStringLiteral("SKIP");
    }
    QJsonObject ev{
        {"seq", ++m_eventSeq},
        {"ts", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"stage", stage},
        {"case_id", caseId},
        {"step_id", sr.stepId},
        {"action", sr.action},
        {"duration_ms", sr.durationMs},
        {"status", statusStr},
        {"reason_code", sr.reasonCode},
        {"expected", sr.expected},
        {"observed", sr.observed},
        {"detail", sr.observed.isEmpty() ? statusStr : sr.observed},
    };
    if (!sr.evidencePaths.isEmpty()) {
        ev.insert(QStringLiteral("evidence"), sr.evidencePaths.first());
    }
    for (auto it = sr.extra.constBegin(); it != sr.extra.constEnd(); ++it) {
        ev.insert(it.key(), it.value());
    }
    if (m_session.reportTreeReady) {
        QString evErr;
        if (!ReportWriter::appendEvent(m_session.outcome().reportDir,
                                       ev,
                                       &evErr,
                                       m_session.options().reportStorage)) {
            recordIoFailure(m_session.outcome().reportDir + QStringLiteral("/events.jsonl"), evErr);
        }
    }
    if (m_session.options().callbacks.onStage) {
        m_session.options().callbacks.onStage(
            stage,
            QStringLiteral("%1/%2 %3: %4").arg(caseId, sr.stepId, sr.action, sr.observed));
    }
}

QString RunRecorder::saveScreenshot(const QString &name, const QImage &img) {
    if (img.isNull() || !m_session.reportTreeReady) return {};
    const QString rel = QStringLiteral("assets/screenshots/%1.png").arg(name);
    const QString abs = m_session.outcome().reportDir + QLatin1Char('/') + rel;
    if (!img.save(abs, "PNG")) {
        recordIoFailure(abs, QStringLiteral("Failed to write PNG screenshot"));
        return {};
    }
    return rel;
}

void RunRecorder::emitFrame(const QImage &frame, const HudEvent &hud) {
    if (m_session.options().callbacks.onFrame && !frame.isNull()) {
        m_session.options().callbacks.onFrame(frame, hud);
    }
}

void RunRecorder::recordCaseResult(const CaseResult &inputCr) {
    // Each case_id produces one final case result and one callback notification
    if (m_statusById.contains(inputCr.caseId)) {
        return;
    }

    CaseResult cr = inputCr;
    // Hard invariant (G1.4): PASS is strictly forbidden without >=1 actually executed passing assertion
    if (cr.status == CaseStatus::Pass && (cr.assertionsPassed <= 0 || cr.assertionsFailed > 0)) {
        if (cr.assertionsFailed > 0) {
            cr.status = CaseStatus::Fail;
            if (cr.reasonCode.isEmpty()) cr.reasonCode = QStringLiteral("ASSERTION_FAILED");
        } else {
            cr.status = cr.required ? CaseStatus::Blocked : CaseStatus::Skip;
            cr.reasonCode = QStringLiteral("NO_VERIFIED_ASSERTION");
            cr.detail = QStringLiteral("Case finished without any executed assertion (refused PASS)");
        }
    }

    m_statusById.insert(cr.caseId, cr.status);
    m_session.result().cases.append(cr);
    if (m_session.options().callbacks.onCaseUpdated) {
        m_session.options().callbacks.onCaseUpdated(cr);
    }
    recordEvent(QStringLiteral("execute"),
                cr.caseId,
                {},
                toString(cr.status),
                cr.reasonCode,
                cr.detail,
                cr.evidencePaths.isEmpty() ? QString() : cr.evidencePaths.first());
}

void RunRecorder::recordDefect(Severity sev,
                               const QString &caseId,
                               const QString &stepId,
                               const QString &impact,
                               const QString &expected,
                               const QString &observed,
                               const QStringList &evidence) {
    DefectRecord d;
    d.defectId = QStringLiteral("DEF-%1").arg(++m_defectSeq, 3, 10, QLatin1Char('0'));
    d.defectSeverity = sev;
    d.caseIds = QStringList{caseId};
    d.stepId = stepId;
    d.impact = impact;
    d.severityReason = QStringLiteral("Derived from confirmed %1 failure").arg(caseId);
    d.expected = expected;
    d.observed = observed;
    d.evidencePaths = evidence;
    m_session.result().defects.append(d);
}

void RunRecorder::archiveEvidenceBeforeCleanup() {
    if (!m_session.reportTreeReady) return;

    QString csvErr;
    const QString csvPath = m_session.outcome().reportDir + QStringLiteral("/assets/telemetry.csv");
    if (m_session.telemetry().writeCsv(csvPath, &csvErr)) {
        m_session.result().evidenceIndex.insert(QStringLiteral("telemetry_csv"),
                                                QStringLiteral("assets/telemetry.csv"));
    } else if (!m_session.options().disableProcessTelemetry) {
        recordIoFailure(csvPath, csvErr);
    }

    bool wineCrashLog = false;
    const QString excerpt = extractWineErrorExcerpt(m_session.sandbox().paths().wineLogPath, &wineCrashLog);
    if (!excerpt.isEmpty()) {
        const QString excerptPath = m_session.outcome().reportDir + QStringLiteral("/assets/wine_error_excerpt.log");
        IReportStorage &st = m_session.options().reportStorage
            ? *m_session.options().reportStorage
            : ReportWriter::defaultStorage();
        QString writeErr;
        if (st.writeAtomic(excerptPath, excerpt.toUtf8(), &writeErr)) {
            m_session.result().evidenceIndex.insert(QStringLiteral("wine_error_excerpt"),
                                                    QStringLiteral("assets/wine_error_excerpt.log"));
        } else {
            recordIoFailure(excerptPath, writeErr);
        }
    }
}

} // namespace wv
