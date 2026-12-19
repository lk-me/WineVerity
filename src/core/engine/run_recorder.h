#pragma once

#include "engine/run_session.h"
#include "engine/step_result.h"

#include <QHash>
#include <QImage>
#include <QString>
#include <QStringList>

namespace wv {

// Centralizes event sequencing, screenshot/evidence archiving, case results,
// defects, progress callbacks, and I/O write error tracking for a RunSession.
class RunRecorder {
public:
    explicit RunRecorder(RunSession &session);

    bool ensureReportTree(QString *errorOut = nullptr);

    void recordEvent(const QString &stage,
                     const QString &caseId,
                     const QString &stepId,
                     const QString &status,
                     const QString &reasonCode,
                     const QString &detail,
                     const QString &evidence = {});

    void recordStepResult(const QString &stage,
                          const QString &caseId,
                          const StepResult &sr,
                          bool requiredCase = true);

    QString saveScreenshot(const QString &name, const QImage &img);
    // Item #3: Captures fullscreen root image for step evidence so overlaid dialogs never render as black boxes.
    QImage captureRootEvidenceFrame(quint64 fallbackWindowId = 0) const;
    QString saveCrashBacktrace(const QString &tag, const QString &backtraceText);
    // F8: Captures root fullscreen PNG + windows.json + processes.json (deduplicated per dedupKey)
    QStringList captureFailureEvidenceTrio(const QString &tag, const QString &dedupKey = QString());
    void emitFrame(const QImage &frame, const HudEvent &hud);

    void recordCaseResult(const CaseResult &cr);
    void recordDefect(Severity sev,
                      const QString &caseId,
                      const QString &stepId,
                      const QString &impact,
                      const QString &expected,
                      const QString &observed,
                      const QStringList &evidence = {},
                      FailureAttribution attribution = FailureAttribution::App,
                      const QString &reasonCode = QString(),
                      const QString &backtrace = QString());

    void recordWarning(const QString &warning);
    void recordIoFailure(const QString &filePath, const QString &err);

    void archiveEvidenceBeforeCleanup();

    bool hasIoWriteFailure() const { return m_ioWriteFailed; }
    QString ioFailureSummary() const { return m_ioWriteErrors.join(QStringLiteral("; ")); }
    const QHash<QString, CaseStatus> &caseStatuses() const { return m_statusById; }
    bool hasCaseResult(const QString &caseId) const { return m_statusById.contains(caseId); }

private:
    RunSession &m_session;
    qint64 m_eventSeq = 0;
    int m_defectSeq = 0;
    int m_conflictSeq = 0;
    bool m_ioWriteFailed = false;
    QStringList m_ioWriteErrors;
    QHash<QString, CaseStatus> m_statusById;
    QHash<QString, QStringList> m_failureTrioByDedupKey;
};

} // namespace wv
