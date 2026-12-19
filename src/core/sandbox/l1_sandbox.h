#pragma once

#include "model/types.h"

#include <QProcessEnvironment>

namespace wv {

struct SandboxPaths {
    QString sandboxRoot;
    QString rootfsDir;      // dpkg-deb -x extracted tree (read-only mount source)
    QString containersDir;  // writable mount for <APP_ROOT>/containers
    QString homeDir;
    QString xdgDataDir;
    QString xdgConfigDir;
    QString xdgCacheDir;
    QString xdgRuntimeDir;
    QString tmpDir;         // task-private writable /tmp shared by target app & in-sandbox helpers (wineserver socket)
    QString taskFilesDir;
    QString logsDir;
    QString wineLogPath;
    QString crashBacktraceLogPath;
};

struct LaunchCommand {
    QString program;
    QStringList arguments;
    QString workingDirectory;
    QProcessEnvironment environment;
    QString effectiveWinePath;
    QString effectivePrefixHint;
};

class L1Sandbox {
public:
    explicit L1Sandbox(QString runId);
    ~L1Sandbox();

    const QString &runId() const { return m_runId; }
    const SandboxPaths &paths() const { return m_paths; }
    bool isPrepared() const { return m_prepared; }
    bool hasAllocatedResources() const { return m_prepared || m_rootCreated; }

    // Preflight checks bwrap availability & mount namespace readiness without host fallback.
    static bool preflightIsolation(QString *reasonCodeOut, QString *errorOut);

    // Item #9: Selects an xattr-capable sandbox base directory (automatically relocating off tmpfs onto ext4
    // when the system /tmp lacks user.* xattr support, e.g. Linux 5.10 tmpfs).
    static QString chooseSandboxBaseDir(const QString &preferredBase = QString(),
                                        bool *relocatedOut = nullptr,
                                        bool *xattrSupportedOut = nullptr);
    bool sandboxFsSupportsXattr() const { return m_sandboxFsSupportsXattr; }
    bool sandboxRelocatedFromTmpfs() const { return m_sandboxRelocatedFromTmpfs; }

    // Optional pre-extracted read-only rootfs from PreparedPackage cache (never mutated or deleted by cleanup).
    void setPreparedRootfsDir(const QString &rootfsDir);

    // F9: Controlled installed-/opt mode (--use-installed-opt) — ro-binds host installed appRoot
    // (preserving dpkg postinst xattrs like user.WINEREPARSE) while keeping containers/HOME/XDG isolated.
    void setUseInstalledAppRoot(bool enabled) { m_useInstalledAppRoot = enabled; }
    bool useInstalledAppRoot() const { return m_useInstalledAppRoot; }

    // Phase 4: Separate bounded diagnostic Wine API tracing (+relay,+timestamp) from normal runs.
    void setWineApiTrace(bool enabled, const QStringList &modules = {});
    bool wineApiTraceEnabled() const { return m_wineApiTraceEnabled; }
    const QStringList &wineApiTraceModules() const { return m_wineApiTraceModules; }

    // Extracts deb (if deb input) into isolated rootfs and creates task-only writable directories.
    bool prepare(const AppManifest &manifest,
                 const CandidateEntry &entry,
                 QString *reasonCodeOut,
                 QString *errorOut);

    // Builds bwrap-isolated invocation preserving original package entry & arguments.
    bool buildLaunchCommand(const AppManifest &manifest,
                            const CandidateEntry &entry,
                            const QStringList &fileArgs,
                            const QString &displayName,
                            const QString &xauthFile,
                            LaunchCommand *cmdOut,
                            QString *errorOut) const;

    // Builds bwrap command to run a probe/helper inside the exact same isolated mount view & prefix.
    bool buildHelperCommand(const AppManifest &manifest,
                            const CandidateEntry &entry,
                            const QString &helperProgram,
                            const QStringList &helperArgs,
                            const QString &displayName,
                            const QString &xauthFile,
                            LaunchCommand *cmdOut,
                            QString *errorOut) const;

    // Resolves the actual task-local writable WINEPREFIX path after first launch (if seeded).
    QString resolveTaskPrefixPath(const CandidateEntry &entry) const;

    // Verifies that template directory inside rootfs has not been modified (SHA/mtime check).
    bool verifyTemplateUntouched(const CandidateEntry &entry) const;

    // Idempotent cleanup: stops only processes belonging to m_runId, deletes sandbox unless retained.
    CleanupStatus cleanup(bool retainDebugDir, QString *detailOut);

private:
    QString m_runId;
    SandboxPaths m_paths;
    bool m_rootCreated = false;
    bool m_prepared = false;
    bool m_cleanedUp = false;
    bool m_usingExternalRootfs = false;
    bool m_useInstalledAppRoot = false;
    bool m_wineApiTraceEnabled = false;
    QStringList m_wineApiTraceModules;
    QString m_templateSnapshotHash;
    bool m_sandboxFsSupportsXattr = false;
    bool m_sandboxRelocatedFromTmpfs = false;
};

} // namespace wv
