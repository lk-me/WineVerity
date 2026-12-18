#include "regression/regression_pack.h"

#include "report/archive_validator.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSet>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace wv {

namespace {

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

QString sha256Hex(const QByteArray &data) {
    return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

quint64 deterministicSeed(const QString &key) {
    const QByteArray h = QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256);
    quint64 v = 0;
    for (int i = 0; i < 8 && i < h.size(); ++i) {
        v = (v << 8) | static_cast<unsigned char>(h[i]);
    }
    return (v == 0) ? 0x5756524547ULL : v;
}

bool copyDirectoryRecursive(const QString &srcDir, const QString &dstDir, QString *errOut) {
    QDir src(srcDir);
    if (!src.exists()) {
        if (errOut) *errOut = QStringLiteral("Source directory does not exist: %1").arg(srcDir);
        return false;
    }
    if (!QDir().mkpath(dstDir)) {
        if (errOut) *errOut = QStringLiteral("Failed to create destination directory: %1").arg(dstDir);
        return false;
    }
    const QFileInfoList entries = src.entryInfoList(
        QDir::NoDotAndDotDot | QDir::AllEntries | QDir::Hidden);
    for (const QFileInfo &fi : entries) {
        const QString target = dstDir + QLatin1Char('/') + fi.fileName();
        if (fi.isDir()) {
            if (!copyDirectoryRecursive(fi.absoluteFilePath(), target, errOut)) {
                return false;
            }
        } else if (fi.isFile()) {
            if (QFile::exists(target)) QFile::remove(target);
            if (!QFile::copy(fi.absoluteFilePath(), target)) {
                if (errOut) {
                    *errOut = QStringLiteral("Failed to copy '%1' to '%2'")
                                  .arg(fi.absoluteFilePath(), target);
                }
                return false;
            }
        }
    }
    return true;
}

// Atomic JSON write via same-directory temp file + POSIX rename so existing pointers/indices
// are NEVER corrupted or left empty on failure (R1).
bool writeJsonAtomic(const QString &path, const QJsonObject &obj, QString *errOut) {
    const QFileInfo fi(path);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errOut) *errOut = QStringLiteral("Failed to create parent dir for %1").arg(path);
        return false;
    }
    const QString tmpPath = path + QStringLiteral(".tmp.")
                            + QUuid::createUuid().toString(QUuid::Id128).left(8);
    QFile f(tmpPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errOut) *errOut = QStringLiteral("Cannot open temp file %1 for writing").arg(tmpPath);
        return false;
    }
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size() || !f.flush()) {
        f.close();
        QFile::remove(tmpPath);
        if (errOut) *errOut = QStringLiteral("Short write on %1").arg(tmpPath);
        return false;
    }
    f.close();

    const QByteArray srcNative = QFile::encodeName(tmpPath);
    const QByteArray dstNative = QFile::encodeName(path);
    if (std::rename(srcNative.constData(), dstNative.constData()) != 0) {
        QFile::remove(tmpPath);
        if (errOut) *errOut = QStringLiteral("Atomic rename failed for %1").arg(path);
        return false;
    }
    return true;
}

bool readJsonFile(const QString &path, QJsonObject *objOut, QString *errOut) {
    if (objOut) *objOut = QJsonObject{};
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Cannot open %1").arg(path);
        return false;
    }
    QJsonParseError pe;
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) *errOut = QStringLiteral("Invalid JSON in %1: %2").arg(path, pe.errorString());
        return false;
    }
    if (objOut) *objOut = doc.object();
    return true;
}

bool isValidSha256Hex(const QString &hex) {
    if (hex.size() != 64) return false;
    for (const QChar ch : hex) {
        const bool ok = (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
                        || (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'))
                        || (ch >= QLatin1Char('A') && ch <= QLatin1Char('F'));
        if (!ok) return false;
    }
    return true;
}

bool isAllowedFixedStressAction(const QString &action) {
    static const QSet<QString> kAllowed = {
        QStringLiteral("stress_approved_controls"),
        QStringLiteral("stress_hotkey_burst"),
    };
    return kAllowed.contains(action);
}

bool isAllowedPostStressAction(const QString &action) {
    static const QSet<QString> kAllowed = {
        QStringLiteral("assert_business_process_alive"),
        QStringLiteral("assert_window_responsive"),
        QStringLiteral("assert_frame_not_blank"),
        QStringLiteral("capture_frame"),
        QStringLiteral("type_text"),
        QStringLiteral("type_unique_token"),
        QStringLiteral("hotkey"),
        QStringLiteral("save_document_to_task_dir"),
        QStringLiteral("close_and_reopen_document"),
        QStringLiteral("assert_document_contains_token"),
        QStringLiteral("assert_menu_state"),
        QStringLiteral("assert_file_nonempty"),
    };
    return kAllowed.contains(action);
}

} // namespace

QJsonObject SemanticControlTarget::toJson() const {
    QJsonObject o{
        {"name", name},
        {"role", role},
        {"class_name", className},
    };
    if (plannedCount > 0) {
        o.insert(QStringLiteral("planned_count"), plannedCount);
    }
    return o;
}

SemanticControlTarget SemanticControlTarget::fromJson(const QJsonObject &obj) {
    SemanticControlTarget t;
    t.name = obj.value(QLatin1String("name")).toString().trimmed();
    t.role = obj.value(QLatin1String("role")).toString().trimmed();
    t.className = obj.value(QLatin1String("class_name")).toString().trimmed();
    t.plannedCount = obj.value(QLatin1String("planned_count")).toInt(0);
    return t;
}

QJsonObject StressRecipeStep::toJson() const {
    QJsonArray targArr;
    for (const auto &t : semanticTargets) targArr.append(t.toJson());
    QJsonArray comboArr;
    for (const auto &c : hotkeyCombos) comboArr.append(toJsonArr(c));
    QJsonArray postArr;
    for (const auto &ps : postStressSteps) {
        QJsonObject po = ps.params;
        if (!ps.id.isEmpty()) po.insert(QStringLiteral("id"), ps.id);
        if (!ps.action.isEmpty()) po.insert(QStringLiteral("action"), ps.action);
        postArr.append(po);
    }
    QJsonObject obj{
        {"case_id", caseId},
        {"case_name", caseName},
        {"step_id", stepId},
        {"action", action},
        {"severity", toString(severity)},
        {"required", required},
        {"depends_on", toJsonArr(dependsOn)},
        {"requires", toJsonArr(requiresCaps)},
        {"preconditions", toJsonArr(preconditions)},
        {"step_timeout_ms", stepTimeoutMs},
        {"semantic_targets", targArr},
        {"combos", comboArr},
        {"rate_hz", rateHz},
        {"duration_ms", durationMs},
        {"planned_count", plannedCount},
        {"min_required_count", minRequiredCount},
        {"min_load_ratio", minLoadRatio},
        {"cooldown_observe_ms", cooldownObserveMs},
        {"stop_on_focus_loss", stopOnFocusLoss},
        {"post_stress_assertions", postArr},
    };
    if (!rawStressProfile.isEmpty()) {
        obj.insert(QStringLiteral("raw_stress_profile"), rawStressProfile);
    }
    if (!targetNameFilter.isEmpty()) {
        obj.insert(QStringLiteral("target_name_filter"), targetNameFilter);
    }
    if (!targetRoleFilter.isEmpty()) {
        obj.insert(QStringLiteral("target_role_filter"), targetRoleFilter);
    }
    if (!targetClassFilter.isEmpty()) {
        obj.insert(QStringLiteral("target_class_filter"), targetClassFilter);
    }
    return obj;
}

bool StressRecipeStep::fromJson(const QJsonObject &obj, StressRecipeStep *out, QString *errOut) {
    if (out) *out = StressRecipeStep{};
    if (errOut) errOut->clear();

    StressRecipeStep s;
    s.caseId = obj.value(QLatin1String("case_id")).toString().trimmed();
    s.caseName = obj.value(QLatin1String("case_name")).toString().trimmed();
    s.stepId = obj.value(QLatin1String("step_id")).toString(QStringLiteral("s1")).trimmed();
    s.action = obj.value(QLatin1String("action")).toString().trimmed();
    const QString sevStr = obj.value(QLatin1String("severity")).toString(QStringLiteral("P0"));
    if (!parseSeverity(sevStr, &s.severity)) {
        if (errOut) *errOut = QStringLiteral("Invalid severity '%1'").arg(sevStr);
        return false;
    }
    s.required = obj.value(QLatin1String("required")).toBool(false);
    s.dependsOn = readStrArr(obj, QStringLiteral("depends_on"));
    s.requiresCaps = readStrArr(obj, QStringLiteral("requires"));
    s.preconditions = readStrArr(obj, QStringLiteral("preconditions"));
    s.stepTimeoutMs = obj.value(QLatin1String("step_timeout_ms")).toInt(10000);
    s.rawStressProfile = obj.value(QLatin1String("raw_stress_profile")).toObject();
    s.targetNameFilter = obj.value(QLatin1String("target_name_filter")).toString().trimmed();
    s.targetRoleFilter = obj.value(QLatin1String("target_role_filter")).toString().trimmed();
    s.targetClassFilter = obj.value(QLatin1String("target_class_filter")).toString().trimmed();

    for (const QJsonValue &tv : obj.value(QLatin1String("semantic_targets")).toArray()) {
        if (tv.isObject()) s.semanticTargets.append(SemanticControlTarget::fromJson(tv.toObject()));
    }
    for (const QJsonValue &cv : obj.value(QLatin1String("combos")).toArray()) {
        if (!cv.isArray()) continue;
        QStringList combo;
        for (const QJsonValue &kv : cv.toArray()) {
            if (kv.isString() && !kv.toString().trimmed().isEmpty()) {
                combo.append(kv.toString().trimmed());
            }
        }
        if (!combo.isEmpty()) s.hotkeyCombos.append(combo);
    }

    s.rateHz = obj.value(QLatin1String("rate_hz")).toInt(10);
    s.durationMs = obj.value(QLatin1String("duration_ms")).toInt(3000);
    s.plannedCount = obj.value(QLatin1String("planned_count")).toInt(std::max(1, (s.rateHz * s.durationMs) / 1000));
    s.minLoadRatio = obj.value(QLatin1String("min_load_ratio")).toDouble(0.5);
    s.minRequiredCount = obj.value(QLatin1String("min_required_count")).toInt(
        std::max(1, static_cast<int>(std::ceil(static_cast<double>(s.plannedCount) * s.minLoadRatio))));
    s.cooldownObserveMs = obj.value(QLatin1String("cooldown_observe_ms")).toInt(5000);
    s.stopOnFocusLoss = obj.value(QLatin1String("stop_on_focus_loss")).toBool(true);

    for (const QJsonValue &pv : obj.value(QLatin1String("post_stress_assertions")).toArray()) {
        if (!pv.isObject()) continue;
        const QJsonObject po = pv.toObject();
        StepSpec ps;
        ps.id = po.value(QLatin1String("id")).toString().trimmed();
        ps.action = po.value(QLatin1String("action")).toString().trimmed();
        ps.params = po;
        s.postStressSteps.append(ps);
    }

    if (s.caseId.isEmpty() || s.action.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("StressRecipeStep requires non-empty case_id and action");
        return false;
    }
    if (out) *out = s;
    return true;
}

QJsonObject StressRecipe::toJson(bool includeDigest) const {
    QJsonArray stepArr;
    for (const auto &s : steps) stepArr.append(s.toJson());
    QJsonObject obj{
        {"schema_version", schemaVersion},
        {"artifact_type", QStringLiteral("stress_recipe")},
        {"recipe_id", recipeId},
        {"app_id", appId},
        {"entry_id", entryId},
        {"app_build", appBuild},
        {"app_profile", appProfile},
        {"source_run_id", sourceRunId},
        {"audit_status", auditStatus},
        {"allow_offline_replay", allowOfflineReplay},
        {"ai_generation_forbidden", aiGenerationForbidden},
        {"seed", QString::number(seed)},
        {"setup_preconditions", toJsonArr(setupPreconditions)},
        {"cleanup_policy", cleanupPolicy},
        {"steps", stepArr},
    };
    if (!staticPlanSha256.isEmpty()) {
        obj.insert(QStringLiteral("static_plan_sha256"), staticPlanSha256);
    }
    if (!dynamicPlanSha256.isEmpty()) {
        obj.insert(QStringLiteral("dynamic_plan_sha256"), dynamicPlanSha256);
    }
    if (!approvedScopeCaseIds.isEmpty()) {
        obj.insert(QStringLiteral("approved_scope_case_ids"), toJsonArr(approvedScopeCaseIds));
    }
    if (includeDigest && !recipeSha256.isEmpty()) {
        obj.insert(QStringLiteral("recipe_sha256"), recipeSha256);
    }
    return obj;
}

QString StressRecipe::computeCanonicalSha256() const {
    const QJsonObject canonical = toJson(/*includeDigest=*/false);
    return sha256Hex(QJsonDocument(canonical).toJson(QJsonDocument::Compact));
}

bool StressRecipe::fromJson(const QJsonObject &obj, StressRecipe *out, QString *errOut) {
    if (out) *out = StressRecipe{};
    if (errOut) errOut->clear();

    StressRecipe r;
    r.schemaVersion = obj.value(QLatin1String("schema_version")).toString(QStringLiteral("0.2"));
    r.recipeId = obj.value(QLatin1String("recipe_id")).toString().trimmed();
    r.appId = obj.value(QLatin1String("app_id")).toString().trimmed();
    r.entryId = obj.value(QLatin1String("entry_id")).toString().trimmed();
    r.appBuild = obj.value(QLatin1String("app_build")).toString().trimmed();
    r.appProfile = obj.value(QLatin1String("app_profile")).toString().trimmed();
    r.sourceRunId = obj.value(QLatin1String("source_run_id")).toString().trimmed();
    r.staticPlanSha256 = obj.value(QLatin1String("static_plan_sha256")).toString().trimmed();
    r.dynamicPlanSha256 = obj.value(QLatin1String("dynamic_plan_sha256")).toString().trimmed();
    r.approvedScopeCaseIds = readStrArr(obj, QStringLiteral("approved_scope_case_ids"));
    r.auditStatus = obj.value(QLatin1String("audit_status")).toString().trimmed();
    r.recipeSha256 = obj.value(QLatin1String("recipe_sha256")).toString().trimmed();
    r.allowOfflineReplay = obj.value(QLatin1String("allow_offline_replay")).toBool(false);
    r.aiGenerationForbidden = obj.value(QLatin1String("ai_generation_forbidden")).toBool(true);
    r.seed = obj.value(QLatin1String("seed")).toString().toULongLong();
    r.setupPreconditions = readStrArr(obj, QStringLiteral("setup_preconditions"));
    r.cleanupPolicy = obj.value(QLatin1String("cleanup_policy")).toObject();

    for (const QJsonValue &sv : obj.value(QLatin1String("steps")).toArray()) {
        if (!sv.isObject()) continue;
        StressRecipeStep st;
        if (!StressRecipeStep::fromJson(sv.toObject(), &st, errOut)) {
            return false;
        }
        r.steps.append(st);
    }

    if (r.recipeId.isEmpty() || r.steps.isEmpty()) {
        if (errOut) *errOut = QStringLiteral("stress_recipe.json requires non-empty recipe_id and at least one stress step");
        return false;
    }
    if (out) *out = r;
    return true;
}

QJsonObject RegressionArchiveInfo::toJson() const {
    return QJsonObject{
        {"app_id", appId},
        {"entry_id", entryId},
        {"app_build", appBuild},
        {"run_id", runId},
        {"archived_run_dir", archivedRunDir},
        {"manifest_path", manifestPath},
        {"stress_recipe_path", stressRecipePath},
        {"stress_result_path", stressResultPath},
        {"verdict", verdict},
        {"run_status", runStatus},
        {"baseline_status", baselineStatus},
        {"preserved_existing_approved_baseline", preservedExistingApprovedBaseline},
        {"existing_approved_run_id", existingApprovedRunId},
    };
}

QString RegressionPack::sanitizeSegment(const QString &raw, const QString &fallback) {
    QString out;
    for (const QChar ch : raw.trimmed()) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_') || ch == QLatin1Char('.')) {
            out.append(ch);
        } else if (ch == QLatin1Char(' ') || ch == QLatin1Char('/') || ch == QLatin1Char(':')) {
            if (!out.isEmpty() && out.back() != QLatin1Char('_')) out.append(QLatin1Char('_'));
        }
    }
    while (out.startsWith(QLatin1Char('.'))) out.remove(0, 1);
    while (out.endsWith(QLatin1Char('_')) || out.endsWith(QLatin1Char('.'))) out.chop(1);
    if (out.isEmpty() || out == QLatin1String("..")) return fallback;
    return out.left(64);
}

QJsonObject RegressionPack::buildRegressionManifest(const RunResult &run, const QString &baselineStatus) {
    QString peSha;
    QString targetRel;
    for (const auto &e : run.manifest.entries) {
        if (e.entryId == run.entryId) {
            peSha = e.pe.sha256;
            targetRel = e.targetExeRel;
            break;
        }
    }
    const QString appId = !run.manifest.debPackage.isEmpty() ? run.manifest.debPackage : run.appName;
    const QString appBuild = !run.appVersion.isEmpty()
        ? run.appVersion
        : (!run.manifest.debVersion.isEmpty() ? run.manifest.debVersion : run.manifest.inputSha256.left(12));

    const QByteArray planBytes = QJsonDocument(run.plan.toJson()).toJson(QJsonDocument::Compact);
    const QString ruleContractSha = sha256Hex(planBytes);
    const QString reqSpecSha = run.plan.requirementsCoverage.value(QLatin1String("spec_sha256")).toString();

    QJsonObject m{
        {"schema_version", run.schemaVersion.isEmpty() ? QStringLiteral("0.3") : run.schemaVersion},
        {"artifact_type", QStringLiteral("regression_manifest")},
        {"app_id", sanitizeSegment(appId, QStringLiteral("app"))},
        {"entry_id", sanitizeSegment(run.entryId, QStringLiteral("default"))},
        {"app_build", sanitizeSegment(appBuild, QStringLiteral("unknown"))},
        {"run_id", run.runId},
        {"generated_at_iso", QDateTime::currentDateTimeUtc().toString(Qt::ISODate)},
        {"app_name", run.appName},
        {"app_version", run.appVersion},
        {"input_path", run.manifest.inputPath},
        {"input_type", run.manifest.inputType},
        {"input_sha256", run.manifest.inputSha256},
        {"fixture_or_exe_sha256", peSha},
        {"target_exe_rel", targetRel},
        {"wine", QJsonObject{
            {"path", run.hostEnv.systemWinePath},
            {"version", run.hostEnv.systemWineVersion},
            {"commit", run.wineCommit},
            {"build_args", run.wineBuildArgs},
            {"winedlloverrides", run.wineDllOverrides},
        }},
        {"environment", QJsonObject{
            {"os_pretty_name", run.hostEnv.osPrettyName},
            {"kernel_release", run.hostEnv.kernelRelease},
            {"host_arch", run.hostEnv.hostArch},
            {"dpkg_arch", run.hostEnv.dpkgArch},
            {"translator", run.hostEnv.translator},
            {"translator_version", run.hostEnv.translatorVersion},
            {"display_mode", run.displayMode},
            {"prefix_template_sha256", run.prefixTemplateSha256},
        }},
        {"execution_mode", run.executionMode.isEmpty()
                               ? (run.intensity == Intensity::High ? QStringLiteral("standard_high")
                                                                   : QStringLiteral("standard_low"))
                               : run.executionMode},
        {"intensity", toString(run.intensity)},
        {"ai_enabled", run.aiEnabled},
        {"trace_enabled", run.traceEnabled},
        {"app_profile", run.plan.appProfile},
        {"effective_timeouts", QJsonObject{
            {"thresholds", run.plan.thresholds.toJson()},
            {"effective_overrides", run.plan.effectiveOverrides},
        }},
        {"rule_contract_sha256", ruleContractSha},
        {"requirements_spec_sha256", reqSpecSha},
        {"intentional_changes", toJsonArr(run.intentionalChanges)},
        {"run_status", toString(run.runStatus)},
        {"verdict", toString(run.summary.verdict)},
        {"baseline_status", baselineStatus},
    };
    if (!run.planPhases.isEmpty()) {
        const QString sSha = run.planPhases.value(QLatin1String("static_plan_sha256")).toString().trimmed();
        const QString dSha = run.planPhases.value(QLatin1String("dynamic_plan_sha256")).toString().trimmed();
        if (!sSha.isEmpty()) m.insert(QStringLiteral("static_plan_sha256"), sSha);
        if (!dSha.isEmpty()) m.insert(QStringLiteral("dynamic_plan_sha256"), dSha);
    }
    return m;
}

bool RegressionPack::buildStressRecipe(const RunResult &run, StressRecipe *out) {
    if (out) *out = StressRecipe{};

    QHash<QString, QJsonObject> observedByKey;
    for (const QJsonValue &v : run.stressStepResults) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        const QString key = o.value(QLatin1String("case_id")).toString()
            + QLatin1Char(':') + o.value(QLatin1String("step_id")).toString();
        observedByKey.insert(key, o);
    }

    const QString rawAppId = !run.manifest.debPackage.isEmpty() ? run.manifest.debPackage : run.appName;
    const QString appId = sanitizeSegment(rawAppId, QStringLiteral("app"));
    const QString entryId = sanitizeSegment(run.entryId, QStringLiteral("default"));
    const QString rawBuild = !run.appVersion.isEmpty()
        ? run.appVersion
        : (!run.manifest.debVersion.isEmpty() ? run.manifest.debVersion : run.manifest.inputSha256.left(12));
    const QString appBuild = sanitizeSegment(rawBuild, QStringLiteral("unknown"));

    StressRecipe recipe;
    recipe.recipeId = QStringLiteral("RECIPE-%1-%2-%3").arg(appId, entryId, run.runId.right(8));
    recipe.appId = appId;
    recipe.entryId = entryId;
    recipe.appBuild = appBuild;
    recipe.appProfile = run.plan.appProfile;
    recipe.sourceRunId = run.runId;
    if (!run.planPhases.isEmpty()) {
        recipe.staticPlanSha256 = run.planPhases.value(QLatin1String("static_plan_sha256")).toString().trimmed();
        recipe.dynamicPlanSha256 = run.planPhases.value(QLatin1String("dynamic_plan_sha256")).toString().trimmed();
    }
    // R5: Generated recipes start as candidate_stress_recipe; approveBaseline promotes to approved_fixed_recipe!
    recipe.auditStatus = QStringLiteral("candidate_stress_recipe");
    recipe.allowOfflineReplay = true;
    recipe.aiGenerationForbidden = true;
    recipe.seed = deterministicSeed(appId + QLatin1Char('|') + entryId + QLatin1Char('|') + run.plan.appProfile);
    recipe.cleanupPolicy = QJsonObject{
        {"release_all_keys", true},
        {"graceful_exit", true},
        {"remove_sandbox", true},
        {"stop_on_focus_loss", true},
    };

    QSet<QString> setupPreSet;
    for (const TestCaseSpec &tc : run.plan.cases) {
        int stressStepIdx = -1;
        for (int i = 0; i < tc.steps.size(); ++i) {
            if (isAllowedFixedStressAction(tc.steps[i].action)) {
                stressStepIdx = i;
                break;
            }
        }
        if (stressStepIdx < 0) continue;

        const StepSpec &sSpec = tc.steps[stressStepIdx];
        const QString obsKey = tc.caseId + QLatin1Char(':') + sSpec.id;
        const QJsonObject obs = observedByKey.value(obsKey);

        StressRecipeStep rs;
        rs.caseId = tc.caseId;
        rs.caseName = tc.name;
        rs.stepId = sSpec.id;
        rs.action = sSpec.action;
        rs.severity = tc.severity;
        rs.required = tc.required;
        rs.dependsOn = tc.dependsOn;
        rs.requiresCaps = tc.requiresCaps;
        rs.preconditions = tc.preconditions;
        rs.stepTimeoutMs = sSpec.params.value(QLatin1String("timeout_ms")).toInt(10000);
        rs.rawStressProfile = tc.stressProfile;
        rs.targetNameFilter = sSpec.params.value(QLatin1String("target_name")).toString().trimmed();
        rs.targetRoleFilter = sSpec.params.value(QLatin1String("target_role")).toString().trimmed();
        rs.targetClassFilter = sSpec.params.value(QLatin1String("target_class")).toString().trimmed();
        for (const QString &p : tc.preconditions) setupPreSet.insert(p);

        const QJsonObject &sp = tc.stressProfile;
        rs.rateHz = std::clamp(sp.value(QLatin1String("rate_hz")).toInt(obs.value(QLatin1String("target_rate_hz")).toInt(10)), 1, 20);
        rs.durationMs = std::clamp(sp.value(QLatin1String("duration_ms")).toInt(obs.value(QLatin1String("planned_duration_ms")).toInt(3000)), 500, 10000);
        rs.cooldownObserveMs = std::clamp(sp.value(QLatin1String("cooldown_observe_ms")).toInt(obs.value(QLatin1String("cooldown_observe_ms")).toInt(5000)), 500, 30000);
        rs.stopOnFocusLoss = sp.value(QLatin1String("stop_on_focus_loss")).toBool(true);
        rs.minLoadRatio = std::clamp(sp.value(QLatin1String("min_load_ratio")).toDouble(0.5), 0.1, 1.0);
        rs.plannedCount = obs.contains(QLatin1String("planned_count"))
            ? obs.value(QLatin1String("planned_count")).toInt()
            : std::max(1, (rs.rateHz * rs.durationMs) / 1000);
        rs.minRequiredCount = obs.contains(QLatin1String("min_required_count"))
            ? obs.value(QLatin1String("min_required_count")).toInt()
            : std::max(1, static_cast<int>(std::ceil(static_cast<double>(rs.plannedCount) * rs.minLoadRatio)));

        // Capture ALL semantic control descriptors in exact execution order + per-target planned counts (R5)
        if (obs.value(QLatin1String("per_target_counts")).isArray()
            && !obs.value(QLatin1String("per_target_counts")).toArray().isEmpty()) {
            for (const QJsonValue &dv : obs.value(QLatin1String("per_target_counts")).toArray()) {
                if (dv.isObject()) rs.semanticTargets.append(SemanticControlTarget::fromJson(dv.toObject()));
            }
        } else if (obs.value(QLatin1String("target_descriptors")).isArray()) {
            for (const QJsonValue &dv : obs.value(QLatin1String("target_descriptors")).toArray()) {
                if (dv.isObject()) rs.semanticTargets.append(SemanticControlTarget::fromJson(dv.toObject()));
            }
        } else if (sSpec.params.value(QLatin1String("target_descriptors")).isArray()) {
            for (const QJsonValue &dv : sSpec.params.value(QLatin1String("target_descriptors")).toArray()) {
                if (dv.isObject()) rs.semanticTargets.append(SemanticControlTarget::fromJson(dv.toObject()));
            }
        } else if (sSpec.params.contains(QLatin1String("target_name"))
                   || sSpec.params.contains(QLatin1String("target_role"))) {
            SemanticControlTarget t;
            t.name = sSpec.params.value(QLatin1String("target_name")).toString();
            t.role = sSpec.params.value(QLatin1String("target_role")).toString();
            t.className = sSpec.params.value(QLatin1String("target_class")).toString();
            rs.semanticTargets.append(t);
        }

        if (sSpec.params.value(QLatin1String("combos")).isArray()) {
            for (const QJsonValue &cv : sSpec.params.value(QLatin1String("combos")).toArray()) {
                if (!cv.isArray()) continue;
                QStringList combo;
                for (const QJsonValue &kv : cv.toArray()) {
                    if (kv.isString() && !kv.toString().trimmed().isEmpty()) combo.append(kv.toString().trimmed());
                }
                if (!combo.isEmpty()) rs.hotkeyCombos.append(combo);
            }
        }

        for (int j = stressStepIdx + 1; j < tc.steps.size(); ++j) {
            if (isAllowedPostStressAction(tc.steps[j].action)) {
                rs.postStressSteps.append(tc.steps[j]);
            }
        }
        recipe.steps.append(rs);
    }

    if (recipe.steps.isEmpty()) {
        return false;
    }
    recipe.setupPreconditions = setupPreSet.values();
    recipe.setupPreconditions.sort();
    recipe.recipeSha256 = recipe.computeCanonicalSha256();
    if (out) *out = recipe;
    return true;
}

QJsonObject RegressionPack::buildStressResult(const RunResult &run) {
    QHash<QString, CaseResult> caseMap;
    for (const CaseResult &cr : run.cases) {
        caseMap.insert(cr.caseId, cr);
    }

    QJsonArray stepArr;
    for (const QJsonValue &v : run.stressStepResults) {
        if (!v.isObject()) continue;
        QJsonObject st = v.toObject();
        const QString cid = st.value(QLatin1String("case_id")).toString();
        const CaseResult cr = caseMap.value(cid);
        st.insert(QStringLiteral("peak_cpu_percent"), run.telemetry.hasCpu ? QJsonValue(run.telemetry.peakCpuPercent) : QJsonValue());
        st.insert(QStringLiteral("peak_pss_mib"), run.telemetry.hasPss ? QJsonValue(run.telemetry.peakPssMiB) : QJsonValue());
        st.insert(QStringLiteral("peak_rss_mib"), run.telemetry.hasRss ? QJsonValue(run.telemetry.peakRssMiB) : QJsonValue());
        st.insert(QStringLiteral("residual_business_procs"), run.telemetry.residualBusinessProcsBeforeCleanup);
        st.insert(QStringLiteral("zombie_procs"), run.telemetry.zombieProcsBeforeCleanup);
        st.insert(QStringLiteral("business_case_status"), toString(cr.status));
        st.insert(QStringLiteral("business_reason_code"), cr.reasonCode);
        st.insert(QStringLiteral("business_detail"), cr.detail);
        st.insert(QStringLiteral("evidence_paths"), toJsonArr(cr.evidencePaths));
        stepArr.append(st);
    }

    return QJsonObject{
        {"schema_version", QStringLiteral("0.2")},
        {"artifact_type", QStringLiteral("stress_result")},
        {"run_id", run.runId},
        {"execution_mode", run.executionMode},
        {"trace_enabled", run.traceEnabled},
        {"verdict", toString(run.summary.verdict)},
        {"run_status", toString(run.runStatus)},
        {"steps", stepArr},
    };
}

bool RegressionPack::loadAndAuditStressRecipe(const QString &recipePath,
                                              const ActionRegistry *registry,
                                              StressRecipe *out,
                                              QString *reasonCodeOut,
                                              QString *errorOut,
                                              const StressReplayAuditOptions &auditOpts) {
    if (out) *out = StressRecipe{};
    if (reasonCodeOut) reasonCodeOut->clear();
    if (errorOut) errorOut->clear();

    QJsonObject obj;
    QString readErr;
    if (!readJsonFile(recipePath, &obj, &readErr)) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_READ_FAILED");
        if (errorOut) *errorOut = readErr;
        return false;
    }

    StressRecipe r;
    QString parseErr;
    if (!StressRecipe::fromJson(obj, &r, &parseErr)) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_INVALID");
        if (errorOut) *errorOut = parseErr;
        return false;
    }

    // R5: Enforce offline replay permission BEFORE launching anything!
    if (!r.allowOfflineReplay) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_OFFLINE_FORBIDDEN");
        if (errorOut) {
            *errorOut = QStringLiteral("Stress recipe '%1' has allow_offline_replay=false; refusing offline execution")
                            .arg(r.recipeId);
        }
        return false;
    }

    // R5: Separate candidate generation from explicit baseline approval
    const bool isApproved = (r.auditStatus == QLatin1String("approved_fixed_recipe")
                             || r.auditStatus == QLatin1String("audited_fixed_recipe"));
    const bool isCandidate = (r.auditStatus == QLatin1String("candidate_stress_recipe"));
    if (!isApproved && !(isCandidate && auditOpts.allowCandidateRecipe)) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_UNAPPROVED");
        if (errorOut) {
            *errorOut = QStringLiteral("Stress recipe '%1' has audit_status='%2' (approve baseline first before fixed replay)")
                            .arg(r.recipeId, r.auditStatus);
        }
        return false;
    }

    if (!r.aiGenerationForbidden) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_AI_FORBIDDEN");
        if (errorOut) *errorOut = QStringLiteral("Fixed stress replay recipe MUST set ai_generation_forbidden=true");
        return false;
    }

    // R5: Enforce mandatory identity, version, and valid canonical SHA-256 digest BEFORE launching anything!
    const QString recApp = sanitizeSegment(r.appId, {});
    const QString recEntry = sanitizeSegment(r.entryId, {});
    const QString recBuild = sanitizeSegment(r.appBuild, {});
    if (recApp.isEmpty() || recEntry.isEmpty()) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_IDENTITY_MISSING");
        if (errorOut) {
            *errorOut = QStringLiteral("Stress recipe '%1' is missing mandatory app_id or entry_id; refusing replay")
                            .arg(r.recipeId);
        }
        return false;
    }
    if (recBuild.isEmpty()) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_VERSION_MISSING");
        if (errorOut) {
            *errorOut = QStringLiteral("Stress recipe '%1' is missing mandatory app_build version; refusing replay")
                            .arg(r.recipeId);
        }
        return false;
    }
    if (!isValidSha256Hex(r.recipeSha256)) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_DIGEST_MISSING");
        if (errorOut) {
            *errorOut = QStringLiteral("Stress recipe '%1' is missing a valid 64-hex recipe_sha256 digest; refusing replay")
                            .arg(r.recipeId);
        }
        return false;
    }
    const QString computedSha = r.computeCanonicalSha256();
    if (r.recipeSha256.compare(computedSha, Qt::CaseInsensitive) != 0) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_DIGEST_MISMATCH");
        if (errorOut) {
            *errorOut = QStringLiteral("Stress recipe '%1' digest mismatch (recorded=%2, actual=%3)")
                            .arg(r.recipeId, r.recipeSha256.left(16), computedSha.left(16));
        }
        return false;
    }
    if (!auditOpts.expectedRecipeSha256.isEmpty()
        && auditOpts.expectedRecipeSha256.compare(computedSha, Qt::CaseInsensitive) != 0) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_DIGEST_MISMATCH");
        if (errorOut) {
            *errorOut = QStringLiteral("Stress recipe '%1' does not match expected approved digest (%2 != %3)")
                            .arg(r.recipeId, computedSha.left(16), auditOpts.expectedRecipeSha256.left(16));
        }
        return false;
    }

    // Review-7 #9: Verify source_run_id & dual-plan SHA-256 (static_plan_sha256 + dynamic_plan_sha256) when expected!
    if (!auditOpts.expectedSourceRunId.trimmed().isEmpty()
        && r.sourceRunId != auditOpts.expectedSourceRunId.trimmed()) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_SOURCE_RUN_MISMATCH");
        if (errorOut) {
            *errorOut = QStringLiteral("Stress recipe '%1' source_run_id (%2) does not match expected run (%3)")
                            .arg(r.recipeId, r.sourceRunId, auditOpts.expectedSourceRunId.trimmed());
        }
        return false;
    }
    if (!auditOpts.expectedStaticPlanSha256.trimmed().isEmpty()
        && r.staticPlanSha256.compare(auditOpts.expectedStaticPlanSha256.trimmed(), Qt::CaseInsensitive) != 0) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_PLAN_HASH_MISMATCH");
        if (errorOut) {
            *errorOut = QStringLiteral("Stress recipe '%1' static_plan_sha256 (%2) does not match expected (%3)")
                            .arg(r.recipeId, r.staticPlanSha256.left(16), auditOpts.expectedStaticPlanSha256.left(16));
        }
        return false;
    }
    if (!auditOpts.expectedDynamicPlanSha256.trimmed().isEmpty()
        && r.dynamicPlanSha256.compare(auditOpts.expectedDynamicPlanSha256.trimmed(), Qt::CaseInsensitive) != 0) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_PLAN_HASH_MISMATCH");
        if (errorOut) {
            *errorOut = QStringLiteral("Stress recipe '%1' dynamic_plan_sha256 (%2) does not match expected (%3)")
                            .arg(r.recipeId, r.dynamicPlanSha256.left(16), auditOpts.expectedDynamicPlanSha256.left(16));
        }
        return false;
    }

    // R5: Verify app_id, entry_id, and app_build match target package/entry/version unless explicitly overridden!
    if (!auditOpts.allowTargetOverride) {
        const QString wantApp = sanitizeSegment(auditOpts.targetAppId, {});
        if (!wantApp.isEmpty() && wantApp != recApp) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_APP_MISMATCH");
            if (errorOut) {
                *errorOut = QStringLiteral("Stress recipe app_id '%1' does not match target app '%2' (pass --allow-target-override to test a new target)")
                                .arg(recApp, wantApp);
            }
            return false;
        }
        const QString wantEntry = sanitizeSegment(auditOpts.targetEntryId, {});
        if (!wantEntry.isEmpty() && wantEntry != recEntry) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_ENTRY_MISMATCH");
            if (errorOut) {
                *errorOut = QStringLiteral("Stress recipe entry_id '%1' does not match target entry '%2'")
                                .arg(recEntry, wantEntry);
            }
            return false;
        }
        const QString wantBuild = sanitizeSegment(auditOpts.targetAppBuild, {});
        if (!wantBuild.isEmpty() && wantBuild != recBuild) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_BUILD_MISMATCH");
            if (errorOut) {
                *errorOut = QStringLiteral("Stress recipe app_build '%1' does not match target build '%2' (pass --allow-target-override to verify a new app version)")
                                .arg(recBuild, wantBuild);
            }
            return false;
        }
    }

    for (const StressRecipeStep &st : r.steps) {
        if (!isAllowedFixedStressAction(st.action)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_ACTION_FORBIDDEN");
            if (errorOut) *errorOut = QStringLiteral("Disallowed stress action '%1' in fixed recipe").arg(st.action);
            return false;
        }
        if (st.rateHz < 1 || st.rateHz > 20 || st.durationMs < 500 || st.durationMs > 10000
            || st.cooldownObserveMs < 500 || st.cooldownObserveMs > 30000
            || st.plannedCount < 1 || st.minRequiredCount < 1
            || st.minRequiredCount > st.plannedCount
            || st.minLoadRatio <= 0.0 || st.minLoadRatio > 1.0) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_BUDGET_INVALID");
            if (errorOut) *errorOut = QStringLiteral("Stress budget out of bounded audit limits on %1").arg(st.caseId);
            return false;
        }
        // R5: Every required semantic target in stress_approved_controls MUST receive at least 1 planned dispatch
        if (st.action == QLatin1String("stress_approved_controls")) {
            if (st.semanticTargets.isEmpty()) {
                if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_NO_TARGETS");
                if (errorOut) *errorOut = QStringLiteral("Fixed control stress step '%1' declares zero semantic targets").arg(st.caseId);
                return false;
            }
            if (st.plannedCount < st.semanticTargets.size()) {
                if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_BUDGET_INSUFFICIENT_FOR_TARGETS");
                if (errorOut) {
                    *errorOut = QStringLiteral("Fixed control stress step '%1' total planned_count (%2) is smaller than target count (%3)")
                                    .arg(st.caseId).arg(st.plannedCount).arg(st.semanticTargets.size());
                }
                return false;
            }
        }
        if (registry && registry->isLoaded() && !registry->isImplemented(st.action)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_ACTION_UNIMPLEMENTED");
            if (errorOut) *errorOut = QStringLiteral("Stress action '%1' not implemented in ActionRegistry").arg(st.action);
            return false;
        }
        bool hasPostAssertion = false;
        for (const StepSpec &ps : st.postStressSteps) {
            if (!isAllowedPostStressAction(ps.action)) {
                if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_POST_ACTION_FORBIDDEN");
                if (errorOut) *errorOut = QStringLiteral("Disallowed post-stress action '%1' in fixed recipe").arg(ps.action);
                return false;
            }
            if (registry && registry->isLoaded() && registry->isAssertion(ps.action)) {
                hasPostAssertion = true;
            } else if (ps.action.startsWith(QLatin1String("assert_"))) {
                hasPostAssertion = true;
            }
        }
        if (!hasPostAssertion) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("STRESS_RECIPE_NO_ASSERTION");
            if (errorOut) *errorOut = QStringLiteral("Fixed stress step '%1' must declare post-stress recovery/business assertions").arg(st.caseId);
            return false;
        }
    }

    r.recipeSha256 = computedSha;
    if (out) *out = r;
    return true;
}

bool RegressionPack::compileFixedStressPlan(const StressRecipe &recipe,
                                            const CandidateEntry &entry,
                                            const QString &profilesDir,
                                            const QString &loginStrategy,
                                            const ActionRegistry *registry,
                                            TestPlan *planOut,
                                            QString *reasonCodeOut,
                                            QString *errorOut) {
    if (planOut) *planOut = TestPlan{};
    if (reasonCodeOut) reasonCodeOut->clear();
    if (errorOut) errorOut->clear();

    TestPlan basePlan;
    QList<ValidationError> valErrs;
    QString brc, bmsg;
    if (!PlanCompiler::compile(entry, profilesDir, recipe.appProfile,
                               Intensity::Low, false, loginStrategy,
                               registry, &basePlan, &valErrs, &brc, &bmsg)) {
        if (reasonCodeOut) *reasonCodeOut = brc;
        if (errorOut) *errorOut = bmsg;
        return false;
    }

    const bool needsOpenDoc = recipe.setupPreconditions.contains(QStringLiteral("NEW_DOC_OPENED"));
    QList<TestCaseSpec> selectedCases;
    for (const TestCaseSpec &c : basePlan.cases) {
        if (c.caseId.startsWith(QLatin1String("BASE-"))) {
            selectedCases.append(c);
        } else if (needsOpenDoc && c.caseId == QLatin1String("TC-OFF-001")) {
            selectedCases.append(c);
        }
    }

    // R2 + R5: Preserve the EXACT frozen source contract (required, depends_on, requires,
    // raw stress_profile, step timeout_ms, and ALL semantic targets in order) so that
    // FixedStressReplay stays strictly comparable with the source run & approved recipe baseline!
    for (const StressRecipeStep &st : recipe.steps) {
        TestCaseSpec tc;
        tc.caseId = st.caseId;
        tc.name = st.caseName.isEmpty() ? QStringLiteral("Fixed Stress Replay (%1)").arg(st.caseId) : st.caseName;
        tc.category = CategoryId::Stress;
        tc.severity = st.severity;
        tc.required = st.required; // Preserve source required flag (no artificial false->true diff!)
        tc.intensity = Intensity::High;
        tc.source = CaseSource::Fixed;
        tc.dependsOn = !st.dependsOn.isEmpty()
            ? st.dependsOn
            : (needsOpenDoc ? QStringList{QStringLiteral("TC-OFF-001")}
                            : QStringList{QStringLiteral("BASE-02")});
        tc.platforms = QStringList{QStringLiteral("WINE"), QStringLiteral("WINDOWS")};
        tc.preconditions = st.preconditions.isEmpty()
            ? QStringList{QStringLiteral("APP_BUSINESS_READY")}
            : st.preconditions;
        tc.hasStressProfile = true;

        if (!st.rawStressProfile.isEmpty()) {
            tc.stressProfile = st.rawStressProfile;
        } else {
            tc.stressProfile = QJsonObject{
                {"target_scope", st.action == QLatin1String("stress_approved_controls")
                                     ? QStringLiteral("approved_safe_buttons")
                                     : QStringLiteral("active_document_shortcuts")},
                {"rate_hz", st.rateHz},
                {"duration_ms", st.durationMs},
                {"cooldown_observe_ms", st.cooldownObserveMs},
                {"min_load_ratio", st.minLoadRatio},
                {"stop_on_focus_loss", st.stopOnFocusLoss},
            };
        }

        StepSpec mainStep;
        mainStep.id = st.stepId.isEmpty() ? QStringLiteral("s1") : st.stepId;
        mainStep.action = st.action;
        mainStep.params = QJsonObject{
            {"id", mainStep.id},
            {"action", mainStep.action},
            {"timeout_ms", st.stepTimeoutMs > 0 ? st.stepTimeoutMs : 10000},
        };
        if (st.action == QLatin1String("stress_approved_controls")) {
            if (!st.targetNameFilter.isEmpty()) {
                mainStep.params.insert(QStringLiteral("target_name"), st.targetNameFilter);
            }
            if (!st.targetRoleFilter.isEmpty()) {
                mainStep.params.insert(QStringLiteral("target_role"), st.targetRoleFilter);
            }
            if (!st.targetClassFilter.isEmpty()) {
                mainStep.params.insert(QStringLiteral("target_class"), st.targetClassFilter);
            }
            if (!st.semanticTargets.isEmpty()) {
                // R5: Pass EVERY declared semantic target in exact order (never drop 2nd+ button!)
                QJsonArray targArr;
                for (const SemanticControlTarget &t : st.semanticTargets) {
                    targArr.append(QJsonObject{
                        {"name", t.name},
                        {"role", t.role},
                        {"class_name", t.className},
                    });
                }
                mainStep.params.insert(QStringLiteral("target_descriptors"), targArr);
            }
        } else {
            if (!st.hotkeyCombos.isEmpty()) {
                QJsonArray ca;
                for (const auto &combo : st.hotkeyCombos) ca.append(toJsonArr(combo));
                mainStep.params.insert(QStringLiteral("combos"), ca);
            }
        }
        tc.steps.append(mainStep);

        int idx = 2;
        for (StepSpec ps : st.postStressSteps) {
            if (ps.id.isEmpty()) ps.id = QStringLiteral("s%1").arg(idx);
            ps.params.insert(QStringLiteral("id"), ps.id);
            ps.params.insert(QStringLiteral("action"), ps.action);
            tc.steps.append(ps);
            idx += 1;
        }

        if (!st.requiresCaps.isEmpty()) {
            tc.requiresCaps = st.requiresCaps;
        } else {
            QSet<QString> capSet{QStringLiteral("process_monitor"), QStringLiteral("window_ping")};
            if (st.action == QLatin1String("stress_approved_controls")) {
                capSet.insert(QStringLiteral("pointer"));
            } else {
                capSet.insert(QStringLiteral("keyboard"));
                capSet.insert(QStringLiteral("window_match"));
            }
            if (registry) {
                for (const StepSpec &ps : st.postStressSteps) {
                    if (const ActionSpec *as = registry->find(ps.action)) {
                        for (const QString &cap : as->requiredCapabilities) capSet.insert(cap);
                    }
                }
            }
            tc.requiresCaps = capSet.values();
            tc.requiresCaps.sort();
        }

        selectedCases.append(tc);
    }

    basePlan.cases = selectedCases;
    basePlan.suiteId = QStringLiteral("FIXED_STRESS_REPLAY:%1").arg(recipe.recipeId);
    basePlan.intensity = Intensity::High;
    basePlan.aiEnabled = false;

    QList<ValidationError> caseErrs;
    if (!PlanCompiler::validateCases(basePlan.cases, &caseErrs)) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("FIXED_STRESS_PLAN_INVALID");
        if (errorOut) *errorOut = caseErrs.isEmpty() ? QStringLiteral("Invalid fixed stress plan") : caseErrs.first().format();
        return false;
    }

    if (planOut) *planOut = basePlan;
    return true;
}

bool RegressionPack::archiveRun(const QString &reportDir,
                                const QString &repoRoot,
                                const QStringList &intentionalChanges,
                                RegressionArchiveInfo *infoOut,
                                QString *errorOut) {
    if (infoOut) *infoOut = RegressionArchiveInfo{};
    if (errorOut) errorOut->clear();

    const ArchiveValidationResult avr = ArchiveValidator::validateReportDir(reportDir);
    if (!avr.reportReadable) {
        if (errorOut) {
            *errorOut = QStringLiteral("Cannot archive unreadable report [%1]: %2")
                            .arg(avr.reasonCode, avr.message);
        }
        return false;
    }

    QJsonObject resObj;
    if (!readJsonFile(reportDir + QStringLiteral("/result.json"), &resObj, errorOut)) {
        return false;
    }

    const QJsonObject manifestInRes = resObj.value(QLatin1String("manifest")).toObject();
    const QString rawAppId = !manifestInRes.value(QLatin1String("deb_package")).toString().isEmpty()
        ? manifestInRes.value(QLatin1String("deb_package")).toString()
        : resObj.value(QLatin1String("app_name")).toString();
    const QString rawEntryId = resObj.value(QLatin1String("entry_id")).toString();
    const QString rawBuild = !resObj.value(QLatin1String("app_version")).toString().isEmpty()
        ? resObj.value(QLatin1String("app_version")).toString()
        : (!manifestInRes.value(QLatin1String("deb_version")).toString().isEmpty()
               ? manifestInRes.value(QLatin1String("deb_version")).toString()
               : manifestInRes.value(QLatin1String("input_sha256")).toString().left(12));
    const QString runId = sanitizeSegment(resObj.value(QLatin1String("run_id")).toString(),
                                          QFileInfo(reportDir).fileName());

    const QString appId = sanitizeSegment(rawAppId, QStringLiteral("app"));
    const QString entryId = sanitizeSegment(rawEntryId, QStringLiteral("default"));
    const QString appBuild = sanitizeSegment(rawBuild, QStringLiteral("unknown"));

    const QString buildDir = QDir::cleanPath(repoRoot)
        + QLatin1Char('/') + appId
        + QLatin1Char('/') + entryId
        + QLatin1Char('/') + appBuild;
    const QString targetRunDir = buildDir + QLatin1Char('/') + runId;

    if (QFileInfo::exists(targetRunDir)) {
        if (errorOut) *errorOut = QStringLiteral("Archived run already exists (non-destructive): %1").arg(targetRunDir);
        return false;
    }

    if (!copyDirectoryRecursive(reportDir, targetRunDir, errorOut)) {
        return false;
    }

    const QString regManifestPath = targetRunDir + QStringLiteral("/replay_bundle/regression_manifest.json");
    QJsonObject regManifest;
    QString dummyErr;
    if (!readJsonFile(regManifestPath, &regManifest, &dummyErr)) {
        regManifest = QJsonObject{
            {"schema_version", QStringLiteral("0.2")},
            {"artifact_type", QStringLiteral("regression_manifest")},
            {"app_id", appId},
            {"entry_id", entryId},
            {"app_build", appBuild},
            {"run_id", runId},
            {"input_sha256", manifestInRes.value(QLatin1String("input_sha256")).toString()},
            {"run_status", resObj.value(QLatin1String("run_status")).toString()},
            {"verdict", resObj.value(QLatin1String("verdict")).toString()},
            {"trace_enabled", resObj.value(QLatin1String("trace_enabled")).toBool(false)},
        };
    }
    regManifest.insert(QStringLiteral("app_id"), appId);
    regManifest.insert(QStringLiteral("entry_id"), entryId);
    regManifest.insert(QStringLiteral("app_build"), appBuild);
    regManifest.insert(QStringLiteral("archived_at_iso"), QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    regManifest.insert(QStringLiteral("baseline_status"), QStringLiteral("candidate"));
    if (!intentionalChanges.isEmpty()) {
        regManifest.insert(QStringLiteral("intentional_changes"), toJsonArr(intentionalChanges));
    }
    if (!writeJsonAtomic(regManifestPath, regManifest, errorOut)) {
        return false;
    }

    bool preservedApproved = false;
    QString existingApprovedRunId;
    const QString approvedPtrPath = buildDir + QStringLiteral("/approved_baseline.json");
    if (QFileInfo(approvedPtrPath).isFile()) {
        QJsonObject approvedObj;
        if (readJsonFile(approvedPtrPath, &approvedObj, &dummyErr)) {
            existingApprovedRunId = approvedObj.value(QLatin1String("run_id")).toString();
            if (!existingApprovedRunId.isEmpty()) {
                preservedApproved = true;
            }
        }
    }

    const QString repoIndexPath = QDir::cleanPath(repoRoot) + QStringLiteral("/regression_index.json");
    QJsonObject repoIndex;
    if (!readJsonFile(repoIndexPath, &repoIndex, &dummyErr)) {
        repoIndex = QJsonObject{
            {"schema_version", QStringLiteral("0.2")},
            {"runs", QJsonArray{}},
        };
    }
    QJsonArray runsArr = repoIndex.value(QLatin1String("runs")).toArray();
    const QString stressRecipePath = targetRunDir + QStringLiteral("/replay_bundle/stress_recipe.json");
    const QString stressResultPath = targetRunDir + QStringLiteral("/replay_bundle/stress_result.json");
    const QString wineCallsPath = targetRunDir + QStringLiteral("/replay_bundle/wine_calls.jsonl");
    const QString wineTestsPath = targetRunDir + QStringLiteral("/replay_bundle/wine_tests.json");

    runsArr.append(QJsonObject{
        {"app_id", appId},
        {"entry_id", entryId},
        {"app_build", appBuild},
        {"run_id", runId},
        {"archived_run_dir", targetRunDir},
        {"app_profile", resObj.value(QLatin1String("plan")).toObject().value(QLatin1String("app_profile")).toString()},
        {"verdict", resObj.value(QLatin1String("verdict")).toString()},
        {"run_status", resObj.value(QLatin1String("run_status")).toString()},
        {"baseline_status", QStringLiteral("candidate")},
        {"trace_enabled", regManifest.value(QLatin1String("trace_enabled")).toBool(false)},
        {"has_stress_recipe", QFileInfo(stressRecipePath).isFile()},
        {"has_wine_calls", QFileInfo(wineCallsPath).isFile()},
        {"has_wine_tests", QFileInfo(wineTestsPath).isFile()},
        {"archived_at_iso", regManifest.value(QLatin1String("archived_at_iso")).toString()},
    });
    repoIndex.insert(QStringLiteral("runs"), runsArr);
    if (!writeJsonAtomic(repoIndexPath, repoIndex, errorOut)) {
        return false;
    }

    if (infoOut) {
        infoOut->appId = appId;
        infoOut->entryId = entryId;
        infoOut->appBuild = appBuild;
        infoOut->runId = runId;
        infoOut->archivedRunDir = targetRunDir;
        infoOut->manifestPath = regManifestPath;
        infoOut->stressRecipePath = QFileInfo(stressRecipePath).isFile() ? stressRecipePath : QString();
        infoOut->stressResultPath = QFileInfo(stressResultPath).isFile() ? stressResultPath : QString();
        infoOut->verdict = resObj.value(QLatin1String("verdict")).toString();
        infoOut->runStatus = resObj.value(QLatin1String("run_status")).toString();
        infoOut->baselineStatus = QStringLiteral("candidate");
        infoOut->preservedExistingApprovedBaseline = preservedApproved;
        infoOut->existingApprovedRunId = existingApprovedRunId;
    }
    return true;
}

bool RegressionPack::approveBaseline(const QString &repoRoot,
                                     const QString &archivedRunDir,
                                     const QString &approverNote,
                                     QString *errorOut,
                                     const BaselineApprovalOptions &approvalOpts) {
    if (errorOut) errorOut->clear();

    // R1: 1. Archive must be complete and readable BEFORE touching any baseline pointer/index!
    const ArchiveValidationResult avr = ArchiveValidator::validateReportDir(archivedRunDir);
    if (!avr.ok || !avr.evidenceComplete) {
        if (errorOut) {
            *errorOut = QStringLiteral("Cannot approve incomplete/corrupted archive [%1]: %2")
                            .arg(avr.reasonCode, avr.message);
        }
        return false;
    }

    const QString manifestPath = archivedRunDir + QStringLiteral("/replay_bundle/regression_manifest.json");
    QJsonObject manifest;
    if (!readJsonFile(manifestPath, &manifest, errorOut)) {
        return false;
    }
    QJsonObject resObj;
    if (!readJsonFile(archivedRunDir + QStringLiteral("/result.json"), &resObj, errorOut)) {
        return false;
    }

    // R1 + Review-7 #7:
    // - ALWAYS reject run_anomaly=true, trace_enabled=true, FAIL, INCOMPLETE, INCOMPLETE_LOW_COVERAGE, ENV_BLOCKED,
    //   and any case with FAIL / BLOCKED / DISPATCHED_UNVERIFIED / ENV_BLOCKED!
    // - Allow NOT_SUPPORTED partial-scope baseline ONLY when approvalOpts.acceptPartialScope == true
    //   and all other selected cases are PASS.
    if (resObj.value(QLatin1String("run_anomaly")).toBool(false)) {
        if (errorOut) {
            *errorOut = QStringLiteral("Cannot approve baseline with run_anomaly=true (%1)")
                            .arg(resObj.value(QLatin1String("run_anomaly_reason")).toString());
        }
        return false;
    }
    if (manifest.value(QLatin1String("trace_enabled")).toBool(false)
        || resObj.value(QLatin1String("trace_enabled")).toBool(false)) {
        if (errorOut) {
            *errorOut = QStringLiteral("Diagnostic trace run (trace_enabled=true) cannot become a normal approved performance baseline");
        }
        return false;
    }

    const QString runStatus = resObj.value(QLatin1String("run_status")).toString();
    const QString verdict = resObj.value(QLatin1String("verdict")).toString();
    if (runStatus != QLatin1String("COMPLETED")) {
        if (errorOut) {
            *errorOut = QStringLiteral("Only COMPLETED runs can become approved baselines (got run_status=%1, verdict=%2)")
                            .arg(runStatus, verdict);
        }
        return false;
    }
    if (verdict == QLatin1String("FAIL")
        || verdict == QLatin1String("ENV_BLOCKED")
        || verdict == QLatin1String("INCOMPLETE")
        || verdict == QLatin1String("INCOMPLETE_LOW_COVERAGE")) {
        if (errorOut) {
            *errorOut = QStringLiteral("Only COMPLETED/PASS runs (or explicit --accept-partial-scope runs with only NOT_SUPPORTED exclusions) can become approved baselines (got verdict=%1)")
                            .arg(verdict);
        }
        return false;
    }

    // Index case results & strictly validate every case status
    QHash<QString, QString> caseStatusById;
    QStringList approvedScopeCaseIds;
    QJsonArray excludedNotSupportedCases;
    int nonSupportedSkipCount = 0;
    for (const QJsonValue &cv : resObj.value(QLatin1String("cases")).toArray()) {
        const QJsonObject co = cv.toObject();
        const QString cid = co.value(QLatin1String("case_id")).toString();
        const QString st = co.value(QLatin1String("status")).toString();
        const QString rc = co.value(QLatin1String("reason_code")).toString();
        caseStatusById.insert(cid, st);
        if (st == QLatin1String("FAIL")
            || st == QLatin1String("BLOCKED")
            || st == QLatin1String("DISPATCHED_UNVERIFIED")
            || st == QLatin1String("ENV_BLOCKED")) {
            if (errorOut) {
                *errorOut = QStringLiteral("Cannot approve run with disallowed case status %1 (%2)").arg(cid, st);
            }
            return false;
        }
        if (st == QLatin1String("NOT_SUPPORTED")) {
            excludedNotSupportedCases.append(QJsonObject{
                {"case_id", cid},
                {"reason_code", rc.isEmpty() ? QStringLiteral("CAPABILITY_MISSING") : rc},
            });
        } else if (st == QLatin1String("PASS")) {
            approvedScopeCaseIds.append(cid);
        } else if (st == QLatin1String("SKIP")) {
            const bool userExcl = co.value(QLatin1String("user_excluded")).toBool(false)
                || rc == QLatin1String("USER_FILTERED")
                || rc == QLatin1String("USER_EXCLUDED");
            if (!userExcl) {
                ++nonSupportedSkipCount;
            }
        }
    }

    const bool hasNotSupported = !excludedNotSupportedCases.isEmpty();
    const bool isPartialScope = hasNotSupported && approvalOpts.acceptPartialScope;
    if (hasNotSupported && !approvalOpts.acceptPartialScope) {
        if (errorOut) {
            *errorOut = QStringLiteral("Run has %1 NOT_SUPPORTED case(s); pass --accept-partial-scope to approve a partial-scope baseline")
                            .arg(excludedNotSupportedCases.size());
        }
        return false;
    }
    if (!isPartialScope && verdict != QLatin1String("PASS")) {
        if (errorOut) {
            *errorOut = QStringLiteral("Only COMPLETED/PASS runs can become approved baselines (got run_status=%1, verdict=%2)")
                            .arg(runStatus, verdict);
        }
        return false;
    }
    if (isPartialScope) {
        if (verdict != QLatin1String("PASS") && verdict != QLatin1String("CONDITIONAL_PASS")) {
            if (errorOut) {
                *errorOut = QStringLiteral("Partial-scope baseline requires PASS or CONDITIONAL_PASS verdict (got %1)").arg(verdict);
            }
            return false;
        }
        if (nonSupportedSkipCount > 0 || approvedScopeCaseIds.isEmpty()) {
            if (errorOut) {
                *errorOut = QStringLiteral("Partial-scope baseline requires >=1 PASS case and zero non-user SKIP cases (passed=%1, skip=%2)")
                                .arg(approvedScopeCaseIds.size()).arg(nonSupportedSkipCount);
            }
            return false;
        }
    }

    const QString appId = manifest.value(QLatin1String("app_id")).toString().trimmed();
    const QString entryId = manifest.value(QLatin1String("entry_id")).toString().trimmed();
    const QString appBuild = manifest.value(QLatin1String("app_build")).toString().trimmed();
    const QString runId = manifest.value(QLatin1String("run_id")).toString().trimmed();
    const QString resRunId = resObj.value(QLatin1String("run_id")).toString().trimmed();
    if (appId.isEmpty() || entryId.isEmpty() || appBuild.isEmpty() || runId.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("regression_manifest.json is missing required app_id/entry_id/app_build/run_id");
        return false;
    }
    if (resRunId.isEmpty() || runId != resRunId) {
        if (errorOut) *errorOut = QStringLiteral("regression_manifest.json run_id (%1) does not match result.json run_id (%2)").arg(runId, resRunId);
        return false;
    }

    // Review-7 #9: Cross-verify two-stage plan_phases SHA-256 across result.json and regression_manifest.json
    const QJsonObject planPhasesObj = resObj.value(QLatin1String("plan_phases")).toObject();
    const QString resStaticSha = planPhasesObj.value(QLatin1String("static_plan_sha256")).toString().trimmed();
    const QString resDynamicSha = planPhasesObj.value(QLatin1String("dynamic_plan_sha256")).toString().trimmed();
    const QString manStaticSha = manifest.value(QLatin1String("static_plan_sha256")).toString().trimmed();
    const QString manDynamicSha = manifest.value(QLatin1String("dynamic_plan_sha256")).toString().trimmed();
    if (!resStaticSha.isEmpty() && !manStaticSha.isEmpty()
        && resStaticSha.compare(manStaticSha, Qt::CaseInsensitive) != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("static_plan_sha256 mismatch between result.json (%1) and regression_manifest.json (%2)")
                            .arg(resStaticSha.left(16), manStaticSha.left(16));
        }
        return false;
    }
    if (!resDynamicSha.isEmpty() && !manDynamicSha.isEmpty()
        && resDynamicSha.compare(manDynamicSha, Qt::CaseInsensitive) != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("dynamic_plan_sha256 mismatch between result.json (%1) and regression_manifest.json (%2)")
                            .arg(resDynamicSha.left(16), manDynamicSha.left(16));
        }
        return false;
    }

    // R1: Preflight regression_index.json integrity BEFORE modifying ANY file!
    const QString repoIndexPath = QDir::cleanPath(repoRoot) + QStringLiteral("/regression_index.json");
    bool hasRepoIndex = false;
    QJsonObject repoIndex;
    if (QFileInfo::exists(repoIndexPath)) {
        QString idxErr;
        if (!readJsonFile(repoIndexPath, &repoIndex, &idxErr)
            || !repoIndex.value(QLatin1String("runs")).isArray()) {
            if (errorOut) {
                *errorOut = QStringLiteral("Corrupted or unreadable regression_index.json (%1); refusing baseline approval")
                                .arg(idxErr.isEmpty() ? QStringLiteral("missing runs[] array") : idxErr);
            }
            return false;
        }
        hasRepoIndex = true;
    }

    // R1: 3. Enumerate ALL stress steps declared in the frozen plan and cross-verify BOTH
    //        stress_recipe.json AND stress_result.json against the authoritative frozen plan!
    struct PlannedStressKey {
        QString caseId;
        QString stepId;
        QString action;
        int planRateHz = 10;
        int planDurationMs = 3000;
        double planMinLoadRatio = 0.5;
        int planPlannedCount = 30;
        int planMinRequired = 15;
    };
    QList<PlannedStressKey> plannedStressSteps;
    const QJsonArray planCases = resObj.value(QLatin1String("plan")).toObject().value(QLatin1String("cases")).toArray();
    for (const QJsonValue &cv : planCases) {
        const QJsonObject co = cv.toObject();
        const QString cid = co.value(QLatin1String("case_id")).toString();
        const QJsonObject sp = co.value(QLatin1String("stress_profile")).toObject();
        const int rateHz = std::clamp(sp.value(QLatin1String("rate_hz")).toInt(10), 1, 20);
        const int durMs = std::clamp(sp.value(QLatin1String("duration_ms")).toInt(3000), 500, 10000);
        const double minRatio = std::clamp(sp.value(QLatin1String("min_load_ratio")).toDouble(0.5), 0.1, 1.0);
        const int pCount = std::max(1, (rateHz * durMs) / 1000);
        const int pMin = std::max(1, static_cast<int>(std::ceil(static_cast<double>(pCount) * minRatio)));
        for (const QJsonValue &sv : co.value(QLatin1String("steps")).toArray()) {
            const QJsonObject so = sv.toObject();
            const QString act = so.value(QLatin1String("action")).toString();
            if (isAllowedFixedStressAction(act)) {
                plannedStressSteps.append({cid, so.value(QLatin1String("id")).toString(), act,
                                           rateHz, durMs, minRatio, pCount, pMin});
            }
        }
    }

    const QString stressRecipePath = archivedRunDir + QStringLiteral("/replay_bundle/stress_recipe.json");
    const QString stressResPath = archivedRunDir + QStringLiteral("/replay_bundle/stress_result.json");
    const bool hasStressArtifacts = QFileInfo(stressRecipePath).isFile() || QFileInfo(stressResPath).isFile();

    StressRecipe promotedRecipe;
    bool hasPromotedRecipe = false;

    if (!plannedStressSteps.isEmpty() || hasStressArtifacts) {
        QJsonObject recipeObj;
        if (!readJsonFile(stressRecipePath, &recipeObj, errorOut)) {
            if (errorOut) *errorOut = QStringLiteral("Missing or corrupted stress_recipe.json: ") + *errorOut;
            return false;
        }
        QString recParseErr;
        if (!StressRecipe::fromJson(recipeObj, &promotedRecipe, &recParseErr) || promotedRecipe.steps.isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("Invalid or empty stress_recipe.json: %1").arg(recParseErr);
            return false;
        }
        // R1 + Review-7 #9: Cross-verify recipe source_run_id AND static_plan_sha256 / dynamic_plan_sha256!
        if (promotedRecipe.sourceRunId != runId) {
            if (errorOut) {
                *errorOut = QStringLiteral("stress_recipe.json source_run_id (%1) does not match archived run_id (%2)")
                                .arg(promotedRecipe.sourceRunId, runId);
            }
            return false;
        }
        if (!resStaticSha.isEmpty()
            && promotedRecipe.staticPlanSha256.compare(resStaticSha, Qt::CaseInsensitive) != 0) {
            if (errorOut) {
                *errorOut = QStringLiteral("stress_recipe.json static_plan_sha256 (%1) does not match result.json plan_phases (%2)")
                                .arg(promotedRecipe.staticPlanSha256.left(16), resStaticSha.left(16));
            }
            return false;
        }
        if (!resDynamicSha.isEmpty()
            && promotedRecipe.dynamicPlanSha256.compare(resDynamicSha, Qt::CaseInsensitive) != 0) {
            if (errorOut) {
                *errorOut = QStringLiteral("stress_recipe.json dynamic_plan_sha256 (%1) does not match result.json plan_phases (%2)")
                                .arg(promotedRecipe.dynamicPlanSha256.left(16), resDynamicSha.left(16));
            }
            return false;
        }
        if (sanitizeSegment(promotedRecipe.appId, {}) != appId
            || sanitizeSegment(promotedRecipe.entryId, {}) != entryId
            || sanitizeSegment(promotedRecipe.appBuild, {}) != appBuild) {
            if (errorOut) {
                *errorOut = QStringLiteral("stress_recipe.json identity (%1/%2/%3) does not match manifest (%4/%5/%6)")
                                .arg(promotedRecipe.appId, promotedRecipe.entryId, promotedRecipe.appBuild,
                                     appId, entryId, appBuild);
            }
            return false;
        }
        if (!promotedRecipe.allowOfflineReplay || !promotedRecipe.aiGenerationForbidden) {
            if (errorOut) *errorOut = QStringLiteral("stress_recipe.json must allow offline replay and forbid AI generation");
            return false;
        }
        const QString origRecSha = promotedRecipe.computeCanonicalSha256();
        if (!isValidSha256Hex(promotedRecipe.recipeSha256)
            || promotedRecipe.recipeSha256.compare(origRecSha, Qt::CaseInsensitive) != 0) {
            if (errorOut) {
                *errorOut = QStringLiteral("stress_recipe.json digest mismatch or missing (recorded=%1, computed=%2)")
                                .arg(promotedRecipe.recipeSha256.left(16), origRecSha.left(16));
            }
            return false;
        }
        if (promotedRecipe.steps.size() != plannedStressSteps.size()) {
            if (errorOut) {
                *errorOut = QStringLiteral("stress_recipe.json step count (%1) differs from frozen plan (%2)")
                                .arg(promotedRecipe.steps.size()).arg(plannedStressSteps.size());
            }
            return false;
        }

        QJsonObject srObj;
        if (!readJsonFile(stressResPath, &srObj, errorOut)) {
            if (errorOut) *errorOut = QStringLiteral("Missing or corrupted stress_result.json: ") + *errorOut;
            return false;
        }
        const QString srRunId = srObj.value(QLatin1String("run_id")).toString();
        if (srRunId.isEmpty() || srRunId != runId) {
            if (errorOut) *errorOut = QStringLiteral("stress_result.json run_id mismatch (%1 vs %2)").arg(srRunId, runId);
            return false;
        }
        const QJsonArray srSteps = srObj.value(QLatin1String("steps")).toArray();
        if (srSteps.isEmpty() || srSteps.size() != plannedStressSteps.size()) {
            if (errorOut) {
                *errorOut = QStringLiteral("stress_result.json step count (%1) differs from frozen plan (%2)")
                                .arg(srSteps.size()).arg(plannedStressSteps.size());
            }
            return false;
        }

        QHash<QString, QJsonObject> resultByKey;
        for (const QJsonValue &sv : srSteps) {
            if (!sv.isObject()) {
                if (errorOut) *errorOut = QStringLiteral("Non-object entry in stress_result.json steps[]");
                return false;
            }
            const QJsonObject so = sv.toObject();
            const QString k = so.value(QLatin1String("case_id")).toString()
                + QLatin1Char(':') + so.value(QLatin1String("step_id")).toString();
            resultByKey.insert(k, so);
        }

        QHash<QString, StressRecipeStep> recipeByKey;
        for (const StressRecipeStep &rs : promotedRecipe.steps) {
            recipeByKey.insert(rs.caseId + QLatin1Char(':') + rs.stepId, rs);
        }

        for (const PlannedStressKey &pk : plannedStressSteps) {
            const QString key = pk.caseId + QLatin1Char(':') + pk.stepId;
            if (!recipeByKey.contains(key)) {
                if (errorOut) *errorOut = QStringLiteral("stress_recipe.json missing planned stress step %1").arg(key);
                return false;
            }
            if (!resultByKey.contains(key)) {
                if (errorOut) *errorOut = QStringLiteral("stress_result.json missing planned stress step %1").arg(key);
                return false;
            }
            const StressRecipeStep &rs = recipeByKey.value(key);
            if (rs.action != pk.action
                || rs.rateHz != pk.planRateHz
                || rs.durationMs != pk.planDurationMs
                || rs.plannedCount != pk.planPlannedCount
                || rs.minRequiredCount < pk.planMinRequired) {
                if (errorOut) {
                    *errorOut = QStringLiteral("stress_recipe.json step %1 budget (%2 Hz, %3 ms, planned=%4, min=%5) conflicts with frozen plan (%6 Hz, %7 ms, planned=%8, min=%9)")
                                    .arg(key).arg(rs.rateHz).arg(rs.durationMs).arg(rs.plannedCount).arg(rs.minRequiredCount)
                                    .arg(pk.planRateHz).arg(pk.planDurationMs).arg(pk.planPlannedCount).arg(pk.planMinRequired);
                }
                return false;
            }

            const QJsonObject so = resultByKey.value(key);
            const QString srAction = so.value(QLatin1String("action")).toString();
            const int planned = so.value(QLatin1String("planned_count")).toInt(0);
            const int minReq = so.value(QLatin1String("min_required_count")).toInt(0);
            const int disp = so.value(QLatin1String("dispatched_count")).toInt(0);
            const bool recovered = so.value(QLatin1String("recovered_responsive")).toBool(false);
            const QString bizSt = so.value(QLatin1String("business_case_status")).toString();
            const QString bizRc = so.value(QLatin1String("business_reason_code")).toString();

            // R1: Verify stress_result.json against AUTHORITATIVE frozen plan budget (never trust lowered self-reported min!)
            if (srAction != pk.action || planned != pk.planPlannedCount || minReq < pk.planMinRequired
                || disp < pk.planMinRequired || disp < minReq || disp > pk.planPlannedCount) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Stress step %1 failed authoritative plan load check (result dispatched=%2, min=%3, planned=%4; frozen plan planned=%5, min=%6)")
                                    .arg(key).arg(disp).arg(minReq).arg(planned)
                                    .arg(pk.planPlannedCount).arg(pk.planMinRequired);
                }
                return false;
            }
            if (!recovered) {
                if (errorOut) *errorOut = QStringLiteral("Stress step %1 failed responsiveness recovery").arg(key);
                return false;
            }
            if (bizSt != QLatin1String("PASS")
                || caseStatusById.value(pk.caseId) != QLatin1String("PASS")
                || bizRc == QLatin1String("STRESS_ZERO_LOAD")
                || bizRc == QLatin1String("STRESS_LOAD_INSUFFICIENT")) {
                if (errorOut) {
                    *errorOut = QStringLiteral("Stress step %1 business status not PASS (stress=%2, case=%3, reason=%4)")
                                    .arg(key, bizSt, caseStatusById.value(pk.caseId), bizRc);
                }
                return false;
            }

            // R1 + R5: For stress_approved_controls, cross-verify FULL per_target_counts against recipe semantic_targets & plan!
            if (pk.action == QLatin1String("stress_approved_controls")) {
                if (rs.semanticTargets.isEmpty()) {
                    if (errorOut) *errorOut = QStringLiteral("Stress step %1 recipe has zero semantic targets").arg(key);
                    return false;
                }
                if (pk.planPlannedCount < rs.semanticTargets.size()) {
                    if (errorOut) {
                        *errorOut = QStringLiteral("Stress step %1 planned budget (%2) cannot cover all %3 semantic target(s)")
                                        .arg(key).arg(pk.planPlannedCount).arg(rs.semanticTargets.size());
                    }
                    return false;
                }
                if (!so.value(QLatin1String("per_target_counts")).isArray()) {
                    if (errorOut) *errorOut = QStringLiteral("Stress step %1 is missing required per_target_counts[] array").arg(key);
                    return false;
                }
                const QJsonArray perTargets = so.value(QLatin1String("per_target_counts")).toArray();
                if (perTargets.size() != rs.semanticTargets.size()) {
                    if (errorOut) {
                        *errorOut = QStringLiteral("Stress step %1 per_target_counts size (%2) differs from recipe semantic_targets (%3)")
                                        .arg(key).arg(perTargets.size()).arg(rs.semanticTargets.size());
                    }
                    return false;
                }
                const int nTargets = rs.semanticTargets.size();
                int sumTargetDispatched = 0;
                for (int ti = 0; ti < nTargets; ++ti) {
                    const SemanticControlTarget &expT = rs.semanticTargets[ti];
                    const QJsonObject to = perTargets[ti].toObject();
                    const QString gotName = to.value(QLatin1String("name")).toString().trimmed();
                    const QString gotRole = to.value(QLatin1String("role")).toString().trimmed();
                    const QString gotCls = to.value(QLatin1String("class_name")).toString().trimmed();
                    if (gotName != expT.name || gotRole != expT.role || gotCls != expT.className) {
                        if (errorOut) {
                            *errorOut = QStringLiteral("Stress step %1 target #%2 mismatch (result='%3/%4/%5' vs recipe='%6/%7/%8')")
                                            .arg(key).arg(ti).arg(gotName, gotRole, gotCls, expT.name, expT.role, expT.className);
                        }
                        return false;
                    }
                    const int expTargetPlanned = (pk.planPlannedCount / nTargets) + (ti < (pk.planPlannedCount % nTargets) ? 1 : 0);
                    const int expTargetMin = std::max(1, static_cast<int>(std::ceil(static_cast<double>(expTargetPlanned) * pk.planMinLoadRatio)));
                    const int tp = to.value(QLatin1String("planned_count")).toInt(0);
                    const int tm = to.value(QLatin1String("min_required_count")).toInt(0);
                    const int td = to.value(QLatin1String("dispatched_count")).toInt(0);
                    if (tp != expTargetPlanned || tp < 1 || tm < expTargetMin || td < expTargetMin || td > expTargetPlanned) {
                        if (errorOut) {
                            *errorOut = QStringLiteral("Stress step %1 target '%2' failed authoritative per-target load check (dispatched=%3, min=%4, planned=%5; expected min=%6, planned=%7)")
                                            .arg(key, gotName).arg(td).arg(tm).arg(tp).arg(expTargetMin).arg(expTargetPlanned);
                        }
                        return false;
                    }
                    sumTargetDispatched += td;
                }
                if (sumTargetDispatched != disp) {
                    if (errorOut) {
                        *errorOut = QStringLiteral("Stress step %1 per_target dispatched sum (%2) != total dispatched (%3)")
                                        .arg(key).arg(sumTargetDispatched).arg(disp);
                    }
                    return false;
                }
            }
        }

        // Promote candidate stress recipe to approved_fixed_recipe & recompute canonical SHA-256
        promotedRecipe.auditStatus = QStringLiteral("approved_fixed_recipe");
        promotedRecipe.recipeSha256 = promotedRecipe.computeCanonicalSha256();
        hasPromotedRecipe = true;
    }

    // R1: 4. All validation checks succeeded — prepare updated payloads and commit with rollback on failure!
    const QString approvedAtIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    const QString baselineScope = isPartialScope ? QStringLiteral("partial_scope") : QStringLiteral("full_scope");
    if (hasPromotedRecipe) {
        manifest.insert(QStringLiteral("approved_recipe_sha256"), promotedRecipe.recipeSha256);
    }
    manifest.insert(QStringLiteral("baseline_status"), QStringLiteral("approved"));
    manifest.insert(QStringLiteral("baseline_scope"), baselineScope);
    manifest.insert(QStringLiteral("approved_scope_case_ids"), toJsonArr(approvedScopeCaseIds));
    if (!excludedNotSupportedCases.isEmpty()) {
        manifest.insert(QStringLiteral("excluded_not_supported_cases"), excludedNotSupportedCases);
    }
    manifest.insert(QStringLiteral("approved_at_iso"), approvedAtIso);
    manifest.insert(QStringLiteral("approver_note"), approverNote);

    const QString approvedPtrPath = QDir::cleanPath(repoRoot)
        + QLatin1Char('/') + appId + QLatin1Char('/') + entryId + QLatin1Char('/') + appBuild
        + QStringLiteral("/approved_baseline.json");
    QJsonObject ptrObj{
        {"schema_version", QStringLiteral("0.3")},
        {"app_id", appId},
        {"entry_id", entryId},
        {"app_build", appBuild},
        {"run_id", runId},
        {"archived_run_dir", QFileInfo(archivedRunDir).absoluteFilePath()},
        {"verdict", verdict},
        {"baseline_scope", baselineScope},
        {"approved_scope_case_ids", toJsonArr(approvedScopeCaseIds)},
        {"excluded_not_supported_cases", excludedNotSupportedCases},
        {"approved_at_iso", approvedAtIso},
        {"approver_note", approverNote},
    };
    if (!resStaticSha.isEmpty()) ptrObj.insert(QStringLiteral("static_plan_sha256"), resStaticSha);
    if (!resDynamicSha.isEmpty()) ptrObj.insert(QStringLiteral("dynamic_plan_sha256"), resDynamicSha);
    if (hasPromotedRecipe) {
        ptrObj.insert(QStringLiteral("approved_recipe_path"), QFileInfo(stressRecipePath).absoluteFilePath());
        ptrObj.insert(QStringLiteral("approved_recipe_sha256"), promotedRecipe.recipeSha256);
    }

    if (hasRepoIndex) {
        QJsonArray runsArr = repoIndex.value(QLatin1String("runs")).toArray();
        for (int i = 0; i < runsArr.size(); ++i) {
            QJsonObject item = runsArr[i].toObject();
            if (item.value(QLatin1String("app_id")).toString() == appId
                && item.value(QLatin1String("entry_id")).toString() == entryId
                && item.value(QLatin1String("app_build")).toString() == appBuild) {
                item.insert(QStringLiteral("baseline_status"),
                            item.value(QLatin1String("run_id")).toString() == runId
                                ? QStringLiteral("approved")
                                : QStringLiteral("candidate"));
                runsArr[i] = item;
            }
        }
        repoIndex.insert(QStringLiteral("runs"), runsArr);
    }

    auto readBackup = [](const QString &p, bool *existedOut, QByteArray *dataOut, QString *errOut) -> bool {
        if (existedOut) *existedOut = false;
        if (dataOut) dataOut->clear();
        QFile f(p);
        if (!f.exists()) {
            return true;
        }
        if (!f.open(QIODevice::ReadOnly)) {
            if (errOut) *errOut = QStringLiteral("Cannot read existing file for transactional backup: %1").arg(p);
            return false;
        }
        if (existedOut) *existedOut = true;
        if (dataOut) *dataOut = f.readAll();
        return true;
    };
    auto restoreBackup = [](const QString &p, bool existed, const QByteArray &data) {
        if (!existed) {
            QFile::remove(p);
            return;
        }
        QFile f(p);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            f.write(data);
            f.flush();
        }
    };

    bool hadRecipeBak = false, hadManifestBak = false, hadIndexBak = false, hadPtrBak = false;
    QByteArray recipeBak, manifestBak, indexBak, ptrBak;
    if ((hasPromotedRecipe && !readBackup(stressRecipePath, &hadRecipeBak, &recipeBak, errorOut))
        || !readBackup(manifestPath, &hadManifestBak, &manifestBak, errorOut)
        || (hasRepoIndex && !readBackup(repoIndexPath, &hadIndexBak, &indexBak, errorOut))
        || !readBackup(approvedPtrPath, &hadPtrBak, &ptrBak, errorOut)) {
        return false;
    }

    auto rollbackAll = [&]() {
        if (hasPromotedRecipe) restoreBackup(stressRecipePath, hadRecipeBak, recipeBak);
        restoreBackup(manifestPath, hadManifestBak, manifestBak);
        if (hasRepoIndex) restoreBackup(repoIndexPath, hadIndexBak, indexBak);
        restoreBackup(approvedPtrPath, hadPtrBak, ptrBak);
    };

    if (hasPromotedRecipe && !writeJsonAtomic(stressRecipePath, promotedRecipe.toJson(/*includeDigest=*/true), errorOut)) {
        rollbackAll();
        return false;
    }
    if (!writeJsonAtomic(manifestPath, manifest, errorOut)) {
        rollbackAll();
        return false;
    }
    if (hasRepoIndex && !writeJsonAtomic(repoIndexPath, repoIndex, errorOut)) {
        rollbackAll();
        return false;
    }
    if (!writeJsonAtomic(approvedPtrPath, ptrObj, errorOut)) {
        rollbackAll();
        return false;
    }

    return true;
}

} // namespace wv
