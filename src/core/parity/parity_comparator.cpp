#include "parity/parity_comparator.h"

#include "report/archive_validator.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QSet>

#include <algorithm>

namespace wv {

namespace {

QString jsonValueBrief(const QJsonValue &v) {
    if (v.isUndefined()) return QStringLiteral("<unset>");
    if (v.isNull()) return QStringLiteral("null");
    if (v.isBool()) return v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    if (v.isDouble()) return QString::number(v.toDouble());
    if (v.isString()) return v.toString();
    if (v.isArray()) return QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
    if (v.isObject()) return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
    return QStringLiteral("?");
}

QHash<QString, QJsonObject> indexPlanCases(const QJsonObject &planObj) {
    QHash<QString, QJsonObject> m;
    for (const QJsonValue &v : planObj.value(QLatin1String("cases")).toArray()) {
        const QJsonObject o = v.toObject();
        const QString cid = o.value(QLatin1String("case_id")).toString();
        if (!cid.isEmpty()) m.insert(cid, o);
    }
    return m;
}

QStringList relevantThresholdKeysForCase(const QString &caseId) {
    if (caseId == QLatin1String("BASE-02")) {
        return {QStringLiteral("ready_timeout_ms"), QStringLiteral("cross_arch_ready_timeout_ms")};
    }
    if (caseId == QLatin1String("BASE-04")) {
        return {QStringLiteral("memory_warmup_ms"), QStringLiteral("memory_min_samples"), QStringLiteral("telemetry_interval_ms")};
    }
    if (caseId == QLatin1String("BASE-05")) {
        return {QStringLiteral("anr_timeout_ms"), QStringLiteral("idle_cpu_warn_percent"),
                QStringLiteral("idle_cpu_warn_duration_ms"), QStringLiteral("telemetry_interval_ms")};
    }
    if (caseId == QLatin1String("BASE-06")) {
        return {QStringLiteral("graceful_exit_timeout_ms")};
    }
    if (caseId == QLatin1String("BASE-02-REUSE")) {
        return {QStringLiteral("ready_timeout_ms"), QStringLiteral("cross_arch_ready_timeout_ms"),
                QStringLiteral("anr_timeout_ms"), QStringLiteral("graceful_exit_timeout_ms")};
    }
    return {};
}

QStringList relevantOverrideKeysForCase(const QString &caseId) {
    if (caseId == QLatin1String("BASE-02")) {
        return {QStringLiteral("ready_timeout_ms_override")};
    }
    if (caseId == QLatin1String("BASE-03") || caseId == QLatin1String("BASE-04") || caseId == QLatin1String("BASE-05")) {
        return {QStringLiteral("steady_sample_ms_override")};
    }
    if (caseId == QLatin1String("BASE-06")) {
        return {QStringLiteral("graceful_exit_timeout_ms_override"), QStringLiteral("exit_action")};
    }
    if (caseId == QLatin1String("BASE-02-REUSE")) {
        return {QStringLiteral("ready_timeout_ms_override"), QStringLiteral("graceful_exit_timeout_ms_override"),
                QStringLiteral("exit_action")};
    }
    return {};
}

QJsonArray sortedStringArray(const QJsonValue &v) {
    if (!v.isArray()) return {};
    QStringList items;
    for (const QJsonValue &it : v.toArray()) {
        if (it.isString()) items.append(it.toString());
    }
    items.removeDuplicates();
    items.sort();
    QJsonArray out;
    for (const QString &s : items) out.append(s);
    return out;
}

QHash<QString, QJsonObject> loadDynamicCaseSpecs(const QString &reportDir) {
    QHash<QString, QJsonObject> out;
    QFile f(reportDir + QStringLiteral("/replay_bundle/dynamic_cases.json"));
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return out;
    for (const QJsonValue &cv : doc.object().value(QLatin1String("cases")).toArray()) {
        if (!cv.isObject()) continue;
        const QJsonObject co = cv.toObject();
        const QString cid = co.value(QLatin1String("case_id")).toString();
        if (!cid.isEmpty()) out.insert(cid, co);
    }
    return out;
}

QJsonArray toJsonStringArray(const QStringList &list) {
    QJsonArray a;
    for (const QString &s : list) a.append(s);
    return a;
}

// Compares per-case and per-step executable contract (actions, assertions, parameters, thresholds, runtime overrides)
// without comparing run_id, timestamps, or host-specific paths (T3 / R2 / R9).
QStringList diffCaseContract(const QString &caseId,
                             const QJsonObject &specA,
                             const QJsonObject &specB,
                             const QJsonObject &threshA,
                             const QJsonObject &threshB,
                             const QJsonObject &ovA,
                             const QJsonObject &ovB,
                             bool requireContractWhenMissing) {
    QStringList diffs;
    if (specA.isEmpty() && specB.isEmpty()) {
        if (requireContractWhenMissing) {
            diffs.append(QStringLiteral("plan_spec (missing_execution_contract on both sides)"));
        }
        return diffs;
    }
    if (specA.isEmpty() != specB.isEmpty()) {
        diffs.append(QStringLiteral("plan_spec (%1 -> %2)")
                         .arg(specA.isEmpty() ? QStringLiteral("absent") : QStringLiteral("present"),
                              specB.isEmpty() ? QStringLiteral("absent") : QStringLiteral("present")));
        return diffs;
    }

    const QStringList caseFields = {
        QStringLiteral("category_id"),
        QStringLiteral("severity"),
        QStringLiteral("required"),
        QStringLiteral("intensity"),
        QStringLiteral("depends_on"),
        QStringLiteral("platforms"),
        QStringLiteral("requires"),
        QStringLiteral("preconditions"),
        QStringLiteral("stress_profile"),
    };
    for (const QString &field : caseFields) {
        const QJsonValue va = (field == QLatin1String("requires")) ? QJsonValue(sortedStringArray(specA.value(field))) : specA.value(field);
        const QJsonValue vb = (field == QLatin1String("requires")) ? QJsonValue(sortedStringArray(specB.value(field))) : specB.value(field);
        if (va != vb) {
            diffs.append(QStringLiteral("%1 (%2 -> %3)").arg(field, jsonValueBrief(va), jsonValueBrief(vb)));
        }
    }

    const QJsonArray stepsA = specA.value(QLatin1String("steps")).toArray();
    const QJsonArray stepsB = specB.value(QLatin1String("steps")).toArray();
    if (stepsA.size() != stepsB.size()) {
        diffs.append(QStringLiteral("steps.length (%1 -> %2)").arg(stepsA.size()).arg(stepsB.size()));
    }

    const int nSteps = std::min(stepsA.size(), stepsB.size());
    for (int i = 0; i < nSteps; ++i) {
        const QJsonObject sa = stepsA[i].toObject();
        const QJsonObject sb = stepsB[i].toObject();
        QStringList keys = sa.keys();
        for (const QString &k : sb.keys()) {
            if (!keys.contains(k)) keys.append(k);
        }
        std::sort(keys.begin(), keys.end());
        const QString stepLabel = sa.value(QLatin1String("id")).toString();
        for (const QString &k : keys) {
            const QJsonValue va = sa.value(k);
            const QJsonValue vb = sb.value(k);
            if (va != vb) {
                const QString prefix = stepLabel.isEmpty()
                    ? QStringLiteral("steps[%1].%2").arg(i).arg(k)
                    : QStringLiteral("steps[%1](%2).%3").arg(i).arg(stepLabel, k);
                diffs.append(QStringLiteral("%1 (%2 -> %3)").arg(prefix, jsonValueBrief(va), jsonValueBrief(vb)));
            }
        }
    }

    if (!threshA.isEmpty() && !threshB.isEmpty()) {
        for (const QString &tk : relevantThresholdKeysForCase(caseId)) {
            const QJsonValue va = threshA.value(tk);
            const QJsonValue vb = threshB.value(tk);
            if (va != vb) {
                diffs.append(QStringLiteral("thresholds.%1 (%2 -> %3)").arg(tk, jsonValueBrief(va), jsonValueBrief(vb)));
            }
        }
    }
    if (!ovA.isEmpty() || !ovB.isEmpty()) {
        for (const QString &ok : relevantOverrideKeysForCase(caseId)) {
            const QJsonValue va = ovA.value(ok);
            const QJsonValue vb = ovB.value(ok);
            if (va != vb) {
                diffs.append(QStringLiteral("effective_overrides.%1 (%2 -> %3)").arg(ok, jsonValueBrief(va), jsonValueBrief(vb)));
            }
        }
    }
    return diffs;
}

QString firstImageEvidence(const QJsonObject &caseObj) {
    const QJsonArray arr = caseObj.value(QLatin1String("evidence_paths")).toArray();
    for (const QJsonValue &v : arr) {
        const QString p = v.toString();
        if (p.endsWith(QLatin1String(".png"), Qt::CaseInsensitive)
            || p.endsWith(QLatin1String(".jpg"), Qt::CaseInsensitive)) {
            return p;
        }
    }
    return {};
}

QString envOneLine(const QJsonObject &resObj) {
    const QJsonObject host = resObj.value(QLatin1String("host_env")).toObject();
    return QStringLiteral("%1 | arch=%2 | translator=%3 | wine=%4 | display=%5")
        .arg(host.value(QLatin1String("os_pretty_name")).toString(QStringLiteral("unknown")),
             host.value(QLatin1String("host_arch")).toString(QStringLiteral("unknown")),
             host.value(QLatin1String("translator")).toString(QStringLiteral("none")),
             host.value(QLatin1String("system_wine_version")).toString(QStringLiteral("unknown")),
             resObj.value(QLatin1String("display_mode")).toString(QStringLiteral("unknown")));
}

} // namespace

QJsonObject CaseComparisonItem::toJson() const {
    QJsonArray diffArr;
    for (const QString &d : ruleDiffs) diffArr.append(d);
    return QJsonObject{
        {"case_id", caseId},
        {"name", name},
        {"severity", severity},
        {"status_a", statusA},
        {"status_b", statusB},
        {"reason_a", reasonA},
        {"reason_b", reasonB},
        {"classification", classification},
        {"rule_comparable", ruleComparable},
        {"rule_diffs", diffArr},
        {"visual_comparable", visualComparable},
        {"visual_non_comparable_reason", visualNonComparableReason},
        {"visual_ssim", visualComparable ? QJsonValue(visualSsim) : QJsonValue(QJsonValue::Null)},
        {"visual_diff_ratio", visualComparable ? QJsonValue(visualDiffRatio) : QJsonValue(QJsonValue::Null)},
        {"visual_hamming", visualComparable ? QJsonValue(visualHamming) : QJsonValue(QJsonValue::Null)},
        {"screenshot_a", screenshotAPath},
        {"screenshot_b", screenshotBPath},
        {"diff_image", diffImageRelPath},
    };
}

QJsonObject ComparisonReport::toJson() const {
    QJsonArray arr;
    for (const auto &c : cases) arr.append(c.toJson());
    QJsonObject obj{
        {"schema_version", schemaVersion},
        {"run_id_a", runIdA},
        {"run_id_b", runIdB},
        {"report_dir_a", reportDirA},
        {"report_dir_b", reportDirB},
        {"platform_a", platformA},
        {"platform_b", platformB},
        {"cross_platform_mode", crossPlatformMode},
        {"env_summary_a", envSummaryA},
        {"env_summary_b", envSummaryB},
        {"functional_comparable", functionalComparable},
        {"functional_non_comparable_reason", functionalNonComparableReason},
        {"visual_comparable", visualComparable},
        {"visual_non_comparable_reason", visualNonComparableReason},
        {"performance_comparable", performanceComparable},
        {"performance_non_comparable_reason", performanceNonComparableReason},
        {"first_divergence_case_id", firstDivergenceCaseId},
        {"first_divergence_detail", firstDivergenceDetail},
        {"attribution_note", attributionNote},
        {"selected_cases", toJsonStringArray(selectedCaseIds)},
        {"unselected_cases", toJsonStringArray(unselectedCaseIds)},
        {"missing_selected_cases", toJsonStringArray(missingSelectedCaseIds)},
        {"common_fail_cases", toJsonStringArray(commonFailCaseIds)},
        {"regression_gate_passed", regressionGatePassed},
        {"regression_gate_reason", regressionGateReason},
        {"performance_comparison", performanceComparison},
        {"cases", arr},
    };
    if (!approvedScopeCaseIds.isEmpty()) {
        obj.insert(QStringLiteral("approved_scope_case_ids"), toJsonStringArray(approvedScopeCaseIds));
    }
    if (!outOfApprovedScopeCaseIds.isEmpty()) {
        obj.insert(QStringLiteral("out_of_approved_scope_case_ids"), toJsonStringArray(outOfApprovedScopeCaseIds));
    }
    if (!schemaCompatibilityNotice.isEmpty()) {
        obj.insert(QStringLiteral("schema_compatibility_notice"), schemaCompatibilityNotice);
    }
    if (!aiDiffAnalysis.isEmpty()) {
        obj.insert(QStringLiteral("ai_diff_analysis"), aiDiffAnalysis);
    }
    return obj;
}

bool ParityComparator::compareRuns(const QString &reportDirA,
                                   const QString &reportDirB,
                                   const QString &outputDir,
                                   ComparisonReport *reportOut,
                                   QString *errorOut,
                                   bool allowLegacyUnmarked,
                                   const QStringList &selectedCaseIds,
                                   AiGateway *aiGateway,
                                   const std::atomic<bool> *cancelFlag) {
    if (reportOut) *reportOut = ComparisonReport{};
    if (errorOut) errorOut->clear();

    const ArchivePolicy policy = allowLegacyUnmarked
        ? ArchivePolicy::AllowLegacyUnmarked
        : ArchivePolicy::StrictPublished;

    const ArchiveValidationResult valA = ArchiveValidator::validateReportDir(reportDirA, policy);
    if (!valA.ok) {
        if (errorOut) {
            *errorOut = QStringLiteral("Run A archive invalid [%1]: %2").arg(valA.reasonCode, valA.message);
        }
        return false;
    }
    const ArchiveValidationResult valB = ArchiveValidator::validateReportDir(reportDirB, policy);
    if (!valB.ok) {
        if (errorOut) {
            *errorOut = QStringLiteral("Run B archive invalid [%1]: %2").arg(valB.reasonCode, valB.message);
        }
        return false;
    }

    const QJsonObject &resA = valA.resultJson;
    const QJsonObject &resB = valB.resultJson;

    ComparisonReport rep;
    rep.runIdA = resA.value(QLatin1String("run_id")).toString();
    rep.runIdB = resB.value(QLatin1String("run_id")).toString();
    rep.reportDirA = QFileInfo(reportDirA).absoluteFilePath();
    rep.reportDirB = QFileInfo(reportDirB).absoluteFilePath();
    rep.platformA = resA.value(QLatin1String("target_platform")).toString(QStringLiteral("WINE"));
    rep.platformB = resB.value(QLatin1String("target_platform")).toString(QStringLiteral("WINE"));
    rep.crossPlatformMode = (rep.platformA.compare(rep.platformB, Qt::CaseInsensitive) != 0);
    rep.envSummaryA = envOneLine(resA);
    rep.envSummaryB = envOneLine(resB);

    // 1. Comparability gate per v0.2 Section 4.7 & B03:
    // Check source payload digest, entry_id, profile, and template_version
    const QJsonObject manA = resA.value(QLatin1String("manifest")).toObject();
    const QJsonObject manB = resB.value(QLatin1String("manifest")).toObject();
    const QJsonObject planA = resA.value(QLatin1String("plan")).toObject();
    const QJsonObject planB = resB.value(QLatin1String("plan")).toObject();

    const QString shaA = manA.value(QLatin1String("input_sha256")).toString();
    const QString shaB = manB.value(QLatin1String("input_sha256")).toString();
    const QString entryA = resA.value(QLatin1String("entry_id")).toString();
    const QString entryB = resB.value(QLatin1String("entry_id")).toString();
    const QString profA = planA.value(QLatin1String("app_profile")).toString();
    const QString profB = planB.value(QLatin1String("app_profile")).toString();
    const QString tplA = planA.value(QLatin1String("template_version")).toString();
    const QString tplB = planB.value(QLatin1String("template_version")).toString();
    const QString intA = resA.value(QLatin1String("intensity")).toString();
    const QString intB = resB.value(QLatin1String("intensity")).toString();
    const QString loginA = resA.value(QLatin1String("login_strategy")).toString();
    const QString loginB = resB.value(QLatin1String("login_strategy")).toString();

    QStringList nonCompReasons;
    if (!shaA.isEmpty() && !shaB.isEmpty() && shaA != shaB) {
        nonCompReasons.append(QStringLiteral("PAYLOAD_HASH_MISMATCH (%1 vs %2)").arg(shaA.left(12), shaB.left(12)));
    }
    if (entryA != entryB) {
        nonCompReasons.append(QStringLiteral("ENTRY_ID_MISMATCH (%1 vs %2)").arg(entryA, entryB));
    }
    if (profA != profB || tplA != tplB) {
        nonCompReasons.append(QStringLiteral("PLAN_TEMPLATE_MISMATCH (%1/%2 vs %3/%4)").arg(profA, tplA, profB, tplB));
    }
    if (!intA.isEmpty() && !intB.isEmpty() && intA != intB) {
        nonCompReasons.append(QStringLiteral("INTENSITY_MISMATCH (%1 vs %2)").arg(intA, intB));
    }
    if (!loginA.isEmpty() && !loginB.isEmpty() && loginA != loginB) {
        nonCompReasons.append(QStringLiteral("LOGIN_STRATEGY_MISMATCH (%1 vs %2)").arg(loginA, loginB));
    }
    const QString modeA = resA.value(QLatin1String("execution_mode")).toString();
    const QString modeB = resB.value(QLatin1String("execution_mode")).toString();
    auto isCrossPlatformReplayPair = [](const QString &a, const QString &b) {
        return (a == QLatin1String("windows_replay") && (b == QLatin1String("standard_low") || b == QLatin1String("standard_high")))
            || (b == QLatin1String("windows_replay") && (a == QLatin1String("standard_low") || a == QLatin1String("standard_high")));
    };
    if (!modeA.isEmpty() && !modeB.isEmpty() && modeA != modeB
        && !(modeA == QLatin1String("fixed_stress_replay") && modeB == QLatin1String("standard_high"))
        && !(modeB == QLatin1String("fixed_stress_replay") && modeA == QLatin1String("standard_high"))
        && !isCrossPlatformReplayPair(modeA, modeB)) {
        nonCompReasons.append(QStringLiteral("EXECUTION_MODE_MISMATCH (%1 vs %2)").arg(modeA, modeB));
    }
    const bool traceA = resA.value(QLatin1String("trace_enabled")).toBool(false);
    const bool traceB = resB.value(QLatin1String("trace_enabled")).toBool(false);

    // Schema 0.2 vs 0.3 cross-version notice (never falsely conflates legacy unverified PASS with 0.3 verified PASS)
    const QString schemaA = resA.value(QLatin1String("schema_version")).toString(QStringLiteral("0.2"));
    const QString schemaB = resB.value(QLatin1String("schema_version")).toString(QStringLiteral("0.2"));
    if (schemaA != schemaB) {
        rep.schemaCompatibilityNotice = QStringLiteral("SCHEMA_VERSION_MISMATCH_LEGACY_0_2 (%1 vs %2)").arg(schemaA, schemaB);
    }

    // Review-7 #7: Load partial-scope approved case IDs from baseline Run A's regression_manifest.json if present
    QSet<QString> approvedScopeSet;
    {
        QFile mf(reportDirA + QStringLiteral("/replay_bundle/regression_manifest.json"));
        if (mf.open(QIODevice::ReadOnly)) {
            const QJsonObject mo = QJsonDocument::fromJson(mf.readAll()).object();
            if (mo.value(QLatin1String("baseline_scope")).toString() == QLatin1String("partial_scope")) {
                for (const QJsonValue &sv : mo.value(QLatin1String("approved_scope_case_ids")).toArray()) {
                    const QString cid = sv.toString().trimmed();
                    if (!cid.isEmpty() && !approvedScopeSet.contains(cid)) {
                        approvedScopeSet.insert(cid);
                        rep.approvedScopeCaseIds.append(cid);
                    }
                }
            }
        }
    }
    const bool hasPartialApprovedScope = !approvedScopeSet.isEmpty();

    const bool runLevelComparable = nonCompReasons.isEmpty();
    QHash<QString, QJsonObject> planCasesA = indexPlanCases(planA);
    QHash<QString, QJsonObject> planCasesB = indexPlanCases(planB);
    // R9: Merge executed dynamic case specs so dynamic cases are compared on their ACTUAL steps/targets!
    const QHash<QString, QJsonObject> dynCasesA = loadDynamicCaseSpecs(reportDirA);
    for (auto it = dynCasesA.constBegin(); it != dynCasesA.constEnd(); ++it) {
        if (!planCasesA.contains(it.key())) planCasesA.insert(it.key(), it.value());
    }
    const QHash<QString, QJsonObject> dynCasesB = loadDynamicCaseSpecs(reportDirB);
    for (auto it = dynCasesB.constBegin(); it != dynCasesB.constEnd(); ++it) {
        if (!planCasesB.contains(it.key())) planCasesB.insert(it.key(), it.value());
    }
    const QJsonObject threshA = planA.value(QLatin1String("thresholds")).toObject();
    const QJsonObject threshB = planB.value(QLatin1String("thresholds")).toObject();
    const QJsonObject ovA = planA.value(QLatin1String("effective_overrides")).toObject();
    const QJsonObject ovB = planB.value(QLatin1String("effective_overrides")).toObject();

    // Check performance comparability (metric availability & same timing category)
    const QJsonObject telA = resA.value(QLatin1String("telemetry")).toObject();
    const QJsonObject telB = resB.value(QLatin1String("telemetry")).toObject();
    const bool hasReadyA = !telA.value(QLatin1String("first_ready_ms")).isNull();
    const bool hasReadyB = !telB.value(QLatin1String("first_ready_ms")).isNull();

    rep.performanceComparison = QJsonObject{
        {"first_ready_ms_a", telA.value(QLatin1String("first_ready_ms"))},
        {"first_ready_ms_b", telB.value(QLatin1String("first_ready_ms"))},
        {"second_ready_ms_a", telA.value(QLatin1String("second_ready_ms"))},
        {"second_ready_ms_b", telB.value(QLatin1String("second_ready_ms"))},
        {"graceful_exit_ms_a", telA.value(QLatin1String("graceful_exit_ms"))},
        {"graceful_exit_ms_b", telB.value(QLatin1String("graceful_exit_ms"))},
        {"peak_pss_mib_a", telA.value(QLatin1String("peak_pss_mib"))},
        {"peak_pss_mib_b", telB.value(QLatin1String("peak_pss_mib"))},
        {"peak_rss_mib_a", telA.value(QLatin1String("peak_rss_mib"))},
        {"peak_rss_mib_b", telB.value(QLatin1String("peak_rss_mib"))},
    };

    // Prepare output directory (independent from original reports so originals are NEVER overwritten)
    if (valA.isLegacyUnmarked || valB.isLegacyUnmarked) {
        rep.attributionNote += QStringLiteral(" [Legacy unmarked archive mode enabled; verify archive integrity manually.]");
    }

    // M3 IP-5: Optional advisory AI cross-platform diff analysis (STRICTLY read-only; NEVER mutates verdicts!)
    if (aiGateway && aiGateway->config().enabled) {
        QString targetCase = rep.firstDivergenceCaseId;
        QImage diffImg;
        double lowestSsim = 2.0;
        for (const auto &c : rep.cases) {
            if (!c.diffImageRelPath.isEmpty() && !outputDir.isEmpty()) {
                if (c.caseId == targetCase) {
                    diffImg = QImage(outputDir + QLatin1Char('/') + c.diffImageRelPath);
                    break;
                }
                if (c.visualComparable && c.visualSsim < lowestSsim) {
                    lowestSsim = c.visualSsim;
                    if (targetCase.isEmpty()) targetCase = c.caseId;
                    diffImg = QImage(outputDir + QLatin1Char('/') + c.diffImageRelPath);
                }
            }
        }
        const AiDiffAnalysis ip5 = aiGateway->analyzeCrossPlatformDiff(
            rep.toJson(), diffImg, targetCase, cancelFlag);
        rep.aiDiffAnalysis = ip5.toJson();
    }

    if (!outputDir.isEmpty()) {
        QDir().mkpath(outputDir + QStringLiteral("/diff_images"));
    }

    // 2. Align cases by case_id preserving order in run A then extra in run B
    QHash<QString, QJsonObject> mapA, mapB;
    QStringList orderedIds;
    for (const QJsonValue &v : resA.value(QLatin1String("cases")).toArray()) {
        const QJsonObject o = v.toObject();
        const QString cid = o.value(QLatin1String("case_id")).toString();
        if (!cid.isEmpty() && !mapA.contains(cid)) {
            mapA.insert(cid, o);
            orderedIds.append(cid);
        }
    }
    for (const QJsonValue &v : resB.value(QLatin1String("cases")).toArray()) {
        const QJsonObject o = v.toObject();
        const QString cid = o.value(QLatin1String("case_id")).toString();
        if (!cid.isEmpty() && !mapB.contains(cid)) {
            mapB.insert(cid, o);
            if (!mapA.contains(cid)) orderedIds.append(cid);
        }
    }

    int comparableVisualCount = 0;
    QStringList visualIssues;
    QStringList ruleMismatchReasons;

    QSet<QString> selectedSet;
    for (const QString &sc : selectedCaseIds) {
        const QString t = sc.trimmed();
        if (!t.isEmpty() && !selectedSet.contains(t)) {
            selectedSet.insert(t);
            rep.selectedCaseIds.append(t);
        }
    }
    const bool scopedSelection = !selectedSet.isEmpty();
    QStringList scopedRuleMismatchReasons;
    int scopedTargetCount = 0;
    int scopedDivergedCount = 0;
    int scopedCommonFailCount = 0;
    int scopedIncompleteCount = 0;
    int scopedOutOfScopeCount = 0;
    int scopedMatchedPassCount = 0;

    for (const QString &cid : orderedIds) {
        const QJsonObject oA = mapA.value(cid);
        const QJsonObject oB = mapB.value(cid);
        const bool inSelectedScope = !scopedSelection || selectedSet.contains(cid);
        if (inSelectedScope) {
            scopedTargetCount += 1;
        } else if (scopedSelection) {
            rep.unselectedCaseIds.append(cid);
        }

        CaseComparisonItem item;
        item.caseId = cid;
        item.name = !oA.isEmpty() ? oA.value(QLatin1String("name")).toString() : oB.value(QLatin1String("name")).toString();
        item.severity = !oA.isEmpty() ? oA.value(QLatin1String("severity")).toString() : oB.value(QLatin1String("severity")).toString();
        item.statusA = oA.isEmpty() ? QStringLiteral("MISSING") : oA.value(QLatin1String("status")).toString();
        item.statusB = oB.isEmpty() ? QStringLiteral("MISSING") : oB.value(QLatin1String("status")).toString();
        item.reasonA = oA.value(QLatin1String("reason_code")).toString();
        item.reasonB = oB.value(QLatin1String("reason_code")).toString();

        const bool isDynamicCase =
            oA.value(QLatin1String("source")).toString() == QLatin1String("AI_RUNTIME_EXPANDED")
            || oB.value(QLatin1String("source")).toString() == QLatin1String("AI_RUNTIME_EXPANDED")
            || cid.startsWith(QLatin1String("TC-AI-"));
        const bool requireContract = isDynamicCase || !planCasesA.isEmpty() || !planCasesB.isEmpty();

        item.ruleDiffs = diffCaseContract(cid, planCasesA.value(cid), planCasesB.value(cid),
                                          threshA, threshB, ovA, ovB, requireContract);
        item.ruleComparable = runLevelComparable && item.ruleDiffs.isEmpty();

        const bool outsideApprovedScope = hasPartialApprovedScope && !approvedScopeSet.contains(cid);
        if (!runLevelComparable) {
            item.classification = QStringLiteral("NON_COMPARABLE");
            if (outsideApprovedScope) {
                rep.outOfApprovedScopeCaseIds.append(cid);
            }
        } else if (outsideApprovedScope) {
            // Review-7 #7: Cases outside a partial-scope baseline's approved_scope_case_ids NEVER grant MATCH_PASS
            // or pass the regression gate, and are listed separately even if not executed in the partial baseline!
            item.classification = QStringLiteral("OUT_OF_APPROVED_SCOPE");
            rep.outOfApprovedScopeCaseIds.append(cid);
            if (inSelectedScope) scopedOutOfScopeCount += 1;
        } else if (!item.ruleComparable) {
            item.classification = QStringLiteral("NON_COMPARABLE");
            const QString rm = QStringLiteral("%1 [%2]").arg(cid, item.ruleDiffs.join(QStringLiteral(", ")));
            ruleMismatchReasons.append(rm);
            if (inSelectedScope) scopedRuleMismatchReasons.append(rm);
        } else if (item.statusA == QLatin1String("PASS") && item.statusB == QLatin1String("PASS")) {
            item.classification = QStringLiteral("MATCH_PASS");
            if (inSelectedScope) scopedMatchedPassCount += 1;
        } else if (item.statusA == QLatin1String("FAIL") && item.statusB == QLatin1String("FAIL")) {
            item.classification = QStringLiteral("MATCH_FAIL");
            if (inSelectedScope) {
                scopedCommonFailCount += 1;
                rep.commonFailCaseIds.append(cid);
            }
        } else if (item.statusA == QLatin1String("FAIL") && item.statusB == QLatin1String("PASS")) {
            item.classification = QStringLiteral("DIVERGED_A_FAIL");
            if (inSelectedScope) scopedDivergedCount += 1;
        } else if (item.statusA == QLatin1String("PASS") && item.statusB == QLatin1String("FAIL")) {
            item.classification = QStringLiteral("DIVERGED_B_FAIL");
            if (inSelectedScope) scopedDivergedCount += 1;
        } else {
            item.classification = QStringLiteral("INCOMPLETE_SIDE");
            if (inSelectedScope) scopedIncompleteCount += 1;
        }

        // Only cases with equivalent contract & rules may be reported as product regression divergence (T3 / R2)
        if (inSelectedScope && item.ruleComparable && rep.firstDivergenceCaseId.isEmpty()
            && (item.classification == QLatin1String("DIVERGED_A_FAIL")
                || item.classification == QLatin1String("DIVERGED_B_FAIL"))) {
            rep.firstDivergenceCaseId = cid;
            rep.firstDivergenceDetail = QStringLiteral("%1 (%2): A=%3%4 vs B=%5%6")
                                            .arg(cid, item.severity, item.statusA,
                                                 item.reasonA.isEmpty() ? QString() : QStringLiteral(" [") + item.reasonA + QLatin1Char(']'),
                                                 item.statusB,
                                                 item.reasonB.isEmpty() ? QString() : QStringLiteral(" [") + item.reasonB + QLatin1Char(']'));
        }

        // Visual comparison when both sides have screenshot evidence and case rules are equivalent
        const QString evA = firstImageEvidence(oA);
        const QString evB = firstImageEvidence(oB);
        if (!evA.isEmpty()) item.screenshotAPath = QFileInfo(reportDirA + QLatin1Char('/') + evA).absoluteFilePath();
        if (!evB.isEmpty()) item.screenshotBPath = QFileInfo(reportDirB + QLatin1Char('/') + evB).absoluteFilePath();
        if (!item.ruleComparable) {
            item.visualComparable = false;
            item.visualNonComparableReason = !runLevelComparable
                ? nonCompReasons.join(QStringLiteral("; "))
                : QStringLiteral("CASE_RULE_MISMATCH (%1)").arg(item.ruleDiffs.join(QStringLiteral(", ")));
        } else if (!evA.isEmpty() && !evB.isEmpty()) {
            const QImage imgA(item.screenshotAPath);
            const QImage imgB(item.screenshotBPath);
            const ImageDiffResult diff = ImageDiff::compare(imgA, imgB);
            if (diff.comparable) {
                item.visualComparable = true;
                item.visualSsim = diff.ssim;
                item.visualDiffRatio = diff.pixelDiffRatio;
                item.visualHamming = diff.hammingDistance;
                comparableVisualCount += 1;
                if (!outputDir.isEmpty() && !diff.diffHeatmap.isNull()) {
                    const QString rel = QStringLiteral("diff_images/%1_diff.png").arg(cid);
                    if (diff.diffHeatmap.save(outputDir + QLatin1Char('/') + rel, "PNG")) {
                        item.diffImageRelPath = rel;
                    }
                }
            } else {
                item.visualComparable = false;
                item.visualNonComparableReason = diff.nonComparableReason;
                visualIssues.append(QStringLiteral("%1:%2").arg(cid, diff.nonComparableReason));
            }
        }

        rep.cases.append(item);
    }

    // Check whether any explicitly selected cases are missing from either run (R2)
    for (const QString &sc : rep.selectedCaseIds) {
        if (!mapA.contains(sc) || !mapB.contains(sc)) {
            rep.missingSelectedCaseIds.append(sc);
        }
    }

    const QStringList &effectiveRuleMismatches = scopedSelection ? scopedRuleMismatchReasons : ruleMismatchReasons;
    if (runLevelComparable && effectiveRuleMismatches.isEmpty() && rep.missingSelectedCaseIds.isEmpty()) {
        rep.functionalComparable = true;
    } else {
        rep.functionalComparable = false;
        QStringList allReasons = nonCompReasons;
        if (!rep.missingSelectedCaseIds.isEmpty()) {
            allReasons.append(QStringLiteral("MISSING_SELECTED_CASES: ") + rep.missingSelectedCaseIds.join(QStringLiteral(", ")));
        }
        if (!effectiveRuleMismatches.isEmpty()) {
            allReasons.append(QStringLiteral("CASE_RULE_MISMATCH: ") + effectiveRuleMismatches.join(QStringLiteral("; ")));
        }
        rep.functionalNonComparableReason = allReasons.join(QStringLiteral("; "));
    }

    // R2: Strict regression release gate — target set must be non-empty, complete, comparable,
    // and EVERY SINGLE selected target must be MATCH_PASS (joint MATCH_FAIL NEVER passes release gate!).
    if (!rep.functionalComparable) {
        rep.regressionGatePassed = false;
        rep.regressionGateReason = QStringLiteral("NON_COMPARABLE: ") + rep.functionalNonComparableReason;
    } else if (scopedDivergedCount > 0 || !rep.firstDivergenceCaseId.isEmpty()) {
        rep.regressionGatePassed = false;
        rep.regressionGateReason = QStringLiteral("DIVERGED: ") + rep.firstDivergenceDetail;
    } else if (scopedCommonFailCount > 0) {
        rep.regressionGatePassed = false;
        rep.regressionGateReason = QStringLiteral("COMMON_FAIL_PRESENT (%1 case(s): %2)")
                                       .arg(scopedCommonFailCount)
                                       .arg(rep.commonFailCaseIds.join(QStringLiteral(", ")));
    } else if (scopedOutOfScopeCount > 0) {
        rep.regressionGatePassed = false;
        rep.regressionGateReason = QStringLiteral("OUT_OF_APPROVED_SCOPE (%1 target case(s) outside partial baseline scope: %2)")
                                       .arg(scopedOutOfScopeCount)
                                       .arg(rep.outOfApprovedScopeCaseIds.join(QStringLiteral(", ")));
    } else if (scopedIncompleteCount > 0) {
        rep.regressionGatePassed = false;
        rep.regressionGateReason = QStringLiteral("INCOMPLETE_TARGET_CASES (%1 case(s) incomplete)").arg(scopedIncompleteCount);
    } else if (scopedTargetCount <= 0 || scopedMatchedPassCount != scopedTargetCount) {
        rep.regressionGatePassed = false;
        rep.regressionGateReason = QStringLiteral("NOT_ALL_TARGET_CASES_MATCH_PASS (%1/%2)")
                                       .arg(scopedMatchedPassCount).arg(scopedTargetCount);
    } else {
        rep.regressionGatePassed = true;
        rep.regressionGateReason = QStringLiteral("ALL_%1_TARGET_CASES_COMPARABLE_AND_MATCH_PASS").arg(scopedMatchedPassCount);
    }

    if (traceA || traceB) {
        rep.performanceComparable = false;
        rep.performanceNonComparableReason = QStringLiteral("DIAGNOSTIC_TRACE_TIMING_EXCLUDED (trace_enabled=%1 vs %2)")
                                                 .arg(traceA ? QStringLiteral("true") : QStringLiteral("false"),
                                                      traceB ? QStringLiteral("true") : QStringLiteral("false"));
    } else if (rep.functionalComparable && hasReadyA && hasReadyB) {
        rep.performanceComparable = true;
    } else {
        rep.performanceComparable = false;
        rep.performanceNonComparableReason = !rep.functionalComparable
            ? rep.functionalNonComparableReason
            : QStringLiteral("MISSING_TIMING_METRICS");
    }

    if (runLevelComparable && comparableVisualCount > 0) {
        rep.visualComparable = true;
    } else {
        rep.visualComparable = false;
        rep.visualNonComparableReason = !runLevelComparable
            ? rep.functionalNonComparableReason
            : (visualIssues.isEmpty() ? QStringLiteral("NO_PAIRED_SCREENSHOTS") : visualIssues.join(QStringLiteral("; ")));
    }

    // Attribution policy (v0.2 B03): single-side failure is reported as observed divergence,
    // NOT automatically asserted as a Wine defect without corroborating evidence.
    if (!rep.functionalComparable) {
        rep.attributionNote = QStringLiteral("Runs are not functionally comparable (%1); do not attribute differences to Wine.")
                                  .arg(rep.functionalNonComparableReason);
    } else if (!rep.firstDivergenceCaseId.isEmpty()) {
        rep.attributionNote = QStringLiteral("Divergence observed starting at %1; verify environment/runtime logs before attributing root cause to Wine.")
                                  .arg(rep.firstDivergenceCaseId);
    } else {
        rep.attributionNote = QStringLiteral("No functional pass/fail divergence observed across aligned comparable cases.");
    }

    if (valA.isLegacyUnmarked || valB.isLegacyUnmarked) {
        rep.attributionNote += QStringLiteral(" [Legacy unmarked archive mode enabled; verify archive integrity manually.]");
    }

    // M3 IP-5: Optional advisory AI cross-platform diff analysis (STRICTLY read-only; NEVER mutates verdicts!)
    if (aiGateway && aiGateway->config().enabled) {
        QString targetCase = rep.firstDivergenceCaseId;
        QImage diffImg;
        double lowestSsim = 2.0;
        for (const auto &c : rep.cases) {
            if (!c.diffImageRelPath.isEmpty() && !outputDir.isEmpty()) {
                if (c.caseId == targetCase) {
                    diffImg = QImage(outputDir + QLatin1Char('/') + c.diffImageRelPath);
                    break;
                }
                if (c.visualComparable && c.visualSsim < lowestSsim) {
                    lowestSsim = c.visualSsim;
                    if (targetCase.isEmpty()) targetCase = c.caseId;
                    diffImg = QImage(outputDir + QLatin1Char('/') + c.diffImageRelPath);
                }
            }
        }
        const AiDiffAnalysis ip5 = aiGateway->analyzeCrossPlatformDiff(
            rep.toJson(), diffImg, targetCase, cancelFlag);
        rep.aiDiffAnalysis = ip5.toJson();
    }

    if (!outputDir.isEmpty()) {
        QFile jf(outputDir + QStringLiteral("/comparison_result.json"));
        if (!jf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to write comparison_result.json");
            return false;
        }
        jf.write(QJsonDocument(rep.toJson()).toJson(QJsonDocument::Indented));

        QFile mf(outputDir + QStringLiteral("/comparison_report.md"));
        if (!mf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to write comparison_report.md");
            return false;
        }
        mf.write(renderMarkdown(rep).toUtf8());
    }

    if (reportOut) *reportOut = rep;
    return true;
}

QString ParityComparator::renderMarkdown(const ComparisonReport &report) {
    QString md;
    md += QStringLiteral("# WineVerity 跨环境对比报告\n\n");
    md += QStringLiteral("## 1. 对比总览\n");
    md += QStringLiteral("- **运行 A**：`%1` (%2)\n").arg(report.runIdA, report.envSummaryA);
    md += QStringLiteral("- **运行 B**：`%1` (%2)\n").arg(report.runIdB, report.envSummaryB);
    md += QStringLiteral("- **功能可比性**：`%1`%2\n")
              .arg(report.functionalComparable ? QStringLiteral("COMPARABLE") : QStringLiteral("NON_COMPARABLE"),
                   report.functionalNonComparableReason.isEmpty() ? QString() : QStringLiteral(" · ") + report.functionalNonComparableReason);
    md += QStringLiteral("- **视觉可比性**：`%1`%2\n")
              .arg(report.visualComparable ? QStringLiteral("COMPARABLE") : QStringLiteral("NON_COMPARABLE"),
                   report.visualNonComparableReason.isEmpty() ? QString() : QStringLiteral(" · ") + report.visualNonComparableReason);
    md += QStringLiteral("- **性能可比性**：`%1`%2\n")
              .arg(report.performanceComparable ? QStringLiteral("COMPARABLE") : QStringLiteral("NON_COMPARABLE"),
                   report.performanceNonComparableReason.isEmpty() ? QString() : QStringLiteral(" · ") + report.performanceNonComparableReason);
    md += QStringLiteral("- **首个分歧**：%1\n")
              .arg(report.firstDivergenceCaseId.isEmpty() ? QStringLiteral("无") : report.firstDivergenceDetail);
    md += QStringLiteral("- **共同失败（MATCH_FAIL）**：%1\n")
              .arg(report.commonFailCaseIds.isEmpty() ? QStringLiteral("无") : report.commonFailCaseIds.join(QStringLiteral(", ")));
    md += QStringLiteral("- **发布回归门禁**：`%1` (%2)\n")
              .arg(report.regressionGatePassed ? QStringLiteral("PASS") : QStringLiteral("BLOCKED"),
                   report.regressionGateReason);
    md += QStringLiteral("- **归因说明**：%1\n\n").arg(report.attributionNote);

    md += QStringLiteral("## 2. 用例对齐明细\n\n");
    md += QStringLiteral("| 用例 ID | 等级 | 运行 A | 运行 B | 对比结论 | 视觉 SSIM | 差异图 |\n");
    md += QStringLiteral("| --- | :---: | :---: | :---: | --- | ---: | --- |\n");
    for (const auto &c : report.cases) {
        const QString ssimCell = c.visualComparable
            ? QStringLiteral("%1 (diff %2%)").arg(c.visualSsim, 0, 'f', 4).arg(c.visualDiffRatio * 100.0, 0, 'f', 2)
            : (c.visualNonComparableReason.isEmpty() ? QStringLiteral("-") : QStringLiteral("不可比: ") + c.visualNonComparableReason);
        const QString clsCell = (!c.ruleComparable && !c.ruleDiffs.isEmpty())
            ? QStringLiteral("`%1` (%2)").arg(c.classification, c.ruleDiffs.join(QStringLiteral("; ")))
            : QStringLiteral("`%1`").arg(c.classification);
        md += QStringLiteral("| `%1` %2 | `%3` | `%4` | `%5` | %6 | %7 | %8 |\n")
                  .arg(c.caseId, c.name, c.severity, c.statusA, c.statusB, clsCell,
                       ssimCell, c.diffImageRelPath.isEmpty() ? QStringLiteral("-") : c.diffImageRelPath);
    }
    md += QLatin1Char('\n');
    if (!report.aiDiffAnalysis.isEmpty()) {
        const QJsonObject &ai = report.aiDiffAnalysis;
        md += QStringLiteral("## 3. AI 跨平台差异分析（IP-5，仅供参考，不改变确定性判定）\n\n");
        md += QStringLiteral("- **分析状态**：`%1` | **使用视觉**：`%2` | **模型**：`%3` | **分析用例**：`%4`\n")
                  .arg(ai.value(QLatin1String("ok")).toBool() ? QStringLiteral("OK") : QStringLiteral("SKIPPED_OR_FAILED"),
                       ai.value(QLatin1String("used_vision")).toBool() ? QStringLiteral("true") : QStringLiteral("false"),
                       ai.value(QLatin1String("model_used")).toString(QStringLiteral("-")),
                       ai.value(QLatin1String("analyzed_case_id")).toString(QStringLiteral("OVERALL")));
        md += QStringLiteral("- **摘要**：%1\n").arg(ai.value(QLatin1String("summary")).toString());
        auto emitBullets = [&](const QString &title, const QString &key) {
            const QJsonArray arr = ai.value(key).toArray();
            if (arr.isEmpty()) return;
            md += QStringLiteral("- **%1**：\n").arg(title);
            for (const QJsonValue &v : arr) {
                md += QStringLiteral("  - %1\n").arg(v.toString());
            }
        };
        emitBullets(QStringLiteral("环境差异"), QStringLiteral("environment_differences"));
        emitBullets(QStringLiteral("排版/视觉差异"), QStringLiteral("layout_differences"));
        emitBullets(QStringLiteral("疑似兼容差距（待验证）"), QStringLiteral("suspected_compat_gaps"));
        emitBullets(QStringLiteral("建议核查步骤"), QStringLiteral("recommended_checks"));
        md += QLatin1Char('\n');
    }
    return md;
}

} // namespace wv
