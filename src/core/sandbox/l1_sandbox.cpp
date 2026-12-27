#include "sandbox/l1_sandbox.h"

#include "analyzer/desktop_parser.h"
#include "monitor/telemetry_monitor.h"
#include "sandbox/prepared_package.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>

#include <sys/stat.h>
#include <unistd.h>

#include <atomic>

namespace wv {

namespace {

bool probeBwrapRoOverlaySupport(const QString &bwrapPath) {
    static int cached = -1;
    if (cached >= 0) return cached == 1;
    QProcess p;
    p.start(bwrapPath, {
        QStringLiteral("--overlay-src"), QStringLiteral("/usr/bin"),
        QStringLiteral("--overlay-src"), QStringLiteral("/usr/bin"),
        QStringLiteral("--ro-overlay"), QStringLiteral("/usr/bin"),
        QStringLiteral("--ro-bind"), QStringLiteral("/usr/lib"), QStringLiteral("/usr/lib"),
        QStringLiteral("--ro-bind-try"), QStringLiteral("/usr/lib64"), QStringLiteral("/usr/lib64"),
        QStringLiteral("--ro-bind-try"), QStringLiteral("/lib"), QStringLiteral("/lib"),
        QStringLiteral("--ro-bind-try"), QStringLiteral("/lib64"), QStringLiteral("/lib64"),
        QStringLiteral("--ro-bind"), QStringLiteral("/etc"), QStringLiteral("/etc"),
        QStringLiteral("/usr/bin/true")
    });
    if (p.waitForStarted(3000) && p.waitForFinished(3000) && p.exitCode() == 0) {
        cached = 1;
    } else {
        cached = 0;
    }
    return cached == 1;
}

bool probeBwrapWritableOverlaySupport(const QString &bwrapPath, const QString &sandboxContainersDir) {
    static int cached = -1;
    if (cached >= 0) return cached == 1;
    const QString probeBase = sandboxContainersDir + QStringLiteral("/.ovl-probe");
    const QString low = probeBase + QStringLiteral("/low");
    const QString up = probeBase + QStringLiteral("/up");
    const QString wk = probeBase + QStringLiteral("/wk");
    QDir().mkpath(low);
    QDir().mkpath(up);
    QDir().mkpath(wk);
    QProcess p;
    p.start(bwrapPath, {
        QStringLiteral("--ro-bind"), QStringLiteral("/"), QStringLiteral("/"),
        QStringLiteral("--dev"), QStringLiteral("/dev"),
        QStringLiteral("--proc"), QStringLiteral("/proc"),
        QStringLiteral("--overlay-src"), low,
        QStringLiteral("--overlay"), up, wk, low,
        QStringLiteral("/usr/bin/true")
    });
    if (p.waitForStarted(3000) && p.waitForFinished(3000) && p.exitCode() == 0) {
        cached = 1;
    } else {
        if (p.state() != QProcess::NotRunning) {
            p.kill();
            p.waitForFinished(1000);
        }
        cached = 0;
    }
    QDir(probeBase).removeRecursively();
    return cached == 1;
}

void appendHostRootMounts(QStringList &bwrapArgs, const QString &skipTopDir) {
    // Build a clean memory root (/) and selectively ro-bind host system top-level dirs/symlinks
    // so custom absolute roots like /data/wv-apps or /opt/exeharbor-apps can always be created.
    static const QSet<QString> kVirtualOrExcluded = {
        QStringLiteral("proc"), QStringLiteral("sys"), QStringLiteral("dev"),
        QStringLiteral("tmp"), QStringLiteral("run"), QStringLiteral("home"),
        QStringLiteral("root"), QStringLiteral("mnt"), QStringLiteral("media"),
        QStringLiteral("lost+found"),
    };

    const QDir rootDir(QStringLiteral("/"));
    const QFileInfoList entries = rootDir.entryInfoList(QDir::AllEntries | QDir::NoDotAndDotDot | QDir::System);
    for (const QFileInfo &fi : entries) {
        const QString name = fi.fileName();
        if (kVirtualOrExcluded.contains(name)) continue;
        if (!skipTopDir.isEmpty() && name == skipTopDir) continue;

        const QString absPath = QLatin1Char('/') + name;
        struct stat st{};
        const QByteArray native = QFile::encodeName(absPath);
        if (::lstat(native.constData(), &st) != 0) continue;

        if (S_ISLNK(st.st_mode)) {
            char buf[4096];
            const ssize_t len = ::readlink(native.constData(), buf, sizeof(buf) - 1);
            if (len > 0) {
                buf[len] = '\0';
                bwrapArgs << QStringLiteral("--symlink")
                          << QFile::decodeName(QByteArray(buf, static_cast<int>(len)))
                          << absPath;
            }
        } else if (S_ISDIR(st.st_mode)) {
            bwrapArgs << QStringLiteral("--ro-bind") << absPath << absPath;
        }
    }

    // If skipTopDir exists on host (e.g. /opt), mirror non-conflicting sibling entries under it
    if (!skipTopDir.isEmpty()) {
        const QString hostSkip = QLatin1Char('/') + skipTopDir;
        if (QFileInfo(hostSkip).isDir()) {
            bwrapArgs << QStringLiteral("--dir") << hostSkip;
            const QDir d(hostSkip);
            for (const QFileInfo &sub : d.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                const QString subAbs = hostSkip + QLatin1Char('/') + sub.fileName();
                bwrapArgs << QStringLiteral("--ro-bind-try") << subAbs << subAbs;
            }
        }
    }
}

QString hashDirectoryListing(const QString &dirPath) {
    if (!QFileInfo(dirPath).isDir()) return {};
    QStringList items;
    const QDir base(dirPath);
    QDirIterator it(dirPath, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString full = it.next();
        const QFileInfo fi(full);
        items.append(QStringLiteral("%1:%2:%3")
                         .arg(base.relativeFilePath(full))
                         .arg(fi.size())
                         .arg(fi.lastModified().toMSecsSinceEpoch()));
    }
    items.sort();
    QCryptographicHash h(QCryptographicHash::Sha256);
    h.addData(items.join('\n').toUtf8());
    return QString::fromLatin1(h.result().toHex());
}

QString extractDisplayNumber(const QString &displayName) {
    QString d = displayName.trimmed();
    if (d.startsWith(':')) d = d.mid(1);
    const int dot = d.indexOf('.');
    if (dot >= 0) d = d.left(dot);
    return d;
}

// Restores owner rwx/rw permissions bottom-up/top-down (without following symlinks) so Linux OverlayFS
// 0000 workdirs inside the disposable sandbox can always be removed cleanly by removeRecursively().
void restoreWritableTree(const QString &path) {
    struct stat st{};
    const QByteArray native = QFile::encodeName(path);
    if (::lstat(native.constData(), &st) != 0) return;
    if (S_ISLNK(st.st_mode)) return;
    if (S_ISDIR(st.st_mode)) {
        (void)::chmod(native.constData(), 0700);
        const QDir d(path);
        const QStringList entries = d.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const QString &name : entries) {
            restoreWritableTree(path + QLatin1Char('/') + name);
        }
    } else if (S_ISREG(st.st_mode)) {
        (void)::chmod(native.constData(), 0600);
    }
}

QString buildWineRelayIncludeSpec(const QStringList &modules) {
    QStringList eff = modules;
    if (eff.isEmpty()) {
        eff = QStringList{
            QStringLiteral("user32"), QStringLiteral("kernel32"), QStringLiteral("kernelbase"),
            QStringLiteral("gdi32"), QStringLiteral("riched20"), QStringLiteral("comdlg32"),
            QStringLiteral("winhttp"), QStringLiteral("wininet"), QStringLiteral("dwrite"),
        };
    }
    QStringList patterns;
    for (const QString &raw : eff) {
        QString m = raw.trimmed().toLower();
        if (m.endsWith(QLatin1String(".dll"))) m.chop(4);
        if (m.isEmpty()) continue;
        if (m == QLatin1String("kernel32") || m == QLatin1String("kernelbase")) {
            // Wine RelayInclude supports exact "mod.Func" or full "mod.*" (NOT prefix wildcards like CreateFile*).
            // Enumerate high-signal file/directory/process/library APIs to capture real I/O without >300 MB boot noise.
            static const char *const kFileApis[] = {
                "CreateFileW", "CreateFileA", "CreateFile2",
                "WriteFile", "WriteFileEx", "ReadFile", "ReadFileEx",
                "FlushFileBuffers", "SetFilePointer", "SetFilePointerEx",
                "DeleteFileW", "DeleteFileA", "MoveFileW", "MoveFileExW", "CopyFileW",
                "CreateDirectoryW", "CreateDirectoryA", "RemoveDirectoryW",
                "CreateProcessW", "CreateProcessA",
                "GetFileAttributesW", "GetFileAttributesExW", "GetFileSize", "GetFileSizeEx",
                "LoadLibraryW", "LoadLibraryA", "LoadLibraryExW"
            };
            for (const char *api : kFileApis) {
                patterns.append(m + QLatin1Char('.') + QLatin1String(api));
            }
        } else {
            patterns.append(m + QStringLiteral(".*"));
        }
    }
    patterns.removeDuplicates();
    return patterns.join(QLatin1Char(';'));
}

bool writeSandboxUserReg(const QString &sourceUserReg,
                         const QString &destUserReg,
                         const QString &relayIncludeSpec,
                         const QString &defaultArch = QString()) {
    QByteArray base = "WINE REGISTRY Version 2\n";
    if (!defaultArch.isEmpty()) {
        base.append("#arch=");
        base.append(defaultArch.toUtf8());
        base.append('\n');
    }
    if (!sourceUserReg.isEmpty() && QFileInfo(sourceUserReg).isFile()) {
        QFile sf(sourceUserReg);
        if (sf.open(QIODevice::ReadOnly)) {
            const QByteArray existing = sf.readAll();
            if (!existing.trimmed().isEmpty()) {
                base = existing;
            }
        }
    }
    if (!base.endsWith('\n')) base.append('\n');
    // Avoid duplicating injected sections when buildHelperCommand() re-invokes buildLaunchCommand() on direct_exe
    const bool alreadyHasWineDbg = base.contains("\"ShowCrashDialog\"=dword:00000000");
    if (!alreadyHasWineDbg) {
        // Item #3: Disable WineDbg interactive crash dialog so `winedbg --auto` immediately dumps the full
        // stack backtrace and exits instead of blocking on the "Program Error" modal dialog!
        base.append("\n[Software\\\\Wine\\\\WineDbg] 1899999999\n"
                    "\"ShowCrashDialog\"=dword:00000000\n");
    }

    if (!relayIncludeSpec.trimmed().isEmpty() && !base.contains("\"RelayInclude\"=")) {
        QString escaped = relayIncludeSpec;
        escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
        base.append("\n[Software\\\\Wine\\\\Debug] 1899999999\n\"RelayInclude\"=\"");
        base.append(escaped.toUtf8());
        base.append("\"\n");
    }

    QFile df(destUserReg);
    if (!df.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return df.write(base) == base.size() && df.flush();
}

struct HostCjkFontChoice {
    QString hostPath;
    QString fileName;
    QString familyName;
};

HostCjkFontChoice findHostCjkFont() {
    struct Candidate {
        const char *path;
        const char *family;
    };
    static const Candidate kCandidates[] = {
        {"/usr/share/fonts/truetype/wqy/wqy-microhei.ttc", "WenQuanYi Micro Hei"},
        {"/usr/share/fonts/truetype/wqy/wqy-zenhei.ttc", "WenQuanYi Zen Hei"},
        {"/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf", "Droid Sans Fallback"},
        {"/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc", "Noto Sans CJK SC"},
        {"/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc", "Noto Sans CJK SC"},
        {"/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc", "Noto Sans CJK SC"},
        {"/usr/share/fonts/opentype/noto/NotoSansCJK-Medium.ttc", "Noto Sans CJK SC"},
        {"/usr/share/fonts/truetype/arphic/uming.ttc", "AR PL UMing CN"},
    };
    for (const auto &c : kCandidates) {
        const QString p = QString::fromLatin1(c.path);
        if (QFileInfo(p).isFile()) {
            return {p, QFileInfo(p).fileName(), QString::fromLatin1(c.family)};
        }
    }
    return {};
}

bool copyPortableAppDirBounded(const QString &srcDir,
                               const QString &dstDir,
                               qint64 maxBytes = 256LL * 1024 * 1024,
                               int maxFiles = 4000) {
    if (QFileInfo(dstDir + QStringLiteral("/.wv-direct-app-ready")).isFile()) {
        return true;
    }
    qint64 totalBytes = 0;
    int fileCount = 0;
    {
        QDirIterator it(srcDir, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            it.next();
            const QFileInfo fi = it.fileInfo();
            totalBytes += fi.size();
            ++fileCount;
            if (totalBytes > maxBytes || fileCount > maxFiles) {
                return false;
            }
        }
    }
    QDir().mkpath(dstDir);
    const QDir srcRoot(srcDir);
    QDirIterator it(srcDir, QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        it.next();
        const QFileInfo fi = it.fileInfo();
        const QString rel = srcRoot.relativeFilePath(fi.absoluteFilePath());
        const QString target = dstDir + QLatin1Char('/') + rel;
        if (fi.isDir()) {
            QDir().mkpath(target);
        } else {
            QDir().mkpath(QFileInfo(target).absolutePath());
            if (!QFileInfo::exists(target)) {
                if (!QFile::copy(fi.absoluteFilePath(), target)) {
                    return false;
                }
                (void)QFile::setPermissions(target, fi.permissions() | QFileDevice::WriteOwner);
            }
        }
    }
    QFile mark(dstDir + QStringLiteral("/.wv-direct-app-ready"));
    if (mark.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        mark.write("ok\n");
    }
    return true;
}

bool writeAeDebugSystemReg(const QString &sourceSystemReg,
                           const QString &destSystemReg,
                           const QString &crashBacktraceLogPath,
                           const QString &defaultArch = QString(),
                           const HostCjkFontChoice &cjkFont = HostCjkFontChoice{}) {
    QByteArray base = "WINE REGISTRY Version 2\n";
    if (!defaultArch.isEmpty()) {
        base.append("#arch=");
        base.append(defaultArch.toUtf8());
        base.append('\n');
    }
    if (!sourceSystemReg.isEmpty() && QFileInfo(sourceSystemReg).isFile()) {
        QFile sf(sourceSystemReg);
        if (sf.open(QIODevice::ReadOnly)) {
            const QByteArray existing = sf.readAll();
            if (!existing.trimmed().isEmpty()) {
                base = existing;
            }
        }
    }
    if (!base.endsWith('\n')) base.append('\n');
    if (sourceSystemReg == destSystemReg
        && base.contains("[Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion\\\\AeDebug]")) {
        return true;
    }
    // Item #3: Configure AeDebug Auto=1 + winedbg --auto for BOTH 64-bit and 32-bit (Wow6432Node) processes,
    // redirecting both stdout and stderr to a dedicated sandbox log file so conhost.exe cannot swallow the backtrace!
    QString dbgCmd = QStringLiteral("winedbg --auto %ld %ld");
    if (!crashBacktraceLogPath.trimmed().isEmpty()) {
        QString winPath = QStringLiteral("Z:") + QString(crashBacktraceLogPath).replace(QLatin1Char('/'), QLatin1Char('\\'));
        if (winPath.contains(QLatin1Char(' '))) {
            dbgCmd = QStringLiteral("cmd.exe /c winedbg --auto %ld %ld >> \"%1\" 2>&1").arg(winPath);
        } else {
            dbgCmd = QStringLiteral("cmd.exe /c winedbg --auto %ld %ld >> %1 2>&1").arg(winPath);
        }
    }
    QString dbgEscaped = dbgCmd;
    dbgEscaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    dbgEscaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    const QByteArray dbgBytes = dbgEscaped.toUtf8();

    base.append("\n[Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion\\\\AeDebug] 1899999999\n"
                "\"Auto\"=\"1\"\n"
                "\"Debugger\"=\"");
    base.append(dbgBytes);
    base.append("\"\n"
                "\n[Software\\\\Wow6432Node\\\\Microsoft\\\\Windows NT\\\\CurrentVersion\\\\AeDebug] 1899999999\n"
                "\"Auto\"=\"1\"\n"
                "\"Debugger\"=\"");
    base.append(dbgBytes);
    base.append("\"\n");

    // For fresh direct_exe Wine prefixes, map default Windows UI fonts to a host CJK font so
    // Chinese/bilingual menus render crisply instead of tofu boxes ("口口口口")!
    if (!cjkFont.fileName.isEmpty() && !cjkFont.familyName.isEmpty()
        && !base.contains("[Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion\\\\FontSubstitutes]")) {
        const QByteArray fam = cjkFont.familyName.toUtf8();
        const QByteArray linkVal = (cjkFont.fileName + QLatin1Char(',') + cjkFont.familyName).toUtf8();
        base.append("\n[Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion\\\\FontSubstitutes] 1899999999\n");
        base.append("\"MS Shell Dlg\"=\"" + fam + "\"\n");
        base.append("\"MS Shell Dlg 2\"=\"" + fam + "\"\n");
        base.append("\"Tahoma\"=\"" + fam + "\"\n");
        base.append("\"Segoe UI\"=\"" + fam + "\"\n");
        base.append("\"SimSun\"=\"" + fam + "\"\n");
        base.append("\"NSimSun\"=\"" + fam + "\"\n");
        base.append("\"Microsoft YaHei\"=\"" + fam + "\"\n");
        base.append("\n[Software\\\\Microsoft\\\\Windows NT\\\\CurrentVersion\\\\FontLink\\\\SystemLink] 1899999999\n");
        base.append("\"Tahoma\"=str(7):\"" + linkVal + "\\0\"\n");
        base.append("\"Segoe UI\"=str(7):\"" + linkVal + "\\0\"\n");
        base.append("\"Microsoft Sans Serif\"=str(7):\"" + linkVal + "\\0\"\n");
        base.append("\"Lucida Sans Unicode\"=str(7):\"" + linkVal + "\\0\"\n");
    }

    QFile df(destSystemReg);
    if (!df.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    return df.write(base) == base.size() && df.flush();
}

} // namespace

QString L1Sandbox::chooseSandboxBaseDir(const QString &preferredBase,
                                        bool *relocatedOut,
                                        bool *xattrSupportedOut) {
    if (relocatedOut) *relocatedOut = false;
    if (xattrSupportedOut) *xattrSupportedOut = false;

    const QString primary = preferredBase.trimmed().isEmpty() ? QDir::tempPath() : preferredBase.trimmed();
    if (PreparedPackage::supportsUserXattr(primary)) {
        if (xattrSupportedOut) *xattrSupportedOut = true;
        return primary;
    }

    // Relocate off non-xattr filesystem (e.g. Linux 5.10 tmpfs /tmp) onto persistent ext4 cache directory!
    QStringList fallbacks;
    const QString xdgCache = QString::fromUtf8(qgetenv("XDG_CACHE_HOME")).trimmed();
    if (!xdgCache.isEmpty()) fallbacks.append(QDir::cleanPath(xdgCache + QStringLiteral("/WineVerity/sandboxes")));
    const QString genCache = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    if (!genCache.isEmpty()) fallbacks.append(QDir::cleanPath(genCache + QStringLiteral("/WineVerity/sandboxes")));
    if (!QDir::homePath().isEmpty()) {
        fallbacks.append(QDir::cleanPath(QDir::homePath() + QStringLiteral("/.cache/WineVerity/sandboxes")));
    }
    fallbacks.append(QStringLiteral("/var/tmp/wineverity-sandboxes"));

    for (const QString &cand : fallbacks) {
        if (QDir().mkpath(cand) && PreparedPackage::supportsUserXattr(cand)) {
            if (relocatedOut) *relocatedOut = true;
            if (xattrSupportedOut) *xattrSupportedOut = true;
            return cand;
        }
    }
    return primary;
}

L1Sandbox::L1Sandbox(QString runId)
    : m_runId(std::move(runId)) {
    const QString base = chooseSandboxBaseDir(QString(), &m_sandboxRelocatedFromTmpfs, &m_sandboxFsSupportsXattr);
    const QString root = QDir::cleanPath(base + QStringLiteral("/wv-sandbox-") + m_runId);
    m_paths.sandboxRoot   = root;
    m_paths.rootfsDir     = root + QStringLiteral("/rootfs");
    m_paths.containersDir = root + QStringLiteral("/containers");
    m_paths.homeDir       = root + QStringLiteral("/home");
    m_paths.xdgDataDir    = root + QStringLiteral("/xdg_data");
    m_paths.xdgConfigDir  = root + QStringLiteral("/xdg_config");
    m_paths.xdgCacheDir   = root + QStringLiteral("/xdg_cache");
    m_paths.xdgRuntimeDir = root + QStringLiteral("/xdg_runtime");
    m_paths.tmpDir        = root + QStringLiteral("/tmp");
    m_paths.taskFilesDir  = root + QStringLiteral("/task_files");
    m_paths.logsDir       = root + QStringLiteral("/logs");
    m_paths.wineLogPath   = m_paths.logsDir + QStringLiteral("/wine_stderr.log");
    m_paths.crashBacktraceLogPath = m_paths.logsDir + QStringLiteral("/winedbg_backtrace.log");
}

L1Sandbox::~L1Sandbox() {
    if ((m_prepared || m_rootCreated) && !m_cleanedUp) {
        QString ignored;
        (void)cleanup(false, &ignored);
    }
}

void L1Sandbox::setPreparedRootfsDir(const QString &rootfsDir) {
    if (!rootfsDir.isEmpty() && QFileInfo(rootfsDir).isDir()) {
        m_paths.rootfsDir = rootfsDir;
        m_usingExternalRootfs = true;
    }
}

void L1Sandbox::setWineApiTrace(bool enabled, const QStringList &modules) {
    m_wineApiTraceEnabled = enabled;
    m_wineApiTraceModules = modules;
}

bool L1Sandbox::preflightIsolation(QString *reasonCodeOut, QString *errorOut) {
    if (reasonCodeOut) reasonCodeOut->clear();
    if (errorOut) errorOut->clear();

    const QString bwrap = QStandardPaths::findExecutable(QStringLiteral("bwrap"));
    if (bwrap.isEmpty()) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("ISOLATION_UNAVAILABLE");
        if (errorOut) *errorOut = QStringLiteral("bubblewrap (bwrap) not found in PATH; L1 isolation unavailable");
        return false;
    }

    QProcess probe;
    probe.start(bwrap, {
        QStringLiteral("--ro-bind"), QStringLiteral("/"), QStringLiteral("/"),
        QStringLiteral("--dev"), QStringLiteral("/dev"),
        QStringLiteral("--proc"), QStringLiteral("/proc"),
        QStringLiteral("--tmpfs"), QStringLiteral("/tmp"),
        QStringLiteral("/bin/true")
    });
    if (!probe.waitForStarted(4000) || !probe.waitForFinished(4000) || probe.exitCode() != 0) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("ISOLATION_UNAVAILABLE");
        if (errorOut) {
            const QString se = QString::fromUtf8(probe.readAllStandardError()).trimmed();
            *errorOut = se.isEmpty()
                ? QStringLiteral("bubblewrap mount namespace probe failed (exit=%1)").arg(probe.exitCode())
                : se;
        }
        return false;
    }
    return true;
}

bool L1Sandbox::prepare(const AppManifest &manifest,
                        const CandidateEntry &entry,
                        QString *reasonCodeOut,
                        QString *errorOut) {
    if (reasonCodeOut) reasonCodeOut->clear();
    if (errorOut) errorOut->clear();

    if (!preflightIsolation(reasonCodeOut, errorOut)) {
        return false;
    }

    QStringList dirs = {
        m_paths.sandboxRoot, m_paths.containersDir,
        m_paths.homeDir, m_paths.xdgDataDir, m_paths.xdgConfigDir,
        m_paths.xdgCacheDir, m_paths.xdgRuntimeDir, m_paths.tmpDir,
        m_paths.taskFilesDir, m_paths.taskFilesDir + QStringLiteral("/docs"), m_paths.logsDir
    };
    if (!m_usingExternalRootfs) {
        dirs.insert(1, m_paths.rootfsDir);
    }
    for (const QString &d : dirs) {
        if (!QDir().mkpath(d)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("SANDBOX_PREPARE_FAILED");
            if (errorOut) *errorOut = QStringLiteral("Failed to create sandbox directory: %1").arg(d);
            return false;
        }
        if (d == m_paths.sandboxRoot) {
            m_rootCreated = true;
            m_cleanedUp = false;
        }
    }
    QFile::setPermissions(m_paths.xdgRuntimeDir,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
    QFile::setPermissions(m_paths.tmpDir,
                          QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    if (manifest.inputType == QLatin1String("deb")) {
        const bool bindInstalledOpt = m_useInstalledAppRoot
                                      && !entry.appRoot.isEmpty()
                                      && QFileInfo(entry.appRoot).isDir();
        if (!bindInstalledOpt && !m_usingExternalRootfs) {
            QProcess dpkg;
            dpkg.start(QStringLiteral("dpkg-deb"), {QStringLiteral("-x"), manifest.inputPath, m_paths.rootfsDir});
            if (!dpkg.waitForStarted(5000) || !dpkg.waitForFinished(180000) || dpkg.exitCode() != 0) {
                if (reasonCodeOut) *reasonCodeOut = QStringLiteral("DEB_UNPACK_FAILED");
                if (errorOut) {
                    *errorOut = QStringLiteral("dpkg-deb -x failed: %1")
                                    .arg(QString::fromUtf8(dpkg.readAllStandardError()).trimmed());
                }
                return false;
            }
            // F9: Restore declared user.WINEREPARSE xattrs safely from DEBIAN/postinst
            (void)PreparedPackage::restoreXattrsFromDeb(manifest.inputPath, m_paths.rootfsDir);
            // Pre-create mountpoint directory inside read-only appRoot so bwrap can --bind writable containers over it
            if (entry.layoutType == QLatin1String("exeharbor")
                && entry.releaseMode != QLatin1String("home_xdg")
                && !entry.appRoot.isEmpty()) {
                QDir().mkpath(m_paths.rootfsDir + entry.appRoot + QStringLiteral("/containers"));
            }
        }
        if (!entry.templatePath.isEmpty()) {
            const QString tplRoot = bindInstalledOpt
                ? entry.templatePath
                : (m_paths.rootfsDir + entry.templatePath);
            m_templateSnapshotHash = hashDirectoryListing(tplRoot);
        }
    }

    m_prepared = true;
    m_cleanedUp = false;
    return true;
}

bool L1Sandbox::buildLaunchCommand(const AppManifest &manifest,
                                   const CandidateEntry &entry,
                                   const QStringList &fileArgs,
                                   const QString &displayName,
                                   const QString &xauthFile,
                                   LaunchCommand *cmdOut,
                                   QString *errorOut) const {
    if (cmdOut) *cmdOut = LaunchCommand{};
    if (errorOut) errorOut->clear();
    if (!m_prepared) {
        if (errorOut) *errorOut = QStringLiteral("Sandbox is not prepared");
        return false;
    }

    const QString bwrap = QStandardPaths::findExecutable(QStringLiteral("bwrap"));
    if (bwrap.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("bwrap not found");
        return false;
    }

    QStringList innerArgv;
    if (!entry.execTokens.isEmpty()) {
        QString expErr;
        if (!DesktopParser::expandExecTokens(entry.execTokens, fileArgs, entry.displayName,
                                             QString(), entry.desktopFile, &innerArgv, &expErr)) {
            if (errorOut) *errorOut = expErr;
            return false;
        }
    } else if (!entry.resolvedLauncher.isEmpty()) {
        if (entry.layoutType == QLatin1String("direct_exe")) {
            innerArgv << QStringLiteral("wine") << entry.resolvedLauncher;
            innerArgv.append(fileArgs);
        } else {
            innerArgv << entry.resolvedLauncher;
            innerArgv.append(fileArgs);
        }
    } else {
        if (errorOut) *errorOut = QStringLiteral("Candidate entry has no executable command");
        return false;
    }

    QString skipTopDir;
    if (manifest.inputType == QLatin1String("deb") && entry.appRoot.startsWith('/')) {
        skipTopDir = entry.appRoot.mid(1).section('/', 0, 0);
    }

    QStringList bwrapArgs;
    appendHostRootMounts(bwrapArgs, skipTopDir);
    bwrapArgs << QStringLiteral("--dev") << QStringLiteral("/dev")
              << QStringLiteral("--proc") << QStringLiteral("/proc")
              << QStringLiteral("--bind") << m_paths.tmpDir << QStringLiteral("/tmp")
              << QStringLiteral("--bind") << m_paths.sandboxRoot << m_paths.sandboxRoot;

    // Bind ONLY this run's isolated X11 socket & XAUTHORITY so host :0 is unreachable
    const QString dispNum = extractDisplayNumber(displayName);
    if (!dispNum.isEmpty()) {
        const QString sockPath = QStringLiteral("/tmp/.X11-unix/X") + dispNum;
        if (QFileInfo::exists(sockPath)) {
            bwrapArgs << QStringLiteral("--dir") << QStringLiteral("/tmp/.X11-unix")
                      << QStringLiteral("--ro-bind") << sockPath << sockPath;
        }
    }
    if (!xauthFile.isEmpty() && QFileInfo::exists(xauthFile)) {
        bwrapArgs << QStringLiteral("--ro-bind") << xauthFile << xauthFile;
    }

    // Mount extracted deb paths (or host installed /opt root in controlled --use-installed-opt mode) at exact absolute paths
    if (manifest.inputType == QLatin1String("deb")) {
        const bool bindInstalledOpt = m_useInstalledAppRoot
                                      && !entry.appRoot.isEmpty()
                                      && QFileInfo(entry.appRoot).isDir();
        const QString appRootSrc = bindInstalledOpt
            ? entry.appRoot
            : (m_paths.rootfsDir + entry.appRoot);
        if (!entry.appRoot.isEmpty() && QFileInfo(appRootSrc).isDir()) {
            bwrapArgs << QStringLiteral("--ro-bind")
                      << appRootSrc
                      << entry.appRoot;
            // ExeHarbor absolute container release path: bind writable task containers dir
            if (entry.layoutType == QLatin1String("exeharbor") && entry.releaseMode != QLatin1String("home_xdg")) {
                if (!bindInstalledOpt || QFileInfo(entry.appRoot + QStringLiteral("/containers")).isDir()) {
                    bwrapArgs << QStringLiteral("--bind")
                              << m_paths.containersDir
                              << (entry.appRoot + QStringLiteral("/containers"));
                }
            }
            // Item #3 + R7: Always overlay sandbox-local system.reg (AeDebug Auto=1 + winedbg --auto -> winedbg_backtrace.log)
            // and user.reg (ShowCrashDialog=0, plus optional RelayInclude in diagnostic trace mode)
            // WITHOUT modifying host/cached template so crashes emit full backtraces without blocking on GUI modal!
            if (!entry.templatePath.isEmpty()) {
                const QString hostTplSysReg = bindInstalledOpt
                    ? (entry.templatePath + QStringLiteral("/system.reg"))
                    : (m_paths.rootfsDir + entry.templatePath + QStringLiteral("/system.reg"));
                if (QFileInfo(hostTplSysReg).isFile()) {
                    const QString aeSysReg = m_paths.logsDir + QStringLiteral("/aedebug_system.reg");
                    if (writeAeDebugSystemReg(hostTplSysReg, aeSysReg, m_paths.crashBacktraceLogPath)) {
                        bwrapArgs << QStringLiteral("--ro-bind")
                                  << aeSysReg
                                  << (entry.templatePath + QStringLiteral("/system.reg"));
                    }
                }
                const QString hostTplUserReg = bindInstalledOpt
                    ? (entry.templatePath + QStringLiteral("/user.reg"))
                    : (m_paths.rootfsDir + entry.templatePath + QStringLiteral("/user.reg"));
                if (QFileInfo(hostTplUserReg).isFile()) {
                    const QString sandboxUserReg = m_paths.logsDir + QStringLiteral("/sandbox_user.reg");
                    const QString relaySpec = m_wineApiTraceEnabled
                        ? buildWineRelayIncludeSpec(m_wineApiTraceModules)
                        : QString();
                    if (writeSandboxUserReg(hostTplUserReg, sandboxUserReg, relaySpec)) {
                        bwrapArgs << QStringLiteral("--ro-bind")
                                  << sandboxUserReg
                                  << (entry.templatePath + QStringLiteral("/user.reg"));
                    }
                }
            }
        }
        // Preserve in-package /usr/bin symlinks/entries using unprivileged ro-overlay when supported
        const QString stageUsrBin = m_paths.rootfsDir + QStringLiteral("/usr/bin");
        if (QFileInfo(stageUsrBin).isDir()) {
            if (probeBwrapRoOverlaySupport(bwrap)) {
                bwrapArgs << QStringLiteral("--overlay-src") << stageUsrBin
                          << QStringLiteral("--overlay-src") << QStringLiteral("/usr/bin")
                          << QStringLiteral("--ro-overlay") << QStringLiteral("/usr/bin");
            } else if (!innerArgv.isEmpty() && innerArgv.first().startsWith(QLatin1String("/usr/bin/"))
                       && !entry.resolvedLauncher.isEmpty()) {
                // Fallback for older bwrap without --ro-overlay: invoke verified resolved launcher path directly
                innerArgv[0] = entry.resolvedLauncher;
            }
        }
    } else if (!entry.resolvedLauncher.isEmpty()) {
        // For non-deb user inputs (.sh/.desktop/.exe) located in excluded roots (/home, /tmp, /mnt, /media),
        // expose ONLY the launcher's dedicated subdirectory (or single file if directly in /home/<user> or /tmp) read-only.
        const QFileInfo lfi(entry.resolvedLauncher);
        const QString launcherAbs = lfi.canonicalFilePath().isEmpty() ? lfi.absoluteFilePath() : lfi.canonicalFilePath();
        const bool inExcludedRoot = launcherAbs.startsWith(QLatin1String("/home/"))
                                    || launcherAbs.startsWith(QLatin1String("/root/"))
                                    || launcherAbs.startsWith(QLatin1String("/mnt/"))
                                    || launcherAbs.startsWith(QLatin1String("/media/"))
                                    || launcherAbs.startsWith(QLatin1String("/tmp/"));
        if (inExcludedRoot && !launcherAbs.startsWith(m_paths.sandboxRoot + QLatin1Char('/')) && QFileInfo::exists(launcherAbs)) {
            const QString parentDir = QFileInfo(launcherAbs).absolutePath();
            const QString userHome = QDir::cleanPath(QDir::homePath());
            const bool parentIsBroadRoot = (parentDir == QLatin1String("/")
                                            || parentDir == QLatin1String("/tmp")
                                            || parentDir == QLatin1String("/home")
                                            || parentDir == QLatin1String("/root")
                                            || parentDir == QLatin1String("/mnt")
                                            || parentDir == QLatin1String("/media")
                                            || parentDir == userHome);
            if (!parentIsBroadRoot && QFileInfo(parentDir).isDir()) {
                // Mount non-deb launcher directory with copy-on-write OverlayFS when kernel supports it
                // so host Wine prefixes remain 100% read-only while writes land inside the disposable sandbox.
                if (probeBwrapWritableOverlaySupport(bwrap, m_paths.containersDir)) {
                    static std::atomic<int> s_cowWorkSeq{0};
                    const QString cowUpper = m_paths.containersDir + QStringLiteral("/cow-upper");
                    const QString cowWork = m_paths.containersDir
                        + QStringLiteral("/cow-work-%1").arg(++s_cowWorkSeq);
                    QDir().mkpath(cowUpper);
                    QDir().mkpath(cowWork);
                    bwrapArgs << QStringLiteral("--overlay-src") << parentDir
                              << QStringLiteral("--overlay") << cowUpper << cowWork << parentDir;
                } else if (entry.layoutType == QLatin1String("direct_exe")) {
                    // Older bwrap (e.g. Debian 10/11 bwrap 0.4.x) lacks --overlay. Stage a disposable
                    // writable copy inside the sandbox for compact portable Windows app dirs (<=256MB)
                    // so portable apps like Notepad++ can initialize langs.xml/config.xml without touching host!
                    const QString stagedAppDir = m_paths.containersDir + QStringLiteral("/direct-app-copy");
                    if (copyPortableAppDirBounded(parentDir, stagedAppDir)) {
                        bwrapArgs << QStringLiteral("--bind") << stagedAppDir << parentDir;
                    } else {
                        bwrapArgs << QStringLiteral("--ro-bind") << parentDir << parentDir;
                    }
                } else {
                    bwrapArgs << QStringLiteral("--ro-bind") << parentDir << parentDir;
                }
            } else {
                bwrapArgs << QStringLiteral("--ro-bind") << launcherAbs << launcherAbs;
            }
        }
    }

    // If caller explicitly configured a custom Wine build via WINE or WINE_BUILD under an excluded root
    // (e.g. a local developer Wine build under /home/.../wine-build), expose ONLY that directory read-only.
    {
        const QString userHome = QDir::cleanPath(QDir::homePath());
        QStringList customWineRoots;
        const QString envWineBuild = QString::fromLocal8Bit(qgetenv("WINE_BUILD")).trimmed();
        const QString envWine = QString::fromLocal8Bit(qgetenv("WINE")).trimmed();
        if (!envWineBuild.isEmpty() && QFileInfo(envWineBuild).isDir()) {
            customWineRoots.append(QFileInfo(envWineBuild).absoluteFilePath());
        }
        if (!envWine.isEmpty() && QFileInfo(envWine).isFile()) {
            customWineRoots.append(QFileInfo(envWine).absolutePath());
        }
        QSet<QString> boundCustomDirs;
        for (const QString &dirRaw : customWineRoots) {
            const QString dir = QDir::cleanPath(dirRaw);
            const bool inExcluded = dir.startsWith(QLatin1String("/home/"))
                                    || dir.startsWith(QLatin1String("/mnt/"))
                                    || dir.startsWith(QLatin1String("/media/"));
            const bool isBroad = (dir == QLatin1String("/") || dir == QLatin1String("/home")
                                  || dir == QLatin1String("/mnt") || dir == QLatin1String("/media")
                                  || dir == userHome);
            if (inExcluded && !isBroad && !boundCustomDirs.contains(dir) && QFileInfo(dir).isDir()) {
                bwrapArgs << QStringLiteral("--ro-bind") << dir << dir;
                boundCustomDirs.insert(dir);
            }
        }
    }

    bwrapArgs << QStringLiteral("--die-with-parent") << QStringLiteral("--");
    bwrapArgs.append(innerArgv);

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert(QStringLiteral("DISPLAY"), displayName);
    if (!xauthFile.isEmpty()) {
        env.insert(QStringLiteral("XAUTHORITY"), xauthFile);
    }
    env.insert(QStringLiteral("HOME"), m_paths.homeDir);
    env.insert(QStringLiteral("XDG_DATA_HOME"), m_paths.xdgDataDir);
    env.insert(QStringLiteral("XDG_CONFIG_HOME"), m_paths.xdgConfigDir);
    env.insert(QStringLiteral("XDG_CACHE_HOME"), m_paths.xdgCacheDir);
    env.insert(QStringLiteral("XDG_RUNTIME_DIR"), m_paths.xdgRuntimeDir);
    env.insert(QStringLiteral("WV_TASK_RUN_ID"), m_runId);
    env.insert(QStringLiteral("WV_TASK_FILES_DIR"), m_paths.taskFilesDir);
    env.insert(QStringLiteral("WV_TASK_DOCS_DIR"), m_paths.taskFilesDir + QStringLiteral("/docs"));
    if (m_wineApiTraceEnabled) {
        env.insert(QStringLiteral("WINEDEBUG"), QStringLiteral("err+all,+relay,+timestamp"));
    } else {
        env.insert(QStringLiteral("WINEDEBUG"), QStringLiteral("err+all,+loaddll"));
    }

    // For non-ExeHarbor direct_exe, assign isolated WINEPREFIX inside sandbox.
    // Match WINEARCH/#arch to the PE architecture (default win64 so PE32+ x64 apps and WoW64 32-bit apps
    // both launch cleanly; without #arch=win64 in a freshly created system.reg, Wine treats the prefix as 32-bit
    // and immediately aborts every 64-bit .exe!).
    QString prefixHint = resolveTaskPrefixPath(entry);
    if (entry.layoutType == QLatin1String("direct_exe")) {
        prefixHint = m_paths.containersDir + QStringLiteral("/direct-prefix");
        QDir().mkpath(prefixHint);
        const QString directArch = QStringLiteral("win64");
        env.insert(QStringLiteral("WINEPREFIX"), prefixHint);
        env.insert(QStringLiteral("WINEARCH"), directArch);
        if (!env.contains(QStringLiteral("WINEDLLOVERRIDES"))) {
            // Avoid 30-45s Wine Mono/Gecko download stalls & background winemenubuilder on fresh direct_exe prefixes
            env.insert(QStringLiteral("WINEDLLOVERRIDES"), QStringLiteral("mscoree=d;mshtml=d;winemenubuilder.exe=d"));
        }
        const HostCjkFontChoice cjkFont = findHostCjkFont();
        if (!cjkFont.hostPath.isEmpty()) {
            const QString fontsDir = prefixHint + QStringLiteral("/drive_c/windows/Fonts");
            QDir().mkpath(fontsDir);
            const QString dstFont = fontsDir + QLatin1Char('/') + cjkFont.fileName;
            if (!QFileInfo::exists(dstFont)) {
                (void)QFile::link(cjkFont.hostPath, dstFont);
            }
        }
        const QString directSysReg = prefixHint + QStringLiteral("/system.reg");
        (void)writeAeDebugSystemReg(directSysReg, directSysReg, m_paths.crashBacktraceLogPath, directArch, cjkFont);
        const QString directUserReg = prefixHint + QStringLiteral("/user.reg");
        const QString relaySpec = m_wineApiTraceEnabled
            ? buildWineRelayIncludeSpec(m_wineApiTraceModules)
            : QString();
        (void)writeSandboxUserReg(directUserReg, directUserReg, relaySpec, directArch);
    }

    if (cmdOut) {
        cmdOut->program = bwrap;
        cmdOut->arguments = bwrapArgs;
        cmdOut->workingDirectory = m_paths.taskFilesDir;
        cmdOut->environment = env;
        cmdOut->effectiveWinePath = entry.bundledWine
            ? (entry.appRoot + QStringLiteral("/wine/bin/wine"))
            : QStandardPaths::findExecutable(QStringLiteral("wine"));
        cmdOut->effectivePrefixHint = prefixHint;
    }
    return true;
}

bool L1Sandbox::buildHelperCommand(const AppManifest &manifest,
                                   const CandidateEntry &entry,
                                   const QString &helperProgram,
                                   const QStringList &helperArgs,
                                   const QString &displayName,
                                   const QString &xauthFile,
                                   LaunchCommand *cmdOut,
                                   QString *errorOut) const {
    LaunchCommand base;
    if (!buildLaunchCommand(manifest, entry, {}, displayName, xauthFile, &base, errorOut)) {
        return false;
    }
    const int sepIdx = base.arguments.indexOf(QStringLiteral("--"));
    if (sepIdx < 0) {
        if (errorOut) *errorOut = QStringLiteral("Internal error constructing bwrap helper command");
        return false;
    }
    QStringList args = base.arguments.mid(0, sepIdx + 1);
    args.append(helperProgram);
    args.append(helperArgs);

    QString pfx = resolveTaskPrefixPath(entry);
    if (entry.layoutType == QLatin1String("exeharbor")
        && entry.releaseMode != QLatin1String("home_xdg")
        && !entry.appRoot.isEmpty()
        && !entry.containerKey.isEmpty()) {
        // Match the exact in-sandbox path used by the ExeHarbor wrapper script
        pfx = entry.appRoot + QStringLiteral("/containers/") + entry.containerKey;
    }
    if (!pfx.isEmpty()) {
        base.environment.insert(QStringLiteral("WINEPREFIX"), pfx);
    }
    base.environment.insert(QStringLiteral("WINEDEBUG"), QStringLiteral("-all"));
    base.arguments = args;
    if (cmdOut) *cmdOut = base;
    return true;
}

QString L1Sandbox::resolveTaskPrefixPath(const CandidateEntry &entry) const {
    if (entry.layoutType == QLatin1String("exeharbor") && !entry.containerKey.isEmpty()) {
        if (entry.releaseMode == QLatin1String("home_xdg")) {
            return m_paths.xdgDataDir + QStringLiteral("/exeharbor-packaged/")
                   + entry.packageName + QLatin1Char('/') + entry.containerKey;
        }
        return m_paths.containersDir + QLatin1Char('/') + entry.containerKey;
    }
    return m_paths.containersDir + QStringLiteral("/direct-prefix");
}

bool L1Sandbox::verifyTemplateUntouched(const CandidateEntry &entry) const {
    if (m_templateSnapshotHash.isEmpty() || entry.templatePath.isEmpty()) {
        return true;
    }
    const bool bindInstalledOpt = m_useInstalledAppRoot
                                  && !entry.appRoot.isEmpty()
                                  && QFileInfo(entry.appRoot).isDir();
    const QString tplRoot = bindInstalledOpt
        ? entry.templatePath
        : (m_paths.rootfsDir + entry.templatePath);
    return hashDirectoryListing(tplRoot) == m_templateSnapshotHash;
}

CleanupStatus L1Sandbox::cleanup(bool retainDebugDir, QString *detailOut) {
    if (detailOut) detailOut->clear();
    if (!m_prepared && !m_rootCreated) {
        return CleanupStatus::NotNeeded;
    }
    if (m_cleanedUp) {
        if (detailOut) *detailOut = QStringLiteral("Cleanup already completed (idempotent)");
        return retainDebugDir ? CleanupStatus::Retained : CleanupStatus::Ok;
    }

    // Always terminate any remaining processes tagged with this runId (never touches other runs)
    const int killed = TelemetryMonitor::terminateTaskProcesses(m_runId, 3000);

    if (retainDebugDir) {
        m_cleanedUp = true;
        if (detailOut) {
            *detailOut = QStringLiteral("Retained debug sandbox at %1 (stopped %2 residual processes)")
                             .arg(m_paths.sandboxRoot)
                             .arg(killed);
        }
        return CleanupStatus::Retained;
    }

    QDir rootDir(m_paths.sandboxRoot);
    if (!rootDir.exists()) {
        m_cleanedUp = true;
        return CleanupStatus::Ok;
    }

    // Restore owner permissions first (Linux overlayfs creates mode 0000 'work' subdirs)
    restoreWritableTree(m_paths.sandboxRoot);
    const bool removed = rootDir.removeRecursively();
    if (!removed) {
        if (detailOut) *detailOut = QStringLiteral("Failed to fully remove sandbox directory: %1").arg(m_paths.sandboxRoot);
        return CleanupStatus::Failed;
    }

    m_cleanedUp = true;
    if (detailOut) {
        *detailOut = QStringLiteral("Sandbox removed cleanly (terminated %1 residual processes)").arg(killed);
    }
    return CleanupStatus::Ok;
}

} // namespace wv
