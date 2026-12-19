#include "report/run_result_loader.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

namespace wv {

namespace {

QStringList parseStringList(const QJsonArray &arr) {
    QStringList out;
    out.reserve(arr.size());
    for (const QJsonValue &v : arr) {
        out.append(v.toString());
    }
    return out;
}

} // namespace

bool RunResultLoader::loadFromReportDir(const QString &reportDir,
                                        RunResult *out,
                                        QString *errorOut) {
    if (out) *out = RunResult{};
    if (errorOut) errorOut->clear();

    const QString resultPath = QDir::cleanPath(reportDir) + QStringLiteral("/result.json");
    QFile f(resultPath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) {
            *errorOut = QStringLiteral("Cannot open result.json at %1: %2").arg(resultPath, f.errorString());
        }
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) {
            *errorOut = QStringLiteral("Invalid JSON in %1: %2").arg(resultPath, pe.errorString());
        }
        return false;
    }
    return loadFromJson(doc.object(), out, errorOut);
}

bool RunResultLoader::loadFromJson(const QJsonObject &rootObj,
                                   RunResult *out,
                                   QString *errorOut) {
    if (out) *out = RunResult{};
    if (errorOut) errorOut->clear();
    if (rootObj.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Empty result JSON object");
        return false;
    }

    RunResult r;
    const QString rawSchema = rootObj.value(QLatin1String("schema_version")).toString().trimmed();
    const bool isLegacy02 = rawSchema.isEmpty() || rawSchema == QLatin1String("0.2") || rawSchema.startsWith(QLatin1String("0.1"));
    r.schemaVersion = isLegacy02 ? QStringLiteral("0.3") : rawSchema;
    r.isLegacyReport = isLegacy02;
    if (isLegacy02) {
        r.legacySchemaVersion = rawSchema.isEmpty() ? QStringLiteral("0.2") : rawSchema;
    }

    r.runId = rootObj.value(QLatin1String("run_id")).toString();
    r.entryId = rootObj.value(QLatin1String("entry_id")).toString();
    r.appName = rootObj.value(QLatin1String("app_name")).toString();
    r.appVersion = rootObj.value(QLatin1String("app_version")).toString();
    r.startedAtIso = rootObj.value(QLatin1String("started_at")).toString();
    r.finishedAtIso = rootObj.value(QLatin1String("finished_at")).toString();
    r.durationMs = static_cast<qint64>(rootObj.value(QLatin1String("duration_ms")).toDouble(0.0));
    r.displayMode = rootObj.value(QLatin1String("display_mode")).toString(QStringLiteral("headless_xvfb"));
    r.targetPlatform = rootObj.value(QLatin1String("target_platform")).toString(QStringLiteral("WINE"));
    r.executionMode = rootObj.value(QLatin1String("execution_mode")).toString();
    r.traceEnabled = rootObj.value(QLatin1String("trace_enabled")).toBool(false);
    r.aiEnabled = rootObj.value(QLatin1String("ai_enabled")).toBool(false);
    r.aiModel = rootObj.value(QLatin1String("ai_model")).toString();
    r.loginStrategy = rootObj.value(QLatin1String("login_strategy")).toString(QStringLiteral("skip"));
    r.verificationScope = rootObj.value(QLatin1String("verification_scope")).toObject();
    r.cleanupDetail = rootObj.value(QLatin1String("cleanup_detail")).toString();
    r.warnings = parseStringList(rootObj.value(QLatin1String("warnings")).toArray());
    r.evidenceIndex = rootObj.value(QLatin1String("evidence_index")).toObject();
    r.aiDocAuthoring = rootObj.value(QLatin1String("ai_doc_authoring")).toObject();
    r.aiExploration = rootObj.value(QLatin1String("ai_exploration")).toObject();
    r.aiDiagnostics = rootObj.value(QLatin1String("ai_diagnostics")).toObject();
    r.stressStepResults = rootObj.value(QLatin1String("stress_step_results")).toArray();
    r.startupErrorLogExcerpt = rootObj.value(QLatin1String("startup_error_log_excerpt")).toString();
    r.appStdoutExcerpt = rootObj.value(QLatin1String("app_stdout_excerpt")).toString();
    r.runAnomaly = rootObj.value(QLatin1String("run_anomaly")).toBool(false);
    r.runAnomalyReason = rootObj.value(QLatin1String("run_anomaly_reason")).toString();
    r.fatalEnvBlocked = rootObj.value(QLatin1String("fatal_env_blocked")).toBool(false);
    r.fatalEnvReason = rootObj.value(QLatin1String("fatal_env_reason")).toString();
    r.preflightBlocked = rootObj.value(QLatin1String("preflight_blocked")).toBool(false);
    r.preflightBlockReason = rootObj.value(QLatin1String("preflight_block_reason")).toString();
    (void)parseFailureAttribution(rootObj.value(QLatin1String("preflight_block_attribution")).toString(),
                                  &r.preflightBlockAttribution);
    r.packageDefectAdvice = rootObj.value(QLatin1String("package_defect_advice")).toString();
    r.capabilityReport = rootObj.value(QLatin1String("capability_report")).toObject();
    r.planPhases = rootObj.value(QLatin1String("plan_phases")).toObject();

    Intensity inten = Intensity::Low;
    if (parseIntensity(rootObj.value(QLatin1String("intensity")).toString(), &inten)) {
        r.intensity = inten;
    }
    RunStatus rs = RunStatus::Completed;
    if (parseRunStatus(rootObj.value(QLatin1String("run_status")).toString(), &rs)) {
        r.runStatus = rs;
    }
    CleanupStatus cs = CleanupStatus::Ok;
    if (parseCleanupStatus(rootObj.value(QLatin1String("cleanup_status")).toString(), &cs)) {
        r.cleanupStatus = cs;
    }

    const QJsonObject envObj = rootObj.value(QLatin1String("host_env")).toObject();
    r.hostEnv.osPrettyName = envObj.value(QLatin1String("os_pretty_name")).toString();
    r.hostEnv.kernelRelease = envObj.value(QLatin1String("kernel_release")).toString();
    r.hostEnv.cpuModel = envObj.value(QLatin1String("cpu_model")).toString();
    r.hostEnv.hostArch = envObj.value(QLatin1String("host_arch")).toString();
    r.hostEnv.dpkgArch = envObj.value(QLatin1String("dpkg_arch")).toString();
    r.hostEnv.totalMemoryMiB = static_cast<quint64>(envObj.value(QLatin1String("total_memory_mib")).toDouble(0.0));
    r.hostEnv.translator = envObj.value(QLatin1String("translator")).toString();
    r.hostEnv.gpuInfo = envObj.value(QLatin1String("gpu_info")).toString();
    r.hostEnv.systemWinePath = envObj.value(QLatin1String("system_wine_path")).toString();
    r.hostEnv.systemWineVersion = envObj.value(QLatin1String("system_wine_version")).toString();
    r.hostEnv.effectiveWinePath = envObj.value(QLatin1String("effective_wine_path")).toString(r.hostEnv.systemWinePath);
    r.hostEnv.effectiveWineVersion = envObj.value(QLatin1String("effective_wine_version")).toString(r.hostEnv.systemWineVersion);
    r.hostEnv.effectiveWineSource = envObj.value(QLatin1String("effective_wine_source")).toString(QStringLiteral("system_default"));
    r.hostEnv.userNamespaceReady = envObj.value(QLatin1String("user_namespace_ready")).toBool(false);

    const QJsonObject telObj = rootObj.value(QLatin1String("telemetry")).toObject();
    if (!telObj.isEmpty()) {
        r.telemetry.effectiveReadyTimeoutMs = telObj.value(QLatin1String("effective_ready_timeout_ms")).toInt(0);
        r.telemetry.readyTimeoutSource = telObj.value(QLatin1String("ready_timeout_source")).toString();
        auto parsePhase = [](const QJsonObject &po, const QString &defName) -> TelemetryPhaseSummary {
            TelemetryPhaseSummary ph;
            ph.phaseName = po.value(QLatin1String("phase")).toString(defName);
            ph.samplesCollected = po.value(QLatin1String("samples_collected")).toInt(0);
            if (!po.value(QLatin1String("peak_rss_mib")).isNull() && po.contains(QLatin1String("peak_rss_mib"))) {
                ph.hasRss = true;
                ph.peakRssMiB = po.value(QLatin1String("peak_rss_mib")).toDouble(0.0);
            }
            if (!po.value(QLatin1String("peak_pss_mib")).isNull() && po.contains(QLatin1String("peak_pss_mib"))) {
                ph.hasPss = true;
                ph.peakPssMiB = po.value(QLatin1String("peak_pss_mib")).toDouble(0.0);
            }
            if (!po.value(QLatin1String("peak_cpu_percent")).isNull() && po.contains(QLatin1String("peak_cpu_percent"))) {
                ph.hasCpu = true;
                ph.peakCpuPercent = po.value(QLatin1String("peak_cpu_percent")).toDouble(0.0);
            }
            ph.memoryTrend = po.value(QLatin1String("memory_trend")).toString(QStringLiteral("insufficient_samples"));
            ph.highCpuObserved = po.value(QLatin1String("high_cpu_observed")).toBool(false);
            return ph;
        };
        if (telObj.contains(QLatin1String("steady_baseline"))) {
            r.telemetry.steadyBaseline = parsePhase(telObj.value(QLatin1String("steady_baseline")).toObject(),
                                                    QStringLiteral("steady_baseline"));
        }
        if (telObj.contains(QLatin1String("active_operation"))) {
            r.telemetry.activeOperation = parsePhase(telObj.value(QLatin1String("active_operation")).toObject(),
                                                     QStringLiteral("active_operation"));
        }
    }

    const QJsonObject manObj = rootObj.value(QLatin1String("manifest")).toObject();
    r.manifest.debPackage = manObj.value(QLatin1String("deb_package")).toString();
    r.manifest.debVersion = manObj.value(QLatin1String("deb_version")).toString();
    r.manifest.inputPath = manObj.value(QLatin1String("input_path")).toString();
    r.manifest.inputType = manObj.value(QLatin1String("input_type")).toString();
    r.manifest.inputSha256 = manObj.value(QLatin1String("input_sha256")).toString();

    const QJsonObject planObj = rootObj.value(QLatin1String("plan")).toObject();
    r.plan.appProfile = planObj.value(QLatin1String("app_profile")).toString();
    r.plan.profileDisplayName = planObj.value(QLatin1String("profile_display_name")).toString();
    r.plan.templateVersion = planObj.value(QLatin1String("template_version")).toString();
    LifecycleType lc = LifecycleType::Gui;
    if (parseLifecycleType(planObj.value(QLatin1String("lifecycle")).toString(), &lc)) {
        r.plan.lifecycle = lc;
    }
    // Parse frozen plan.cases steps & metadata so semantic pass guard and M3 Windows replay preserve exact plan contract!
    r.plan.effectiveOverrides = planObj.value(QLatin1String("effective_overrides")).toObject();
    const QJsonObject thObj = planObj.value(QLatin1String("thresholds")).toObject();
    if (!thObj.isEmpty()) {
        if (thObj.contains(QLatin1String("ready_timeout_ms"))) r.plan.thresholds.readyTimeoutMs = thObj.value(QLatin1String("ready_timeout_ms")).toInt(r.plan.thresholds.readyTimeoutMs);
        if (thObj.contains(QLatin1String("cross_arch_ready_timeout_ms"))) r.plan.thresholds.crossArchReadyTimeoutMs = thObj.value(QLatin1String("cross_arch_ready_timeout_ms")).toInt(r.plan.thresholds.crossArchReadyTimeoutMs);
        if (thObj.contains(QLatin1String("stable_window_ms"))) r.plan.thresholds.stableWindowMs = thObj.value(QLatin1String("stable_window_ms")).toInt(r.plan.thresholds.stableWindowMs);
        if (thObj.contains(QLatin1String("anr_timeout_ms"))) r.plan.thresholds.anrTimeoutMs = thObj.value(QLatin1String("anr_timeout_ms")).toInt(r.plan.thresholds.anrTimeoutMs);
        if (thObj.contains(QLatin1String("graceful_exit_timeout_ms"))) r.plan.thresholds.gracefulExitTimeoutMs = thObj.value(QLatin1String("graceful_exit_timeout_ms")).toInt(r.plan.thresholds.gracefulExitTimeoutMs);
        if (thObj.contains(QLatin1String("max_auto_relaunch"))) r.plan.thresholds.maxAutoRelaunch = thObj.value(QLatin1String("max_auto_relaunch")).toInt(r.plan.thresholds.maxAutoRelaunch);
    }
    QHash<QString, TestCaseSpec> planSpecById;
    for (const QJsonValue &pv : planObj.value(QLatin1String("cases")).toArray()) {
        if (!pv.isObject()) continue;
        const QJsonObject po = pv.toObject();
        TestCaseSpec sp;
        sp.caseId = po.value(QLatin1String("case_id")).toString();
        sp.name = po.value(QLatin1String("name")).toString();
        (void)parseCategoryId(po.value(QLatin1String("category_id")).toString(), &sp.category);
        (void)parseSeverity(po.value(QLatin1String("severity")).toString(), &sp.severity);
        sp.required = po.value(QLatin1String("required")).toBool(true);
        (void)parseCaseSource(po.value(QLatin1String("source")).toString(), &sp.source);
        (void)parseIntensity(po.value(QLatin1String("intensity")).toString(), &sp.intensity);
        sp.dependsOn = parseStringList(po.value(QLatin1String("depends_on")).toArray());
        sp.platforms = parseStringList(po.value(QLatin1String("platforms")).toArray());
        sp.requiresCaps = parseStringList(po.value(QLatin1String("requires")).toArray());
        sp.preconditions = parseStringList(po.value(QLatin1String("preconditions")).toArray());
        for (const QJsonValue &sv : po.value(QLatin1String("steps")).toArray()) {
            if (!sv.isObject()) continue;
            const QJsonObject so = sv.toObject();
            StepSpec st;
            st.id = so.value(QLatin1String("id")).toString();
            st.action = so.value(QLatin1String("action")).toString();
            st.params = so.value(QLatin1String("params")).isObject() ? so.value(QLatin1String("params")).toObject() : so;
            sp.steps.append(st);
        }
        if (!sp.caseId.isEmpty()) {
            planSpecById.insert(sp.caseId, sp);
            r.plan.cases.append(sp);
        }
    }

    const QJsonObject sumObj = rootObj.value(QLatin1String("summary")).toObject();
    if (sumObj.contains(QLatin1String("low_coverage_verdict_threshold"))) {
        r.lowCoverageVerdictThreshold = sumObj.value(QLatin1String("low_coverage_verdict_threshold")).toDouble(0.50);
    }

    // Load cases (preserving legacy 0.2 rows without mutating disk files)
    const QJsonArray casesArr = rootObj.value(QLatin1String("cases")).toArray();
    r.cases.reserve(casesArr.size());
    for (const QJsonValue &cv : casesArr) {
        if (!cv.isObject()) continue;
        const QJsonObject co = cv.toObject();
        CaseResult cr;
        cr.caseId = co.value(QLatin1String("case_id")).toString();
        cr.name = co.value(QLatin1String("name")).toString();
        (void)parseCategoryId(co.value(QLatin1String("category_id")).toString(), &cr.category);
        (void)parseSeverity(co.value(QLatin1String("severity")).toString(), &cr.severity);
        cr.required = co.value(QLatin1String("required")).toBool(true);
        (void)parseCaseSource(co.value(QLatin1String("source")).toString(), &cr.source);
        (void)parseCaseStatus(co.value(QLatin1String("status")).toString(), &cr.status);
        (void)parseDispatchStatus(co.value(QLatin1String("dispatch_status")).toString(), &cr.dispatchStatus);
        (void)parseVerificationStatus(co.value(QLatin1String("verification_status")).toString(), &cr.verificationStatus);
        (void)parseFailureAttribution(co.value(QLatin1String("attribution")).toString(), &cr.attribution);
        cr.businessAssertionVerified = co.value(QLatin1String("business_assertion_verified")).toBool(false);
        cr.userExcluded = co.value(QLatin1String("user_excluded")).toBool(false);
        cr.reasonCode = co.value(QLatin1String("reason_code")).toString();
        cr.rootCauseCase = co.value(QLatin1String("root_cause_case")).toString();
        cr.rootCauseStep = co.value(QLatin1String("root_cause_step")).toString();
        cr.locatorUsed = co.value(QLatin1String("locator_used")).toString();
        cr.locatorConfidence = co.value(QLatin1String("locator_confidence")).toDouble(0.0);
        cr.detail = co.value(QLatin1String("detail")).toString();
        cr.durationMs = static_cast<qint64>(co.value(QLatin1String("duration_ms")).toDouble(0.0));
        cr.assertionsPassed = co.value(QLatin1String("assertions_passed")).toInt(0);
        cr.assertionsFailed = co.value(QLatin1String("assertions_failed")).toInt(0);
        cr.evidencePaths = parseStringList(co.value(QLatin1String("evidence_paths")).toArray());
        if (cr.evidencePaths.isEmpty() && co.value(QLatin1String("evidence")).isArray()) {
            cr.evidencePaths = parseStringList(co.value(QLatin1String("evidence")).toArray());
        }
        // Apply Item #1 & #2 semantic pass guard to loaded Schema 0.3 cases so UI & replay match summary!
        const auto pit = planSpecById.constFind(cr.caseId);
        (void)ResultAggregator::applySemanticPassGuard(
            &cr, (pit != planSpecById.constEnd()) ? &pit.value() : nullptr, r.isLegacyReport);
        r.cases.append(cr);
    }

    // Load defects
    const QJsonArray defArr = rootObj.value(QLatin1String("defects")).toArray();
    r.defects.reserve(defArr.size());
    for (const QJsonValue &dv : defArr) {
        if (!dv.isObject()) continue;
        const QJsonObject d = dv.toObject();
        DefectRecord dr;
        dr.defectId = d.value(QLatin1String("defect_id")).toString();
        (void)parseSeverity(d.value(QLatin1String("defect_severity")).toString(), &dr.defectSeverity);
        if (d.contains(QLatin1String("attribution"))) {
            (void)parseFailureAttribution(d.value(QLatin1String("attribution")).toString(), &dr.attribution);
        } else {
            dr.attribution = FailureAttribution::App;
        }
        dr.reasonCode = d.value(QLatin1String("reason_code")).toString();
        dr.caseIds = parseStringList(d.value(QLatin1String("case_ids")).toArray());
        dr.stepId = d.value(QLatin1String("step_id")).toString();
        dr.impact = d.value(QLatin1String("impact")).toString();
        dr.severityReason = d.value(QLatin1String("severity_reason")).toString();
        dr.expected = d.value(QLatin1String("expected")).toString();
        dr.observed = d.value(QLatin1String("observed")).toString();
        dr.backtrace = d.value(QLatin1String("backtrace")).toString();
        dr.evidencePaths = parseStringList(d.value(QLatin1String("evidence_paths")).toArray());
        r.defects.append(dr);
    }

    // Recompute authoritative Schema 0.3 summary metrics (including legacy 0.2 actual_execution_rate = (PASS+FAIL)/selected)
    r.summary = ResultAggregator::aggregate(r);

    if (out) *out = r;
    return true;
}

} // namespace wv
