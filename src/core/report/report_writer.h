#pragma once

#include "report/result_aggregator.h"

namespace wv {

struct ReplayCheckResult {
    bool ok = false;
    QString reasonCode;
    QString message;
    QString recordedSourceSha256;
    QString actualSourceSha256;
};

// Injectable storage abstraction for ReportWriter so unit tests can deterministically
// simulate directory creation, events.jsonl append, and final-file publish failures (G3).
class IReportStorage {
public:
    virtual ~IReportStorage() = default;

    virtual bool ensureDir(const QString &dirPath, QString *errorOut) = 0;
    virtual bool appendBytes(const QString &filePath, const QByteArray &bytes, QString *errorOut) = 0;
    virtual bool writeAtomic(const QString &filePath, const QByteArray &bytes, QString *errorOut) = 0;
    virtual bool renameFile(const QString &srcPath, const QString &dstPath, QString *errorOut) = 0;
    virtual bool verifyNonEmptyFile(const QString &filePath, QString *errorOut) = 0;
    virtual bool removeFile(const QString &filePath) = 0;
    virtual bool removeDirRecursive(const QString &dirPath) = 0;
};

class ReportWriter {
public:
    static IReportStorage &defaultStorage();

    static QString generateRunId(const QString &slugHint);

    static bool ensureReportTree(const QString &reportDir,
                                 QString *errorOut,
                                 IReportStorage *storage = nullptr);

    static bool appendEvent(const QString &reportDir,
                            const QJsonObject &eventObj,
                            QString *errorOut,
                            IReportStorage *storage = nullptr);

    // Stages complete report on the same filesystem, verifies every artifact, atomically publishes
    // replay_bundle/*, report.md, result.json, and writes completion marker .published last.
    // On any failure, cleans up staged/partial final artifacts so no stale PASS result.json remains.
    static bool publish(const QString &reportDir,
                        const RunResult &run,
                        QString *errorOut,
                        IReportStorage *storage = nullptr);

    static QString renderMarkdown(const RunResult &run);

    // Converts any Markdown document (including GFM tables, lists, code fences, blockquotes)
    // into a standalone Apple-styled HTML5 report suitable for browsers and PDF printing.
    static QString markdownToHtml(const QString &markdown, const QString &title = {});

    static QString renderHtml(const RunResult &run);

    static bool exportHtml(const QString &markdown,
                           const QString &destHtmlPath,
                           const QString &title = {},
                           QString *errorOut = nullptr);

    // Converts any Markdown string into a paginated A4 PDF using Qt5::Gui QPdfWriter + QTextDocument
    // (requires a QGuiApplication, including QT_QPA_PLATFORM=offscreen).
    static bool markdownToPdf(const QString &markdown,
                              const QString &destPdfPath,
                              const QString &title = {},
                              QString *errorOut = nullptr);

    static bool exportPdf(const RunResult &run,
                          const QString &destPdfPath,
                          QString *errorOut = nullptr);

    // Validates that archived report and replay bundle remain readable after cleanup,
    // and checks payload source availability & SHA-256 consistency (A08).
    static ReplayCheckResult verifyArchivedReplay(const QString &reportDir,
                                                  const QString &overrideSourcePath = {});
};

} // namespace wv
