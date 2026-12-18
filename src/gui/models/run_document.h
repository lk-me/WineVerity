#pragma once

#include "engine/test_runner.h"

#include <QDateTime>
#include <QList>
#include <QString>
#include <QStringList>

namespace wv {

struct RecentRunEntry {
    QString runId;
    QString appName;
    QString reportDir;
    QString verdictText;
    QString actualExecutionText;
    bool isLegacy = false;
    QDateTime modifiedAt;
};

// Unified GUI data model shared by both live TestRunner executions and historical
// report directory inspection (Review-7 Batch 3 / U9).
class RunDocument {
public:
    bool hasDocument = false;
    bool isHistorical = false;
    QString sourceDir;
    RunOutcome outcome;
    QString markdownReport;
    QString htmlReport;
    QStringList recentEventLines;

    void clear();

    // Populates the document from an in-memory live TestRunner outcome.
    void loadFromLiveOutcome(const RunOutcome &liveOutcome);

    // Loads a persisted report directory (Schema 0.3 or read-only Legacy 0.2 via RunResultLoader).
    bool loadFromReportDir(const QString &reportDir, QString *errorOut = nullptr);

    // Finds a case result by ID for the detail inspection pane (U8).
    const CaseResult *findCaseById(const QString &caseId) const;

    // Lists recent report directories under reportsBaseDir sorted newest-first (U9).
    static QList<RecentRunEntry> listRecentReports(const QString &reportsBaseDir, int maxCount = 25);

    // Default user reports directory (~/.local/share/WineVerity/reports).
    static QString defaultReportsDir();
};

} // namespace wv
