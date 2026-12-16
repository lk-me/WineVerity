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

class ReportWriter {
public:
    static QString generateRunId(const QString &slugHint);

    static bool ensureReportTree(const QString &reportDir, QString *errorOut);

    static bool appendEvent(const QString &reportDir, const QJsonObject &eventObj, QString *errorOut);

    // Writes result.json (atomically), report.md, and replay_bundle/*
    static bool publish(const QString &reportDir, const RunResult &run, QString *errorOut);

    static QString renderMarkdown(const RunResult &run);

    // Validates that archived report and replay bundle remain readable after cleanup,
    // and checks payload source availability & SHA-256 consistency (A08).
    static ReplayCheckResult verifyArchivedReplay(const QString &reportDir,
                                                  const QString &overrideSourcePath = {});
};

} // namespace wv
