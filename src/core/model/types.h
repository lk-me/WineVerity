#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace wv {

enum class CategoryId {
    Lifecycle,
    Interaction,
    Network,
    Render,
    Service,
    Stress
};

enum class Severity {
    P0,
    P1,
    P2,
    P3
};

enum class CaseStatus {
    Pass,
    Fail,
    DispatchedUnverified,
    Blocked,
    NotSupported,
    EnvBlocked,
    Skip,
    NotApplicable
};

enum class DispatchStatus {
    NotRun,
    Dispatched,
    DispatchFailed,
    BlockedPrecheck
};

enum class VerificationStatus {
    NotApplicable,
    Verified,
    Unverified,
    Contradicted
};

enum class FailureAttribution {
    None,
    App,
    Env,
    Framework,
    TestDesign,
    Config,
    Package
};

enum class RunStatus {
    Completed,
    Blocked,
    Cancelled,
    Error
};

enum class CleanupStatus {
    Ok,
    Retained,
    NotNeeded,
    Failed
};

enum class Verdict {
    Pass,
    ConditionalPass,
    Incomplete,
    IncompleteLowCoverage,
    EnvBlocked,
    PreflightBlocked,
    Fail
};

enum class LifecycleType {
    Gui,
    Tray,
    Service,
    Cli
};

enum class Intensity {
    Low,
    High
};

enum class CaseSource {
    Fixed,
    Manual,
    AiPlanned,
    AiRuntimeExpanded
};

QString toString(CategoryId v);
bool parseCategoryId(const QString &s, CategoryId *out);

QString toString(Severity v);
bool parseSeverity(const QString &s, Severity *out);
QString severityLabelZh(Severity v);

QString toString(CaseStatus v);
bool parseCaseStatus(const QString &s, CaseStatus *out);
QString toString(DispatchStatus v);
bool parseDispatchStatus(const QString &s, DispatchStatus *out);
QString toString(VerificationStatus v);
bool parseVerificationStatus(const QString &s, VerificationStatus *out);
QString toString(FailureAttribution v);
bool parseFailureAttribution(const QString &s, FailureAttribution *out);
QString toString(RunStatus v);
bool parseRunStatus(const QString &s, RunStatus *out);
QString toString(CleanupStatus v);
bool parseCleanupStatus(const QString &s, CleanupStatus *out);
QString toString(Verdict v);
bool parseVerdict(const QString &s, Verdict *out);

QString toString(LifecycleType v);
bool parseLifecycleType(const QString &s, LifecycleType *out);

QString toString(Intensity v);
bool parseIntensity(const QString &s, Intensity *out);

QString toString(CaseSource v);
bool parseCaseSource(const QString &s, CaseSource *out);

struct PeInfo {
    bool valid = false;
    QString machine;       // "i386", "amd64", "arm64", "unknown"
    bool isPe32Plus = false;
    QString subsystem;     // "gui", "cui", "unknown"
    QString productName;
    QString fileDescription;
    QString companyName;
    QString productVersion;
    QString fileVersion;
    QString originalFilename;
    QString sha256;
    QStringList importedDlls;

    QJsonObject toJson() const;
};

struct RegistryUninstallInfo {
    bool found = false;
    QString sourceFile;
    QString displayName;
    QString displayVersion;
    QString publisher;
    QString installLocation;
    QString displayIcon;
    QString urlInfoAbout;

    QJsonObject toJson() const;
};

struct SymlinkHop {
    QString fromPath;
    QString targetRaw;
    QString resolvedPath;
};

struct CandidateEntry {
    QString entryId;
    QString displayName;
    QString entrySource;      // "desktop", "manifest", "direct_exe", "direct_script", "fallback"
    QString desktopFile;      // package-relative or host path
    QString rawExec;
    QString tryExec;
    QString workingDir;
    QStringList execTokens;   // parsed Exec argv tokens (placeholders retained until expansion)
    QStringList categories;
    QStringList mimeTypes;
    bool terminal = false;
    bool dbusActivatable = false;

    bool valid = true;
    QString invalidReason;
    QString reasonCode;

    QList<SymlinkHop> symlinkChain;
    QString resolvedLauncher; // installed absolute path inside deb (e.g. /opt/exeharbor-apps/pkg/bin/pkg)
    QString layoutType;       // "exeharbor", "deepin_spark", "custom_script", "direct_exe", "unknown"
    QString appRoot;          // installed absolute package root (e.g. /opt/exeharbor-apps/pkg)
    QString packageName;
    QString containerKey;
    QString templatePath;     // installed path to template/<CKEY>
    QString userDataExpr;     // raw USER_DATA expression from wrapper
    QString releaseMode;      // "default_abs", "custom_abs", "home_xdg", "unknown"
    QString workRel;          // relative path under drive_c
    QString origUser;
    QString wineBinExpr;      // "wine" or /<APP_ROOT>/wine/bin/wine
    bool bundledWine = false;
    QString winEntryPath;     // C:\...\app.exe
    QString targetExeInStage; // actual file path during static inspection
    QString targetExeRel;     // relative path under template/drive_c

    PeInfo pe;
    RegistryUninstallInfo registry;
    QStringList unresolvedFields;

    QJsonObject toJson() const;
};

struct AppManifest {
    QString schemaVersion = QStringLiteral("0.2");
    QString inputPath;
    QString inputType;        // "deb", "desktop", "script", "exe", "launch_json"
    QString inputSha256;
    QString debPackage;
    QString debVersion;
    QString debArchitecture;
    QString debMaintainer;
    QString debDescription;
    QStringList debDepends;
    QString manifestPath;
    QJsonObject packageManifestMeta;
    QList<CandidateEntry> entries;
    QStringList warnings;

    QJsonObject toJson() const;
};

struct HostEnvironment {
    QString osPrettyName;
    QString kernelRelease;
    QString cpuModel;
    QString hostArch;
    QString dpkgArch;
    quint64 totalMemoryMiB = 0;
    QString translator;       // "none", "wowbox64", "latx", "box64", "fex", "qemu-user"
    QString translatorVersion;
    QString gpuInfo;
    QString systemWinePath;
    QString systemWineVersion;
    QString effectiveWinePath;
    QString effectiveWineVersion;
    QString effectiveWineSource; // "proc_exe" | "bundled_manifest" | "launcher_script" | "system_default"
    QJsonObject toolAvailability; // bwrap, Xvfb, Xephyr, openbox, dpkg-deb, 7z, dbus-run-session, x11vnc
    bool userNamespaceReady = false;
    QString userNamespaceError;

    QJsonObject toJson() const;
};

} // namespace wv
