#include "wine_trace/wine_call_index.h"

#include "ai/privacy_guard.h"
#include "regression/regression_pack.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QVariant>
#include <QVector>

#include <algorithm>
#include <cmath>

namespace wv {

namespace {

constexpr qint64 kMaxRelayLogReadBytes = 512LL * 1024LL * 1024LL; // 512 MiB bounded streaming cap
constexpr int kMaxAggregatedCallRecords = 4000;
constexpr int kMaxPerThreadCallStack = 512;

QJsonArray toJsonArr(const QStringList &list) {
    QJsonArray a;
    for (const QString &s : list) a.append(s);
    return a;
}

QStringList readStrArr(const QJsonObject &obj, const QString &key) {
    QStringList out;
    const QJsonValue v = obj.value(key);
    if (!v.isArray()) return out;
    for (const QJsonValue &it : v.toArray()) {
        if (it.isString() && !it.toString().trimmed().isEmpty()) {
            out.append(it.toString().trimmed());
        }
    }
    return out;
}

struct StepTimeWindow {
    QString caseId;
    QString stepId;
    bool hasMono = false;
    qint64 startMonoMs = -1;
    qint64 endMonoMs = -1;
    qint64 startRelMs = 0;
    qint64 endRelMs = 0;
};

struct LoadedEventTimeline {
    QList<StepTimeWindow> windows;
    bool hasMonotonicWindows = false;
    qint64 runOriginMonoMs = -1;
};

LoadedEventTimeline loadEventStepWindows(const QString &eventsJsonlPath) {
    LoadedEventTimeline tl;
    if (eventsJsonlPath.isEmpty()) return tl;

    QFile f(eventsJsonlPath);
    if (!f.open(QIODevice::ReadOnly)) return tl;

    qint64 originEpochMs = -1;
    qint64 prevRelMs = 0;
    while (!f.atEnd()) {
        const QByteArray line = f.readLine(65536).trimmed();
        if (line.isEmpty()) continue;
        const QJsonObject obj = QJsonDocument::fromJson(line).object();
        const QString tsIso = obj.value(QLatin1String("ts")).toString();
        qint64 epochMs = -1;
        if (!tsIso.isEmpty()) {
            const QDateTime dt = QDateTime::fromString(tsIso, Qt::ISODateWithMs);
            if (dt.isValid()) {
                epochMs = dt.toMSecsSinceEpoch();
                if (originEpochMs < 0) originEpochMs = epochMs;
            }
        }
        const qint64 relMs = (originEpochMs >= 0 && epochMs >= originEpochMs) ? (epochMs - originEpochMs) : prevRelMs;
        const qint64 evMonoMs = obj.contains(QLatin1String("mono_ms"))
            ? obj.value(QLatin1String("mono_ms")).toVariant().toLongLong()
            : -1;
        if (evMonoMs > 0 && (tl.runOriginMonoMs < 0 || evMonoMs < tl.runOriginMonoMs)) {
            tl.runOriginMonoMs = evMonoMs;
        }

        const QString cid = obj.value(QLatin1String("case_id")).toString();
        const QString sid = obj.value(QLatin1String("step_id")).toString();
        if (!cid.isEmpty() && !sid.isEmpty()) {
            StepTimeWindow w;
            w.caseId = cid;
            w.stepId = sid;
            w.startRelMs = prevRelMs;
            w.endRelMs = std::max(prevRelMs, relMs);
            const qint64 sMono = obj.contains(QLatin1String("start_mono_ms"))
                ? obj.value(QLatin1String("start_mono_ms")).toVariant().toLongLong()
                : -1;
            const qint64 eMono = obj.contains(QLatin1String("end_mono_ms"))
                ? obj.value(QLatin1String("end_mono_ms")).toVariant().toLongLong()
                : -1;
            if (sMono > 0 && eMono >= sMono) {
                w.hasMono = true;
                w.startMonoMs = sMono;
                w.endMonoMs = eMono;
                tl.hasMonotonicWindows = true;
                if (tl.runOriginMonoMs < 0 || sMono < tl.runOriginMonoMs) {
                    tl.runOriginMonoMs = sMono;
                }
            }
            tl.windows.append(w);
        }
        prevRelMs = std::max(prevRelMs, relMs);
    }

    return tl;
}

struct KnownModuleTestCatalogEntry {
    QString wineModule;
    QStringList wineSourcePaths;
    QString wineNativeTestFile;
    QString localNativeTestFile;
    QString testFunction;
    QStringList triggerApiPrefixes;
    QString reproConditions;
};

const QList<KnownModuleTestCatalogEntry> &knownModuleTestCatalog() {
    static const QList<KnownModuleTestCatalogEntry> kCatalog = {
        {
            QStringLiteral("user32"),
            QStringList{QStringLiteral("dlls/user32/menu.c"), QStringLiteral("dlls/user32/focus.c"), QStringLiteral("dlls/user32/message.c")},
            QStringLiteral("dlls/user32/tests/menu.c"),
            QStringLiteral("tests/wine_native/user32_menu_focus_test.c"),
            QStringLiteral("test_menu_focus_return"),
            QStringList{QStringLiteral("menu"), QStringLiteral("focus"), QStringLiteral("popup"),
                        QStringLiteral("sendmessage"), QStringLiteral("dispatchmessage"),
                        QStringLiteral("peekmessage"), QStringLiteral("clipboard"), QStringLiteral("defwindowproc")},
            QStringLiteral("Pure Win32 popup menu open/cancel focus restoration & window message responsiveness (zero app dependency)"),
        },
        {
            QStringLiteral("kernel32"),
            QStringList{QStringLiteral("dlls/kernel32/file.c"), QStringLiteral("dlls/kernelbase/file.c")},
            QStringLiteral("dlls/kernel32/tests/file.c"),
            QStringLiteral("tests/wine_native/kernel32_doc_roundtrip_test.c"),
            QStringLiteral("test_utf8_doc_roundtrip"),
            QStringList{QStringLiteral("createfile"), QStringLiteral("writefile"), QStringLiteral("readfile"),
                        QStringLiteral("flushfile"), QStringLiteral("setfilepointer")},
            QStringLiteral("Pure Win32 UTF-8 Chinese file write/flush/close/reopen/readback & Unicode clipboard roundtrip (zero app dependency)"),
        },
        {
            QStringLiteral("kernelbase"),
            QStringList{QStringLiteral("dlls/kernelbase/file.c"), QStringLiteral("dlls/kernelbase/path.c")},
            QStringLiteral("dlls/kernel32/tests/file.c"),
            QStringLiteral("tests/wine_native/kernel32_doc_roundtrip_test.c"),
            QStringLiteral("test_utf8_doc_roundtrip"),
            QStringList{QStringLiteral("createfile"), QStringLiteral("writefile"), QStringLiteral("readfile"),
                        QStringLiteral("flushfile"), QStringLiteral("setfilepointer")},
            QStringLiteral("Pure Win32 UTF-8 file I/O roundtrip covering kernelbase file paths (zero app dependency)"),
        },
        {
            QStringLiteral("gdi32"),
            QStringList{QStringLiteral("dlls/gdi32/dc.c"), QStringLiteral("dlls/gdi32/bitmap.c")},
            QStringLiteral("dlls/gdi32/tests/bitmap.c"),
            QString(),
            QStringLiteral("test_dib_section"),
            QStringList{QStringLiteral("bitblt"), QStringLiteral("stretchblt"), QStringLiteral("createcompatible"),
                        QStringLiteral("textout"), QStringLiteral("exttextout")},
            QStringLiteral("Upstream Wine GDI32 bitmap/render tests"),
        },
        {
            QStringLiteral("riched20"),
            QStringList{QStringLiteral("dlls/riched20/editor.c")},
            QStringLiteral("dlls/riched20/tests/editor.c"),
            QString(),
            QStringLiteral("test_WM_SETTEXT"),
            QStringList{QStringLiteral("richedit"), QStringLiteral("createtextservices")},
            QStringLiteral("Upstream Wine riched20 editor tests"),
        },
        {
            QStringLiteral("comdlg32"),
            QStringList{QStringLiteral("dlls/comdlg32/filedlg.c")},
            QStringLiteral("dlls/comdlg32/tests/filedlg.c"),
            QString(),
            QStringLiteral("test_GetSaveFileName"),
            QStringList{QStringLiteral("getopenfilename"), QStringLiteral("getsavefilename")},
            QStringLiteral("Upstream Wine comdlg32 save/open dialog tests"),
        },
    };
    return kCatalog;
}

QString normalizeRetvalOutcome(const QString &retHex) {
    const QString clean = retHex.trimmed().toLower();
    if (clean.isEmpty()) return QStringLiteral("unknown_no_ret");
    bool ok = false;
    const quint64 v = clean.toULongLong(&ok, 16);
    if (!ok) return QStringLiteral("unknown_no_ret");
    if (v == 0) return QStringLiteral("null_or_zero");
    if (v == 0xffffffffULL || v == 0xffffffffffffffffULL || v == 0x80004005ULL) {
        return QStringLiteral("error");
    }
    return QStringLiteral("ok");
}

bool readJsonObj(const QString &path, QJsonObject *out) {
    if (out) *out = QJsonObject{};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return false;
    QJsonParseError pe;
    const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !d.isObject()) return false;
    if (out) *out = d.object();
    return true;
}

} // namespace

QJsonObject WineCallRecord::toJson() const {
    return QJsonObject{
        {"case_id", caseId},
        {"step_id", stepId},
        {"process_role", processRole},
        {"thread_id", threadId},
        {"relative_time_ms", relativeTimeMs},
        {"module", module},
        {"api", api},
        {"normalized_outcome", normalizedOutcome},
        {"call_count", callCount},
        {"observation_method", observationMethod},
        {"evidence_status", evidenceStatus},
    };
}

bool WineCallRecord::fromJson(const QJsonObject &obj, WineCallRecord *out) {
    if (out) *out = WineCallRecord{};
    WineCallRecord r;
    r.caseId = obj.value(QLatin1String("case_id")).toString();
    r.stepId = obj.value(QLatin1String("step_id")).toString();
    r.processRole = obj.value(QLatin1String("process_role")).toString(QStringLiteral("business"));
    r.threadId = obj.value(QLatin1String("thread_id")).toString();
    r.relativeTimeMs = obj.value(QLatin1String("relative_time_ms")).toVariant().toLongLong();
    r.module = obj.value(QLatin1String("module")).toString().trimmed().toLower();
    r.api = obj.value(QLatin1String("api")).toString().trimmed();
    r.normalizedOutcome = obj.value(QLatin1String("normalized_outcome")).toString();
    r.callCount = obj.value(QLatin1String("call_count")).toInt(0);
    r.observationMethod = obj.value(QLatin1String("observation_method")).toString();
    r.evidenceStatus = obj.value(QLatin1String("evidence_status")).toString();
    if (out) *out = r;
    return !r.evidenceStatus.isEmpty();
}

QJsonObject RelayParseStats::toJson() const {
    return QJsonObject{
        {"total_log_bytes", totalLogBytes},
        {"bytes_scanned", bytesScanned},
        {"log_truncated", logTruncated},
        {"max_observed_rel_ms", maxObservedRelMs},
        {"paired_call_ret_count", pairedCallRetCount},
        {"unpaired_call_count", unpairedCallCount},
        {"monotonic_clock_aligned", monotonicClockAligned},
    };
}

QJsonObject WineTestLink::toJson() const {
    return QJsonObject{
        {"test_id", testId},
        {"wine_module", wineModule},
        {"wine_source_paths", toJsonArr(wineSourcePaths)},
        {"wine_native_test_file", wineNativeTestFile},
        {"local_native_test_file", localNativeTestFile},
        {"test_function", testFunction},
        {"observed_apis", toJsonArr(observedApis)},
        {"candidate_apis", toJsonArr(candidateApis)},
        {"linked_requirement_ids", toJsonArr(linkedRequirementIds)},
        {"linked_app_id", linkedAppId},
        {"linked_entry_id", linkedEntryId},
        {"linked_case_ids", toJsonArr(linkedCaseIds)},
        {"linked_step_ids", toJsonArr(linkedStepIds)},
        {"matched_call_links", matchedCallLinks},
        {"repro_conditions", reproConditions},
        {"applicable_archs", toJsonArr(applicableArchs)},
        {"windows_baseline_status", windowsBaselineStatus},
        {"candidate_wine_result", candidateWineResult},
        {"defect_classification", WineCallIndex::classifyDefect(windowsBaselineStatus, candidateWineResult)},
        {"requires_real_app_retest", requiresRealAppRetest},
        {"has_candidate_native_test", hasCandidateNativeTest},
        {"minimal_repro_extracted", minimalReproExtracted},
    };
}

bool WineTestLink::fromJson(const QJsonObject &obj, WineTestLink *out) {
    if (out) *out = WineTestLink{};
    WineTestLink t;
    t.testId = obj.value(QLatin1String("test_id")).toString();
    t.wineModule = obj.value(QLatin1String("wine_module")).toString().trimmed().toLower();
    t.wineSourcePaths = readStrArr(obj, QStringLiteral("wine_source_paths"));
    t.wineNativeTestFile = obj.value(QLatin1String("wine_native_test_file")).toString();
    t.localNativeTestFile = obj.value(QLatin1String("local_native_test_file")).toString();
    t.testFunction = obj.value(QLatin1String("test_function")).toString();
    t.observedApis = readStrArr(obj, QStringLiteral("observed_apis"));
    t.candidateApis = readStrArr(obj, QStringLiteral("candidate_apis"));
    t.linkedRequirementIds = readStrArr(obj, QStringLiteral("linked_requirement_ids"));
    t.linkedAppId = obj.value(QLatin1String("linked_app_id")).toString();
    t.linkedEntryId = obj.value(QLatin1String("linked_entry_id")).toString();
    t.linkedCaseIds = readStrArr(obj, QStringLiteral("linked_case_ids"));
    t.linkedStepIds = readStrArr(obj, QStringLiteral("linked_step_ids"));
    t.matchedCallLinks = obj.value(QLatin1String("matched_call_links")).toArray();
    t.reproConditions = obj.value(QLatin1String("repro_conditions")).toString();
    t.applicableArchs = readStrArr(obj, QStringLiteral("applicable_archs"));
    t.windowsBaselineStatus = obj.value(QLatin1String("windows_baseline_status"))
                                  .toString(QStringLiteral("unverified_on_native_windows"));
    t.candidateWineResult = obj.value(QLatin1String("candidate_wine_result"))
                                .toString(QStringLiteral("not_run"));
    t.defectClassification = WineCallIndex::classifyDefect(t.windowsBaselineStatus, t.candidateWineResult);
    t.requiresRealAppRetest = obj.value(QLatin1String("requires_real_app_retest")).toBool(true);
    t.hasCandidateNativeTest = obj.value(QLatin1String("has_candidate_native_test")).toBool(false);
    t.minimalReproExtracted = obj.value(QLatin1String("minimal_repro_extracted")).toBool(false);
    if (out) *out = t;
    return !t.wineModule.isEmpty();
}

QJsonObject RegressionSelectionResult::toJson() const {
    return QJsonObject{
        {"schema_version", QStringLiteral("0.2")},
        {"changed_files", toJsonArr(changedFiles)},
        {"affected_wine_modules", toJsonArr(affectedWineModules)},
        {"uncovered_modules", toJsonArr(uncoveredModules)},
        {"candidate_only_modules", toJsonArr(candidateOnlyModules)},
        {"unmapped_files", toJsonArr(unmappedFiles)},
        {"wine_c_tests", toJsonArr(wineCTests)},
        {"affected_app_cases", affectedAppCases},
        {"selected_approved_baselines", selectedApprovedBaselines},
        {"historical_module_failures", historicalModuleFailures},
        {"stress_recipes_to_replay", toJsonArr(stressRecipesToReplay)},
        {"escalation_required", escalationRequired},
        {"escalation_reasons", toJsonArr(escalationReasons)},
    };
}

QString WineCallIndex::classifyDefect(const QString &windowsBaselineStatus,
                                      const QString &candidateWineResult) {
    const QString win = windowsBaselineStatus.trimmed().toLower();
    const QString wine = candidateWineResult.trimmed().toLower();

    if (win == QLatin1String("pass") && wine == QLatin1String("fail")) {
        return QStringLiteral("confirmed_wine_compat_bug");
    }
    if (win == QLatin1String("fail") && wine == QLatin1String("fail")) {
        return QStringLiteral("matches_windows_behavior");
    }
    if (win == QLatin1String("pass") && wine == QLatin1String("pass")) {
        return QStringLiteral("verified_parity_pass");
    }
    if (wine == QLatin1String("fail")) {
        return QStringLiteral("wine_version_diff_or_unverified");
    }
    return QStringLiteral("observation_only");
}

QString WineCallIndex::wineSourcePathToModule(const QString &path, bool *isSharedCoreOut) {
    if (isSharedCoreOut) *isSharedCoreOut = false;
    const QString norm = path.trimmed().replace(QLatin1Char('\\'), QLatin1Char('/'));
    if (norm.isEmpty()) return {};

    static const QRegularExpression kDllRe(QStringLiteral("(?:^|/)dlls/([A-Za-z0-9_.-]+)/"));
    const QRegularExpressionMatch dm = kDllRe.match(norm);
    if (dm.hasMatch()) {
        QString mod = dm.captured(1).toLower();
        if (mod.endsWith(QLatin1String(".dll"))) mod.chop(4);
        if (mod.endsWith(QLatin1String(".drv"))) mod.chop(4);
        if (mod == QLatin1String("ntdll") || mod == QLatin1String("kernelbase")
            || mod == QLatin1String("win32u") || mod == QLatin1String("winex11")) {
            if (isSharedCoreOut) *isSharedCoreOut = true;
        }
        return mod;
    }

    if (norm.startsWith(QLatin1String("server/")) || norm.contains(QLatin1String("/server/"))) {
        if (isSharedCoreOut) *isSharedCoreOut = true;
        return QStringLiteral("wineserver");
    }
    if (norm.startsWith(QLatin1String("include/")) || norm.contains(QLatin1String("/include/"))) {
        if (isSharedCoreOut) *isSharedCoreOut = true;
        return QStringLiteral("wine_headers");
    }
    if (norm.startsWith(QLatin1String("programs/")) || norm.contains(QLatin1String("/programs/"))) {
        static const QRegularExpression kProgRe(QStringLiteral("(?:^|/)programs/([A-Za-z0-9_.-]+)/"));
        const QRegularExpressionMatch pm = kProgRe.match(norm);
        if (pm.hasMatch()) return pm.captured(1).toLower();
    }
    return {};
}

bool WineCallIndex::parseWineRelayLog(const QString &wineLogPath,
                                      const QString &eventsJsonlPath,
                                      bool traceEnabled,
                                      const QStringList &allowedModules,
                                      QList<WineCallRecord> *recordsOut,
                                      QByteArray *jsonlBytesOut,
                                      QString *errorOut,
                                      RelayParseStats *statsOut) {
    if (recordsOut) recordsOut->clear();
    if (jsonlBytesOut) jsonlBytesOut->clear();
    if (errorOut) errorOut->clear();
    if (statsOut) *statsOut = RelayParseStats{};

    if (!traceEnabled) {
        WineCallRecord meta;
        meta.processRole = QStringLiteral("unknown");
        meta.observationMethod = QStringLiteral("not_collected");
        meta.evidenceStatus = QStringLiteral("not_collected");
        meta.normalizedOutcome = QStringLiteral("normal_run_trace_disabled");
        if (recordsOut) recordsOut->append(meta);
        if (jsonlBytesOut) {
            *jsonlBytesOut = QJsonDocument(meta.toJson()).toJson(QJsonDocument::Compact) + "\n";
        }
        return true;
    }

    QFile lf(wineLogPath);
    if (wineLogPath.isEmpty() || !lf.open(QIODevice::ReadOnly)) {
        WineCallRecord meta;
        meta.processRole = QStringLiteral("unknown");
        meta.observationMethod = QStringLiteral("wine_relay_bounded");
        meta.evidenceStatus = QStringLiteral("unobserved");
        meta.normalizedOutcome = QStringLiteral("wine_log_unavailable");
        if (recordsOut) recordsOut->append(meta);
        if (jsonlBytesOut) {
            *jsonlBytesOut = QJsonDocument(meta.toJson()).toJson(QJsonDocument::Compact) + "\n";
        }
        return true;
    }

    RelayParseStats stats;
    stats.totalLogBytes = QFileInfo(wineLogPath).size();

    QSet<QString> allowSet;
    for (const QString &m : allowedModules) {
        QString clean = m.trimmed().toLower();
        if (clean.endsWith(QLatin1String(".dll"))) clean.chop(4);
        if (!clean.isEmpty()) allowSet.insert(clean);
    }

    const LoadedEventTimeline timeline = loadEventStepWindows(eventsJsonlPath);
    const QList<StepTimeWindow> &stepWindows = timeline.windows;

    static const QRegularExpression kCallRe(
        QStringLiteral("^(?:([0-9]+\\.[0-9]+):)?([0-9a-fA-F]{4,8}):Call\\s+([A-Za-z0-9_.-]+)\\.([A-Za-z0-9_@]+)\\("));
    static const QRegularExpression kRetRe(
        QStringLiteral("^(?:([0-9]+\\.[0-9]+):)?([0-9a-fA-F]{4,8}):Ret\\s+([A-Za-z0-9_.-]+)\\.([A-Za-z0-9_@]+)\\(\\)\\s+retval=([0-9a-fA-F]+)"));

    struct PendingCall {
        QString caseId;
        QString stepId;
        QString processRole;
        QString threadId;
        qint64 relativeTimeMs = -1;
        QString module;
        QString api;
        QString evidenceStatus;
    };

    QHash<QString, QVector<PendingCall>> threadStacks;
    QHash<QString, WineCallRecord> agg;
    QStringList aggOrder;

    auto recordFinalizedCall = [&](const PendingCall &pc, const QString &outcome) {
        const QString key = pc.caseId + QLatin1Char('|') + pc.stepId + QLatin1Char('|')
            + pc.processRole + QLatin1Char('|') + pc.module + QLatin1Char('|')
            + pc.api + QLatin1Char('|') + outcome + QLatin1Char('|') + pc.evidenceStatus;
        if (!agg.contains(key)) {
            if (agg.size() >= kMaxAggregatedCallRecords) {
                // Prioritize business TC-* records over BASE-* / unattributed records if cap reached
                if (pc.caseId.isEmpty() || pc.caseId.startsWith(QLatin1String("BASE-"))) {
                    return;
                }
                // Evict one unattributed candidate entry to make room for real business TC-* record
                QString evictKey;
                for (const QString &candKey : aggOrder) {
                    const WineCallRecord &cr = agg.value(candKey);
                    if (cr.caseId.isEmpty() || cr.evidenceStatus == QLatin1String("candidate")) {
                        evictKey = candKey;
                        break;
                    }
                }
                if (evictKey.isEmpty()) return;
                agg.remove(evictKey);
                aggOrder.removeOne(evictKey);
            }
            WineCallRecord rec;
            rec.caseId = pc.caseId;
            rec.stepId = pc.stepId;
            rec.processRole = pc.processRole;
            rec.threadId = pc.threadId;
            rec.relativeTimeMs = pc.relativeTimeMs;
            rec.module = pc.module;
            rec.api = pc.api;
            rec.normalizedOutcome = outcome;
            rec.callCount = 1;
            rec.observationMethod = QStringLiteral("wine_relay_bounded");
            rec.evidenceStatus = pc.evidenceStatus;
            agg.insert(key, rec);
            aggOrder.append(key);
        } else {
            agg[key].callCount += 1;
        }
    };

    double firstLogTsSec = -1.0;
    bool usingAbsoluteMono = false;

    auto classifyStepForTimestamp = [&](double tsSec,
                                        qint64 *relMsOut,
                                        QString *caseOut,
                                        QString *stepOut,
                                        QString *evStatusOut) {
        caseOut->clear();
        stepOut->clear();
        *relMsOut = -1;
        if (tsSec < 0.0) {
            *evStatusOut = QStringLiteral("candidate");
            return;
        }

        const qint64 logMonoMs = static_cast<qint64>(std::llround(tsSec * 1000.0));
        if (firstLogTsSec < 0.0) {
            firstLogTsSec = tsSec;
            // Detect whether Wine +timestamp matches CLOCK_MONOTONIC range of recorded events (R7)
            if (timeline.hasMonotonicWindows && timeline.runOriginMonoMs > 0
                && std::llabs(logMonoMs - timeline.runOriginMonoMs) < 3600000LL) {
                usingAbsoluteMono = true;
                stats.monotonicClockAligned = true;
            }
        }

        if (usingAbsoluteMono) {
            *relMsOut = std::max<qint64>(0, logMonoMs - timeline.runOriginMonoMs);
            if (*relMsOut > stats.maxObservedRelMs) stats.maxObservedRelMs = *relMsOut;
            int matches = 0;
            for (const StepTimeWindow &w : stepWindows) {
                if (!w.hasMono) continue;
                if (logMonoMs >= w.startMonoMs && logMonoMs <= w.endMonoMs) {
                    *caseOut = w.caseId;
                    *stepOut = w.stepId;
                    matches += 1;
                }
            }
            *evStatusOut = (matches == 1) ? QStringLiteral("observed") : QStringLiteral("candidate");
            return;
        }

        // R7: When Wine +timestamp clock is NOT aligned with CLOCK_MONOTONIC step windows,
        // NEVER promote calls to "observed" or guess step attribution — keep as "candidate"!
        const qint64 relMs = std::max<qint64>(0, static_cast<qint64>(std::llround((tsSec - firstLogTsSec) * 1000.0)));
        *relMsOut = relMs;
        if (relMs > stats.maxObservedRelMs) stats.maxObservedRelMs = relMs;
        caseOut->clear();
        stepOut->clear();
        *evStatusOut = QStringLiteral("candidate");
    };

    while (!lf.atEnd() && stats.bytesScanned < kMaxRelayLogReadBytes) {
        const QByteArray rawLine = lf.readLine(4096);
        stats.bytesScanned += rawLine.size();
        // Fast pre-filter before running regex on 100k+ lines
        if (!rawLine.contains(":Call ") && !rawLine.contains(":Ret ")) {
            continue;
        }
        const QString line = QString::fromUtf8(rawLine).trimmed();

        // 1. Ret line: match against top of this thread's Call stack (R7 stack pairing!)
        if (line.contains(QLatin1String(":Ret "))) {
            const QRegularExpressionMatch rm = kRetRe.match(line);
            if (!rm.hasMatch()) continue;
            const QString tid = rm.captured(2).toLower();
            QString mod = rm.captured(3).toLower();
            if (mod.endsWith(QLatin1String(".dll"))) mod.chop(4);
            if (!allowSet.isEmpty() && !allowSet.contains(mod)) continue;
            const QString api = rm.captured(4);
            const QString safeMod = PrivacyGuard::redactText(mod);
            const QString safeApi = PrivacyGuard::redactText(api);
            const QString outcome = normalizeRetvalOutcome(rm.captured(5));

            QVector<PendingCall> &stk = threadStacks[tid];
            int matchIdx = -1;
            for (int idx = stk.size() - 1; idx >= 0; --idx) {
                if (stk[idx].module == safeMod && stk[idx].api == safeApi) {
                    matchIdx = idx;
                    break;
                }
            }
            if (matchIdx >= 0) {
                const PendingCall matched = stk[matchIdx];
                stk.removeAt(matchIdx);
                stats.pairedCallRetCount += 1;
                recordFinalizedCall(matched, outcome);
            }
            continue;
        }

        // 2. Call line: push onto this thread's stack until matching Ret arrives
        const QRegularExpressionMatch cm = kCallRe.match(line);
        if (!cm.hasMatch()) continue;

        QString mod = cm.captured(3).toLower();
        if (mod.endsWith(QLatin1String(".dll"))) mod.chop(4);
        if (!allowSet.isEmpty() && !allowSet.contains(mod)) continue;

        const QString tid = cm.captured(2).toLower();
        const QString safeMod = PrivacyGuard::redactText(mod);
        const QString safeApi = PrivacyGuard::redactText(cm.captured(4));

        double tsSec = -1.0;
        if (!cm.captured(1).isEmpty()) {
            bool ok = false;
            const double parsed = cm.captured(1).toDouble(&ok);
            if (ok) tsSec = parsed;
        }

        qint64 relMs = -1;
        QString cid, sid, evStatus;
        classifyStepForTimestamp(tsSec, &relMs, &cid, &sid, &evStatus);

        PendingCall pc;
        pc.caseId = cid;
        pc.stepId = sid;
        pc.processRole = (safeMod == QLatin1String("wineserver") || safeMod == QLatin1String("explorer"))
            ? QStringLiteral("wine_infra")
            : QStringLiteral("business");
        pc.threadId = tid;
        pc.relativeTimeMs = relMs;
        pc.module = safeMod;
        pc.api = safeApi;
        // R7: Non-business process roles or unaligned clocks stay candidate (never confirmed business observation)
        pc.evidenceStatus = (pc.processRole == QLatin1String("business")) ? evStatus : QStringLiteral("candidate");

        QVector<PendingCall> &stk = threadStacks[tid];
        if (stk.size() >= kMaxPerThreadCallStack) {
            // Flush oldest unpaired call honestly as unknown_no_ret
            stats.unpairedCallCount += 1;
            recordFinalizedCall(stk.first(), QStringLiteral("unknown_no_ret"));
            stk.removeFirst();
        }
        stk.append(pc);
    }

    if (!lf.atEnd()) {
        stats.logTruncated = true;
    }

    // Flush all remaining Calls that never had a matching Ret -> outcome="unknown_no_ret" (R7)
    for (auto it = threadStacks.begin(); it != threadStacks.end(); ++it) {
        for (const PendingCall &pc : it.value()) {
            stats.unpairedCallCount += 1;
            recordFinalizedCall(pc, QStringLiteral("unknown_no_ret"));
        }
    }

    QList<WineCallRecord> outList;
    QByteArray jsonl;
    if (aggOrder.isEmpty()) {
        WineCallRecord meta;
        meta.processRole = QStringLiteral("unknown");
        meta.observationMethod = QStringLiteral("wine_relay_bounded");
        meta.evidenceStatus = QStringLiteral("unobserved");
        meta.normalizedOutcome = QStringLiteral("zero_matching_relay_calls");
        outList.append(meta);
        jsonl = QJsonDocument(meta.toJson()).toJson(QJsonDocument::Compact) + "\n";
    } else {
        for (const QString &k : aggOrder) {
            const WineCallRecord &rec = agg[k];
            outList.append(rec);
            jsonl += QJsonDocument(rec.toJson()).toJson(QJsonDocument::Compact) + "\n";
        }
    }

    if (recordsOut) *recordsOut = outList;
    if (jsonlBytesOut) *jsonlBytesOut = jsonl;
    if (statsOut) *statsOut = stats;
    return true;
}

QJsonObject WineCallIndex::buildWineTestsDocument(const RunResult &run,
                                                  const QList<WineCallRecord> &observedRecords,
                                                  const QHash<QString, QString> &windowsBaselineByTestId,
                                                  const QHash<QString, QString> &candidateWineByTestId,
                                                  const RelayParseStats *parseStats) {
    // R7: Strictly separate CONFIRMED attributed business records from candidate records,
    // and retain per-record (process_role, thread_id, module, api, case_id, step_id) attribution
    // so unrelated APIs in the same module NEVER bleed across cases/requirements!
    QHash<QString, QList<WineCallRecord>> confirmedRecsByMod;
    QHash<QString, QList<WineCallRecord>> candidateRecsByMod;
    QHash<QString, QSet<QString>> confirmedApisByMod;
    QHash<QString, QSet<QString>> candidateApisByMod;
    int realObservedRecords = 0;
    int confirmedAttributedRecords = 0;

    for (const WineCallRecord &rec : observedRecords) {
        if (rec.module.isEmpty() || rec.api.isEmpty()) continue;
        if (rec.evidenceStatus == QLatin1String("observed")
            && !rec.caseId.isEmpty()
            && rec.processRole == QLatin1String("business")) {
            realObservedRecords += 1;
            confirmedAttributedRecords += 1;
            confirmedRecsByMod[rec.module].append(rec);
            confirmedApisByMod[rec.module].insert(rec.api);
        } else if (rec.evidenceStatus == QLatin1String("candidate")
                   || rec.evidenceStatus == QLatin1String("observed")) {
            realObservedRecords += 1;
            candidateRecsByMod[rec.module].append(rec);
            candidateApisByMod[rec.module].insert(rec.api);
        }
    }

    QHash<QString, QStringList> reqsByCaseId;
    for (const TestCaseSpec &tc : run.plan.cases) {
        reqsByCaseId.insert(tc.caseId, tc.requirementIds);
    }

    const QString appId = !run.manifest.debPackage.isEmpty() ? run.manifest.debPackage : run.appName;
    QStringList archs;
    for (const auto &e : run.manifest.entries) {
        if (e.entryId == run.entryId && !e.pe.machine.isEmpty()) {
            archs.append(e.pe.machine);
            break;
        }
    }
    if (archs.isEmpty()) archs.append(QStringLiteral("i386"));

    QJsonArray testsArr;
    QSet<QString> mappedModules;

    for (const KnownModuleTestCatalogEntry &cat : knownModuleTestCatalog()) {
        const bool hasConfirmed = confirmedRecsByMod.contains(cat.wineModule);
        const bool hasCandidate = candidateRecsByMod.contains(cat.wineModule);
        if (!hasConfirmed && !hasCandidate) {
            continue;
        }

        auto apiMatchesCatalog = [&cat](const QString &api) -> bool {
            const QString apiLow = api.toLower();
            for (const QString &pref : cat.triggerApiPrefixes) {
                if (apiLow.contains(pref)) return true;
            }
            return false;
        };

        // R7: Filter concrete call records by triggerApiPrefixes FIRST, then derive linked_case_ids,
        // linked_step_ids, linked_requirement_ids, and matched_call_links strictly from those matching records!
        QSet<QString> matchedConfirmedApiSet;
        QSet<QString> matchedCandidateApiSet;
        QSet<QString> matchedCaseSet;
        QSet<QString> matchedStepSet;
        QSet<QString> matchedReqSet;
        QJsonArray matchedCallLinks;
        QSet<QString> seenLinkKeys;

        for (const WineCallRecord &rec : confirmedRecsByMod.value(cat.wineModule)) {
            if (!apiMatchesCatalog(rec.api)) continue;
            matchedConfirmedApiSet.insert(rec.api);
            matchedCaseSet.insert(rec.caseId);
            if (!rec.stepId.isEmpty()) {
                matchedStepSet.insert(rec.caseId + QLatin1Char(':') + rec.stepId);
            }
            for (const QString &rid : reqsByCaseId.value(rec.caseId)) {
                matchedReqSet.insert(rid);
            }
            const QString lk = rec.processRole + QLatin1Char('|') + rec.threadId + QLatin1Char('|')
                + rec.module + QLatin1Char('|') + rec.api + QLatin1Char('|') + rec.caseId
                + QLatin1Char('|') + rec.stepId + QLatin1Char('|') + rec.normalizedOutcome;
            if (!seenLinkKeys.contains(lk) && matchedCallLinks.size() < 64) {
                seenLinkKeys.insert(lk);
                matchedCallLinks.append(QJsonObject{
                    {"process_role", rec.processRole},
                    {"thread_id", rec.threadId},
                    {"module", rec.module},
                    {"api", rec.api},
                    {"case_id", rec.caseId},
                    {"step_id", rec.stepId},
                    {"normalized_outcome", rec.normalizedOutcome},
                    {"call_count", rec.callCount},
                });
            }
        }
        for (const WineCallRecord &rec : candidateRecsByMod.value(cat.wineModule)) {
            if (!apiMatchesCatalog(rec.api)) continue;
            matchedCandidateApiSet.insert(rec.api);
        }

        QStringList matchedConfirmed = matchedConfirmedApiSet.values();
        matchedConfirmed.sort();
        if (matchedConfirmed.size() > 16) matchedConfirmed = matchedConfirmed.mid(0, 16);

        QStringList matchedCandidate = matchedCandidateApiSet.values();
        matchedCandidate.sort();
        if (matchedCandidate.size() > 16) matchedCandidate = matchedCandidate.mid(0, 16);

        if (matchedConfirmed.isEmpty() && matchedCandidate.isEmpty()) {
            continue;
        }

        WineTestLink link;
        link.testId = QStringLiteral("WINE-TEST-%1-%2").arg(cat.wineModule.toUpper(), cat.testFunction);
        link.wineModule = cat.wineModule;
        link.wineSourcePaths = cat.wineSourcePaths;
        link.wineNativeTestFile = cat.wineNativeTestFile;
        link.localNativeTestFile = cat.localNativeTestFile;
        link.testFunction = cat.testFunction;
        link.observedApis = matchedConfirmed;
        link.candidateApis = matchedCandidate;
        link.linkedAppId = appId;
        link.linkedEntryId = run.entryId;
        link.matchedCallLinks = matchedCallLinks;

        // R7: ONLY populate linked_case_ids/requirements from trigger-matched CONFIRMED calls!
        if (!matchedConfirmed.isEmpty()) {
            QStringList linkedCases = matchedCaseSet.values();
            linkedCases.sort();
            link.linkedCaseIds = linkedCases;

            QStringList linkedSteps = matchedStepSet.values();
            linkedSteps.sort();
            link.linkedStepIds = linkedSteps;

            QStringList linkedReqs = matchedReqSet.values();
            linkedReqs.sort();
            link.linkedRequirementIds = linkedReqs;
        }

        link.reproConditions = cat.reproConditions;
        link.applicableArchs = archs;
        link.windowsBaselineStatus = windowsBaselineByTestId.value(
            link.testId, QStringLiteral("unverified_on_native_windows"));
        link.candidateWineResult = candidateWineByTestId.value(
            link.testId, QStringLiteral("not_run"));
        link.defectClassification = classifyDefect(link.windowsBaselineStatus, link.candidateWineResult);
        link.requiresRealAppRetest = true;
        // R7: Catalog C test availability != extracted minimal repro for a confirmed app bug!
        link.hasCandidateNativeTest = !cat.localNativeTestFile.isEmpty();
        link.minimalReproExtracted = (link.defectClassification == QLatin1String("confirmed_wine_compat_bug")
                                      && link.hasCandidateNativeTest);

        testsArr.append(link.toJson());
        mappedModules.insert(cat.wineModule);
    }

    // Record any observed module that did not map to a relevant catalog test as an explicit gap
    QSet<QString> allSeenMods;
    for (auto it = confirmedApisByMod.constBegin(); it != confirmedApisByMod.constEnd(); ++it) allSeenMods.insert(it.key());
    for (auto it = candidateApisByMod.constBegin(); it != candidateApisByMod.constEnd(); ++it) allSeenMods.insert(it.key());

    QJsonArray unmappedGaps;
    for (const QString &mod : allSeenMods) {
        if (mappedModules.contains(mod)) continue;
        QStringList apis = confirmedApisByMod.value(mod).values();
        if (apis.isEmpty()) apis = candidateApisByMod.value(mod).values();
        apis.sort();
        if (apis.size() > 10) apis = apis.mid(0, 10);
        unmappedGaps.append(QJsonObject{
            {"wine_module", mod},
            {"observed_apis", toJsonArr(apis)},
            {"minimal_repro_extracted", false},
            {"note", QStringLiteral("Observed in diagnostic trace without matching module C test trigger; retain app-level regression")},
        });
    }

    const QString obsStatus = !run.traceEnabled
        ? QStringLiteral("not_collected")
        : (realObservedRecords > 0 ? QStringLiteral("observed") : QStringLiteral("unobserved"));

    QJsonObject doc{
        {"schema_version", QStringLiteral("0.2")},
        {"artifact_type", QStringLiteral("wine_tests")},
        {"run_id", run.runId},
        {"app_id", appId},
        {"entry_id", run.entryId},
        {"trace_enabled", run.traceEnabled},
        {"observation_status", obsStatus},
        {"observed_call_summary_count", realObservedRecords},
        {"confirmed_attributed_summary_count", confirmedAttributedRecords},
        {"tests", testsArr},
        {"unextracted_module_gaps", unmappedGaps},
    };
    if (parseStats) {
        doc.insert(QStringLiteral("trace_scan_stats"), parseStats->toJson());
    }
    return doc;
}

bool WineCallIndex::collectChangedFilesFromGit(const QString &wineRepoDir,
                                               const QString &gitDiffSpec,
                                               QStringList *changedFilesOut,
                                               QString *errorOut) {
    if (changedFilesOut) changedFilesOut->clear();
    if (errorOut) errorOut->clear();

    QProcess p;
    p.setWorkingDirectory(wineRepoDir);
    // R6: Use --name-status -M with quotepath disabled so cross-module renames/copies report BOTH old and new paths!
    QStringList args{
        QStringLiteral("-c"), QStringLiteral("core.quotepath=false"),
        QStringLiteral("diff"), QStringLiteral("--name-status"), QStringLiteral("-M"),
    };
    if (!gitDiffSpec.trimmed().isEmpty()) {
        args.append(gitDiffSpec.trimmed());
    }
    p.start(QStringLiteral("git"), args);
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("git diff failed in '%1': %2")
                            .arg(wineRepoDir, QString::fromUtf8(p.readAllStandardError()).trimmed());
        }
        return false;
    }
    QStringList out;
    auto addPath = [&out](QString path) {
        path = path.trimmed();
        if (path.size() >= 2 && path.front() == QLatin1Char('"') && path.back() == QLatin1Char('"')) {
            path = path.mid(1, path.size() - 2);
        }
        if (!path.isEmpty() && !out.contains(path)) out.append(path);
    };
    for (const QByteArray &ln : p.readAllStandardOutput().split('\n')) {
        const QString line = QString::fromUtf8(ln).trimmed();
        if (line.isEmpty()) continue;
        const QStringList parts = line.split(QLatin1Char('\t'));
        if (parts.size() >= 2) {
            const QString status = parts[0].trimmed();
            if (status.startsWith(QLatin1Char('R')) || status.startsWith(QLatin1Char('C'))) {
                addPath(parts[1]);
                if (parts.size() >= 3) addPath(parts[2]);
            } else {
                addPath(parts[1]);
            }
        } else {
            addPath(line);
        }
    }
    if (changedFilesOut) *changedFilesOut = out;
    return true;
}

bool WineCallIndex::selectRegressionForChangedFiles(const QString &regressionRoot,
                                                    const QStringList &changedFiles,
                                                    RegressionSelectionResult *out,
                                                    QString *errorOut) {
    if (out) *out = RegressionSelectionResult{};
    if (errorOut) errorOut->clear();

    RegressionSelectionResult res;
    res.changedFiles = changedFiles;
    auto addEscalation = [&res](const QString &reason) {
        res.escalationRequired = true;
        if (!reason.isEmpty() && !res.escalationReasons.contains(reason)) {
            res.escalationReasons.append(reason);
        }
    };

    QSet<QString> targetModules;
    for (const QString &f : changedFiles) {
        bool isSharedCore = false;
        const QString mod = wineSourcePathToModule(f, &isSharedCore);
        if (mod.isEmpty()) {
            res.unmappedFiles.append(f);
            addEscalation(
                QStringLiteral("Unmapped changed file '%1': escalate to full affected application matrix").arg(f));
        } else {
            targetModules.insert(mod);
            if (isSharedCore) {
                addEscalation(
                    QStringLiteral("Shared core Wine component '%1' (%2) modified: escalate to full stress regression")
                        .arg(mod, f));
            }
        }
    }
    res.affectedWineModules = targetModules.values();
    res.affectedWineModules.sort();

    // 1. Direct module-level Wine C tests from catalog
    QSet<QString> cTestSet;
    for (const KnownModuleTestCatalogEntry &cat : knownModuleTestCatalog()) {
        if (targetModules.contains(cat.wineModule)) {
            if (!cat.wineNativeTestFile.isEmpty()) cTestSet.insert(cat.wineNativeTestFile);
            if (!cat.localNativeTestFile.isEmpty()) cTestSet.insert(cat.localNativeTestFile);
        }
    }

    // 2. Per-module coverage tracking across archived diagnostic runs & current approved_baseline.json pointers (R6)
    QSet<QString> confirmedCoveredMods;
    QSet<QString> candidateHitMods;

    const QString cleanRepo = QDir::cleanPath(regressionRoot);
    const QString indexPath = cleanRepo + QStringLiteral("/regression_index.json");
    QJsonObject idxObj;
    QSet<QString> seenAppRuns;
    QSet<QString> seenApprovedAppKeys;
    QSet<QString> recipeSet;

    if (readJsonObj(indexPath, &idxObj)) {
        const QJsonArray runs = idxObj.value(QLatin1String("runs")).toArray();
        for (const QJsonValue &rv : runs) {
            const QJsonObject ro = rv.toObject();
            const QString runDir = ro.value(QLatin1String("archived_run_dir")).toString();
            if (runDir.isEmpty() || !QFileInfo(runDir).isDir()) continue;

            const QString appId = ro.value(QLatin1String("app_id")).toString();
            const QString entryId = ro.value(QLatin1String("entry_id")).toString();
            const QString appBuild = ro.value(QLatin1String("app_build")).toString();
            const QString runId = ro.value(QLatin1String("run_id")).toString();
            const QString verdict = ro.value(QLatin1String("verdict")).toString();

            QSet<QString> confirmedHitModsHere;
            QSet<QString> candidateHitModsHere;
            QSet<QString> hitCaseIds;
            QSet<QString> hitApis;
            QSet<QString> hitReqs;

            const QString callsPath = runDir + QStringLiteral("/replay_bundle/wine_calls.jsonl");
            QFile cf(callsPath);
            if (cf.open(QIODevice::ReadOnly)) {
                while (!cf.atEnd()) {
                    const QByteArray ln = cf.readLine(8192).trimmed();
                    if (ln.isEmpty()) continue;
                    const QJsonObject co = QJsonDocument::fromJson(ln).object();
                    const QString st = co.value(QLatin1String("evidence_status")).toString();
                    if (st != QLatin1String("observed") && st != QLatin1String("candidate")) continue;
                    const QString mod = co.value(QLatin1String("module")).toString().trimmed().toLower();
                    if (!targetModules.contains(mod)) continue;

                    const QString api = co.value(QLatin1String("api")).toString();
                    const QString cid = co.value(QLatin1String("case_id")).toString();
                    if (!api.isEmpty()) hitApis.insert(mod + QLatin1Char('.') + api);
                    if (st == QLatin1String("observed") && !cid.isEmpty()) {
                        confirmedHitModsHere.insert(mod);
                        hitCaseIds.insert(cid);
                    } else {
                        candidateHitModsHere.insert(mod);
                    }
                }
            }

            QJsonObject wtObj;
            if (readJsonObj(runDir + QStringLiteral("/replay_bundle/wine_tests.json"), &wtObj)) {
                for (const QJsonValue &tv : wtObj.value(QLatin1String("tests")).toArray()) {
                    const QJsonObject to = tv.toObject();
                    const QString mod = to.value(QLatin1String("wine_module")).toString().trimmed().toLower();
                    if (!targetModules.contains(mod)) continue;

                    const QString nt = to.value(QLatin1String("wine_native_test_file")).toString();
                    const QString lt = to.value(QLatin1String("local_native_test_file")).toString();
                    if (!nt.isEmpty()) cTestSet.insert(nt);
                    if (!lt.isEmpty()) cTestSet.insert(lt);

                    const QStringList linkedCids = readStrArr(to, QStringLiteral("linked_case_ids"));
                    const QStringList obsApis = readStrArr(to, QStringLiteral("observed_apis"));
                    const QStringList candApis = readStrArr(to, QStringLiteral("candidate_apis"));
                    if (!obsApis.isEmpty() && !linkedCids.isEmpty()) {
                        confirmedHitModsHere.insert(mod);
                        for (const QString &cid : linkedCids) hitCaseIds.insert(cid);
                        for (const QString &rid : readStrArr(to, QStringLiteral("linked_requirement_ids"))) hitReqs.insert(rid);
                        for (const QString &api : obsApis) hitApis.insert(mod + QLatin1Char('.') + api);
                    } else if (!candApis.isEmpty()) {
                        candidateHitModsHere.insert(mod);
                        for (const QString &api : candApis) hitApis.insert(mod + QLatin1Char('.') + api);
                    }
                }
            }

            if (confirmedHitModsHere.isEmpty() && candidateHitModsHere.isEmpty()) {
                continue;
            }

            for (const QString &m : confirmedHitModsHere) confirmedCoveredMods.insert(m);
            for (const QString &m : candidateHitModsHere) candidateHitMods.insert(m);

            // R6: Resolve AND strictly audit approved baseline & recipe via RegressionPack::loadAndAuditStressRecipe()!
            // Corrupt/truncated/empty-steps/digest-mismatched recipes MUST NEVER be selected and MUST escalate.
            const QString appBuildKey = appId + QLatin1Char('/') + entryId + QLatin1Char('/') + appBuild;
            const QString approvedPtrPath = cleanRepo + QLatin1Char('/') + appBuildKey
                + QStringLiteral("/approved_baseline.json");
            QString approvedRunDir;
            QString approvedRecipePath;
            QString approvedRecipeSha;
            QString recipeAuditErr;
            QStringList targetStressCases;
            bool recipeAuditedOk = false;
            QJsonObject ptrObj;
            if (readJsonObj(approvedPtrPath, &ptrObj)) {
                const QString candDir = ptrObj.value(QLatin1String("archived_run_dir")).toString();
                if (!candDir.isEmpty() && QFileInfo(candDir).isDir()) {
                    approvedRunDir = candDir;
                }
                const QString candRecipe = ptrObj.value(QLatin1String("approved_recipe_path")).toString();
                if (!candRecipe.isEmpty() && QFileInfo(candRecipe).isFile()) {
                    approvedRecipePath = candRecipe;
                    approvedRecipeSha = ptrObj.value(QLatin1String("approved_recipe_sha256")).toString().trimmed();
                } else if (!approvedRunDir.isEmpty()) {
                    const QString fallbackRec = approvedRunDir + QStringLiteral("/replay_bundle/stress_recipe.json");
                    if (QFileInfo(fallbackRec).isFile()) {
                        approvedRecipePath = fallbackRec;
                    }
                }
            }

            if (approvedRecipePath.isEmpty()) {
                recipeAuditErr = QStringLiteral("missing approved_baseline.json or approved_recipe_path");
            } else {
                StressReplayAuditOptions auditOpts;
                auditOpts.targetAppId = appId;
                auditOpts.targetEntryId = entryId;
                auditOpts.targetAppBuild = appBuild;
                auditOpts.expectedRecipeSha256 = approvedRecipeSha;
                auditOpts.allowTargetOverride = false;
                StressRecipe parsedRec;
                QString auditReasonCode;
                if (RegressionPack::loadAndAuditStressRecipe(
                        approvedRecipePath, nullptr, &parsedRec, &auditReasonCode, &recipeAuditErr, auditOpts)) {
                    for (const StressRecipeStep &st : parsedRec.steps) {
                        if (!st.caseId.isEmpty() && !targetStressCases.contains(st.caseId)) {
                            targetStressCases.append(st.caseId);
                        }
                    }
                    if (targetStressCases.isEmpty()) {
                        recipeAuditErr = QStringLiteral("stress_recipe.json has zero target case_ids");
                    } else {
                        recipeAuditedOk = true;
                        approvedRecipeSha = parsedRec.recipeSha256;
                    }
                }
            }

            if (!recipeAuditedOk) {
                approvedRecipePath.clear();
                addEscalation(
                    QStringLiteral("Affected app '%1' has unusable approved stress recipe (%2); escalate")
                        .arg(appBuildKey, recipeAuditErr));
            } else {
                recipeSet.insert(approvedRecipePath);
                if (!seenApprovedAppKeys.contains(appBuildKey)) {
                    seenApprovedAppKeys.insert(appBuildKey);
                    QStringList mm = (confirmedHitModsHere + candidateHitModsHere).values();
                    mm.sort();
                    res.selectedApprovedBaselines.append(QJsonObject{
                        {"app_id", appId},
                        {"entry_id", entryId},
                        {"app_build", appBuild},
                        {"approved_run_id", ptrObj.value(QLatin1String("run_id")).toString()},
                        {"approved_run_dir", approvedRunDir},
                        {"approved_recipe_path", approvedRecipePath},
                        {"approved_recipe_sha256", approvedRecipeSha},
                        {"target_case_ids", toJsonArr(targetStressCases)},
                        {"matched_modules", toJsonArr(mm)},
                    });
                }
            }

            QStringList hm = (confirmedHitModsHere + candidateHitModsHere).values();
            hm.sort();
            QStringList hc = hitCaseIds.values();
            hc.sort();
            QStringList ha = hitApis.values();
            ha.sort();
            if (ha.size() > 12) ha = ha.mid(0, 12);
            QStringList hr = hitReqs.values();
            hr.sort();

            const QString appRunKey = appId + QLatin1Char('/') + entryId + QLatin1Char('/') + runId;
            if (!seenAppRuns.contains(appRunKey)) {
                seenAppRuns.insert(appRunKey);
                QJsonObject entryObj{
                    {"app_id", appId},
                    {"entry_id", entryId},
                    {"app_build", appBuild},
                    {"run_id", runId},
                    {"archived_run_dir", runDir},
                    {"approved_baseline_run_dir", approvedRunDir},
                    {"matched_modules", toJsonArr(hm)},
                    {"confirmed_modules", toJsonArr(confirmedHitModsHere.values())},
                    {"matched_apis", toJsonArr(ha)},
                    {"case_ids", toJsonArr(hc)},
                    {"requirement_ids", toJsonArr(hr)},
                    {"stress_recipe_path", approvedRecipePath},
                    {"verdict", verdict},
                };
                if (!recipeAuditErr.isEmpty()) {
                    entryObj.insert(QStringLiteral("recipe_audit_error"), recipeAuditErr);
                }
                res.affectedAppCases.append(entryObj);
                if (verdict == QLatin1String("FAIL")) {
                    res.historicalModuleFailures.append(entryObj);
                    addEscalation(
                        QStringLiteral("Historical FAIL observed for %1/%2 on module(s) [%3]")
                            .arg(appId, entryId, hm.join(QStringLiteral(", "))));
                }
            }
        }
    }

    // R6: Check coverage INDIVIDUALLY for every affected module so one covered module NEVER masks uncovered modules!
    for (const QString &mod : res.affectedWineModules) {
        if (!confirmedCoveredMods.contains(mod)) {
            if (candidateHitMods.contains(mod)) {
                res.candidateOnlyModules.append(mod);
                addEscalation(
                    QStringLiteral("Wine module '%1' only has candidate (unattributed) trace evidence; escalate")
                        .arg(mod));
            } else {
                res.uncoveredModules.append(mod);
                addEscalation(
                    QStringLiteral("No archived diagnostic Wine API index hit module '%1'; collect trace or escalate to full matrix")
                        .arg(mod));
            }
        }
    }

    res.wineCTests = cTestSet.values();
    res.wineCTests.sort();
    res.stressRecipesToReplay = recipeSet.values();
    res.stressRecipesToReplay.sort();

    if (out) *out = res;
    return true;
}

} // namespace wv
