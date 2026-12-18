#pragma once

#include "report/result_aggregator.h"

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>
#include <QStringList>

namespace wv {

struct WineCallRecord {
    QString caseId;
    QString stepId;
    QString processRole = QStringLiteral("business"); // "business" | "wine_infra" | "unknown"
    QString threadId;
    qint64 relativeTimeMs = -1;
    QString module;            // lowercase DLL module without .dll, e.g. "user32", "kernel32"
    QString api;               // function name, e.g. "TrackPopupMenuEx", "CreateFileW"
    QString normalizedOutcome; // "ok" | "error" | "null_or_zero" | "unknown_no_ret" | "normal_run_trace_disabled"
    int callCount = 0;
    QString observationMethod; // "wine_relay_bounded" | "not_collected"
    QString evidenceStatus;    // "observed" | "candidate" | "not_collected" | "unobserved"

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, WineCallRecord *out);
};

struct RelayParseStats {
    qint64 totalLogBytes = 0;
    qint64 bytesScanned = 0;
    bool logTruncated = false;
    qint64 maxObservedRelMs = -1;
    int pairedCallRetCount = 0;
    int unpairedCallCount = 0;
    bool monotonicClockAligned = false;

    QJsonObject toJson() const;
};

struct WineTestLink {
    QString testId;
    QString wineModule;
    QStringList wineSourcePaths;    // e.g. ["dlls/user32/menu.c"]
    QString wineNativeTestFile;     // upstream path, e.g. "dlls/user32/tests/menu.c"
    QString localNativeTestFile;    // local runnable Wine-format C test, e.g. "tests/wine_native/user32_menu_focus_test.c"
    QString testFunction;           // e.g. "test_menu_focus_return"
    QStringList observedApis;       // ONLY confirmed observed APIs (never fabricated!)
    QStringList candidateApis;      // Unattributed candidate APIs separated from confirmed links
    QStringList linkedRequirementIds;
    QString linkedAppId;
    QString linkedEntryId;
    QStringList linkedCaseIds;      // ONLY cases backed by trigger-matched observed calls (NEVER fallback-filled!)
    QStringList linkedStepIds;
    QJsonArray matchedCallLinks;    // Concrete (process_role, thread_id, module, api, case_id, step_id) evidence tuples (R7)
    QString reproConditions;
    QStringList applicableArchs;    // e.g. ["i386", "amd64"]
    QString windowsBaselineStatus = QStringLiteral("unverified_on_native_windows");
    QString candidateWineResult = QStringLiteral("not_run");
    QString defectClassification = QStringLiteral("observation_only");
    bool requiresRealAppRetest = true;
    bool hasCandidateNativeTest = false;
    bool minimalReproExtracted = false; // Only true when specifically extracted & verified for a reproduced defect

    QJsonObject toJson() const;
    static bool fromJson(const QJsonObject &obj, WineTestLink *out);
};

struct RegressionSelectionResult {
    QStringList changedFiles;
    QStringList affectedWineModules;
    QStringList uncoveredModules;
    QStringList candidateOnlyModules;
    QStringList unmappedFiles;
    QStringList wineCTests;
    QJsonArray affectedAppCases;
    QJsonArray selectedApprovedBaselines; // Resolved directly from approved_baseline.json pointers (R6)
    QJsonArray historicalModuleFailures;
    QStringList stressRecipesToReplay;
    bool escalationRequired = false;
    QStringList escalationReasons;

    QJsonObject toJson() const;
};

class WineCallIndex {
public:
    // Strictly enforces defect attribution rule:
    // NEVER returns "confirmed_wine_compat_bug" unless windowsBaselineStatus == "pass" AND candidateWineResult == "fail"!
    static QString classifyDefect(const QString &windowsBaselineStatus,
                                  const QString &candidateWineResult);

    // Maps a Wine source path (e.g. "dlls/user32/menu.c", "server/window.c") to a canonical module name.
    static QString wineSourcePathToModule(const QString &path, bool *isSharedCoreOut = nullptr);

    // Parses genuine Wine +relay,+timestamp logs using per-thread Call/Ret stack pairing and
    // CLOCK_MONOTONIC step window alignment, scrubs any sensitive text, and reports exact scan/truncation stats.
    // When traceEnabled == false, NEVER fabricates API calls (writes explicit not_collected metadata).
    static bool parseWineRelayLog(const QString &wineLogPath,
                                  const QString &eventsJsonlPath,
                                  bool traceEnabled,
                                  const QStringList &allowedModules,
                                  QList<WineCallRecord> *recordsOut,
                                  QByteArray *jsonlBytesOut,
                                  QString *errorOut = nullptr,
                                  RelayParseStats *statsOut = nullptr);

    // Builds replay_bundle/wine_tests.json strictly from actually observed Wine API calls.
    // Candidate calls are NEVER promoted to confirmed links, and missing matches NEVER backfill all cases.
    static QJsonObject buildWineTestsDocument(const RunResult &run,
                                              const QList<WineCallRecord> &observedRecords,
                                              const QHash<QString, QString> &windowsBaselineByTestId = QHash<QString, QString>(),
                                              const QHash<QString, QString> &candidateWineByTestId = QHash<QString, QString>(),
                                              const RelayParseStats *parseStats = nullptr);

    static bool collectChangedFilesFromGit(const QString &wineRepoDir,
                                           const QString &gitDiffSpec,
                                           QStringList *changedFilesOut,
                                           QString *errorOut);

    // Change-driven fast regression selector (R6):
    // Evaluates coverage PER MODULE so mixed changes NEVER mask uncovered/candidate-only modules,
    // and resolves approved stress recipes strictly from current approved_baseline.json pointers.
    static bool selectRegressionForChangedFiles(const QString &regressionRoot,
                                                const QStringList &changedFiles,
                                                RegressionSelectionResult *out,
                                                QString *errorOut = nullptr);
};

} // namespace wv
