#include "plan/plan_compiler.h"
#include "engine/failure_attributor.h"
#include "engine/lifecycle_strategy.h"
#include "plan/action_registry.h"
#include "probe/capability_probe.h"
#include "report/result_aggregator.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonDocument>
#include <QSet>

#include <functional>
#include <queue>
#include <vector>

namespace wv {

namespace {

QStringList jsonToStringList(const QJsonArray &arr, bool *allStrings = nullptr) {
    if (allStrings) *allStrings = true;
    QStringList out;
    for (const QJsonValue &v : arr) {
        if (!v.isString()) {
            if (allStrings) *allStrings = false;
            continue;
        }
        out.append(v.toString());
    }
    return out;
}

QJsonArray strListToJson(const QStringList &list) {
    QJsonArray arr;
    for (const QString &s : list) arr.append(s);
    return arr;
}

bool loadJsonFile(const QString &path, QJsonObject *objOut, QString *errOut) {
    if (objOut) *objOut = QJsonObject{};
    if (errOut) errOut->clear();
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errOut) *errOut = QStringLiteral("Cannot open profile file: %1").arg(path);
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errOut) *errOut = QStringLiteral("Invalid JSON in %1: %2").arg(path, pe.errorString());
        return false;
    }
    if (objOut) *objOut = doc.object();
    return true;
}

ProfileThresholds parseThresholds(const QJsonObject &obj) {
    ProfileThresholds t;
    if (obj.contains(QLatin1String("ready_timeout_ms"))) t.readyTimeoutMs = obj.value(QLatin1String("ready_timeout_ms")).toInt(t.readyTimeoutMs);
    if (obj.contains(QLatin1String("cross_arch_ready_timeout_ms"))) t.crossArchReadyTimeoutMs = obj.value(QLatin1String("cross_arch_ready_timeout_ms")).toInt(t.crossArchReadyTimeoutMs);
    if (obj.contains(QLatin1String("graceful_exit_timeout_ms"))) t.gracefulExitTimeoutMs = obj.value(QLatin1String("graceful_exit_timeout_ms")).toInt(t.gracefulExitTimeoutMs);
    if (obj.contains(QLatin1String("anr_timeout_ms"))) t.anrTimeoutMs = obj.value(QLatin1String("anr_timeout_ms")).toInt(t.anrTimeoutMs);
    if (obj.contains(QLatin1String("idle_cpu_warn_percent"))) t.idleCpuWarnPercent = obj.value(QLatin1String("idle_cpu_warn_percent")).toDouble(t.idleCpuWarnPercent);
    if (obj.contains(QLatin1String("idle_cpu_warn_duration_ms"))) t.idleCpuWarnDurationMs = obj.value(QLatin1String("idle_cpu_warn_duration_ms")).toInt(t.idleCpuWarnDurationMs);
    if (obj.contains(QLatin1String("telemetry_interval_ms"))) t.telemetryIntervalMs = obj.value(QLatin1String("telemetry_interval_ms")).toInt(t.telemetryIntervalMs);
    if (obj.contains(QLatin1String("stress_telemetry_interval_ms"))) t.stressTelemetryIntervalMs = obj.value(QLatin1String("stress_telemetry_interval_ms")).toInt(t.stressTelemetryIntervalMs);
    if (obj.contains(QLatin1String("memory_warmup_ms"))) t.memoryWarmupMs = obj.value(QLatin1String("memory_warmup_ms")).toInt(t.memoryWarmupMs);
    if (obj.contains(QLatin1String("memory_min_samples"))) t.memoryMinSamples = obj.value(QLatin1String("memory_min_samples")).toInt(t.memoryMinSamples);
    if (obj.contains(QLatin1String("stable_window_ms"))) t.stableWindowMs = std::max(0, obj.value(QLatin1String("stable_window_ms")).toInt(t.stableWindowMs));
    if (obj.contains(QLatin1String("max_auto_relaunch"))) t.maxAutoRelaunch = std::max(0, obj.value(QLatin1String("max_auto_relaunch")).toInt(t.maxAutoRelaunch));
    if (obj.contains(QLatin1String("min_main_width"))) t.minMainWidth = std::max(0, obj.value(QLatin1String("min_main_width")).toInt(t.minMainWidth));
    if (obj.contains(QLatin1String("min_main_height"))) t.minMainHeight = std::max(0, obj.value(QLatin1String("min_main_height")).toInt(t.minMainHeight));
    return t;
}

} // namespace

QString ValidationError::format() const {
    return QStringLiteral("%1 / %2 / %3: %4")
        .arg(caseId.isEmpty() ? QStringLiteral("<plan>") : caseId,
             stepId.isEmpty() ? QStringLiteral("-") : stepId,
             fieldPath,
             message);
}

QJsonObject ValidationError::toJson() const {
    return QJsonObject{
        {"case_id", caseId},
        {"step_id", stepId},
        {"field_path", fieldPath},
        {"message", message},
    };
}

QJsonObject TestCaseSpec::toJson() const {
    QJsonArray stepArr;
    for (const auto &s : steps) {
        QJsonObject stepObj = s.params;
        if (!s.id.isEmpty()) stepObj.insert(QStringLiteral("id"), s.id);
        if (!s.action.isEmpty()) stepObj.insert(QStringLiteral("action"), s.action);
        stepArr.append(stepObj);
    }
    QJsonObject obj{
        {"case_id", caseId},
        {"name", name},
        {"category_id", toString(category)},
        {"severity", toString(severity)},
        {"required", required},
        {"intensity", toString(intensity)},
        {"source", toString(source)},
        {"depends_on", strListToJson(dependsOn)},
        {"platforms", strListToJson(platforms)},
        {"requires", strListToJson(requiresCaps)},
        {"preconditions", strListToJson(preconditions)},
        {"steps", stepArr},
    };
    if (parentEventId >= 0) {
        obj.insert(QStringLiteral("parent_event_id"), parentEventId);
    }
    if (hasStressProfile) {
        obj.insert(QStringLiteral("stress_profile"), stressProfile);
    }
    if (!requirementIds.isEmpty()) {
        obj.insert(QStringLiteral("requirement_ids"), strListToJson(requirementIds));
    }
    if (!caseOrigin.isEmpty()) {
        obj.insert(QStringLiteral("case_origin"), caseOrigin);
    }
    if (planNotSupported) {
        obj.insert(QStringLiteral("plan_not_supported"), true);
        obj.insert(QStringLiteral("plan_not_supported_reason"), planNotSupportedReason);
    }
    return obj;
}

QJsonObject ProfileThresholds::toJson() const {
    QJsonObject o{
        {"ready_timeout_ms", readyTimeoutMs},
        {"cross_arch_ready_timeout_ms", crossArchReadyTimeoutMs},
        {"graceful_exit_timeout_ms", gracefulExitTimeoutMs},
        {"anr_timeout_ms", anrTimeoutMs},
        {"idle_cpu_warn_percent", idleCpuWarnPercent},
        {"idle_cpu_warn_duration_ms", idleCpuWarnDurationMs},
        {"telemetry_interval_ms", telemetryIntervalMs},
        {"stress_telemetry_interval_ms", stressTelemetryIntervalMs},
        {"memory_warmup_ms", memoryWarmupMs},
        {"memory_min_samples", memoryMinSamples},
        {"stable_window_ms", stableWindowMs},
        {"max_auto_relaunch", maxAutoRelaunch},
    };
    if (minMainWidth > 0) o.insert(QStringLiteral("min_main_width"), minMainWidth);
    if (minMainHeight > 0) o.insert(QStringLiteral("min_main_height"), minMainHeight);
    return o;
}

QJsonObject TestPlan::toJson() const {
    QJsonArray arr;
    for (const auto &c : cases) {
        arr.append(c.toJson());
    }
    QJsonObject obj{
        {"schema_version", schemaVersion},
        {"suite_id", suiteId},
        {"entry_id", entryId},
        {"app_profile", appProfile},
        {"profile_display_name", profileDisplayName},
        {"template_version", templateVersion},
        {"lifecycle", toString(lifecycle)},
        {"intensity", toString(intensity)},
        {"ai_enabled", aiEnabled},
        {"login_strategy", loginStrategy},
        {"thresholds", thresholds.toJson()},
        {"cases", arr},
    };
    if (!effectiveOverrides.isEmpty()) {
        obj.insert(QStringLiteral("effective_overrides"), effectiveOverrides);
    }
    if (!keytipsMap.isEmpty()) {
        obj.insert(QStringLiteral("keytips_map"), keytipsMap);
    }
    if (!requirementsCoverage.isEmpty()) {
        obj.insert(QStringLiteral("requirements_coverage"), requirementsCoverage);
    }
    return obj;
}

bool PlanCompiler::parseCaseJson(const QJsonObject &obj,
                                 TestCaseSpec *out,
                                 QList<ValidationError> *errorsOut) {
    return parseCaseJson(obj, out, errorsOut, &ActionRegistry::defaultRegistry());
}

bool PlanCompiler::parseCaseJson(const QJsonObject &obj,
                                 TestCaseSpec *out,
                                 QList<ValidationError> *errorsOut,
                                 const ActionRegistry *registry) {
    if (out) *out = TestCaseSpec{};
    QList<ValidationError> localErrs;
    const ActionRegistry *reg = registry ? registry : &ActionRegistry::defaultRegistry();

    const QString cid = obj.value(QLatin1String("case_id")).toString().trimmed();
    auto addErr = [&](const QString &stepId, const QString &field, const QString &msg) {
        localErrs.append(ValidationError{cid, stepId, field, msg});
    };

    if (cid.isEmpty()) {
        addErr({}, QStringLiteral("case_id"), QStringLiteral("case_id must be a non-empty string"));
    }

    const QString name = obj.value(QLatin1String("name")).toString().trimmed();
    if (name.isEmpty()) {
        addErr({}, QStringLiteral("name"), QStringLiteral("name must be a non-empty string"));
    }

    if (obj.contains(QLatin1String("priority"))) {
        addErr({}, QStringLiteral("priority"), QStringLiteral("deprecated field 'priority' is forbidden in v0.2; use 'severity' (P0-P3)"));
    }

    CategoryId cat = CategoryId::Lifecycle;
    if (!parseCategoryId(obj.value(QLatin1String("category_id")).toString(), &cat)) {
        addErr({}, QStringLiteral("category_id"), QStringLiteral("invalid or missing category_id"));
    }

    Severity sev = Severity::P1;
    if (!obj.contains(QLatin1String("severity"))
        || !obj.value(QLatin1String("severity")).isString()
        || !parseSeverity(obj.value(QLatin1String("severity")).toString(), &sev)) {
        addErr({}, QStringLiteral("severity"), QStringLiteral("missing or unknown severity (must be P0, P1, P2, or P3)"));
    }

    bool required = true;
    if (!obj.contains(QLatin1String("required")) || !obj.value(QLatin1String("required")).isBool()) {
        addErr({}, QStringLiteral("required"), QStringLiteral("required must be a boolean"));
    } else {
        required = obj.value(QLatin1String("required")).toBool();
    }

    Intensity intensity = Intensity::Low;
    if (obj.contains(QLatin1String("intensity"))) {
        if (!parseIntensity(obj.value(QLatin1String("intensity")).toString(), &intensity)) {
            addErr({}, QStringLiteral("intensity"), QStringLiteral("invalid intensity (must be LOW or HIGH)"));
        }
    }

    CaseSource source = CaseSource::Fixed;
    if (!parseCaseSource(obj.value(QLatin1String("source")).toString(), &source)) {
        addErr({}, QStringLiteral("source"), QStringLiteral("invalid or missing source"));
    }

    qint64 parentEventId = -1;
    if (source == CaseSource::AiRuntimeExpanded) {
        const QJsonValue pev = obj.value(QLatin1String("parent_event_id"));
        const qint64 parsedId = pev.isDouble() ? static_cast<qint64>(pev.toDouble(-1.0)) : -1;
        if (!obj.contains(QLatin1String("parent_event_id")) || parsedId < 0) {
            addErr({}, QStringLiteral("parent_event_id"), QStringLiteral("AI_RUNTIME_EXPANDED case requires non-negative parent_event_id"));
        } else {
            parentEventId = parsedId;
        }
    }

    QStringList dependsOn;
    if (obj.contains(QLatin1String("depends_on"))) {
        if (!obj.value(QLatin1String("depends_on")).isArray()) {
            addErr({}, QStringLiteral("depends_on"), QStringLiteral("depends_on must be an array"));
        } else {
            bool allStr = true;
            dependsOn = jsonToStringList(obj.value(QLatin1String("depends_on")).toArray(), &allStr);
            if (!allStr) addErr({}, QStringLiteral("depends_on"), QStringLiteral("depends_on entries must be strings"));
        }
    }

    QStringList platforms;
    if (!obj.value(QLatin1String("platforms")).isArray()) {
        addErr({}, QStringLiteral("platforms"), QStringLiteral("platforms must be a non-empty array"));
    } else {
        platforms = jsonToStringList(obj.value(QLatin1String("platforms")).toArray());
        if (platforms.isEmpty()) {
            addErr({}, QStringLiteral("platforms"), QStringLiteral("platforms must not be empty"));
        }
        for (const QString &pl : platforms) {
            if (pl != QLatin1String("WINE") && pl != QLatin1String("WINDOWS")) {
                addErr({}, QStringLiteral("platforms"), QStringLiteral("unknown platform '%1'").arg(pl));
            }
        }
    }

    QStringList requiresCaps;
    if (obj.contains(QLatin1String("requires"))) {
        if (!obj.value(QLatin1String("requires")).isArray()) {
            addErr({}, QStringLiteral("requires"), QStringLiteral("requires must be an array"));
        } else {
            requiresCaps = jsonToStringList(obj.value(QLatin1String("requires")).toArray());
        }
    }

    QStringList preconditions;
    if (obj.contains(QLatin1String("preconditions"))) {
        if (!obj.value(QLatin1String("preconditions")).isArray()) {
            addErr({}, QStringLiteral("preconditions"), QStringLiteral("preconditions must be an array"));
        } else {
            preconditions = jsonToStringList(obj.value(QLatin1String("preconditions")).toArray());
        }
    }

    bool hasStress = obj.contains(QLatin1String("stress_profile"));
    QJsonObject stressObj;
    if (hasStress) {
        if (!obj.value(QLatin1String("stress_profile")).isObject()) {
            addErr({}, QStringLiteral("stress_profile"), QStringLiteral("stress_profile must be an object"));
        } else if (intensity != Intensity::High || cat != CategoryId::Stress) {
            addErr({}, QStringLiteral("stress_profile"), QStringLiteral("stress_profile is only allowed on HIGH CAT_STRESS cases"));
        } else {
            stressObj = obj.value(QLatin1String("stress_profile")).toObject();
        }
    }

    QList<StepSpec> steps;
    if (!obj.value(QLatin1String("steps")).isArray() || obj.value(QLatin1String("steps")).toArray().isEmpty()) {
        addErr({}, QStringLiteral("steps"), QStringLiteral("steps must be a non-empty ordered array"));
    } else {
        const QJsonArray stepArr = obj.value(QLatin1String("steps")).toArray();
        QSet<QString> seenStepIds;
        QSet<QString> boundRefs;
        bool hasAssert = false;

        for (int i = 0; i < stepArr.size(); ++i) {
            if (!stepArr[i].isObject()) {
                addErr(QStringLiteral("#%1").arg(i), QStringLiteral("steps"), QStringLiteral("step entry must be an object"));
                continue;
            }
            const QJsonObject st = stepArr[i].toObject();
            const QString sid = st.value(QLatin1String("id")).toString().trimmed();
            if (sid.isEmpty()) {
                addErr(QStringLiteral("#%1").arg(i), QStringLiteral("steps.id"), QStringLiteral("step id is required"));
            } else if (seenStepIds.contains(sid)) {
                addErr(sid, QStringLiteral("steps.id"), QStringLiteral("duplicate step id '%1'").arg(sid));
            } else {
                seenStepIds.insert(sid);
            }

            const QString action = st.value(QLatin1String("action")).toString().trimmed();
            if (!reg || !reg->isLoaded()) {
                addErr(sid, QStringLiteral("steps.action"), QStringLiteral("ActionRegistry is not loaded"));
            } else {
                const bool stepValid = reg->validateStep(cid, sid, st, &localErrs);
                if (stepValid && reg->isAssertion(action)) {
                    hasAssert = true;
                }
            }

            for (const QString &refKey : {QStringLiteral("target_ref"), QStringLiteral("token_ref"), QStringLiteral("baseline_ref")}) {
                if (st.contains(refKey)) {
                    const QString refVal = st.value(refKey).toString();
                    if (refVal.isEmpty() || !boundRefs.contains(refVal)) {
                        addErr(sid, QStringLiteral("steps.%1").arg(refKey),
                               QStringLiteral("unbound reference '%1' (must be bound by an earlier step)").arg(refVal));
                    }
                }
            }
            if (st.contains(QLatin1String("bind"))) {
                const QString b = st.value(QLatin1String("bind")).toString().trimmed();
                if (!b.isEmpty()) boundRefs.insert(b);
            }

            steps.append(StepSpec{sid, action, st});
        }

        if (!hasAssert) {
            addErr({}, QStringLiteral("steps"), QStringLiteral("case must contain at least one registered assertion step"));
        }
    }

    if (errorsOut) {
        errorsOut->append(localErrs);
    }
    if (!localErrs.isEmpty()) {
        return false;
    }

    if (out) {
        out->caseId = cid;
        out->name = name;
        out->category = cat;
        out->severity = sev;
        out->required = required;
        out->intensity = intensity;
        out->source = source;
        out->parentEventId = parentEventId;
        out->dependsOn = dependsOn;
        out->platforms = platforms;
        out->requiresCaps = requiresCaps;
        out->preconditions = preconditions;
        if (obj.value(QLatin1String("requirement_ids")).isArray()) {
            for (const QJsonValue &rv : obj.value(QLatin1String("requirement_ids")).toArray()) {
                if (rv.isString() && !rv.toString().trimmed().isEmpty()) {
                    out->requirementIds.append(rv.toString().trimmed());
                }
            }
        }
        out->hasStressProfile = hasStress;
        out->stressProfile = stressObj;
        out->steps = steps;
    }
    return true;
}

bool PlanCompiler::validateCases(const QList<TestCaseSpec> &cases,
                                 QList<ValidationError> *errorsOut) {
    QList<ValidationError> localErrs;
    QHash<QString, QStringList> depGraph;
    QSet<QString> ids;

    for (const auto &c : cases) {
        if (ids.contains(c.caseId)) {
            localErrs.append(ValidationError{c.caseId, {}, QStringLiteral("case_id"),
                                             QStringLiteral("duplicate case_id in plan")});
        }
        ids.insert(c.caseId);
        depGraph.insert(c.caseId, c.dependsOn);
    }

    for (const auto &c : cases) {
        const int curStage = caseExecutionStage(c.caseId);
        for (const QString &dep : c.dependsOn) {
            if (!ids.contains(dep)) {
                localErrs.append(ValidationError{c.caseId, {}, QStringLiteral("depends_on"),
                                                 QStringLiteral("dependency '%1' not registered in plan").arg(dep)});
            } else if (caseExecutionStage(dep) > curStage) {
                localErrs.append(ValidationError{
                    c.caseId, {}, QStringLiteral("depends_on"),
                    QStringLiteral("cross-stage reverse dependency: '%1' (stage %2) cannot depend on '%3' (stage %4)")
                        .arg(c.caseId)
                        .arg(curStage)
                        .arg(dep)
                        .arg(caseExecutionStage(dep))});
            }
        }
    }

    // 3-color DFS cycle detection: 0=unvisited, 1=visiting, 2=done
    QHash<QString, int> color;
    std::function<bool(const QString &)> hasCycle = [&](const QString &node) -> bool {
        color[node] = 1;
        for (const QString &nxt : depGraph.value(node)) {
            if (!ids.contains(nxt)) continue;
            const int st = color.value(nxt, 0);
            if (st == 1) return true;
            if (st == 0 && hasCycle(nxt)) return true;
        }
        color[node] = 2;
        return false;
    };

    for (const auto &c : cases) {
        if (color.value(c.caseId, 0) == 0 && hasCycle(c.caseId)) {
            localErrs.append(ValidationError{c.caseId, {}, QStringLiteral("depends_on"),
                                             QStringLiteral("circular dependency detected involving '%1'").arg(c.caseId)});
        }
    }

    if (errorsOut) errorsOut->append(localErrs);
    return localErrs.isEmpty();
}

int PlanCompiler::caseExecutionStage(const QString &caseId) {
    if (caseId == QLatin1String("BASE-01")) return 0;
    if (caseId == QLatin1String("BASE-02")) return 1;
    if (caseId == QLatin1String("BASE-06")) return 3;
    if (caseId == QLatin1String("BASE-02-REUSE")) return 4;
    return 2;
}

QList<const TestCaseSpec *> PlanCompiler::sortStageCasesTopologically(
    const QList<const TestCaseSpec *> &stageCases) {
    const int n = stageCases.size();
    if (n <= 1) return stageCases;

    QHash<QString, int> idToIndex;
    idToIndex.reserve(n);
    for (int i = 0; i < n; ++i) {
        if (stageCases[i]) {
            idToIndex.insert(stageCases[i]->caseId, i);
        }
    }

    std::vector<int> inDegree(static_cast<size_t>(n), 0);
    std::vector<std::vector<int>> dependents(static_cast<size_t>(n));
    for (int i = 0; i < n; ++i) {
        if (!stageCases[i]) continue;
        QSet<int> seenDeps;
        for (const QString &dep : stageCases[i]->dependsOn) {
            auto it = idToIndex.constFind(dep);
            if (it == idToIndex.constEnd()) continue;
            const int depIdx = it.value();
            if (depIdx == i || seenDeps.contains(depIdx)) continue;
            seenDeps.insert(depIdx);
            dependents[static_cast<size_t>(depIdx)].push_back(i);
            inDegree[static_cast<size_t>(i)] += 1;
        }
    }

    // Min-heap by original template index guarantees stable relative order among independent cases (T6)
    std::priority_queue<int, std::vector<int>, std::greater<int>> ready;
    for (int i = 0; i < n; ++i) {
        if (inDegree[static_cast<size_t>(i)] == 0) {
            ready.push(i);
        }
    }

    QList<const TestCaseSpec *> ordered;
    ordered.reserve(n);
    std::vector<bool> emitted(static_cast<size_t>(n), false);
    while (!ready.empty()) {
        const int u = ready.top();
        ready.pop();
        emitted[static_cast<size_t>(u)] = true;
        ordered.append(stageCases[u]);
        for (int v : dependents[static_cast<size_t>(u)]) {
            inDegree[static_cast<size_t>(v)] -= 1;
            if (inDegree[static_cast<size_t>(v)] == 0) {
                ready.push(v);
            }
        }
    }

    for (int i = 0; i < n; ++i) {
        if (!emitted[static_cast<size_t>(i)]) {
            ordered.append(stageCases[i]);
        }
    }
    return ordered;
}

bool PlanCompiler::validatePlan(const TestPlan &plan, QList<ValidationError> *errorsOut) {
    QList<ValidationError> localErrs;
    if (plan.intensity == Intensity::Low) {
        for (const auto &c : plan.cases) {
            if (c.hasStressProfile || c.intensity == Intensity::High) {
                localErrs.append(ValidationError{c.caseId, {}, QStringLiteral("stress_profile"),
                                                 QStringLiteral("HIGH/stress case is forbidden under LOW intensity")});
            }
        }
    }
    validateCases(plan.cases, &localErrs);
    if (errorsOut) errorsOut->append(localErrs);
    return localErrs.isEmpty();
}

static bool isNonProfileMetadataFile(const QString &fileName) {
    static const QSet<QString> kMetaFiles = {
        QStringLiteral("baseline_l0.json"),
        QStringLiteral("action_registry.json"),
        QStringLiteral("requirements.json"),
        QStringLiteral("regression_manifest.json"),
        QStringLiteral("stress_recipe.json"),
        QStringLiteral("stress_result.json"),
        QStringLiteral("wine_tests.json"),
    };
    return kMetaFiles.contains(fileName);
}

static QStringList discoverProfileFiles(const QString &profilesDir) {
    QStringList out;
    const QDir dir(profilesDir);
    for (const QString &fn : dir.entryList({QStringLiteral("*.json")}, QDir::Files, QDir::Name)) {
        if (isNonProfileMetadataFile(fn)) continue;
        out.append(dir.filePath(fn));
    }
    const QString appsDir = dir.filePath(QStringLiteral("apps"));
    if (QFileInfo(appsDir).isDir()) {
        QStringList appFiles;
        QDirIterator it(appsDir, {QStringLiteral("*.json")}, QDir::Files, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString full = it.next();
            if (isNonProfileMetadataFile(QFileInfo(full).fileName())) continue;
            appFiles.append(full);
        }
        appFiles.sort();
        out.append(appFiles);
    }
    return out;
}

ProfileMatchResult PlanCompiler::classifyEntry(const CandidateEntry &entry, const QString &profilesDir) {
    ProfileMatchResult best;
    best.profileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    best.displayName = QStringLiteral("单机工具与效率软件类");
    best.defaultLifecycle = entry.terminal ? LifecycleType::Cli : LifecycleType::Gui;

    const QStringList files = discoverProfileFiles(profilesDir);
    const QString exeBase = QFileInfo(entry.winEntryPath.isEmpty() ? entry.resolvedLauncher : entry.winEntryPath)
                                .completeBaseName()
                                .toLower();
    const QString dispLower = entry.displayName.toLower();

    for (const QString &filePath : files) {
        QJsonObject prof;
        QString err;
        if (!loadJsonFile(filePath, &prof, &err)) continue;

        const QJsonObject rules = prof.value(QLatin1String("match_rules")).toObject();
        const int minScore = rules.value(QLatin1String("min_score")).toInt(15);
        int score = 0;
        QStringList signalsHit;

        const QStringList ruleCats = jsonToStringList(rules.value(QLatin1String("desktop_categories")).toArray());
        for (const QString &c : entry.categories) {
            for (const QString &rc : ruleCats) {
                if (c.compare(rc, Qt::CaseInsensitive) == 0) {
                    score += 25;
                    signalsHit.append(QStringLiteral("category:%1").arg(rc));
                }
            }
        }

        const QStringList ruleKws = jsonToStringList(rules.value(QLatin1String("exe_keywords")).toArray());
        for (const QString &kw : ruleKws) {
            const QString k = kw.toLower();
            if ((!exeBase.isEmpty() && exeBase.contains(k)) || dispLower.contains(k)) {
                score += 30;
                signalsHit.append(QStringLiteral("keyword:%1").arg(kw));
            }
        }

        const QStringList ruleImps = jsonToStringList(rules.value(QLatin1String("pe_imports_any")).toArray());
        for (const QString &imp : ruleImps) {
            if (entry.pe.importedDlls.contains(imp.toLower())) {
                score += 10;
                signalsHit.append(QStringLiteral("pe_import:%1").arg(imp));
            }
        }

        const bool isAppSpecific = !prof.value(QLatin1String("extends")).toString().trimmed().isEmpty();
        const int effectiveScore = (score >= minScore && isAppSpecific) ? (score + 15) : score;
        if (score >= minScore && effectiveScore > best.score) {
            best.score = effectiveScore;
            best.profileId = prof.value(QLatin1String("profile_id")).toString();
            best.displayName = prof.value(QLatin1String("display_name")).toString();
            best.loginGateHint = prof.value(QLatin1String("login_gate_hint")).toString(QStringLiteral("NONE"));
            LifecycleType lc = LifecycleType::Gui;
            if (parseLifecycleType(prof.value(QLatin1String("default_lifecycle")).toString(), &lc)) {
                best.defaultLifecycle = entry.terminal ? LifecycleType::Cli : lc;
            }
            best.matchedSignals = signalsHit;
        }
    }
    return best;
}

bool PlanCompiler::compile(const CandidateEntry &entry,
                           const QString &profilesDir,
                           const QString &explicitProfileId,
                           Intensity intensity,
                           bool aiEnabled,
                           const QString &loginStrategy,
                           TestPlan *planOut,
                           QList<ValidationError> *errorsOut,
                           QString *blockReasonCodeOut,
                           QString *blockMessageOut) {
    return compile(entry, profilesDir, explicitProfileId, intensity, aiEnabled, loginStrategy,
                   nullptr, planOut, errorsOut, blockReasonCodeOut, blockMessageOut);
}

bool PlanCompiler::compile(const CandidateEntry &entry,
                           const QString &profilesDir,
                           const QString &explicitProfileId,
                           Intensity intensity,
                           bool aiEnabled,
                           const QString &loginStrategy,
                           const ActionRegistry *registryOverride,
                           TestPlan *planOut,
                           QList<ValidationError> *errorsOut,
                           QString *blockReasonCodeOut,
                           QString *blockMessageOut) {
    if (planOut) *planOut = TestPlan{};
    if (errorsOut) errorsOut->clear();
    if (blockReasonCodeOut) blockReasonCodeOut->clear();
    if (blockMessageOut) blockMessageOut->clear();

    // v0.2 Section 5.2 hard gate: HIGH without AI must be blocked at preflight
    if (intensity == Intensity::High && !aiEnabled) {
        if (blockReasonCodeOut) *blockReasonCodeOut = QStringLiteral("AI_MODEL_REQUIRED_FOR_HIGH");
        if (blockMessageOut) *blockMessageOut = QStringLiteral("HIGH intensity requires AI mode (text + multimodal models) enabled");
        return false;
    }

    const QDir dir(profilesDir);
    QJsonObject baseObj;
    QString err;
    if (!loadJsonFile(dir.filePath(QStringLiteral("baseline_l0.json")), &baseObj, &err)) {
        if (blockReasonCodeOut) *blockReasonCodeOut = QStringLiteral("PROFILE_LOAD_FAILED");
        if (blockMessageOut) *blockMessageOut = err;
        return false;
    }

    TestPlan plan;
    plan.entryId = entry.entryId;
    plan.intensity = intensity;
    plan.aiEnabled = aiEnabled;
    plan.loginStrategy = loginStrategy.isEmpty() ? QStringLiteral("skip") : loginStrategy;
    plan.thresholds = parseThresholds(baseObj.value(QLatin1String("thresholds")).toObject());

    ActionRegistry loadedReg;
    const ActionRegistry *activeRegistry = registryOverride;
    if (!activeRegistry) {
        QString regErr;
        loadedReg = ActionRegistry::loadForProfilesDir(profilesDir, &regErr);
        if (!loadedReg.isLoaded()) {
            if (blockReasonCodeOut) *blockReasonCodeOut = QStringLiteral("ACTION_REGISTRY_LOAD_FAILED");
            if (blockMessageOut) {
                *blockMessageOut = regErr.isEmpty()
                    ? QStringLiteral("Failed to load ActionRegistry from %1").arg(profilesDir)
                    : regErr;
            }
            return false;
        }
        activeRegistry = &loadedReg;
    } else if (!activeRegistry->isLoaded()) {
        if (blockReasonCodeOut) *blockReasonCodeOut = QStringLiteral("ACTION_REGISTRY_LOAD_FAILED");
        if (blockMessageOut) *blockMessageOut = QStringLiteral("Provided ActionRegistry snapshot is empty");
        return false;
    }

    QList<ValidationError> errs;
    auto ingestCases = [&](const QJsonArray &arr, bool allowOverride) {
        for (const QJsonValue &v : arr) {
            TestCaseSpec spec;
            if (!parseCaseJson(v.toObject(), &spec, &errs, activeRegistry)) {
                continue;
            }
            // In LOW intensity, exclude HIGH-only (e.g. stress) cases
            if (intensity == Intensity::Low && spec.intensity == Intensity::High) {
                continue;
            }
            if (allowOverride) {
                bool replaced = false;
                for (int i = 0; i < plan.cases.size(); ++i) {
                    if (plan.cases[i].caseId == spec.caseId) {
                        plan.cases[i] = spec;
                        replaced = true;
                        break;
                    }
                }
                if (replaced) continue;
            }
            plan.cases.append(spec);
        }
    };

    ingestCases(baseObj.value(QLatin1String("cases")).toArray(), false);

    // Select domain or app-specific profile (supports recursive discovery & strict "extends" inheritance)
    const QString explicitTrimmed = explicitProfileId.trimmed();
    QString wantedProfile = explicitTrimmed;
    ProfileMatchResult matched = classifyEntry(entry, profilesDir);
    if (wantedProfile.isEmpty()) {
        wantedProfile = matched.profileId;
    }
    plan.appProfile = wantedProfile;
    plan.profileDisplayName = matched.displayName;
    plan.lifecycle = matched.defaultLifecycle;

    QHash<QString, QJsonObject> allProfiles;
    for (const QString &filePath : discoverProfileFiles(profilesDir)) {
        QJsonObject cand;
        if (!loadJsonFile(filePath, &cand, nullptr)) continue;
        const QString pid = cand.value(QLatin1String("profile_id")).toString();
        if (!pid.isEmpty()) {
            allProfiles.insert(pid, cand);
        }
    }

    // F5: Strictly reject unknown explicit profile instead of silently executing only L0 baseline!
    if (!allProfiles.contains(wantedProfile)) {
        if (!explicitTrimmed.isEmpty() || !allProfiles.isEmpty()) {
            if (blockReasonCodeOut) *blockReasonCodeOut = QStringLiteral("UNKNOWN_PROFILE");
            if (blockMessageOut) {
                *blockMessageOut = QStringLiteral("Requested profile '%1' does not exist in %2")
                                       .arg(wantedProfile, profilesDir);
            }
            return false;
        }
    }

    if (allProfiles.contains(wantedProfile)) {
        // Resolve inheritance chain strictly: reject missing parents and inheritance cycles (F5)
        QList<QJsonObject> chain;
        QSet<QString> visited;
        QString curId = wantedProfile;
        while (!curId.isEmpty()) {
            if (visited.contains(curId)) {
                if (blockReasonCodeOut) *blockReasonCodeOut = QStringLiteral("PROFILE_INHERITANCE_CYCLE");
                if (blockMessageOut) {
                    *blockMessageOut = QStringLiteral("Profile inheritance cycle detected involving '%1'").arg(curId);
                }
                return false;
            }
            if (!allProfiles.contains(curId)) {
                if (blockReasonCodeOut) *blockReasonCodeOut = QStringLiteral("MISSING_PARENT_PROFILE");
                if (blockMessageOut) {
                    *blockMessageOut = QStringLiteral("Profile '%1' extends missing parent profile '%2'")
                                           .arg(wantedProfile, curId);
                }
                return false;
            }
            if (chain.size() >= 16) {
                if (blockReasonCodeOut) *blockReasonCodeOut = QStringLiteral("PROFILE_INHERITANCE_CYCLE");
                if (blockMessageOut) {
                    *blockMessageOut = QStringLiteral("Profile inheritance depth exceeded limit for '%1'").arg(wantedProfile);
                }
                return false;
            }
            visited.insert(curId);
            const QJsonObject obj = allProfiles.value(curId);
            chain.prepend(obj);
            curId = obj.value(QLatin1String("extends")).toString().trimmed();
        }
        for (int idx = 0; idx < chain.size(); ++idx) {
            const QJsonObject &layer = chain[idx];
            plan.profileDisplayName = layer.value(QLatin1String("display_name")).toString(plan.profileDisplayName);
            LifecycleType lc = plan.lifecycle;
            if (parseLifecycleType(layer.value(QLatin1String("default_lifecycle")).toString(), &lc)) {
                plan.lifecycle = entry.terminal ? LifecycleType::Cli : lc;
            }
            if (layer.value(QLatin1String("thresholds")).isObject()) {
                QJsonObject mergedThr = plan.thresholds.toJson();
                const QJsonObject ov = layer.value(QLatin1String("thresholds")).toObject();
                for (auto it = ov.constBegin(); it != ov.constEnd(); ++it) {
                    mergedThr.insert(it.key(), it.value());
                }
                plan.thresholds = parseThresholds(mergedThr);
            }
            if (layer.value(QLatin1String("keytips_map")).isObject()) {
                const QJsonObject km = layer.value(QLatin1String("keytips_map")).toObject();
                for (auto it = km.constBegin(); it != km.constEnd(); ++it) {
                    if (it.key() == QLatin1String("bindings") && it.value().isObject()
                        && plan.keytipsMap.value(QLatin1String("bindings")).isObject()) {
                        QJsonObject mergedBindings = plan.keytipsMap.value(QLatin1String("bindings")).toObject();
                        const QJsonObject sub = it.value().toObject();
                        for (auto bit = sub.constBegin(); bit != sub.constEnd(); ++bit) {
                            mergedBindings.insert(bit.key(), bit.value());
                        }
                        plan.keytipsMap.insert(QStringLiteral("bindings"), mergedBindings);
                    } else {
                        plan.keytipsMap.insert(it.key(), it.value());
                    }
                }
            }
            ingestCases(layer.value(QLatin1String("cases")).toArray(), idx > 0);
        }
    }

    LifecycleStrategy::adaptBaselineForLifecycle(&plan);
    plan.suiteId = QStringLiteral("%1_%2_%3").arg(entry.entryId, plan.appProfile, toString(intensity).toLower());

    validatePlan(plan, &errs);
    if (!errs.isEmpty()) {
        if (errorsOut) *errorsOut = errs;
        if (blockReasonCodeOut) *blockReasonCodeOut = QStringLiteral("PLAN_VALIDATION_FAILED");
        if (blockMessageOut) *blockMessageOut = errs.first().format();
        return false;
    }

    if (planOut) *planOut = plan;
    return true;
}

QJsonObject DynamicPlanResolution::toPlanPhasesJson(int staticCaseCount) const {
    return QJsonObject{
        {"static_plan_sha256", staticPlanSha256},
        {"static_case_count", staticCaseCount},
        {"dynamic_plan_sha256", dynamicPlanSha256},
        {"dynamic_added_count", executableCases.size()},
        {"ai_parsed_case_count", aiParsedCaseCount},
        {"doc_derived_case_count", docDerivedCaseCount},
        {"not_supported_filtered_count", notSupportedFilteredCount},
        {"rejected_destructive_count", rejectedDestructiveCases.size()},
    };
}

    QStringList PlanCompiler::findRenderCasesWithoutVisualReference(const TestPlan &plan) {
    QStringList missing;
    for (const TestCaseSpec &c : plan.cases) {
        if (c.category != CategoryId::Render) continue;
        bool hasVisualRef = false;
        for (const StepSpec &s : c.steps) {
            if (s.action == QLatin1String("assert_visual_match")) {
                hasVisualRef = true;
                break;
            }
            if (s.action == QLatin1String("assert_visible")
                && !s.params.value(QLatin1String("reference_image")).toString().trimmed().isEmpty()) {
                hasVisualRef = true;
                break;
            }
        }
        if (!hasVisualRef) {
            missing.append(c.caseId);
        }
    }
    return missing;
}

QString PlanCompiler::computePlanSha256(const TestPlan &plan) {
    const QByteArray bytes = QJsonDocument(plan.toJson()).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

DynamicPlanResolution PlanCompiler::resolveDynamicPlan(const TestPlan &staticPlan,
                                                       const QList<TestCaseSpec> &candidateDynamicCases,
                                                       const CapabilityReport &caps,
                                                       const QJsonObject &keytipsMap,
                                                       const QStringList &discoveredOcrLabels) {
    DynamicPlanResolution out;
    out.staticPlanSha256 = computePlanSha256(staticPlan);

    QSet<QString> ocrLowerSet;
    for (const QString &lbl : discoveredOcrLabels) {
        const QString t = lbl.trimmed().toLower();
        if (!t.isEmpty()) ocrLowerSet.insert(t);
    }

    const QJsonObject effectiveKeytips = keytipsMap.isEmpty() ? staticPlan.keytipsMap : keytipsMap;
    const QJsonObject ktBindings = effectiveKeytips.value(QLatin1String("bindings")).isObject()
        ? effectiveKeytips.value(QLatin1String("bindings")).toObject()
        : effectiveKeytips;

    auto hasKeytipMatch = [&](const QString &path, const QString &name) -> bool {
        if (!caps.keytipsAvailable || ktBindings.isEmpty()) return false;
        auto matchKey = [&](const QString &k) -> bool {
            if (k.isEmpty()) return false;
            if (ktBindings.contains(k)) return true;
            for (auto it = ktBindings.constBegin(); it != ktBindings.constEnd(); ++it) {
                if (it.key().compare(k, Qt::CaseInsensitive) == 0) return true;
            }
            return false;
        };
        if (matchKey(path)) return true;
        // 3+ level path collapse: "开始 > 字体 > 边框" -> "开始 > 边框" (matches LocatorChain::lookupKeyTipSequence)
        if (path.contains(QLatin1Char('>'))) {
            const QString firstSeg = path.section(QLatin1Char('>'), 0, 0).trimmed();
            const QString lastSeg = path.section(QLatin1Char('>'), -1).trimmed();
            if (!firstSeg.isEmpty() && !lastSeg.isEmpty() && firstSeg != lastSeg) {
                if (matchKey(firstSeg + QStringLiteral(" > ") + lastSeg)) return true;
            }
            if (!lastSeg.isEmpty() && matchKey(lastSeg)) return true;
        }
        if (matchKey(name)) return true;
        return false;
    };

    auto hasOcrMatch = [&](const QString &path, const QString &name) -> bool {
        if (!caps.offlineOcrAvailable) return false;
        if (ocrLowerSet.isEmpty()) return false;
        auto matchToken = [&](const QString &tok) -> bool {
            const QString tLow = tok.trimmed().toLower();
            if (tLow.isEmpty()) return false;
            for (const QString &lbl : ocrLowerSet) {
                if (lbl == tLow || lbl.contains(tLow)) return true;
            }
            return false;
        };
        if (matchToken(name)) return true;
        // U4 parent-tab path walking: if parent Ribbon tab (e.g. "插入" or "页面布局"->"页面") is visible via OCR,
        // LocatorChain can walk to that tab first and locate the leaf!
        if (path.contains(QLatin1Char('>'))) {
            const QString firstSeg = path.section(QLatin1Char('>'), 0, 0).trimmed();
            if (matchToken(firstSeg)) return true;
            if ((firstSeg == QStringLiteral("页面布局") || firstSeg == QStringLiteral("布局"))
                && matchToken(QStringLiteral("页面"))) {
                return true;
            }
        }
        return false;
    };

    QSet<QString> seenIds;
    for (const auto &sc : staticPlan.cases) seenIds.insert(sc.caseId);

    for (TestCaseSpec cand : candidateDynamicCases) {
        if (cand.caseId.isEmpty() || cand.caseId.startsWith(QLatin1String("BASE-")) || seenIds.contains(cand.caseId)) {
            continue;
        }

        // F2: Strictly reject unguarded session-destructive AI/dynamic cases at planning time!
        bool hasSessionDestructiveStep = false;
        for (const StepSpec &st : cand.steps) {
            if (FailureAttributor::isSessionDestructiveAction(st.action, st.params)) {
                hasSessionDestructiveStep = true;
                break;
            }
        }
        if (hasSessionDestructiveStep) {
            out.rejectedDestructiveCases.append(cand);
            continue;
        }

        seenIds.insert(cand.caseId);

        // Addendum #3: Track AI-returned vs built-in checklist-derived cases separately!
        const QString origin = cand.caseOrigin.trimmed().toLower();
        if (origin == QLatin1String("ai_parsed")) {
            out.aiParsedCaseCount += 1;
        } else if (origin == QLatin1String("doc_derived") || cand.source == CaseSource::AiPlanned) {
            if (cand.caseOrigin.isEmpty()) cand.caseOrigin = QStringLiteral("doc_derived");
            out.docDerivedCaseCount += 1;
        }

        // 1. A3 + Addendum #3: Check semantic click capability resolution FIRST so unlocatable targets
        // always report CAPABILITY_MISSING cleanly at planning time!
        bool unlocatableClick = false;
        QString unlocatableTarget;
        bool hasLocatableClick = false;
        for (const StepSpec &st : cand.steps) {
            if (st.action != QLatin1String("click")) continue;
            const QString targetName = st.params.value(QLatin1String("target_name")).toString().trimmed();
            const QString targetPath = st.params.value(QLatin1String("target_path")).toString().trimmed();
            const QString targetRef = st.params.value(QLatin1String("target_ref")).toString().trimmed();
            const bool isSemanticClick = !targetName.isEmpty() || !targetPath.isEmpty() || !targetRef.isEmpty();
            if (!isSemanticClick) continue;

            const bool locatable =
                caps.controlTreeUsable
                || hasKeytipMatch(targetPath, targetName)
                || hasOcrMatch(targetPath, targetName)
                || (caps.visionModelAvailable && caps.somAvailable);
            if (!locatable) {
                unlocatableClick = true;
                unlocatableTarget = !targetPath.isEmpty() ? targetPath : (!targetName.isEmpty() ? targetName : targetRef);
                break;
            }
            hasLocatableClick = true;
        }

        if (unlocatableClick) {
            cand.planNotSupported = true;
            cand.planNotSupportedReason = QStringLiteral("CAPABILITY_MISSING");
            cand.planNotSupportedAttribution = FailureAttribution::Env;
            cand.planNotSupportedDetail = QStringLiteral(
                "Plan-time capability check: semantic target '%1' cannot be located "
                "(control_tree_usable=%2, keytips=%3, ocr=%4, vision_model=%5 [%6])")
                .arg(unlocatableTarget,
                     caps.controlTreeUsable ? QStringLiteral("true") : QStringLiteral("false"),
                     caps.keytipsAvailable ? QStringLiteral("true") : QStringLiteral("false"),
                     caps.offlineOcrAvailable ? QStringLiteral("true") : QStringLiteral("false"),
                     caps.visionModelAvailable ? QStringLiteral("true") : QStringLiteral("false"),
                     caps.visionProbeStatus);
            out.notSupportedCases.append(cand);
            out.notSupportedFilteredCount += 1;
            out.resolvedCases.append(cand);
            continue;
        }

        // 2. Item #6: Audit that EVERY executable AI/doc-derived case has a verifiable business assertion
        // (or is a visual baseline render assertion, or a locatable semantic click verified at runtime).
        // Empty / health-only cases are flagged at planning time as NO_BUSINESS_ASSERTION_DESIGN!
        bool hasInteractiveStep = false;
        bool hasVisualBaselineStep = false;
        for (const StepSpec &st : cand.steps) {
            if (st.action == QLatin1String("click")
                || st.action == QLatin1String("hotkey")
                || st.action == QLatin1String("type_text")
                || st.action == QLatin1String("type_unique_token")
                || st.action == QLatin1String("save_document_to_task_dir")
                || st.action == QLatin1String("close_and_reopen_document")
                || st.action == QLatin1String("export_secondary_format")
                || st.action == QLatin1String("stress_hotkey_burst")
                || st.action == QLatin1String("stress_approved_controls")
                || st.action == QLatin1String("resize_window")) {
                hasInteractiveStep = true;
            }
            if (st.action == QLatin1String("assert_visual_match")
                || (st.action == QLatin1String("assert_visible")
                    && !st.params.value(QLatin1String("reference_image")).toString().trimmed().isEmpty())) {
                hasVisualBaselineStep = true;
            }
        }
        const bool hasBusinessAssertion = ResultAggregator::specHasBusinessAssertion(cand) || hasLocatableClick;

        if (cand.planNotSupported || (!hasVisualBaselineStep && (!hasInteractiveStep || !hasBusinessAssertion))) {
            if (!cand.planNotSupported) {
                cand.planNotSupported = true;
                cand.planNotSupportedReason = QStringLiteral("NO_BUSINESS_ASSERTION_DESIGN");
                cand.planNotSupportedAttribution = FailureAttribution::TestDesign;
                cand.planNotSupportedDetail = !hasInteractiveStep
                    ? QStringLiteral("Plan-time semantic audit: case has no interactive action step")
                    : QStringLiteral("Plan-time semantic audit: case has no verifiable business assertion (health-only)");
            }
            out.notSupportedCases.append(cand);
            out.notSupportedFilteredCount += 1;
        } else {
            out.executableCases.append(cand);
        }
        out.resolvedCases.append(cand);
    }

    TestPlan combined = staticPlan;
    for (const auto &rc : out.resolvedCases) {
        combined.cases.append(rc);
    }
    out.dynamicPlanSha256 = computePlanSha256(combined);
    return out;
}

} // namespace wv
