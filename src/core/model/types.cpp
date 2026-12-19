#include "model/types.h"

namespace wv {

QString toString(CategoryId v) {
    switch (v) {
    case CategoryId::Lifecycle:   return QStringLiteral("CAT_LIFECYCLE");
    case CategoryId::Interaction: return QStringLiteral("CAT_INTERACTION");
    case CategoryId::Network:     return QStringLiteral("CAT_NETWORK");
    case CategoryId::Render:      return QStringLiteral("CAT_RENDER");
    case CategoryId::Service:     return QStringLiteral("CAT_SERVICE");
    case CategoryId::Stress:      return QStringLiteral("CAT_STRESS");
    }
    return QStringLiteral("CAT_LIFECYCLE");
}

bool parseCategoryId(const QString &s, CategoryId *out) {
    if (!out) return false;
    *out = CategoryId::Lifecycle;
    if (s == QLatin1String("CAT_LIFECYCLE"))   { *out = CategoryId::Lifecycle;   return true; }
    if (s == QLatin1String("CAT_INTERACTION")) { *out = CategoryId::Interaction; return true; }
    if (s == QLatin1String("CAT_NETWORK"))     { *out = CategoryId::Network;     return true; }
    if (s == QLatin1String("CAT_RENDER"))      { *out = CategoryId::Render;      return true; }
    if (s == QLatin1String("CAT_SERVICE"))     { *out = CategoryId::Service;     return true; }
    if (s == QLatin1String("CAT_STRESS"))      { *out = CategoryId::Stress;      return true; }
    return false;
}

QString toString(Severity v) {
    switch (v) {
    case Severity::P0: return QStringLiteral("P0");
    case Severity::P1: return QStringLiteral("P1");
    case Severity::P2: return QStringLiteral("P2");
    case Severity::P3: return QStringLiteral("P3");
    }
    return QStringLiteral("P1");
}

bool parseSeverity(const QString &s, Severity *out) {
    if (!out) return false;
    *out = Severity::P1;
    if (s == QLatin1String("P0")) { *out = Severity::P0; return true; }
    if (s == QLatin1String("P1")) { *out = Severity::P1; return true; }
    if (s == QLatin1String("P2")) { *out = Severity::P2; return true; }
    if (s == QLatin1String("P3")) { *out = Severity::P3; return true; }
    return false;
}

QString severityLabelZh(Severity v) {
    switch (v) {
    case Severity::P0: return QStringLiteral("P0 严重阻塞");
    case Severity::P1: return QStringLiteral("P1 影响使用");
    case Severity::P2: return QStringLiteral("P2 非常用功能问题");
    case Severity::P3: return QStringLiteral("P3 图表等显示问题");
    }
    return QStringLiteral("P1 影响使用");
}

QString toString(CaseStatus v) {
    switch (v) {
    case CaseStatus::Pass:                 return QStringLiteral("PASS");
    case CaseStatus::Fail:                 return QStringLiteral("FAIL");
    case CaseStatus::DispatchedUnverified: return QStringLiteral("DISPATCHED_UNVERIFIED");
    case CaseStatus::Blocked:              return QStringLiteral("BLOCKED");
    case CaseStatus::NotSupported:         return QStringLiteral("NOT_SUPPORTED");
    case CaseStatus::EnvBlocked:           return QStringLiteral("ENV_BLOCKED");
    case CaseStatus::Skip:                 return QStringLiteral("SKIP");
    case CaseStatus::NotApplicable:        return QStringLiteral("N/A");
    }
    return QStringLiteral("BLOCKED");
}

bool parseCaseStatus(const QString &s, CaseStatus *out) {
    if (!out) return false;
    *out = CaseStatus::Blocked;
    const QString u = s.trimmed().toUpper();
    if (u == QLatin1String("PASS"))                  { *out = CaseStatus::Pass;                 return true; }
    if (u == QLatin1String("FAIL"))                  { *out = CaseStatus::Fail;                 return true; }
    if (u == QLatin1String("DISPATCHED_UNVERIFIED")) { *out = CaseStatus::DispatchedUnverified; return true; }
    if (u == QLatin1String("BLOCKED"))               { *out = CaseStatus::Blocked;              return true; }
    if (u == QLatin1String("NOT_SUPPORTED"))         { *out = CaseStatus::NotSupported;         return true; }
    if (u == QLatin1String("ENV_BLOCKED"))           { *out = CaseStatus::EnvBlocked;           return true; }
    if (u == QLatin1String("SKIP"))                  { *out = CaseStatus::Skip;                 return true; }
    if (u == QLatin1String("N/A") || u == QLatin1String("NA")) { *out = CaseStatus::NotApplicable; return true; }
    return false;
}

QString toString(DispatchStatus v) {
    switch (v) {
    case DispatchStatus::NotRun:          return QStringLiteral("NOT_RUN");
    case DispatchStatus::Dispatched:      return QStringLiteral("DISPATCHED");
    case DispatchStatus::DispatchFailed:  return QStringLiteral("DISPATCH_FAILED");
    case DispatchStatus::BlockedPrecheck: return QStringLiteral("BLOCKED_PRECHECK");
    }
    return QStringLiteral("NOT_RUN");
}

bool parseDispatchStatus(const QString &s, DispatchStatus *out) {
    if (!out) return false;
    *out = DispatchStatus::NotRun;
    const QString u = s.trimmed().toUpper();
    if (u == QLatin1String("NOT_RUN"))          { *out = DispatchStatus::NotRun;          return true; }
    if (u == QLatin1String("DISPATCHED"))       { *out = DispatchStatus::Dispatched;      return true; }
    if (u == QLatin1String("DISPATCH_FAILED"))  { *out = DispatchStatus::DispatchFailed;  return true; }
    if (u == QLatin1String("BLOCKED_PRECHECK")) { *out = DispatchStatus::BlockedPrecheck; return true; }
    return false;
}

QString toString(VerificationStatus v) {
    switch (v) {
    case VerificationStatus::NotApplicable: return QStringLiteral("NOT_APPLICABLE");
    case VerificationStatus::Verified:      return QStringLiteral("VERIFIED");
    case VerificationStatus::Unverified:    return QStringLiteral("UNVERIFIED");
    case VerificationStatus::Contradicted:  return QStringLiteral("CONTRADICTED");
    }
    return QStringLiteral("NOT_APPLICABLE");
}

bool parseVerificationStatus(const QString &s, VerificationStatus *out) {
    if (!out) return false;
    *out = VerificationStatus::NotApplicable;
    const QString u = s.trimmed().toUpper();
    if (u == QLatin1String("NOT_APPLICABLE")) { *out = VerificationStatus::NotApplicable; return true; }
    if (u == QLatin1String("VERIFIED"))       { *out = VerificationStatus::Verified;      return true; }
    if (u == QLatin1String("UNVERIFIED"))     { *out = VerificationStatus::Unverified;    return true; }
    if (u == QLatin1String("CONTRADICTED"))   { *out = VerificationStatus::Contradicted;  return true; }
    return false;
}

QString toString(FailureAttribution v) {
    switch (v) {
    case FailureAttribution::None:       return QStringLiteral("NONE");
    case FailureAttribution::App:        return QStringLiteral("APP");
    case FailureAttribution::Env:        return QStringLiteral("ENV");
    case FailureAttribution::Framework:  return QStringLiteral("FRAMEWORK");
    case FailureAttribution::TestDesign: return QStringLiteral("TEST_DESIGN");
    case FailureAttribution::Config:     return QStringLiteral("CONFIG");
    case FailureAttribution::Package:    return QStringLiteral("PACKAGE");
    }
    return QStringLiteral("NONE");
}

bool parseFailureAttribution(const QString &s, FailureAttribution *out) {
    if (!out) return false;
    *out = FailureAttribution::None;
    const QString u = s.trimmed().toUpper();
    if (u == QLatin1String("NONE") || u.isEmpty()) { *out = FailureAttribution::None;       return true; }
    if (u == QLatin1String("APP"))                 { *out = FailureAttribution::App;        return true; }
    if (u == QLatin1String("ENV"))                 { *out = FailureAttribution::Env;        return true; }
    if (u == QLatin1String("FRAMEWORK"))           { *out = FailureAttribution::Framework;  return true; }
    if (u == QLatin1String("TEST_DESIGN"))         { *out = FailureAttribution::TestDesign; return true; }
    if (u == QLatin1String("CONFIG"))              { *out = FailureAttribution::Config;     return true; }
    if (u == QLatin1String("PACKAGE"))             { *out = FailureAttribution::Package;    return true; }
    return false;
}

QString toString(RunStatus v) {
    switch (v) {
    case RunStatus::Completed: return QStringLiteral("COMPLETED");
    case RunStatus::Blocked:   return QStringLiteral("BLOCKED");
    case RunStatus::Cancelled: return QStringLiteral("CANCELLED");
    case RunStatus::Error:     return QStringLiteral("ERROR");
    }
    return QStringLiteral("ERROR");
}

bool parseRunStatus(const QString &s, RunStatus *out) {
    if (!out) return false;
    *out = RunStatus::Error;
    const QString u = s.trimmed().toUpper();
    if (u == QLatin1String("COMPLETED")) { *out = RunStatus::Completed; return true; }
    if (u == QLatin1String("BLOCKED"))   { *out = RunStatus::Blocked;   return true; }
    if (u == QLatin1String("CANCELLED")) { *out = RunStatus::Cancelled; return true; }
    if (u == QLatin1String("ERROR"))     { *out = RunStatus::Error;     return true; }
    return false;
}

QString toString(CleanupStatus v) {
    switch (v) {
    case CleanupStatus::Ok:        return QStringLiteral("OK");
    case CleanupStatus::Retained:  return QStringLiteral("RETAINED");
    case CleanupStatus::NotNeeded: return QStringLiteral("NOT_NEEDED");
    case CleanupStatus::Failed:    return QStringLiteral("FAILED");
    }
    return QStringLiteral("FAILED");
}

bool parseCleanupStatus(const QString &s, CleanupStatus *out) {
    if (!out) return false;
    *out = CleanupStatus::Failed;
    const QString u = s.trimmed().toUpper();
    if (u == QLatin1String("OK"))         { *out = CleanupStatus::Ok;        return true; }
    if (u == QLatin1String("RETAINED"))   { *out = CleanupStatus::Retained;  return true; }
    if (u == QLatin1String("NOT_NEEDED")) { *out = CleanupStatus::NotNeeded; return true; }
    if (u == QLatin1String("FAILED"))     { *out = CleanupStatus::Failed;    return true; }
    return false;
}

QString toString(Verdict v) {
    switch (v) {
    case Verdict::Pass:                  return QStringLiteral("PASS");
    case Verdict::ConditionalPass:       return QStringLiteral("CONDITIONAL_PASS");
    case Verdict::Incomplete:            return QStringLiteral("INCOMPLETE");
    case Verdict::IncompleteLowCoverage: return QStringLiteral("INCOMPLETE_LOW_COVERAGE");
    case Verdict::EnvBlocked:            return QStringLiteral("ENV_BLOCKED");
    case Verdict::PreflightBlocked:      return QStringLiteral("PREFLIGHT_BLOCKED");
    case Verdict::Fail:                  return QStringLiteral("FAIL");
    }
    return QStringLiteral("INCOMPLETE");
}

bool parseVerdict(const QString &s, Verdict *out) {
    if (!out) return false;
    *out = Verdict::Incomplete;
    const QString u = s.trimmed().toUpper();
    if (u == QLatin1String("PASS"))                    { *out = Verdict::Pass;                  return true; }
    if (u == QLatin1String("CONDITIONAL_PASS"))        { *out = Verdict::ConditionalPass;       return true; }
    if (u == QLatin1String("INCOMPLETE"))              { *out = Verdict::Incomplete;            return true; }
    if (u == QLatin1String("INCOMPLETE_LOW_COVERAGE")) { *out = Verdict::IncompleteLowCoverage; return true; }
    if (u == QLatin1String("ENV_BLOCKED"))             { *out = Verdict::EnvBlocked;            return true; }
    if (u == QLatin1String("PREFLIGHT_BLOCKED"))       { *out = Verdict::PreflightBlocked;      return true; }
    if (u == QLatin1String("FAIL"))                    { *out = Verdict::Fail;                  return true; }
    return false;
}

QString toString(LifecycleType v) {
    switch (v) {
    case LifecycleType::Gui:     return QStringLiteral("GUI");
    case LifecycleType::Tray:    return QStringLiteral("TRAY");
    case LifecycleType::Service: return QStringLiteral("SERVICE");
    case LifecycleType::Cli:     return QStringLiteral("CLI");
    }
    return QStringLiteral("GUI");
}

bool parseLifecycleType(const QString &s, LifecycleType *out) {
    if (!out) return false;
    *out = LifecycleType::Gui;
    const QString u = s.trimmed().toUpper();
    if (u == QLatin1String("GUI"))     { *out = LifecycleType::Gui;     return true; }
    if (u == QLatin1String("TRAY"))    { *out = LifecycleType::Tray;    return true; }
    if (u == QLatin1String("SERVICE")) { *out = LifecycleType::Service; return true; }
    if (u == QLatin1String("CLI"))     { *out = LifecycleType::Cli;     return true; }
    return false;
}

QString toString(Intensity v) {
    return (v == Intensity::High) ? QStringLiteral("HIGH") : QStringLiteral("LOW");
}

bool parseIntensity(const QString &s, Intensity *out) {
    if (!out) return false;
    *out = Intensity::Low;
    const QString u = s.trimmed().toUpper();
    if (u == QLatin1String("LOW"))  { *out = Intensity::Low;  return true; }
    if (u == QLatin1String("HIGH")) { *out = Intensity::High; return true; }
    return false;
}

QString toString(CaseSource v) {
    switch (v) {
    case CaseSource::Fixed:             return QStringLiteral("FIXED");
    case CaseSource::Manual:            return QStringLiteral("MANUAL");
    case CaseSource::AiPlanned:         return QStringLiteral("AI_PLANNED");
    case CaseSource::AiRuntimeExpanded: return QStringLiteral("AI_RUNTIME_EXPANDED");
    }
    return QStringLiteral("FIXED");
}

bool parseCaseSource(const QString &s, CaseSource *out) {
    if (!out) return false;
    *out = CaseSource::Fixed;
    if (s == QLatin1String("FIXED"))               { *out = CaseSource::Fixed;             return true; }
    if (s == QLatin1String("MANUAL"))              { *out = CaseSource::Manual;            return true; }
    if (s == QLatin1String("AI_PLANNED"))          { *out = CaseSource::AiPlanned;         return true; }
    if (s == QLatin1String("AI_RUNTIME_EXPANDED")) { *out = CaseSource::AiRuntimeExpanded; return true; }
    return false;
}

static QJsonArray toJsonArray(const QStringList &list) {
    QJsonArray arr;
    for (const QString &s : list) {
        arr.append(s);
    }
    return arr;
}

QJsonObject PeInfo::toJson() const {
    return QJsonObject{
        {"valid", valid},
        {"machine", machine},
        {"is_pe32_plus", isPe32Plus},
        {"subsystem", subsystem},
        {"product_name", productName},
        {"file_description", fileDescription},
        {"company_name", companyName},
        {"product_version", productVersion},
        {"file_version", fileVersion},
        {"original_filename", originalFilename},
        {"sha256", sha256},
        {"imported_dlls", toJsonArray(importedDlls)},
    };
}

QJsonObject RegistryUninstallInfo::toJson() const {
    return QJsonObject{
        {"found", found},
        {"source_file", sourceFile},
        {"display_name", displayName},
        {"display_version", displayVersion},
        {"publisher", publisher},
        {"install_location", installLocation},
        {"display_icon", displayIcon},
        {"url_info_about", urlInfoAbout},
    };
}

QJsonObject CandidateEntry::toJson() const {
    QJsonArray hops;
    for (const auto &h : symlinkChain) {
        hops.append(QJsonObject{
            {"from", h.fromPath},
            {"target_raw", h.targetRaw},
            {"resolved", h.resolvedPath},
        });
    }
    return QJsonObject{
        {"entry_id", entryId},
        {"display_name", displayName},
        {"entry_source", entrySource},
        {"desktop_file", desktopFile},
        {"raw_exec", rawExec},
        {"try_exec", tryExec},
        {"working_dir", workingDir},
        {"exec_tokens", toJsonArray(execTokens)},
        {"categories", toJsonArray(categories)},
        {"mime_types", toJsonArray(mimeTypes)},
        {"terminal", terminal},
        {"dbus_activatable", dbusActivatable},
        {"valid", valid},
        {"invalid_reason", invalidReason},
        {"reason_code", reasonCode},
        {"symlink_chain", hops},
        {"resolved_launcher", resolvedLauncher},
        {"layout_type", layoutType},
        {"app_root", appRoot},
        {"package_name", packageName},
        {"container_key", containerKey},
        {"template_path", templatePath},
        {"user_data_expr", userDataExpr},
        {"release_mode", releaseMode},
        {"work_rel", workRel},
        {"orig_user", origUser},
        {"wine_bin_expr", wineBinExpr},
        {"bundled_wine", bundledWine},
        {"win_entry_path", winEntryPath},
        {"target_exe_rel", targetExeRel},
        {"pe", pe.toJson()},
        {"registry", registry.toJson()},
        {"unresolved_fields", toJsonArray(unresolvedFields)},
    };
}

QJsonObject AppManifest::toJson() const {
    QJsonArray entryArr;
    for (const auto &e : entries) {
        entryArr.append(e.toJson());
    }
    return QJsonObject{
        {"schema_version", schemaVersion},
        {"input_path", inputPath},
        {"input_type", inputType},
        {"input_sha256", inputSha256},
        {"deb_package", debPackage},
        {"deb_version", debVersion},
        {"deb_architecture", debArchitecture},
        {"deb_maintainer", debMaintainer},
        {"deb_description", debDescription},
        {"deb_depends", toJsonArray(debDepends)},
        {"manifest_path", manifestPath},
        {"package_manifest_meta", packageManifestMeta},
        {"entries", entryArr},
        {"warnings", toJsonArray(warnings)},
    };
}

QJsonObject HostEnvironment::toJson() const {
    return QJsonObject{
        {"os_pretty_name", osPrettyName},
        {"kernel_release", kernelRelease},
        {"cpu_model", cpuModel},
        {"host_arch", hostArch},
        {"dpkg_arch", dpkgArch},
        {"total_memory_mib", static_cast<qint64>(totalMemoryMiB)},
        {"translator", translator},
        {"translator_version", translatorVersion},
        {"gpu_info", gpuInfo},
        {"system_wine_path", systemWinePath},
        {"system_wine_version", systemWineVersion},
        {"effective_wine_path", effectiveWinePath.isEmpty() ? systemWinePath : effectiveWinePath},
        {"effective_wine_version", effectiveWineVersion.isEmpty() ? systemWineVersion : effectiveWineVersion},
        {"effective_wine_source", effectiveWineSource.isEmpty() ? QStringLiteral("system_default") : effectiveWineSource},
        {"tools", toolAvailability},
        {"user_namespace_ready", userNamespaceReady},
        {"user_namespace_error", userNamespaceError},
    };
}

} // namespace wv
