#include "arch/arch_probe.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QSysInfo>

#include <sys/utsname.h>

namespace wv {

namespace {

struct CmdOutput {
    bool started = false;
    int exitCode = -1;
    QString stdoutText;
    QString stderrText;
};

CmdOutput runQuick(const QString &program, const QStringList &args, int timeoutMs = 4000) {
    CmdOutput res;
    QProcess proc;
    proc.start(program, args);
    if (!proc.waitForStarted(timeoutMs)) {
        return res;
    }
    res.started = true;
    if (!proc.waitForFinished(timeoutMs)) {
        proc.kill();
        proc.waitForFinished(1000);
        return res;
    }
    res.exitCode = proc.exitCode();
    res.stdoutText = QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
    res.stderrText = QString::fromUtf8(proc.readAllStandardError()).trimmed();
    return res;
}

QString readOsPrettyName() {
    QFile f(QStringLiteral("/etc/os-release"));
    if (f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        while (!f.atEnd()) {
            const QString line = QString::fromUtf8(f.readLine()).trimmed();
            if (line.startsWith(QLatin1String("PRETTY_NAME="))) {
                QString v = line.mid(12).trimmed();
                if (v.size() >= 2 && v.startsWith('"') && v.endsWith('"')) {
                    v = v.mid(1, v.size() - 2);
                }
                return v;
            }
        }
    }
    return QSysInfo::prettyProductName();
}

QString readCpuModel() {
    QFile f(QStringLiteral("/proc/cpuinfo"));
    if (f.open(QIODevice::ReadOnly)) {
        const QString text = QString::fromUtf8(f.readAll());
        for (const QString &line : text.split('\n')) {
            const int sep = line.indexOf(':');
            if (sep <= 0) continue;
            const QString key = line.left(sep).trimmed().toLower();
            if (key == QLatin1String("model name") || key == QLatin1String("hardware")) {
                const QString val = line.mid(sep + 1).trimmed();
                if (!val.isEmpty()) return val;
            }
        }
    }
    return QStringLiteral("unknown");
}

quint64 readTotalMemMiB() {
    QFile f(QStringLiteral("/proc/meminfo"));
    if (f.open(QIODevice::ReadOnly)) {
        static const QRegularExpression rx(QStringLiteral(R"(^MemTotal:\s+(\d+)\s+kB)"));
        const QString text = QString::fromUtf8(f.readAll());
        for (const QString &line : text.split('\n')) {
            const auto m = rx.match(line);
            if (m.hasMatch()) {
                return m.captured(1).toULongLong() / 1024u;
            }
        }
    }
    return 0;
}

} // namespace

QString ArchProbe::probeWineVersion(const QString &wineExecutable) {
    if (wineExecutable.isEmpty()) {
        return {};
    }
    const QString bin = QFileInfo(wineExecutable).isAbsolute()
        ? wineExecutable
        : QStandardPaths::findExecutable(wineExecutable);
    if (bin.isEmpty() || !QFileInfo(bin).isExecutable()) {
        return {};
    }
    const auto out = runQuick(bin, {QStringLiteral("--version")}, 5000);
    if (out.started && out.exitCode == 0 && !out.stdoutText.isEmpty()) {
        return out.stdoutText.section('\n', 0, 0).trimmed();
    }
    return {};
}

QString ArchProbe::sha256File(const QString &filePath) {
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        return {};
    }
    QCryptographicHash hash(QCryptographicHash::Sha256);
    if (!hash.addData(&f)) {
        return {};
    }
    return QString::fromLatin1(hash.result().toHex());
}

HostEnvironment ArchProbe::probeHost() {
    HostEnvironment env;
    env.osPrettyName = readOsPrettyName();
    env.cpuModel = readCpuModel();
    env.totalMemoryMiB = readTotalMemMiB();

    struct utsname uts{};
    if (::uname(&uts) == 0) {
        env.kernelRelease = QString::fromLocal8Bit(uts.release);
        env.hostArch = QString::fromLocal8Bit(uts.machine);
    } else {
        env.kernelRelease = QSysInfo::kernelVersion();
        env.hostArch = QSysInfo::currentCpuArchitecture();
    }

    const QString dpkg = QStandardPaths::findExecutable(QStringLiteral("dpkg"));
    if (!dpkg.isEmpty()) {
        const auto d = runQuick(dpkg, {QStringLiteral("--print-architecture")});
        if (d.started && d.exitCode == 0) {
            env.dpkgArch = d.stdoutText.section('\n', 0, 0).trimmed();
        }
    }
    if (env.dpkgArch.isEmpty()) {
        env.dpkgArch = env.hostArch;
    }

    // Detect binary translators for non-x86 hosts (or installed emulators)
    env.translator = QStringLiteral("none");
    struct TranslatorCandidate { const char *name; const char *bin; const char *arg; };
    static const TranslatorCandidate kTranslators[] = {
        {"latx",      "latx-x86_64", "--version"},
        {"latx",      "latx-i386",   "--version"},
        {"box64",     "box64",       "--version"},
        {"fex",       "FEXInterpreter", "--version"},
        {"qemu-user", "qemu-x86_64", "--version"},
    };
    if (env.hostArch != QLatin1String("x86_64") && env.hostArch != QLatin1String("i686")) {
        for (const auto &cand : kTranslators) {
            const QString bin = QStandardPaths::findExecutable(QString::fromLatin1(cand.bin));
            if (!bin.isEmpty()) {
                env.translator = QString::fromLatin1(cand.name);
                const auto v = runQuick(bin, {QString::fromLatin1(cand.arg)});
                env.translatorVersion = v.stdoutText.section('\n', 0, 0).trimmed();
                break;
            }
        }
    }

    // GPU summary via lspci (best effort, never fatal)
    const QString lspci = QStandardPaths::findExecutable(QStringLiteral("lspci"));
    if (!lspci.isEmpty()) {
        const auto pci = runQuick(lspci, {});
        if (pci.started && pci.exitCode == 0) {
            for (const QString &line : pci.stdoutText.split('\n')) {
                if (line.contains(QLatin1String("VGA compatible controller"), Qt::CaseInsensitive)
                    || line.contains(QLatin1String("3D controller"), Qt::CaseInsensitive)) {
                    env.gpuInfo = line.section(':', 2).trimmed();
                    break;
                }
            }
        }
    }

    // System wine
    env.systemWinePath = QStandardPaths::findExecutable(QStringLiteral("wine"));
    if (!env.systemWinePath.isEmpty()) {
        env.systemWineVersion = probeWineVersion(env.systemWinePath);
    }

    // External runtime tools availability
    static const char *kTools[] = {
        "bwrap", "Xvfb", "Xephyr", "openbox", "dpkg-deb", "7z", "dbus-run-session", "x11vnc", "xauth"
    };
    for (const char *tool : kTools) {
        const QString name = QString::fromLatin1(tool);
        const QString found = QStandardPaths::findExecutable(name);
        env.toolAvailability.insert(name, found.isEmpty() ? QJsonValue(false) : QJsonValue(found));
    }

    // Preflight unprivileged user namespace / bubblewrap capability
    const QString bwrap = QStandardPaths::findExecutable(QStringLiteral("bwrap"));
    if (bwrap.isEmpty()) {
        env.userNamespaceReady = false;
        env.userNamespaceError = QStringLiteral("bwrap executable not found");
    } else {
        const auto test = runQuick(bwrap, {
            QStringLiteral("--ro-bind"), QStringLiteral("/"), QStringLiteral("/"),
            QStringLiteral("--unshare-pid"),
            QStringLiteral("--die-with-parent"),
            QStringLiteral("/bin/true")
        }, 4000);
        if (test.started && test.exitCode == 0) {
            env.userNamespaceReady = true;
        } else {
            env.userNamespaceReady = false;
            env.userNamespaceError = test.stderrText.isEmpty()
                ? QStringLiteral("bwrap isolation probe exited with code %1").arg(test.exitCode)
                : test.stderrText;
        }
    }

    return env;
}

EffectiveWineInfo ArchProbe::resolveEffectiveWine(const CandidateEntry &entry,
                                                  const QString &rootfsDir,
                                                  const QList<qint64> &candidatePids,
                                                  const HostEnvironment &hostEnv,
                                                  bool useInstalledAppRoot) {
    EffectiveWineInfo out;
    QString manifestVersionHint;

    // F11 (Item #8): Strictly require an absolute executable regular FILE (NEVER a directory or bare version label!)
    auto isExecFile = [](const QString &path) -> bool {
        if (!path.startsWith(QLatin1Char('/'))) return false;
        const QFileInfo fi(path);
        return fi.exists() && fi.isFile() && fi.isExecutable();
    };

    auto mapToHostExec = [&](const QString &logicalPath) -> QString {
        if (!logicalPath.startsWith(QLatin1Char('/'))) return {};
        if (!useInstalledAppRoot && !rootfsDir.isEmpty()) {
            const QString inRootfs = QDir::cleanPath(rootfsDir + logicalPath);
            if (isExecFile(inRootfs)) {
                return inRootfs;
            }
        }
        if (isExecFile(logicalPath)) {
            return logicalPath;
        }
        return {};
    };

    auto resolveNonEmptyVersion = [&](const QString &hostExec, const QString &logicalPath) -> QString {
        QString ver = probeWineVersion(hostExec).trimmed();
        if (!ver.isEmpty()) return ver;
        if (!manifestVersionHint.isEmpty()) return manifestVersionHint;
        static const QRegularExpression wineVerRx(QStringLiteral(R"((wine-\d+\.\d+(?:\.\d+)?))"),
                                                  QRegularExpression::CaseInsensitiveOption);
        const auto m = wineVerRx.match(logicalPath);
        if (m.hasMatch()) return m.captured(1);
        if (!hostEnv.systemWineVersion.trimmed().isEmpty()) return hostEnv.systemWineVersion.trimmed();
        return QStringLiteral("unknown");
    };

    auto tryCandidate = [&](const QString &logicalPath, const QString &source) -> bool {
        const QString cleanPath = QDir::cleanPath(logicalPath.trimmed());
        if (!cleanPath.startsWith(QLatin1Char('/'))) return false;
        const QString hostExec = mapToHostExec(cleanPath);
        if (hostExec.isEmpty()) return false;
        out.winePath = cleanPath;
        out.hostExecPath = hostExec;
        out.source = source;
        out.wineVersion = resolveNonEmptyVersion(hostExec, cleanPath);
        return true;
    };

    // Pre-scan ExeHarbor install-manifest.txt for Bundled-Wine version label (e.g. "wine-11.16") as fallback hint
    if (!entry.appRoot.isEmpty()) {
        const QString manifestLogical = entry.appRoot + QStringLiteral("/install-manifest.txt");
        const QString manifestHost = (!useInstalledAppRoot && !rootfsDir.isEmpty())
            ? (rootfsDir + manifestLogical)
            : manifestLogical;
        QFile mf(manifestHost);
        if (mf.open(QIODevice::ReadOnly | QIODevice::Text)) {
            while (!mf.atEnd()) {
                const QString line = QString::fromUtf8(mf.readLine()).trimmed();
                if (line.startsWith(QLatin1String("Bundled-Wine:"), Qt::CaseInsensitive)) {
                    const QString val = line.section(QLatin1Char(':'), 1).trimmed();
                    if (!val.isEmpty() && !val.startsWith(QLatin1Char('/'))) {
                        manifestVersionHint = val;
                    }
                    break;
                }
            }
        }
    }

    // 1. Inspect live running business / wineserver processes (/proc/<pid>/environ WINELOADER and /proc/<pid>/exe)
    for (qint64 pid : candidatePids) {
        if (pid <= 1) continue;
        QFile envFile(QStringLiteral("/proc/%1/environ").arg(pid));
        if (envFile.open(QIODevice::ReadOnly)) {
            const QByteArray rawEnv = envFile.readAll();
            for (const QByteArray &kv : rawEnv.split('\0')) {
                if (kv.startsWith("WINELOADER=")) {
                    const QString loader = QString::fromUtf8(kv.mid(11)).trimmed();
                    if (tryCandidate(loader, QStringLiteral("proc_exe"))) {
                        return out;
                    }
                }
            }
        }
        const QString exeLink = QFileInfo(QStringLiteral("/proc/%1/exe").arg(pid)).symLinkTarget();
        const QString exeBase = QFileInfo(exeLink).fileName().toLower();
        if (exeBase == QLatin1String("wine") || exeBase == QLatin1String("wine64")
            || exeBase == QLatin1String("wine-preloader") || exeBase == QLatin1String("wine64-preloader")
            || exeBase == QLatin1String("wineserver")) {
            QString logicalWine = exeLink;
            if (exeBase == QLatin1String("wineserver") || exeBase.endsWith(QLatin1String("-preloader"))) {
                const QString exeDir = QFileInfo(exeLink).absolutePath();
                const QStringList relCandidates = {
                    QDir::cleanPath(exeDir + QStringLiteral("/wine")),
                    QDir::cleanPath(exeDir + QStringLiteral("/../../../bin/wine")),
                    QDir::cleanPath(exeDir + QStringLiteral("/../../bin/wine")),
                    QDir::cleanPath(exeDir + QStringLiteral("/../bin/wine")),
                };
                for (const QString &cand : relCandidates) {
                    if (!mapToHostExec(cand).isEmpty()) {
                        logicalWine = cand;
                        break;
                    }
                }
            }
            if (tryCandidate(logicalWine, QStringLiteral("proc_exe"))) {
                return out;
            }
        }
    }

    // 2. Inspect ExeHarbor install-manifest.txt (absolute Wine-Bin/Bundled-Wine path) and <appRoot>/wine/bin/wine
    if (!entry.appRoot.isEmpty()) {
        const QString manifestLogical = entry.appRoot + QStringLiteral("/install-manifest.txt");
        const QString manifestHost = (!useInstalledAppRoot && !rootfsDir.isEmpty())
            ? (rootfsDir + manifestLogical)
            : manifestLogical;
        QFile mf(manifestHost);
        if (mf.open(QIODevice::ReadOnly | QIODevice::Text)) {
            while (!mf.atEnd()) {
                const QString line = QString::fromUtf8(mf.readLine()).trimmed();
                if (line.startsWith(QLatin1String("Bundled-Wine:"), Qt::CaseInsensitive)
                    || line.startsWith(QLatin1String("Wine-Bin:"), Qt::CaseInsensitive)) {
                    const QString val = line.section(QLatin1Char(':'), 1).trimmed();
                    if (val.startsWith(QLatin1Char('/')) && tryCandidate(val, QStringLiteral("bundled_manifest"))) {
                        return out;
                    }
                }
            }
        }

        for (const QString &rel : {QStringLiteral("/wine/bin/wine"),
                                   QStringLiteral("/wine/bin/wine64"),
                                   QStringLiteral("/wine/lib/wine/x86_64-unix/wine"),
                                   QStringLiteral("/runtime/wine/bin/wine")}) {
            if (tryCandidate(entry.appRoot + rel, QStringLiteral("bundled_manifest"))) {
                return out;
            }
        }
        if (!manifestVersionHint.isEmpty()) {
            const QString optCand = QStringLiteral("/opt/%1/bin/wine").arg(manifestVersionHint);
            if (tryCandidate(optCand, QStringLiteral("bundled_manifest"))) {
                return out;
            }
        }
    }

    // 3. Parse launcher script for WINE_BIN= / WINELOADER= / WINE= or exec '/.../wine'
    if (!entry.resolvedLauncher.isEmpty()) {
        const QString launcherHost = (!useInstalledAppRoot && !rootfsDir.isEmpty()
                                      && entry.resolvedLauncher.startsWith(QLatin1Char('/')))
            ? (rootfsDir + entry.resolvedLauncher)
            : entry.resolvedLauncher;
        QFile lf(launcherHost);
        if (lf.open(QIODevice::ReadOnly)) {
            const QString text = QString::fromUtf8(lf.read(65536));
            static const QRegularExpression rx(QStringLiteral(
                R"((?:^|\n)\s*(?:export\s+)?(?:WINE_BIN|WINELOADER|WINE_EXEC|WINE)\s*=\s*["']?([^"'\n#]+)["']?)"));
            QRegularExpressionMatchIterator it = rx.globalMatch(text);
            while (it.hasNext()) {
                QString val = it.next().captured(1).trimmed();
                if (!entry.appRoot.isEmpty()) {
                    val.replace(QStringLiteral("$APP_ROOT"), entry.appRoot);
                    val.replace(QStringLiteral("${APP_ROOT}"), entry.appRoot);
                }
                if (val.startsWith(QLatin1Char('/')) && tryCandidate(val, QStringLiteral("launcher_script"))) {
                    return out;
                }
            }
            static const QRegularExpression execRx(QStringLiteral(
                R"((?:^|\n)\s*exec\s+["']?(/[^"'\s]+/wine(?:64)?)["']?)"));
            QRegularExpressionMatchIterator eit = execRx.globalMatch(text);
            while (eit.hasNext()) {
                QString val = eit.next().captured(1).trimmed();
                if (!entry.appRoot.isEmpty()) {
                    val.replace(QStringLiteral("$APP_ROOT"), entry.appRoot);
                    val.replace(QStringLiteral("${APP_ROOT}"), entry.appRoot);
                }
                if (val.startsWith(QLatin1Char('/')) && tryCandidate(val, QStringLiteral("launcher_script"))) {
                    return out;
                }
            }
        }
    }

    // 4. Fallback to host system Wine (always absolute path and non-empty version!)
    out.winePath = hostEnv.systemWinePath;
    if (!out.winePath.startsWith(QLatin1Char('/'))) {
        const QString found = QStandardPaths::findExecutable(QStringLiteral("wine"));
        if (!found.isEmpty()) out.winePath = found;
    }
    out.hostExecPath = out.winePath;
    out.wineVersion = !hostEnv.systemWineVersion.trimmed().isEmpty()
        ? hostEnv.systemWineVersion.trimmed()
        : resolveNonEmptyVersion(out.hostExecPath, out.winePath);
    out.source = QStringLiteral("system_default");
    return out;
}

} // namespace wv
