#include "arch/arch_probe.h"

#include <QCryptographicHash>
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

} // namespace wv
