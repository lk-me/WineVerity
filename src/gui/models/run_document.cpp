#include "models/run_document.h"

#include "report/report_writer.h"
#include "report/run_result_loader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QStandardPaths>

#include <algorithm>

namespace wv {

void RunDocument::clear() {
    hasDocument = false;
    isHistorical = false;
    sourceDir.clear();
    outcome = RunOutcome{};
    markdownReport.clear();
    htmlReport.clear();
    recentEventLines.clear();
}

void RunDocument::loadFromLiveOutcome(const RunOutcome &liveOutcome) {
    clear();
    hasDocument = true;
    isHistorical = false;
    outcome = liveOutcome;
    sourceDir = liveOutcome.reportDir;
    markdownReport = ReportWriter::renderMarkdown(outcome.result);
    htmlReport = ReportWriter::renderHtml(outcome.result);
}

bool RunDocument::loadFromReportDir(const QString &reportDir, QString *errorOut) {
    if (errorOut) errorOut->clear();
    if (reportDir.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Report directory path is empty");
        return false;
    }

    const QFileInfo dirFi(reportDir);
    if (!dirFi.exists() || !dirFi.isDir()) {
        if (errorOut) *errorOut = QStringLiteral("Report directory does not exist: %1").arg(reportDir);
        return false;
    }

    RunResult loaded;
    QString err;
    if (!RunResultLoader::loadFromReportDir(dirFi.absoluteFilePath(), &loaded, &err)) {
        if (errorOut) *errorOut = err;
        return false;
    }

    clear();
    hasDocument = true;
    isHistorical = true;
    sourceDir = dirFi.absoluteFilePath();
    outcome.published = true;
    outcome.reportDir = sourceDir;
    outcome.result = loaded;

    // For legacy 0.2 reports (or whenever report.md/html is missing), render fresh Schema 0.3 views
    // so recalculated actual_execution_rate and legacy notice banner are clearly presented without
    // modifying any file on disk.
    const QString mdPath = sourceDir + QStringLiteral("/report.md");
    const QString htmlPath = sourceDir + QStringLiteral("/report.html");
    if (!loaded.isLegacyReport && QFileInfo(mdPath).isFile()) {
        QFile f(mdPath);
        if (f.open(QIODevice::ReadOnly)) {
            markdownReport = QString::fromUtf8(f.readAll());
        }
    }
    if (markdownReport.isEmpty()) {
        markdownReport = ReportWriter::renderMarkdown(loaded);
    }

    if (!loaded.isLegacyReport && QFileInfo(htmlPath).isFile()) {
        QFile f(htmlPath);
        if (f.open(QIODevice::ReadOnly)) {
            htmlReport = QString::fromUtf8(f.readAll());
        }
    }
    if (htmlReport.isEmpty()) {
        htmlReport = ReportWriter::renderHtml(loaded);
    }

    // Load tail of events.jsonl for historical HUD event replay
    const QString evPath = sourceDir + QStringLiteral("/events.jsonl");
    QFile ef(evPath);
    if (ef.open(QIODevice::ReadOnly)) {
        const QByteArray bytes = ef.read(512 * 1024);
        const QList<QByteArray> lines = bytes.split('\n');
        const int startIdx = std::max(0, static_cast<int>(lines.size()) - 300);
        for (int i = startIdx; i < lines.size(); ++i) {
            const QByteArray raw = lines[i].trimmed();
            if (raw.isEmpty()) continue;
            const QJsonObject ev = QJsonDocument::fromJson(raw).object();
            if (ev.isEmpty()) continue;
            const QString stage = ev.value(QLatin1String("stage")).toString();
            const QString cid = ev.value(QLatin1String("case_id")).toString();
            const QString st = ev.value(QLatin1String("status")).toString();
            const QString det = ev.value(QLatin1String("detail")).toString();
            recentEventLines.append(QStringLiteral("[%1] %2 %3 %4")
                                        .arg(stage,
                                             cid.isEmpty() ? QStringLiteral("-") : cid,
                                             st,
                                             det).trimmed());
        }
    }
    return true;
}

const CaseResult *RunDocument::findCaseById(const QString &caseId) const {
    if (!hasDocument || caseId.isEmpty()) return nullptr;
    for (const CaseResult &cr : outcome.result.cases) {
        if (cr.caseId == caseId) return &cr;
    }
    return nullptr;
}

QString RunDocument::defaultReportsDir() {
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation)
           + QStringLiteral("/WineVerity/reports");
}

QList<RecentRunEntry> RunDocument::listRecentReports(const QString &reportsBaseDir, int maxCount) {
    QList<RecentRunEntry> entries;
    const QString base = reportsBaseDir.trimmed().isEmpty() ? defaultReportsDir() : reportsBaseDir.trimmed();
    QDir dir(base);
    if (!dir.exists()) return entries;

    const QFileInfoList subdirs = dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Time);
    for (const QFileInfo &sub : subdirs) {
        if (entries.size() >= maxCount) break;
        const QString resPath = sub.absoluteFilePath() + QStringLiteral("/result.json");
        if (!QFileInfo(resPath).isFile()) continue;

        RunResult rr;
        if (!RunResultLoader::loadFromReportDir(sub.absoluteFilePath(), &rr, nullptr)) {
            continue;
        }
        RecentRunEntry item;
        item.runId = rr.runId.isEmpty() ? sub.fileName() : rr.runId;
        item.appName = rr.appName.isEmpty() ? rr.entryId : rr.appName;
        item.reportDir = sub.absoluteFilePath();
        item.verdictText = toString(rr.summary.verdict);
        item.actualExecutionText = rr.summary.actualExecutionRateText;
        item.isLegacy = rr.isLegacyReport;
        item.modifiedAt = QFileInfo(resPath).lastModified();
        entries.append(item);
    }
    std::sort(entries.begin(), entries.end(), [](const RecentRunEntry &a, const RecentRunEntry &b) {
        return a.modifiedAt > b.modifiedAt;
    });
    return entries;
}

} // namespace wv
