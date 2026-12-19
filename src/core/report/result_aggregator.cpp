#include "report/result_aggregator.h"

#include <QHash>
#include <QSet>

#include <algorithm>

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

bool isUserExcludedSkip(const CaseResult &cr) {
    if (cr.status != CaseStatus::Skip) return false;
    return cr.userExcluded
        || cr.reasonCode == QLatin1String("USER_FILTERED")
        || cr.reasonCode == QLatin1String("USER_EXCLUDED");
}

void tallyBucket(BucketCounts *b, const CaseResult &cr) {
    if (!b) return;
    b->planned += 1;
    if (cr.status == CaseStatus::NotApplicable) {
        b->na += 1;
        return;
    }
    b->applicable += 1;
    if (isUserExcludedSkip(cr)) {
        b->userExcluded += 1;
        b->skip += 1;
        return;
    }
    b->selected += 1;
    switch (cr.status) {
    case CaseStatus::Pass:
        b->pass += 1;
        b->executed += 1;
        if (cr.verificationStatus != VerificationStatus::Unverified) {
            b->verifiedPass += 1;
        }
        break;
    case CaseStatus::Fail:
        b->fail += 1;
        b->executed += 1;
        break;
    case CaseStatus::DispatchedUnverified:
        b->dispatchedUnverified += 1;
        break;
    case CaseStatus::Blocked:
        b->blocked += 1;
        break;
    case CaseStatus::NotSupported:
        b->notSupported += 1;
        break;
    case CaseStatus::EnvBlocked:
        b->envBlocked += 1;
        break;
    case CaseStatus::Skip:
        b->skip += 1;
        break;
    case CaseStatus::NotApplicable:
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
    QJsonObject obj{
        {"case_id", caseId},
        {"name", name},
        {"category_id", toString(category)},
        {"severity", toString(severity)},
        {"required", required},
        {"source", toString(source)},
        {"status", toString(status)},
        {"dispatch_status", toString(dispatchStatus)},
        {"verification_status", toString(verificationStatus)},
        {"business_assertion_verified", businessAssertionVerified},
        {"attribution", toString(attribution)},
        {"user_excluded", userExcluded},
        {"reason_code", reasonCode},
        {"detail", detail},
        {"duration_ms", durationMs},
        {"assertions_passed", assertionsPassed},
        {"assertions_failed", assertionsFailed},
        {"evidence_paths", toJsonArr(evidencePaths)},
    };
    if (!rootCauseCase.isEmpty()) obj.insert(QStringLiteral("root_cause_case"), rootCauseCase);
    if (!rootCauseStep.isEmpty()) obj.insert(QStringLiteral("root_cause_step"), rootCauseStep);
    if (!locatorUsed.isEmpty()) {
        obj.insert(QStringLiteral("locator_used"), locatorUsed);
        obj.insert(QStringLiteral("locator_confidence"), locatorConfidence);
    }
    return obj;
}

QJsonObject DefectRecord::toJson() const {
    QJsonObject obj{
        {"defect_id", defectId},
        {"defect_severity", toString(defectSeverity)},
        {"attribution", toString(attribution)},
        {"case_ids", toJsonArr(caseIds)},
        {"step_id", stepId},
        {"impact", impact},
        {"severity_reason", severityReason},
        {"expected", expected},
        {"observed", observed},
        {"evidence_paths", toJsonArr(evidencePaths)},
    };
    if (!reasonCode.isEmpty()) obj.insert(QStringLiteral("reason_code"), reasonCode);
    if (!backtrace.isEmpty()) obj.insert(QStringLiteral("backtrace"), backtrace);
    return obj;
}

QJsonObject BlockReasonRank::toJson() const {
    return QJsonObject{
        {"reason_code", reasonCode},
        {"attribution", toString(attribution)},
        {"root_cause_case", rootCauseCase},
        {"count", count},
    };
}

QString BucketCounts::execPassRateText() const {
    return formatRatio(pass, pass + fail);
}

QString BucketCounts::actualExecutionRateText() const {
    return formatRatio(executed, selected);
}

QString BucketCounts::effectiveVerificationRateText() const {
    return formatRatio(verifiedPass, selected);
}

QJsonObject BucketCounts::toJson() const {
    return QJsonObject{
        {"planned", planned},
        {"applicable", applicable},
        {"selected", selected},
        {"user_excluded", userExcluded},
        {"executed", executed},
        {"pass", pass},
        {"verified_pass", verifiedPass},
        {"fail", fail},
        {"dispatched_unverified", dispatchedUnverified},
        {"blocked", blocked},
        {"not_supported", notSupported},
        {"env_blocked", envBlocked},
        {"skip", skip},
        {"na", na},
        {"actual_execution_rate", actualExecutionRateText()},
        {"effective_verification_rate", effectiveVerificationRateText()},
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
    QJsonObject defAttr;
    for (FailureAttribution fa : {FailureAttribution::App, FailureAttribution::Env,
                                  FailureAttribution::Framework, FailureAttribution::TestDesign,
                                  FailureAttribution::Config, FailureAttribution::Package}) {
        defAttr.insert(toString(fa), defectsByAttribution.value(fa, 0));
    }
    QJsonArray topBlocksArr;
    for (const auto &br : topBlockReasons) {
        topBlocksArr.append(br.toJson());
    }

    QJsonObject bySource{
        {"FIXED", fixedSourceTotal.toJson()},
        {"AI_PLANNED", aiPlannedTotal.toJson()},
        {"DYNAMIC", dynamicTotal.toJson()},
    };

    return QJsonObject{
        {"verdict", toString(verdict)},
        {"verdict_reason", verdictReason},
        {"low_coverage_verdict_threshold", lowCoverageVerdictThreshold},
        {"planned_count", plannedCount},
        {"applicable_count", applicableCount},
        {"selected_count", selectedCount},
        {"user_excluded_count", userExcludedCount},
        {"actual_execution_count", actualExecutionCount},
        {"actual_execution_rate", hasActualExecutionRate ? QJsonValue(actualExecutionRate) : QJsonValue(QJsonValue::Null)},
        {"actual_execution_rate_text", actualExecutionRateText},
        {"effective_verification_count", effectiveVerificationCount},
        {"effective_verification_rate", hasEffectiveVerificationRate ? QJsonValue(effectiveVerificationRate) : QJsonValue(QJsonValue::Null)},
        {"effective_verification_rate_text", effectiveVerificationRateText},
        {"top_block_reasons", topBlocksArr},
        {"by_source", bySource},
        {"overall_total", overallTotal.toJson()},
        {"fixed_total", fixedTotal.toJson()},
        {"ai_planned_total", aiPlannedTotal.toJson()},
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
        {"defects_by_attribution", defAttr},
        {"required_incomplete_count", requiredIncompleteCount},
        {"optional_incomplete_count", optionalIncompleteCount},
    };
}

QJsonObject TelemetryPhaseSummary::toJson() const {
    return QJsonObject{
        {"phase", phaseName},
        {"samples_collected", samplesCollected},
        {"peak_rss_mib", hasRss ? QJsonValue(peakRssMiB) : QJsonValue(QJsonValue::Null)},
        {"peak_pss_mib", hasPss ? QJsonValue(peakPssMiB) : QJsonValue(QJsonValue::Null)},
        {"peak_cpu_percent", hasCpu ? QJsonValue(peakCpuPercent) : QJsonValue(QJsonValue::Null)},
        {"memory_trend", memoryTrend},
        {"memory_slope_mib_per_min", hasMemorySlope ? QJsonValue(memorySlopeMiBPerMin) : QJsonValue(QJsonValue::Null)},
        {"high_cpu_observed", highCpuObserved},
    };
}

QJsonObject TelemetrySummary::toJson() const {
    TelemetryPhaseSummary steadyOut = steadyBaseline;
    if (steadyOut.phaseName.isEmpty()) steadyOut.phaseName = QStringLiteral("steady_baseline");
    TelemetryPhaseSummary activeOut = activeOperation;
    if (activeOut.phaseName.isEmpty()) activeOut.phaseName = QStringLiteral("active_operation");

    QJsonObject obj{
        {"template_seed_ms", templateSeedMs >= 0 ? QJsonValue(templateSeedMs) : QJsonValue(QJsonValue::Null)},
        {"first_window_map_ms", firstWindowMapMs >= 0 ? QJsonValue(firstWindowMapMs) : QJsonValue(QJsonValue::Null)},
        {"first_ready_ms", firstReadyMs >= 0 ? QJsonValue(firstReadyMs) : QJsonValue(QJsonValue::Null)},
        {"second_ready_ms", secondReadyMs >= 0 ? QJsonValue(secondReadyMs) : QJsonValue(QJsonValue::Null)},
        {"graceful_exit_ms", gracefulExitMs >= 0 ? QJsonValue(gracefulExitMs) : QJsonValue(QJsonValue::Null)},
        {"effective_ready_timeout_ms", effectiveReadyTimeoutMs},
        {"ready_timeout_source", readyTimeoutSource},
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
        {"steady_baseline", steadyOut.toJson()},
        {"active_operation", activeOut.toJson()},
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
        {"target_platform", targetPlatform},
        {"intensity", toString(intensity)},
        {"ai_enabled", aiEnabled},
        {"ai_model", aiModel},
        {"login_strategy", loginStrategy},
        {"verification_scope", verificationScope},
        {"run_status", toString(runStatus)},
        {"cleanup_status", toString(cleanupStatus)},
        {"cleanup_detail", cleanupDetail},
        {"verdict", toString(summary.verdict)},
        {"run_anomaly", runAnomaly},
        {"run_anomaly_reason", runAnomalyReason},
        {"fatal_env_blocked", fatalEnvBlocked},
        {"fatal_env_reason", fatalEnvReason},
        {"preflight_blocked", preflightBlocked},
        {"preflight_block_reason", preflightBlockReason},
        {"preflight_block_attribution", toString(preflightBlockAttribution)},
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
    if (isLegacyReport) {
        obj.insert(QStringLiteral("is_legacy_report"), true);
        obj.insert(QStringLiteral("legacy_schema_version"), legacySchemaVersion);
    }
    if (!capabilityReport.isEmpty()) {
        obj.insert(QStringLiteral("capability_report"), capabilityReport);
    }
    if (!planPhases.isEmpty()) {
        obj.insert(QStringLiteral("plan_phases"), planPhases);
    }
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
    if (!packageDefectAdvice.isEmpty()) {
        obj.insert(QStringLiteral("package_defect_advice"), packageDefectAdvice);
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
    // Item #7: When AI/config preflight failed before execution started, DO NOT expand into 11 BLOCKED cases!
    if (run->preflightBlocked) {
        return;
    }
    run->cases = buildAlignedCaseResults(*run);
}

bool ResultAggregator::isHealthOnlyAssertion(const QString &action) {
    static const QSet<QString> kHealthAssertions = {
        QStringLiteral("assert_business_process_alive"),
        QStringLiteral("assert_window_responsive"),
        QStringLiteral("assert_frame_not_blank"),
        QStringLiteral("assert_no_oom_crash"),
        QStringLiteral("assert_runtime_ready"),
        QStringLiteral("assert_window_ready"),
        QStringLiteral("assert_clean_exit_and_zero_zombies"),
    };
    return kHealthAssertions.contains(action);
}

bool ResultAggregator::specHasBusinessAssertion(const TestCaseSpec &spec) {
    for (const StepSpec &s : spec.steps) {
        if (s.action == QLatin1String("assert_document_contains_token")
            || s.action == QLatin1String("assert_file_nonempty")
            || s.action == QLatin1String("assert_visual_match")
            || s.action == QLatin1String("assert_menu_state")
            || s.action == QLatin1String("assert_mock_http_hit")
            || s.action == QLatin1String("assert_download_sha256")
            || s.action == QLatin1String("save_document_to_task_dir")
            || s.action == QLatin1String("close_and_reopen_document")
            || s.action == QLatin1String("export_secondary_format")
            || s.action == QLatin1String("stress_hotkey_burst")
            || s.action == QLatin1String("stress_approved_controls")) {
            return true;
        }
        if (s.action == QLatin1String("assert_visible")
            && !s.params.value(QLatin1String("reference_image")).toString().trimmed().isEmpty()) {
            return true;
        }
        if ((s.action == QLatin1String("hotkey")
             || s.action == QLatin1String("click")
             || s.action == QLatin1String("type_text")
             || s.action == QLatin1String("type_unique_token"))
            && (s.params.value(QLatin1String("require_observable_effect")).toBool(false)
                || s.params.value(QLatin1String("expect_title_change")).toBool(false)
                || !s.params.value(QLatin1String("expected_title_regex")).toString().trimmed().isEmpty())) {
            return true;
        }
    }
    return false;
}

bool ResultAggregator::requiresBusinessActionAndAssertion(const CaseResult &cr, const TestCaseSpec *spec) {
    if (cr.caseId.startsWith(QLatin1String("BASE-"))) {
        return false;
    }
    // AI-planned / doc-derived / runtime-expanded cases ALWAYS require dispatched interaction + business assertion
    if (cr.source == CaseSource::AiPlanned
        || cr.source == CaseSource::AiRuntimeExpanded
        || cr.caseId.startsWith(QLatin1String("TC-DOC-"))
        || cr.caseId.startsWith(QLatin1String("TC-AI-"))
        || cr.caseId.startsWith(QLatin1String("TC-UI-"))
        || cr.caseId.startsWith(QLatin1String("TC-LIFE-"))) {
        return true;
    }
    if (cr.category == CategoryId::Interaction || cr.category == CategoryId::Stress) {
        return true;
    }
    if (cr.category == CategoryId::Network) {
        if (spec) {
            for (const StepSpec &s : spec->steps) {
                if (s.action == QLatin1String("scan_task_listening_ports")) return false;
            }
        }
        return true;
    }
    return false;
}

bool ResultAggregator::applySemanticPassGuard(CaseResult *cr, const TestCaseSpec *spec, bool isLegacyReport) {
    if (!cr || cr->status != CaseStatus::Pass) {
        return false;
    }
    // Legacy Schema 0.2 reports did not record dispatch_status or verification_status; preserve their read-only counts.
    if (isLegacyReport) {
        return false;
    }

    // Item #2 (F6): TC-OFF-004 (or any visual-baseline render case) MUST NOT pass purely on non-blank frame!
    const bool isOff004 = (cr->caseId == QLatin1String("TC-OFF-004"));
    if (isOff004) {
        bool hasVisualBaseline = false;
        if (spec) {
            for (const StepSpec &s : spec->steps) {
                if (s.action == QLatin1String("assert_visual_match")
                    || (s.action == QLatin1String("assert_visible")
                        && !s.params.value(QLatin1String("reference_image")).toString().trimmed().isEmpty())) {
                    hasVisualBaseline = true;
                    break;
                }
            }
        } else {
            hasVisualBaseline = cr->detail.contains(QLatin1String("Visual match passed"), Qt::CaseInsensitive)
                || cr->detail.contains(QLatin1String("ssim="), Qt::CaseInsensitive);
        }
        if (!hasVisualBaseline) {
            cr->status = CaseStatus::Blocked;
            cr->verificationStatus = VerificationStatus::NotApplicable;
            cr->reasonCode = QStringLiteral("REFERENCE_IMAGE_MISSING");
            cr->attribution = FailureAttribution::TestDesign;
            return true;
        }
    }

    // Item #1: Unverified assertion can NEVER be PASS (replaces arbitrary 50ms threshold!)
    if (cr->verificationStatus == VerificationStatus::Unverified) {
        cr->status = CaseStatus::DispatchedUnverified;
        if (cr->reasonCode.isEmpty()) cr->reasonCode = QStringLiteral("NO_BUSINESS_ASSERTION");
        if (cr->attribution == FailureAttribution::None) cr->attribution = FailureAttribution::TestDesign;
        return true;
    }

    // Item #1: Functional cases MUST have at least one DISPATCHED interaction AND >=1 VERIFIED business assertion
    if (requiresBusinessActionAndAssertion(*cr, spec)) {
        if (cr->dispatchStatus != DispatchStatus::Dispatched) {
            cr->status = CaseStatus::DispatchedUnverified;
            cr->verificationStatus = VerificationStatus::Unverified;
            cr->reasonCode = QStringLiteral("NO_ACTION_DISPATCHED");
            cr->attribution = FailureAttribution::TestDesign;
            return true;
        }
        const bool detailIsHealthOnly =
            cr->detail.contains(QLatin1String("alive business process"), Qt::CaseInsensitive)
            || cr->detail.startsWith(QLatin1String("Non-blank ("), Qt::CaseInsensitive)
            || cr->detail.contains(QLatin1String("EWMH _NET_WM_PING"), Qt::CaseInsensitive);
        const bool specLacksBiz = (spec != nullptr && !specHasBusinessAssertion(*spec));
        if (!cr->businessAssertionVerified && (specLacksBiz || detailIsHealthOnly)) {
            cr->status = CaseStatus::DispatchedUnverified;
            cr->verificationStatus = VerificationStatus::Unverified;
            cr->reasonCode = QStringLiteral("NO_BUSINESS_ASSERTION");
            cr->attribution = FailureAttribution::TestDesign;
            return true;
        }
    }
    return false;
}

bool ResultAggregator::applyFastPassNoEvidenceGuard(CaseResult *cr, bool requireEvidenceForFastRuntime) {
    Q_UNUSED(requireEvidenceForFastRuntime);
    return applySemanticPassGuard(cr, nullptr, false);
}

AggregatedSummary ResultAggregator::aggregate(const RunResult &run) {
    AggregatedSummary out;
    out.lowCoverageVerdictThreshold = (run.lowCoverageVerdictThreshold > 0.0 && run.lowCoverageVerdictThreshold <= 1.0)
        ? run.lowCoverageVerdictThreshold
        : 0.50;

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

    QHash<QString, const TestCaseSpec *> planSpecById;
    for (const TestCaseSpec &sp : run.plan.cases) {
        planSpecById.insert(sp.caseId, &sp);
    }

    QHash<QString, BlockReasonRank> blockRankMap;
    const QList<CaseResult> alignedCases = run.preflightBlocked ? run.cases : buildAlignedCaseResults(run);
    for (CaseResult cr : alignedCases) {
        // Apply Item #1 & #2 semantic anti-no-action-PASS guard unconditionally (no 50ms heuristic!)
        (void)applySemanticPassGuard(&cr, planSpecById.value(cr.caseId, nullptr), run.isLegacyReport);

        tallyBucket(&out.overallTotal, cr);

        if (isDynamicSource(cr.source)) {
            tallyBucket(&out.dynamicTotal, cr);
            tallyBucket(&out.dynamicByCategory[cr.category], cr);
            tallyBucket(&out.dynamicBySeverity[cr.severity], cr);
        } else {
            tallyBucket(&out.fixedTotal, cr);
            tallyBucket(&out.fixedByCategory[cr.category], cr);
            tallyBucket(&out.fixedBySeverity[cr.severity], cr);
            if (cr.source == CaseSource::AiPlanned) {
                tallyBucket(&out.aiPlannedTotal, cr);
            } else {
                tallyBucket(&out.fixedSourceTotal, cr);
            }
        }

        const bool userExcl = isUserExcludedSkip(cr);
        const bool isIncompleteNonPass =
            (cr.status == CaseStatus::Blocked
             || cr.status == CaseStatus::DispatchedUnverified
             || cr.status == CaseStatus::NotSupported
             || cr.status == CaseStatus::EnvBlocked
             || (cr.status == CaseStatus::Skip && !userExcl));
        if (isIncompleteNonPass) {
            if (cr.required) out.requiredIncompleteCount += 1;
            else out.optionalIncompleteCount += 1;

            // Aggregate block / non-pass root causes (excluding user-filtered skips)
            const QString rc = cr.reasonCode.trimmed().isEmpty()
                ? toString(cr.status)
                : cr.reasonCode.trimmed();
            const QString rankKey = QStringLiteral("%1|%2|%3")
                                        .arg(rc, toString(cr.attribution), cr.rootCauseCase);
            auto it = blockRankMap.find(rankKey);
            if (it == blockRankMap.end()) {
                BlockReasonRank br;
                br.reasonCode = rc;
                br.attribution = cr.attribution;
                br.rootCauseCase = cr.rootCauseCase;
                br.count = 1;
                blockRankMap.insert(rankKey, br);
            } else {
                it.value().count += 1;
            }
        }
        if (cr.status == CaseStatus::Pass || cr.status == CaseStatus::Fail) {
            out.totalExecutedCases += 1;
        }
    }

    // Sort top 3 block reasons deterministically (count desc, reason_code asc)
    QList<BlockReasonRank> allRanks = blockRankMap.values();
    std::sort(allRanks.begin(), allRanks.end(), [](const BlockReasonRank &a, const BlockReasonRank &b) {
        if (a.count != b.count) return a.count > b.count;
        return a.reasonCode < b.reasonCode;
    });
    for (int i = 0; i < allRanks.size() && i < 3; ++i) {
        out.topBlockReasons.append(allRanks[i]);
    }

    // Unique defect counting by defect_id — ONLY APP-attributed defects count as application defects!
    QSet<QString> seenDefects;
    for (const auto &d : run.defects) {
        if (d.defectId.isEmpty() || seenDefects.contains(d.defectId)) continue;
        seenDefects.insert(d.defectId);
        const FailureAttribution effAttr = (d.attribution == FailureAttribution::None)
            ? FailureAttribution::App
            : d.attribution;
        out.defectsByAttribution[effAttr] += 1;
        if (effAttr == FailureAttribution::App) {
            out.totalUniqueDefects += 1;
            out.defectsBySeverity[d.defectSeverity] += 1;
        }
    }

    // Three-tier denominator metrics (Review-7 #1 & #2): planned -> applicable -> selected
    out.plannedCount = out.overallTotal.planned;
    out.applicableCount = out.overallTotal.applicable;
    out.userExcludedCount = out.overallTotal.userExcluded;
    out.selectedCount = out.overallTotal.selected;
    out.actualExecutionCount = out.overallTotal.executed; // PASS + FAIL
    out.effectiveVerificationCount = out.overallTotal.verifiedPass;

    if (out.selectedCount > 0) {
        out.hasActualExecutionRate = true;
        out.actualExecutionRate = static_cast<double>(out.actualExecutionCount) / static_cast<double>(out.selectedCount);
        out.hasEffectiveVerificationRate = true;
        out.effectiveVerificationRate = static_cast<double>(out.effectiveVerificationCount) / static_cast<double>(out.selectedCount);
    }
    out.actualExecutionRateText = formatRatio(out.actualExecutionCount, out.selectedCount);
    out.effectiveVerificationRateText = formatRatio(out.effectiveVerificationCount, out.selectedCount);

    // Secondary legacy rates preserved for backward compatibility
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

    // Verdict priority (Review-7 Schema 0.3 + Follow-up Item #7):
    // PREFLIGHT_BLOCKED > FAIL > ENV_BLOCKED > INCOMPLETE_LOW_COVERAGE > INCOMPLETE > CONDITIONAL_PASS > PASS
    const int totalFail = out.overallTotal.fail;
    const bool isFatalEnv = run.fatalEnvBlocked
        || (out.overallTotal.envBlocked > 0 && out.actualExecutionCount == 0);
    const bool isLowCoverageCompleted =
        (run.runStatus == RunStatus::Completed)
        && (run.runAnomaly
            || (out.selectedCount > 0
                && out.actualExecutionCount > 0
                && out.actualExecutionRate < out.lowCoverageVerdictThreshold)
            || (out.selectedCount > 0
                && out.actualExecutionCount == 0
                && (out.overallTotal.dispatchedUnverified > 0 || out.overallTotal.notSupported > 0)));

    if (run.preflightBlocked) {
        out.verdict = Verdict::PreflightBlocked;
        const FailureAttribution pAttr = (run.preflightBlockAttribution != FailureAttribution::None)
            ? run.preflightBlockAttribution
            : FailureAttribution::Env;
        out.verdictReason = QStringLiteral("[%1] %2")
            .arg(toString(pAttr),
                 run.preflightBlockReason.isEmpty()
                     ? QStringLiteral("Preflight check blocked before test execution")
                     : run.preflightBlockReason);
    } else if (totalFail > 0 || run.appCrashed) {
        out.verdict = Verdict::Fail;
        out.verdictReason = QStringLiteral("Detected %1 failed case(s)%2")
            .arg(totalFail)
            .arg(run.appCrashed ? QStringLiteral(" and confirmed application crash") : QString());
    } else if (isFatalEnv) {
        out.verdict = Verdict::EnvBlocked;
        out.verdictReason = run.fatalEnvReason.isEmpty()
            ? QStringLiteral("Fatal environment/framework block (%1 env-blocked case(s))").arg(out.overallTotal.envBlocked)
            : QStringLiteral("Fatal environment block: %1").arg(run.fatalEnvReason);
    } else if (isLowCoverageCompleted) {
        out.verdict = Verdict::IncompleteLowCoverage;
        QStringList reasons;
        if (run.runAnomaly) {
            reasons.append(QStringLiteral("run_anomaly=%1").arg(
                run.runAnomalyReason.isEmpty() ? QStringLiteral("CIRCUIT_OPEN") : run.runAnomalyReason));
        }
        reasons.append(QStringLiteral("actual_execution=%1 (<%2%)")
                           .arg(out.actualExecutionRateText)
                           .arg(out.lowCoverageVerdictThreshold * 100.0, 0, 'f', 0));
        if (!out.topBlockReasons.isEmpty()) {
            QStringList topStrs;
            for (const auto &br : out.topBlockReasons) {
                topStrs.append(QStringLiteral("%1(%2)").arg(br.reasonCode).arg(br.count));
            }
            reasons.append(QStringLiteral("top_blockers=[%1]").arg(topStrs.join(QStringLiteral(", "))));
        }
        out.verdictReason = reasons.join(QStringLiteral("; "));
    } else if (run.runStatus != RunStatus::Completed
               || run.cleanupStatus == CleanupStatus::Failed
               || out.requiredIncompleteCount > 0
               || run.missingRequiredEvidence
               || out.selectedCount == 0
               || out.totalExecutedCases == 0) {
        out.verdict = Verdict::Incomplete;
        QStringList reasons;
        if (run.runStatus != RunStatus::Completed) reasons.append(QStringLiteral("run_status=%1").arg(toString(run.runStatus)));
        if (run.cleanupStatus == CleanupStatus::Failed) reasons.append(QStringLiteral("cleanup_status=FAILED"));
        if (out.requiredIncompleteCount > 0) reasons.append(QStringLiteral("required_incomplete=%1").arg(out.requiredIncompleteCount));
        if (run.missingRequiredEvidence) reasons.append(QStringLiteral("missing_required_evidence"));
        if (out.totalExecutedCases == 0) reasons.append(QStringLiteral("no_executed_assertions"));
        out.verdictReason = reasons.join(QStringLiteral("; "));
    } else if (out.optionalIncompleteCount > 0
               || out.overallTotal.dispatchedUnverified > 0
               || out.overallTotal.notSupported > 0
               || out.overallTotal.envBlocked > 0
               || run.explorationStoppedEarly
               || !run.warnings.isEmpty()) {
        out.verdict = Verdict::ConditionalPass;
        QStringList reasons;
        if (out.optionalIncompleteCount > 0) reasons.append(QStringLiteral("optional_unexecuted=%1").arg(out.optionalIncompleteCount));
        if (out.overallTotal.dispatchedUnverified > 0) reasons.append(QStringLiteral("dispatched_unverified=%1").arg(out.overallTotal.dispatchedUnverified));
        if (out.overallTotal.notSupported > 0) reasons.append(QStringLiteral("not_supported=%1").arg(out.overallTotal.notSupported));
        if (out.overallTotal.envBlocked > 0) reasons.append(QStringLiteral("env_blocked=%1").arg(out.overallTotal.envBlocked));
        if (run.explorationStoppedEarly) reasons.append(QStringLiteral("exploration_stopped_early"));
        if (!run.warnings.isEmpty()) reasons.append(QStringLiteral("warnings=%1").arg(run.warnings.size()));
        out.verdictReason = reasons.join(QStringLiteral("; "));
    } else {
        out.verdict = Verdict::Pass;
        out.verdictReason = out.userExcludedCount > 0
            ? QStringLiteral("All %1 selected case(s) passed (%2 user-excluded)").arg(out.selectedCount).arg(out.userExcludedCount)
            : QStringLiteral("All selected applicable cases passed with complete evidence and clean teardown");
    }

    return out;
}

} // namespace wv
