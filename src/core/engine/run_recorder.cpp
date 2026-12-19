#include "engine/run_recorder.h"

#include "ai/privacy_guard.h"
#include "engine/state_keeper.h"
#include "report/report_writer.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <time.h>

namespace wv {

namespace {

qint64 recorderMonotonicMs() {
    struct timespec ts{};
#ifdef CLOCK_MONOTONIC_RAW
    if (::clock_gettime(CLOCK_MONOTONIC_RAW, &ts) == 0) {
#else
    if (::clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
#endif
        return static_cast<qint64>(ts.tv_sec) * 1000LL + static_cast<qint64>(ts.tv_nsec / 1000000LL);
    }
    return -1;
}

QString extractWineErrorExcerpt(const QString &logPath, bool includeFallbackTail, bool *foundCrashOut) {
    if (foundCrashOut) *foundCrashOut = false;
    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    if (f.size() > 512 * 1024) {
        f.seek(f.size() - 512 * 1024);
    }
    const QString text = QString::fromUtf8(f.readAll());
    QStringList kept;
    QStringList nonEmptyAll;
    for (const QString &rawLine : text.split('\n')) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty()) continue;
        if (nonEmptyAll.size() >= 120) nonEmptyAll.removeFirst();
        nonEmptyAll.append(line);

        const QString low = line.toLower();
        if (low.contains(QLatin1String("page fault"))
            || low.contains(QLatin1String("unhandled exception"))
            || low.contains(QLatin1String("access violation"))
            || low.contains(QLatin1String("segmentation fault"))
            || low.contains(QLatin1String("assertion failed"))) {
            if (foundCrashOut) *foundCrashOut = true;
            if (kept.size() < 200) kept.append(line);
        } else if (low.contains(QLatin1String("err:"))
                   || low.contains(QLatin1String("import_dll"))
                   || low.contains(QLatin1String("loader_init"))
                   || low.contains(QLatin1String("resolve_reparse_point"))
                   || low.contains(QLatin1String("status c0000"))
                   || low.contains(QLatin1String("bwrap:"))
                   || low.contains(QLatin1String("cannot execute"))
                   || low.contains(QLatin1String("permission denied"))
                   || low.contains(QLatin1String("no such file"))
                   || low.contains(QLatin1String("error:"))
                   || low.contains(QLatin1String("fatal:"))) {
            if (kept.size() < 200) kept.append(line);
        }
    }
    if (kept.isEmpty() && includeFallbackTail && !nonEmptyAll.isEmpty()) {
        kept = nonEmptyAll.mid(std::max(0, nonEmptyAll.size() - 60));
    }
    return PrivacyGuard::redactText(kept.join(QLatin1Char('\n')));
}

QString extractLogTailRedacted(const QString &logPath, int maxLines, int maxBytes) {
    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    if (f.size() > 128 * 1024) {
        f.seek(f.size() - 128 * 1024);
    }
    const QString text = QString::fromUtf8(f.readAll());
    QStringList lines;
    for (const QString &raw : text.split('\n')) {
        const QString t = raw.trimmed();
        if (!t.isEmpty()) lines.append(t);
    }
    if (lines.isEmpty()) return {};
    if (lines.size() > maxLines) {
        lines = lines.mid(lines.size() - maxLines);
    }
    QString out = PrivacyGuard::redactText(lines.join(QLatin1Char('\n')));
    if (out.size() > maxBytes) {
        out = out.right(maxBytes);
    }
    return out;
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
        {"mono_ms", recorderMonotonicMs()},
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
    Q_UNUSED(requiredCase);
    // F1: Runtime inability to complete is ALWAYS recorded as BLOCKED (never rewritten to SKIP).
    const QString statusStr = toString(sr.outcome);
    QJsonObject ev{
        {"seq", ++m_eventSeq},
        {"ts", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
        {"mono_ms", sr.endMonoMs >= 0 ? sr.endMonoMs : recorderMonotonicMs()},
        {"start_mono_ms", sr.startMonoMs},
        {"end_mono_ms", sr.endMonoMs},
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
    if (!sr.locatorUsed.isEmpty()) {
        ev.insert(QStringLiteral("locator_used"), sr.locatorUsed);
        ev.insert(QStringLiteral("locator_confidence"), sr.locatorConfidence);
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

QImage RunRecorder::captureRootEvidenceFrame(quint64 fallbackWindowId) const {
    if (!m_session.display() || !m_session.display()->isRunning()) {
        return {};
    }
    const QImage root = m_session.display()->captureScreen();
    if (!root.isNull()) {
        return root;
    }
    if (fallbackWindowId != 0) {
        return m_session.display()->captureWindow(fallbackWindowId);
    }
    return {};
}

QString RunRecorder::saveCrashBacktrace(const QString &tag, const QString &backtraceText) {
    if (backtraceText.trimmed().isEmpty() || !m_session.reportTreeReady) return {};
    QString safeTag = tag;
    for (QChar &ch : safeTag) {
        if (!ch.isLetterOrNumber() && ch != QLatin1Char('_') && ch != QLatin1Char('-')) {
            ch = QLatin1Char('_');
        }
    }
    if (safeTag.isEmpty()) safeTag = QStringLiteral("crash");
    const QString rel = QStringLiteral("assets/%1_backtrace.log").arg(safeTag);
    const QString abs = m_session.outcome().reportDir + QLatin1Char('/') + rel;
    IReportStorage &st = m_session.options().reportStorage
        ? *m_session.options().reportStorage
        : ReportWriter::defaultStorage();
    QString err;
    if (!st.writeAtomic(abs, backtraceText.toUtf8(), &err)) {
        recordIoFailure(abs, err);
        return {};
    }
    m_session.result().evidenceIndex.insert(QStringLiteral("wine_crash_backtrace"), rel);
    return rel;
}

QStringList RunRecorder::captureFailureEvidenceTrio(const QString &tag, const QString &dedupKey) {
    if (!m_session.reportTreeReady) return {};
    if (!dedupKey.isEmpty() && m_failureTrioByDedupKey.contains(dedupKey)) {
        return m_failureTrioByDedupKey.value(dedupKey);
    }

    QString safeTag = tag;
    for (QChar &ch : safeTag) {
        if (!ch.isLetterOrNumber() && ch != QLatin1Char('_') && ch != QLatin1Char('-')) {
            ch = QLatin1Char('_');
        }
    }
    if (safeTag.isEmpty()) safeTag = QStringLiteral("failure");

    QStringList paths;
    const QString diagDir = m_session.outcome().reportDir + QStringLiteral("/assets/diagnostics");
    QDir().mkpath(diagDir);

    // 1. Root fullscreen screenshot
    if (m_session.display() && m_session.display()->isRunning()) {
        const QImage rootImg = m_session.display()->captureScreen();
        if (!rootImg.isNull()) {
            const QString pngRel = saveScreenshot(safeTag + QStringLiteral("_root"), rootImg);
            if (!pngRel.isEmpty()) paths.append(pngRel);
        }
    }

    // 2. Window list JSON snapshot
    {
        QJsonArray winArr;
        quint64 activeId = 0;
        if (m_session.display() && m_session.display()->isRunning()) {
            activeId = m_session.display()->activeWindow();
            for (const WindowInfo &w : m_session.display()->listWindows()) {
                winArr.append(QJsonObject{
                    {"window_id", QStringLiteral("0x%1").arg(w.windowId, 0, 16)},
                    {"pid", w.pid},
                    {"title", w.title},
                    {"wm_class", w.wmClass},
                    {"x", w.geometry.x()},
                    {"y", w.geometry.y()},
                    {"width", w.geometry.width()},
                    {"height", w.geometry.height()},
                    {"supports_ping", w.supportsPing},
                    {"supports_delete", w.supportsDelete},
                });
            }
        }
        const QJsonObject winDoc{
            {"captured_at", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"active_window_id", QStringLiteral("0x%1").arg(activeId, 0, 16)},
            {"bound_main_window_id", QStringLiteral("0x%1").arg(m_session.mainWindow.windowId, 0, 16)},
            {"windows", winArr},
        };
        const QString rel = QStringLiteral("assets/diagnostics/%1_windows.json").arg(safeTag);
        QFile wf(m_session.outcome().reportDir + QLatin1Char('/') + rel);
        if (wf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            wf.write(QJsonDocument(winDoc).toJson(QJsonDocument::Indented));
            wf.close();
            paths.append(rel);
        }
    }

    // 3. Task process list JSON snapshot
    {
        QJsonArray procArr;
        if (!m_session.options().disableProcessTelemetry) {
            for (const auto &p : m_session.telemetry().scanTaskProcesses()) {
                procArr.append(QJsonObject{
                    {"pid", p.pid},
                    {"ppid", p.ppid},
                    {"comm", p.comm},
                    {"state", QString(QChar(p.state))},
                    {"role", (p.role == ProcessRole::Business)
                                 ? QStringLiteral("business")
                                 : (p.role == ProcessRole::WineInfra ? QStringLiteral("wine_infra") : QStringLiteral("other"))},
                });
            }
        }
        const QJsonObject procDoc{
            {"captured_at", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs)},
            {"telemetry_disabled", m_session.options().disableProcessTelemetry},
            {"processes", procArr},
        };
        const QString rel = QStringLiteral("assets/diagnostics/%1_processes.json").arg(safeTag);
        QFile pf(m_session.outcome().reportDir + QLatin1Char('/') + rel);
        if (pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            pf.write(QJsonDocument(procDoc).toJson(QJsonDocument::Indented));
            pf.close();
            paths.append(rel);
        }
    }

    if (!dedupKey.isEmpty()) {
        m_failureTrioByDedupKey.insert(dedupKey, paths);
    }
    return paths;
}

void RunRecorder::emitFrame(const QImage &frame, const HudEvent &hud) {
    if (m_session.options().callbacks.onFrame && !frame.isNull()) {
        m_session.options().callbacks.onFrame(frame, hud);
    }
}

void RunRecorder::recordCaseResult(const CaseResult &inputCr) {
    CaseResult cr = inputCr;
    // Detect duplicate case_id conflicts instead of silently dropping failures (F2)
    if (m_statusById.contains(cr.caseId)) {
        const CaseStatus existing = m_statusById.value(cr.caseId);
        // Truly identical idempotent re-record of an already finalized same-status case -> skip duplicate
        if (existing == cr.status && cr.status != CaseStatus::Fail) {
            return;
        }
        const QString conflictMsg = QStringLiteral("Duplicate case_id conflict for '%1' (existing=%2, incoming=%3, reason=%4)")
                                        .arg(cr.caseId, toString(existing), toString(cr.status), cr.reasonCode);
        recordWarning(conflictMsg);
        recordEvent(QStringLiteral("execute"), cr.caseId, {}, QStringLiteral("ERROR"),
                    QStringLiteral("DUPLICATE_CASE_ID_CONFLICT"), conflictMsg);
        // Never silently discard a conflicting result (especially a FAIL!); disambiguate so verdict reflects it
        cr.caseId = QStringLiteral("%1#conflict-%2").arg(cr.caseId).arg(++m_conflictSeq);
    }

    // Hard invariant (G1.4): PASS is strictly forbidden without >=1 actually executed passing assertion
    if (cr.status == CaseStatus::Pass && (cr.assertionsPassed <= 0 || cr.assertionsFailed > 0)) {
        if (cr.assertionsFailed > 0) {
            cr.status = CaseStatus::Fail;
            if (cr.reasonCode.isEmpty()) cr.reasonCode = QStringLiteral("ASSERTION_FAILED");
        } else {
            cr.status = CaseStatus::Blocked;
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
                               const QStringList &evidence,
                               FailureAttribution attribution,
                               const QString &reasonCode,
                               const QString &backtrace) {
    DefectRecord d;
    d.defectId = QStringLiteral("DEF-%1").arg(++m_defectSeq, 3, 10, QLatin1Char('0'));
    d.defectSeverity = sev;
    d.attribution = attribution;
    d.reasonCode = reasonCode;
    d.caseIds = QStringList{caseId};
    d.stepId = stepId;
    d.impact = impact;
    d.severityReason = QStringLiteral("Derived from confirmed %1 failure").arg(caseId);
    d.expected = expected;
    d.observed = observed;
    d.backtrace = backtrace;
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

    bool hasFailureOrNotReady = !m_session.mainWindowReady || !m_session.result().defects.isEmpty();
    if (!hasFailureOrNotReady) {
        for (const auto &cr : m_session.result().cases) {
            if (cr.status == CaseStatus::Fail || cr.status == CaseStatus::Blocked) {
                hasFailureOrNotReady = true;
                break;
            }
        }
    }

    bool wineCrashLog = false;
    const QString excerpt = extractWineErrorExcerpt(
        m_session.sandbox().paths().wineLogPath, hasFailureOrNotReady, &wineCrashLog);
    if (!excerpt.isEmpty()) {
        // Embed bounded redacted excerpt directly into RunResult so report.md / report.html / PDF show it inline
        QStringList excerptLines = excerpt.split(QLatin1Char('\n'));
        if (excerptLines.size() > 80) {
            excerptLines = excerptLines.mid(excerptLines.size() - 80);
        }
        QString inlineExcerpt = excerptLines.join(QLatin1Char('\n'));
        if (inlineExcerpt.size() > 8192) {
            inlineExcerpt = inlineExcerpt.right(8192);
        }
        m_session.result().startupErrorLogExcerpt = inlineExcerpt;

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

    // Item #3: Extract and archive full Wine AeDebug crash backtrace whenever present in wine_stderr.log
    QString fullBt = StateKeeper::extractWineBacktraceFromLog(m_session.sandbox().paths().wineLogPath);
    if (!StateKeeper::hasCompleteWineBacktrace(fullBt) && !m_session.sandbox().paths().logsDir.isEmpty()) {
        const QDir ldir(m_session.sandbox().paths().logsDir);
        const QStringList rotated = ldir.entryList(
            {QStringLiteral("winedbg_backtrace_before_relaunch_*.log")}, QDir::Files, QDir::Name);
        for (int i = rotated.size() - 1; i >= 0; --i) {
            const QString cand = StateKeeper::extractWineBacktraceFromLog(ldir.filePath(rotated.at(i)));
            if (StateKeeper::hasCompleteWineBacktrace(cand)) {
                fullBt = cand;
                break;
            }
        }
    }
    if (!fullBt.isEmpty()) {
        const QString btRel = saveCrashBacktrace(QStringLiteral("wine_crash"), fullBt);
        for (DefectRecord &d : m_session.result().defects) {
            if (d.attribution == FailureAttribution::App && d.backtrace.isEmpty()
                && (d.reasonCode == QLatin1String("APP_CRASH")
                    || d.reasonCode == QLatin1String("APP_UNEXPECTED_CRASH")
                    || d.reasonCode == QLatin1String("DOCUMENT_SAVE_FAILED"))) {
                d.backtrace = fullBt;
                if (!btRel.isEmpty() && !d.evidencePaths.contains(btRel)) {
                    d.evidencePaths.append(btRel);
                }
            }
        }
    }

    if (hasFailureOrNotReady) {
        const QString stdoutLog = m_session.sandbox().paths().logsDir + QStringLiteral("/app_stdout.log");
        const QString stdoutExcerpt = extractLogTailRedacted(stdoutLog, 40, 4096);
        if (!stdoutExcerpt.isEmpty()) {
            m_session.result().appStdoutExcerpt = stdoutExcerpt;
        }
    }
}

} // namespace wv
