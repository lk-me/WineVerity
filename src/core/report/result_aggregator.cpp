#include "report/result_aggregator.h"

#include <QHash>
#include <QSet>

namespace wv {

namespace {

QJsonArray toJsonArr(const QStringList &l) {
    QJsonArray a;
    for (const QString &s : l) a.append(s);
    return a;
}

bool isDynamicSource(CaseSource s) {
    return s == CaseSource::AiRuntimeExpanded;
}

void tallyBucket(BucketCounts *b, CaseStatus st) {
    if (!b) return;
    switch (st) {
    case CaseStatus::Pass:
        b->pass += 1;
        b->applicable += 1;
        break;
    case CaseStatus::Fail:
        b->fail += 1;
        b->applicable += 1;
        break;
    case CaseStatus::Blocked:
        b->blocked += 1;
        b->applicable += 1;
        break;
    case CaseStatus::Skip:
        b->skip += 1;
        b->applicable += 1;
        break;
    case CaseStatus::NotApplicable:
        b->na += 1;
        break;
    }
}

QString formatRatio(int num, int den) {
    if (den <= 0) return QStringLiteral("N/A");
    const double pct = (100.0 * static_cast<double>(num)) / static_cast<double>(den);
    return QStringLiteral("%1/%2 (%3%)").arg(num).arg(den).arg(pct, 0, 'f', 1);
}

QList<CaseResult> buildAlignedCaseResults(const RunResult &run) {
    const QString platform = run.targetPlatform.isEmpty() ? QStringLiteral("WINE") : run.targetPlatform;

    // 1. Deduplicate observed results by case_id (retries keep events, counted once, ALWAYS preserving confirmed FAIL)
    QHash<QString, CaseResult> observedById;
    QStringList observedOrder;
    for (const auto &cr : run.cases) {
        if (cr.caseId.isEmpty()) continue;
        auto it = observedById.find(cr.caseId);
        if (it == observedById.end()) {
            observedById.insert(cr.caseId, cr);
            observedOrder.append(cr.caseId);
        } else {
            if (it.value().status == CaseStatus::Fail) {
                for (const QString &ev : cr.evidencePaths) {
                    if (!it.value().evidencePaths.contains(ev)) {
                        it.value().evidencePaths.append(ev);
                    }
                }
            } else if (cr.status == CaseStatus::Fail) {
                CaseResult merged = cr;
                for (const QString &ev : it.value().evidencePaths) {
                    if (!merged.evidencePaths.contains(ev)) {
                        merged.evidencePaths.prepend(ev);
                    }
                }
                it.value() = merged;
            } else if (cr.status == CaseStatus::Pass && it.value().status != CaseStatus::Pass) {
                it.value() = cr;
            }
        }
    }

    QList<CaseResult> aligned;
    if (run.plan.cases.isEmpty()) {
        // When plan compilation failed before freezing (plan empty and cases empty), return empty (no fake coverage).
        // When legacy/direct RunResult fixtures populate run.cases without run.plan.cases, preserve deduplicated cases.
        aligned.reserve(observedOrder.size());
        for (const QString &cid : observedOrder) {
            aligned.append(observedById.value(cid));
        }
        return aligned;
    }

    // 2. Align strictly against frozen run.plan.cases (FIXED / MANUAL / AI_PLANNED),
    // enforcing shared platform/lifecycle applicability (R3) and backfilling missing rows.
    QSet<QString> handledIds;
    aligned.reserve(run.plan.cases.size());
    for (const TestCaseSpec &spec : run.plan.cases) {
        if (spec.caseId.isEmpty() || handledIds.contains(spec.caseId)) {
            continue;
        }
        handledIds.insert(spec.caseId);

        const ApplicabilityResult app = ResultAggregator::evaluateApplicability(spec, platform, run.plan.lifecycle);
        if (!app.applicable) {
            CaseResult naRow;
            naRow.caseId = spec.caseId;
            naRow.name = spec.name;
            naRow.category = spec.category;
            naRow.severity = spec.severity;
            naRow.required = spec.required;
            naRow.source = spec.source;
            naRow.status = CaseStatus::NotApplicable;
            naRow.reasonCode = app.reasonCode;
            naRow.detail = app.detail;
            aligned.append(naRow);
            continue;
        }

        auto it = observedById.constFind(spec.caseId);
        if (it != observedById.constEnd()) {
            CaseResult cr = it.value();
            if (cr.name.isEmpty()) cr.name = spec.name;
            cr.category = spec.category;
            cr.severity = spec.severity;
            cr.required = spec.required;
            cr.source = spec.source;
            aligned.append(cr);
        } else {
            CaseResult backfilled;
            backfilled.caseId = spec.caseId;
            backfilled.name = spec.name;
            backfilled.category = spec.category;
            backfilled.severity = spec.severity;
            backfilled.required = spec.required;
            backfilled.source = spec.source;
            backfilled.durationMs = 0;
            backfilled.assertionsPassed = 0;
            backfilled.assertionsFailed = 0;

            if (run.runStatus == RunStatus::Cancelled) {
                backfilled.status = CaseStatus::Skip;
                backfilled.reasonCode = QStringLiteral("CANCELLED");
                backfilled.detail = QStringLiteral("Not executed because run was cancelled");
            } else {
                backfilled.status = spec.required ? CaseStatus::Blocked : CaseStatus::Skip;
                backfilled.reasonCode = QStringLiteral("RUN_ENDED_BEFORE_EXECUTION");
                backfilled.detail = QStringLiteral("Not executed because run ended early (run_status=%1)")
                                        .arg(toString(run.runStatus));
            }
            aligned.append(backfilled);
        }
    }

    // 3. Append runtime-expanded dynamic cases separately without inflating fixed plan denominator
    for (const QString &cid : observedOrder) {
        if (handledIds.contains(cid)) continue;
        const CaseResult &cr = observedById.value(cid);
        if (isDynamicSource(cr.source)) {
            handledIds.insert(cid);
            aligned.append(cr);
        }
    }
    return aligned;
}

} // namespace

QJsonObject CaseResult::toJson() const {
    return QJsonObject{
        {"case_id", caseId},
        {"name", name},
        {"category_id", toString(category)},
        {"severity", toString(severity)},
        {"required", required},
        {"source", toString(source)},
        {"status", toString(status)},
        {"reason_code", reasonCode},
        {"detail", detail},
        {"duration_ms", durationMs},
        {"assertions_passed", assertionsPassed},
        {"assertions_failed", assertionsFailed},
        {"evidence_paths", toJsonArr(evidencePaths)},
    };
}

QJsonObject DefectRecord::toJson() const {
    return QJsonObject{
        {"defect_id", defectId},
        {"defect_severity", toString(defectSeverity)},
        {"case_ids", toJsonArr(caseIds)},
        {"step_id", stepId},
        {"impact", impact},
        {"severity_reason", severityReason},
        {"expected", expected},
        {"observed", observed},
        {"evidence_paths", toJsonArr(evidencePaths)},
    };
}

QString BucketCounts::execPassRateText() const {
    return formatRatio(pass, pass + fail);
}

QJsonObject BucketCounts::toJson() const {
    return QJsonObject{
        {"applicable", applicable},
        {"pass", pass},
        {"fail", fail},
        {"blocked", blocked},
        {"skip", skip},
        {"na", na},
        {"exec_pass_rate", execPassRateText()},
    };
}

QJsonObject AggregatedSummary::toJson() const {
    auto catMapToJson = [](const QMap<CategoryId, BucketCounts> &m) {
        QJsonObject obj;
        for (auto it = m.constBegin(); it != m.constEnd(); ++it) {
            obj.insert(toString(it.key()), it.value().toJson());
        }
        return obj;
    };
    auto sevMapToJson = [](const QMap<Severity, BucketCounts> &m) {
        QJsonObject obj;
        for (auto it = m.constBegin(); it != m.constEnd(); ++it) {
            obj.insert(toString(it.key()), it.value().toJson());
        }
        return obj;
    };
    QJsonObject defSev;
    for (auto it = defectsBySeverity.constBegin(); it != defectsBySeverity.constEnd(); ++it) {
        defSev.insert(toString(it.key()), it.value());
    }

    return QJsonObject{
        {"verdict", toString(verdict)},
        {"verdict_reason", verdictReason},
        {"fixed_total", fixedTotal.toJson()},
        {"dynamic_total", dynamicTotal.toJson()},
        {"fixed_by_category", catMapToJson(fixedByCategory)},
        {"fixed_by_severity", sevMapToJson(fixedBySeverity)},
        {"dynamic_by_category", catMapToJson(dynamicByCategory)},
        {"dynamic_by_severity", sevMapToJson(dynamicBySeverity)},
        {"fixed_exec_pass_rate", fixedExecPassRateText},
        {"fixed_coverage_rate", fixedCoverageRateText},
        {"dynamic_exec_pass_rate", dynamicExecPassRateText},
        {"total_unique_defects", totalUniqueDefects},
        {"defects_by_severity", defSev},
        {"required_incomplete_count", requiredIncompleteCount},
        {"optional_incomplete_count", optionalIncompleteCount},
    };
}

QJsonObject TelemetrySummary::toJson() const {
    QJsonObject obj{
        {"template_seed_ms", templateSeedMs >= 0 ? QJsonValue(templateSeedMs) : QJsonValue(QJsonValue::Null)},
        {"first_window_map_ms", firstWindowMapMs >= 0 ? QJsonValue(firstWindowMapMs) : QJsonValue(QJsonValue::Null)},
        {"first_ready_ms", firstReadyMs >= 0 ? QJsonValue(firstReadyMs) : QJsonValue(QJsonValue::Null)},
        {"second_ready_ms", secondReadyMs >= 0 ? QJsonValue(secondReadyMs) : QJsonValue(QJsonValue::Null)},
        {"graceful_exit_ms", gracefulExitMs >= 0 ? QJsonValue(gracefulExitMs) : QJsonValue(QJsonValue::Null)},
        {"peak_pss_mib", hasPss ? QJsonValue(peakPssMiB) : QJsonValue(QJsonValue::Null)},
        {"pss_unavailable_reason", pssUnavailableReason},
        {"peak_rss_mib", hasRss ? QJsonValue(peakRssMiB) : QJsonValue(QJsonValue::Null)},
        {"memory_trend", memoryTrend},
        {"memory_slope_mib_per_min", hasMemorySlope ? QJsonValue(memorySlopeMiBPerMin) : QJsonValue(QJsonValue::Null)},
        {"peak_cpu_percent", hasCpu ? QJsonValue(peakCpuPercent) : QJsonValue(QJsonValue::Null)},
        {"high_cpu_observed", highCpuObserved},
        {"anr_detected", anrDetected},
        {"residual_business_procs_before_cleanup", residualBusinessProcsBeforeCleanup},
        {"zombie_procs_before_cleanup", zombieProcsBeforeCleanup},
        {"wineserver_exit_note", wineserverExitNote},
        {"observed_business_processes", toJsonArr(observedBusinessProcesses)},
    };
    return obj;
}

QJsonObject RunResult::toJson() const {
    QJsonArray caseArr;
    for (const auto &c : cases) caseArr.append(c.toJson());
    QJsonArray defArr;
    for (const auto &d : defects) defArr.append(d.toJson());

    QJsonObject obj{
        {"schema_version", schemaVersion},
        {"run_id", runId},
        {"entry_id", entryId},
        {"app_name", appName},
        {"app_version", appVersion},
        {"started_at", startedAtIso},
        {"finished_at", finishedAtIso},
        {"duration_ms", durationMs},
        {"display_mode", displayMode},
        {"intensity", toString(intensity)},
        {"ai_enabled", aiEnabled},
        {"ai_model", aiModel},
        {"login_strategy", loginStrategy},
        {"verification_scope", verificationScope},
        {"run_status", toString(runStatus)},
        {"cleanup_status", toString(cleanupStatus)},
        {"cleanup_detail", cleanupDetail},
        {"verdict", toString(summary.verdict)},
        {"host_env", hostEnv.toJson()},
        {"manifest", manifest.toJson()},
        {"plan", plan.toJson()},
        {"telemetry", telemetry.toJson()},
        {"cases", caseArr},
        {"defects", defArr},
        {"warnings", toJsonArr(warnings)},
        {"evidence_index", evidenceIndex},
        {"summary", summary.toJson()},
    };
    if (!aiDocAuthoring.isEmpty()) {
        obj.insert(QStringLiteral("ai_doc_authoring"), aiDocAuthoring);
    }
    if (!aiExploration.isEmpty()) {
        obj.insert(QStringLiteral("ai_exploration"), aiExploration);
    }
    if (!aiDiagnostics.isEmpty()) {
        obj.insert(QStringLiteral("ai_diagnostics"), aiDiagnostics);
    }
    if (!executionMode.isEmpty()) {
        obj.insert(QStringLiteral("execution_mode"), executionMode);
    }
    obj.insert(QStringLiteral("trace_enabled"), traceEnabled);
    if (!intentionalChanges.isEmpty()) {
        obj.insert(QStringLiteral("intentional_changes"), toJsonArr(intentionalChanges));
    }
    if (!stressStepResults.isEmpty()) {
        obj.insert(QStringLiteral("stress_step_results"), stressStepResults);
    }
    if (!startupErrorLogExcerpt.isEmpty()) {
        obj.insert(QStringLiteral("startup_error_log_excerpt"), startupErrorLogExcerpt);
    }
    if (!appStdoutExcerpt.isEmpty()) {
        obj.insert(QStringLiteral("app_stdout_excerpt"), appStdoutExcerpt);
    }
    return obj;
}

ApplicabilityResult ResultAggregator::evaluateApplicability(const TestCaseSpec &spec,
                                                              const QString &targetPlatform,
                                                              LifecycleType lifecycle) {
    ApplicabilityResult res;
    const QString platform = targetPlatform.isEmpty() ? QStringLiteral("WINE") : targetPlatform;

    if (!spec.platforms.isEmpty() && !spec.platforms.contains(platform)) {
        res.applicable = false;
        res.reasonCode = QStringLiteral("PLATFORM_NOT_APPLICABLE");
        res.detail = QStringLiteral("Case platforms [%1] do not include target platform '%2'")
                         .arg(spec.platforms.join(QStringLiteral(", ")), platform);
        return res;
    }

    if (lifecycle == LifecycleType::Cli) {
        const bool needsGui = spec.requiresCaps.contains(QStringLiteral("display_capture"))
                              || spec.requiresCaps.contains(QStringLiteral("window_match"))
                              || spec.requiresCaps.contains(QStringLiteral("window_control"))
                              || spec.requiresCaps.contains(QStringLiteral("window_ping"));
        if (needsGui) {
            res.applicable = false;
            res.reasonCode = QStringLiteral("LIFECYCLE_NOT_APPLICABLE");
            res.detail = QStringLiteral("GUI window/display check is not applicable to CLI lifecycle");
            return res;
        }
    }

    return res;
}

void ResultAggregator::reconcileWithFrozenPlan(RunResult *run) {
    if (!run || run->plan.cases.isEmpty()) return;
    run->cases = buildAlignedCaseResults(*run);
}

AggregatedSummary ResultAggregator::aggregate(const RunResult &run) {
    AggregatedSummary out;

    static const QList<CategoryId> kAllCats = {
        CategoryId::Lifecycle, CategoryId::Interaction, CategoryId::Network,
        CategoryId::Render, CategoryId::Service, CategoryId::Stress
    };
    static const QList<Severity> kAllSevs = {
        Severity::P0, Severity::P1, Severity::P2, Severity::P3
    };
    for (CategoryId c : kAllCats) {
        out.fixedByCategory.insert(c, BucketCounts{});
        out.dynamicByCategory.insert(c, BucketCounts{});
    }
    for (Severity s : kAllSevs) {
        out.fixedBySeverity.insert(s, BucketCounts{});
        out.dynamicBySeverity.insert(s, BucketCounts{});
        out.defectsBySeverity.insert(s, 0);
    }

    const QList<CaseResult> alignedCases = buildAlignedCaseResults(run);
    for (const auto &cr : alignedCases) {
        if (isDynamicSource(cr.source)) {
            tallyBucket(&out.dynamicTotal, cr.status);
            tallyBucket(&out.dynamicByCategory[cr.category], cr.status);
            tallyBucket(&out.dynamicBySeverity[cr.severity], cr.status);
        } else {
            tallyBucket(&out.fixedTotal, cr.status);
            tallyBucket(&out.fixedByCategory[cr.category], cr.status);
            tallyBucket(&out.fixedBySeverity[cr.severity], cr.status);
        }

        if (cr.status == CaseStatus::Blocked || cr.status == CaseStatus::Skip) {
            if (cr.required) out.requiredIncompleteCount += 1;
            else out.optionalIncompleteCount += 1;
        }
        if (cr.status == CaseStatus::Pass || cr.status == CaseStatus::Fail) {
            out.totalExecutedCases += 1;
        }
    }

    // Unique defect counting by defect_id
    QSet<QString> seenDefects;
    for (const auto &d : run.defects) {
        if (d.defectId.isEmpty() || seenDefects.contains(d.defectId)) continue;
        seenDefects.insert(d.defectId);
        out.totalUniqueDefects += 1;
        out.defectsBySeverity[d.defectSeverity] += 1;
    }

    const int fixedExecDen = out.fixedTotal.pass + out.fixedTotal.fail;
    if (fixedExecDen > 0) {
        out.hasFixedExecPassRate = true;
        out.fixedExecPassRate = static_cast<double>(out.fixedTotal.pass) / static_cast<double>(fixedExecDen);
    }
    out.fixedExecPassRateText = formatRatio(out.fixedTotal.pass, fixedExecDen);

    if (out.fixedTotal.applicable > 0) {
        out.hasFixedCoverageRate = true;
        out.fixedCoverageRate = static_cast<double>(fixedExecDen) / static_cast<double>(out.fixedTotal.applicable);
    }
    out.fixedCoverageRateText = formatRatio(fixedExecDen, out.fixedTotal.applicable);

    const int dynExecDen = out.dynamicTotal.pass + out.dynamicTotal.fail;
    if (dynExecDen > 0) {
        out.hasDynamicExecPassRate = true;
        out.dynamicExecPassRate = static_cast<double>(out.dynamicTotal.pass) / static_cast<double>(dynExecDen);
    }
    out.dynamicExecPassRateText = formatRatio(out.dynamicTotal.pass, dynExecDen);

    // Verdict priority strictly per v0.2 Section 7.2: FAIL > INCOMPLETE > CONDITIONAL_PASS > PASS
    const int totalFail = out.fixedTotal.fail + out.dynamicTotal.fail;
    if (totalFail > 0 || run.appCrashed) {
        out.verdict = Verdict::Fail;
        out.verdictReason = QStringLiteral("Detected %1 failed case(s)%2")
            .arg(totalFail)
            .arg(run.appCrashed ? QStringLiteral(" and confirmed application crash") : QString());
    } else if (run.runStatus != RunStatus::Completed
               || run.cleanupStatus == CleanupStatus::Failed
               || out.requiredIncompleteCount > 0
               || run.missingRequiredEvidence
               || out.totalExecutedCases == 0) {
        out.verdict = Verdict::Incomplete;
        QStringList reasons;
        if (run.runStatus != RunStatus::Completed) reasons.append(QStringLiteral("run_status=%1").arg(toString(run.runStatus)));
        if (run.cleanupStatus == CleanupStatus::Failed) reasons.append(QStringLiteral("cleanup_status=FAILED"));
        if (out.requiredIncompleteCount > 0) reasons.append(QStringLiteral("required_incomplete=%1").arg(out.requiredIncompleteCount));
        if (run.missingRequiredEvidence) reasons.append(QStringLiteral("missing_required_evidence"));
        if (out.totalExecutedCases == 0) reasons.append(QStringLiteral("no_executed_assertions"));
        out.verdictReason = reasons.join(QStringLiteral("; "));
    } else if (out.optionalIncompleteCount > 0 || run.explorationStoppedEarly || !run.warnings.isEmpty()) {
        out.verdict = Verdict::ConditionalPass;
        QStringList reasons;
        if (out.optionalIncompleteCount > 0) reasons.append(QStringLiteral("optional_unexecuted=%1").arg(out.optionalIncompleteCount));
        if (run.explorationStoppedEarly) reasons.append(QStringLiteral("exploration_stopped_early"));
        if (!run.warnings.isEmpty()) reasons.append(QStringLiteral("warnings=%1").arg(run.warnings.size()));
        out.verdictReason = reasons.join(QStringLiteral("; "));
    } else {
        out.verdict = Verdict::Pass;
        out.verdictReason = QStringLiteral("All applicable cases passed with complete evidence and clean teardown");
    }

    return out;
}

} // namespace wv
