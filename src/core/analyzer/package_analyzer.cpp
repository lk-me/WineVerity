#include "analyzer/package_analyzer.h"

#include "analyzer/desktop_parser.h"
#include "analyzer/pe_inspector.h"
#include "analyzer/registry_inspector.h"
#include "arch/arch_probe.h"
#include "util/qt_compat.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>

namespace wv {

namespace {

bool isCancelled(const std::atomic<bool> *cancelFlag) {
    return cancelFlag && cancelFlag->load();
}

QString formatByteSize(quint64 bytes) {
    if (bytes >= 1024ULL * 1024 * 1024) {
        return QStringLiteral("%1 GB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
    }
    if (bytes >= 1024ULL * 1024) {
        return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
    }
    if (bytes >= 1024ULL) {
        return QStringLiteral("%1 KB").arg(static_cast<double>(bytes) / 1024.0, 0, 'f', 0);
    }
    return QStringLiteral("%1 B").arg(bytes);
}

bool hashFileStreaming(const QString &filePath,
                       QString *shaOut,
                       QString *errorOut,
                       const AnalyzeProgressCallback &progressCb,
                       int percentStart,
                       int percentSpan,
                       const std::atomic<bool> *cancelFlag) {
    if (shaOut) shaOut->clear();
    if (errorOut) errorOut->clear();
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to open input file for hashing: %1").arg(filePath);
        return false;
    }
    const quint64 totalBytes = static_cast<quint64>(std::max<qint64>(0, f.size()));
    QCryptographicHash hash(QCryptographicHash::Sha256);
    QByteArray chunk(4 * 1024 * 1024, Qt::Uninitialized);
    quint64 processed = 0;
    QElapsedTimer emitTimer;
    emitTimer.start();

    if (progressCb) {
        AnalyzeProgress p;
        p.percent = percentStart;
        p.stage = QStringLiteral("hashing");
        p.bytesProcessed = 0;
        p.bytesTotal = totalBytes;
        p.detail = totalBytes > 0
                       ? QStringLiteral("0 B / %1").arg(formatByteSize(totalBytes))
                       : QStringLiteral("0 B");
        progressCb(p);
    }

    while (!f.atEnd()) {
        if (isCancelled(cancelFlag)) {
            if (errorOut) *errorOut = QStringLiteral("Analysis cancelled by user");
            return false;
        }
        const qint64 n = f.read(chunk.data(), chunk.size());
        if (n < 0) {
            if (errorOut) *errorOut = QStringLiteral("Failed reading input file: %1").arg(f.errorString());
            return false;
        }
        if (n == 0) break;
        hash.addData(chunk.constData(), static_cast<int>(n));
        processed += static_cast<quint64>(n);

        if (progressCb && (emitTimer.elapsed() >= 90 || processed >= totalBytes)) {
            emitTimer.restart();
            AnalyzeProgress p;
            p.stage = QStringLiteral("hashing");
            p.bytesProcessed = processed;
            p.bytesTotal = totalBytes;
            p.percent = (totalBytes > 0)
                            ? std::min(percentStart + percentSpan,
                                       percentStart + static_cast<int>((processed * static_cast<quint64>(percentSpan)) / totalBytes))
                            : percentStart;
            p.detail = QStringLiteral("%1 / %2").arg(formatByteSize(processed), formatByteSize(totalBytes));
            progressCb(p);
        }
    }
    if (shaOut) *shaOut = QString::fromLatin1(hash.result().toHex());
    return true;
}

bool normalizeVirtualPath(const QString &raw, QString *out) {
    if (!out) return false;
    out->clear();
    if (!raw.startsWith('/')) return false;
    const QStringList parts = raw.split('/');
    QStringList stack;
    for (const QString &p : parts) {
        if (p.isEmpty() || p == QLatin1String(".")) continue;
        if (p == QLatin1String("..")) {
            if (stack.isEmpty()) {
                return false; // Path escape above virtual root
            }
            stack.removeLast();
        } else {
            stack.append(p);
        }
    }
    *out = QLatin1Char('/') + stack.join(QLatin1Char('/'));
    return true;
}

QString unquoteShellLiteral(QString s) {
    s = s.trimmed();
    if (s.size() >= 2 && s.startsWith('\'') && s.endsWith('\'')) {
        s = s.mid(1, s.size() - 2);
        s.replace(QStringLiteral("'\\''"), QStringLiteral("'"));
        return s;
    }
    if (s.size() >= 2 && s.startsWith('"') && s.endsWith('"')) {
        return s.mid(1, s.size() - 2);
    }
    return s;
}

QString slugifyEntryId(const QString &raw) {
    QString s = raw.toLower();
    s.replace(QRegularExpression(QStringLiteral("[^a-z0-9._-]+")), QStringLiteral("-"));
    s.remove(QRegularExpression(QStringLiteral("^-+|-+$")));
    return s.isEmpty() ? QStringLiteral("entry") : s;
}

bool isNoiseExeName(const QString &filename) {
    const QString low = filename.toLower();
    static const QStringList kNoise = {
        QStringLiteral("unins000.exe"),
        QStringLiteral("uninstall.exe"),
        QStringLiteral("uninst.exe"),
        QStringLiteral("setup.exe"),
        QStringLiteral("updater.exe"),
        QStringLiteral("update.exe"),
        QStringLiteral("crashreporter.exe"),
    };
    return kNoise.contains(low);
}

QString mapWindowsPathToDriveCRel(const QString &winPath) {
    QString p = winPath.trimmed();
    p.replace('\\', '/');
    if (p.startsWith(QLatin1String("c:/"), Qt::CaseInsensitive)) {
        return p.mid(3);
    }
    return {};
}

QJsonObject parseInstallManifest(const QString &path) {
    QJsonObject obj;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return obj;
    }
    QJsonArray apps;
    while (!f.atEnd()) {
        const QString line = QString::fromUtf8(f.readLine()).trimmed();
        const int colon = line.indexOf(':');
        if (colon <= 0) continue;
        const QString key = line.left(colon).trimmed();
        const QString val = line.mid(colon + 1).trimmed();
        if (key == QLatin1String("App")) {
            apps.append(val);
        } else {
            obj.insert(key, val);
        }
    }
    if (!apps.isEmpty()) {
        obj.insert(QStringLiteral("Apps"), apps);
    }
    return obj;
}

void parseDebControl(const QString &controlPath, AppManifest *manifest, quint64 *installedSizeKiBOut = nullptr) {
    if (installedSizeKiBOut) *installedSizeKiBOut = 0;
    if (!manifest) return;
    QFile f(controlPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) return;
    QString lastKey;
    while (!f.atEnd()) {
        const QString raw = QString::fromUtf8(f.readLine());
        if (raw.startsWith(' ') || raw.startsWith('\t')) {
            if (lastKey == QLatin1String("Description")) {
                manifest->debDescription += QLatin1Char('\n') + raw.trimmed();
            }
            continue;
        }
        const int sep = raw.indexOf(':');
        if (sep <= 0) continue;
        const QString key = raw.left(sep).trimmed();
        const QString val = raw.mid(sep + 1).trimmed();
        lastKey = key;
        if (key == QLatin1String("Package")) manifest->debPackage = val;
        else if (key == QLatin1String("Version")) manifest->debVersion = val;
        else if (key == QLatin1String("Architecture")) manifest->debArchitecture = val;
        else if (key == QLatin1String("Maintainer")) manifest->debMaintainer = val;
        else if (key == QLatin1String("Description")) manifest->debDescription = val;
        else if (key == QLatin1String("Installed-Size")) {
            bool ok = false;
            const quint64 kib = val.toULongLong(&ok);
            if (ok && installedSizeKiBOut) *installedSizeKiBOut = kib;
        } else if (key == QLatin1String("Depends")) {
            for (const QString &dep : val.split(',')) {
                const QString t = dep.trimmed();
                if (!t.isEmpty()) manifest->debDepends.append(t);
            }
        }
    }
}

void inspectWrapperScript(const QString &scriptStagePath,
                          const QString &stageRoot,
                          CandidateEntry *entry) {
    if (!entry) return;
    QFile f(scriptStagePath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
        entry->unresolvedFields.append(QStringLiteral("wrapper_unreadable"));
        return;
    }
    const QByteArray rawBytes = f.read(256 * 1024);
    if (!rawBytes.startsWith("#!")) {
        // Binary executable, not a shell wrapper
        entry->layoutType = QStringLiteral("native_binary");
        return;
    }

    const QString text = QString::fromUtf8(rawBytes);
    QHash<QString, QString> vars;
    static const QRegularExpression assignRx(
        QStringLiteral(R"(^(?:export\s+)?([A-Z][A-Z0-9_]*)=(.+)$)"));
    static const QRegularExpression execExeHarborRx(
        QStringLiteral(R"(^exec\s+('[^']+'|"[^"]+"|\S+)\s+('[^']+'|"[^"]+"|\S+))"));
    static const QRegularExpression winExeInLineRx(
        QStringLiteral(R"(([A-Za-z]:\\[^'"\r\n]+?\.exe))"),
        QRegularExpression::CaseInsensitiveOption);

    const QStringList lines = text.split('\n');
    for (QString line : lines) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith('#')) continue;

        const auto am = assignRx.match(line);
        if (am.hasMatch()) {
            const QString k = am.captured(1);
            const QString rawV = am.captured(2).trimmed();
            if (!vars.contains(k)) {
                vars.insert(k, rawV);
            }
        }

        if (line.startsWith(QLatin1String("exec "))) {
            const auto em = execExeHarborRx.match(line);
            if (em.hasMatch()) {
                entry->wineBinExpr = unquoteShellLiteral(em.captured(1));
                const QString arg2 = unquoteShellLiteral(em.captured(2));
                if (arg2.endsWith(QLatin1String(".exe"), Qt::CaseInsensitive)
                    || arg2.contains(QLatin1String(":\\"))) {
                    entry->winEntryPath = arg2;
                }
            }
            if (entry->winEntryPath.isEmpty()) {
                const auto wm = winExeInLineRx.match(line);
                if (wm.hasMatch()) {
                    entry->winEntryPath = wm.captured(1);
                }
            }
        }
    }

    // Detect ExeHarbor self-contained layout
    if (vars.contains(QStringLiteral("TEMPLATE")) && vars.contains(QStringLiteral("APP_ROOT"))) {
        entry->layoutType = QStringLiteral("exeharbor");
        entry->packageName = unquoteShellLiteral(vars.value(QStringLiteral("PKG")));
        entry->containerKey = unquoteShellLiteral(vars.value(QStringLiteral("CKEY")));
        entry->appRoot = unquoteShellLiteral(vars.value(QStringLiteral("APP_ROOT")));
        entry->templatePath = unquoteShellLiteral(vars.value(QStringLiteral("TEMPLATE")));
        entry->workRel = unquoteShellLiteral(vars.value(QStringLiteral("WORK_REL")));
        entry->origUser = unquoteShellLiteral(vars.value(QStringLiteral("ORIG_USER")));
        entry->userDataExpr = vars.value(QStringLiteral("USER_DATA"));

        if (entry->userDataExpr.contains(QLatin1String("HOME"))
            || entry->userDataExpr.contains(QLatin1String("XDG_DATA_HOME"))) {
            entry->releaseMode = QStringLiteral("home_xdg");
        } else if (entry->appRoot.startsWith(QLatin1String("/opt/exeharbor-apps/"))) {
            entry->releaseMode = QStringLiteral("default_abs");
        } else if (entry->appRoot.startsWith('/')) {
            entry->releaseMode = QStringLiteral("custom_abs");
        } else {
            entry->releaseMode = QStringLiteral("unknown");
        }

        // Check for bundled wine inside stageRoot
        if (!entry->appRoot.isEmpty() && !stageRoot.isEmpty()) {
            const QString stageWine = stageRoot + entry->appRoot + QStringLiteral("/wine/bin/wine");
            if (QFileInfo(stageWine).isFile()) {
                entry->bundledWine = true;
            }
        }
    } else if (vars.contains(QStringLiteral("BOTTLENAME")) || text.contains(QLatin1String("files.7z"))) {
        entry->layoutType = QStringLiteral("deepin_spark");
        entry->packageName = unquoteShellLiteral(vars.value(QStringLiteral("BOTTLENAME")));
        if (entry->appRoot.isEmpty()) {
            entry->appRoot = unquoteShellLiteral(vars.value(QStringLiteral("APPDIR")));
        }
        entry->userDataExpr = vars.value(QStringLiteral("WINEPREFIX"));
        if (entry->wineBinExpr.isEmpty()) {
            entry->wineBinExpr = unquoteShellLiteral(vars.value(QStringLiteral("WINE_CMD")));
        }
        if (entry->winEntryPath.isEmpty() && vars.contains(QStringLiteral("EXEC_PATH"))) {
            entry->winEntryPath = unquoteShellLiteral(vars.value(QStringLiteral("EXEC_PATH")));
        }
        // Inspect optional Deepin/Spark info.json in parent of files/
        if (!stageRoot.isEmpty() && !entry->resolvedLauncher.isEmpty()) {
            QDir d = QFileInfo(stageRoot + entry->resolvedLauncher).dir();
            for (int up = 0; up < 2; ++up) {
                const QString infoPath = d.filePath(QStringLiteral("info.json"));
                if (QFileInfo(infoPath).isFile()) {
                    QFile inf(infoPath);
                    if (inf.open(QIODevice::ReadOnly)) {
                        const QJsonObject obj = QJsonDocument::fromJson(inf.readAll()).object();
                        if (entry->packageName.isEmpty()) entry->packageName = obj.value(QLatin1String("appid")).toString();
                        if (entry->displayName.isEmpty()) entry->displayName = obj.value(QLatin1String("name")).toString();
                        entry->appRoot = QLatin1Char('/') + QDir(stageRoot).relativeFilePath(d.absolutePath());
                    }
                    break;
                }
                if (!d.cdUp()) break;
            }
        }
    } else {
        entry->layoutType = QStringLiteral("custom_script");
        entry->userDataExpr = vars.value(QStringLiteral("WINEPREFIX"));
        if (entry->wineBinExpr.isEmpty() && vars.contains(QStringLiteral("WINELOADER"))) {
            entry->wineBinExpr = unquoteShellLiteral(vars.value(QStringLiteral("WINELOADER")));
        }
        if (entry->winEntryPath.isEmpty()) {
            entry->unresolvedFields.append(QStringLiteral("target_exe_unresolved_in_script"));
        }
    }

    // Locate target EXE inside template/drive_c when available in stageRoot
    if (!stageRoot.isEmpty() && !entry->templatePath.isEmpty()) {
        const QString stageTpl = stageRoot + entry->templatePath;
        const QString relUnderDriveC = mapWindowsPathToDriveCRel(entry->winEntryPath);
        if (!relUnderDriveC.isEmpty()) {
            entry->targetExeRel = QStringLiteral("drive_c/") + relUnderDriveC;
            const QString stageExe = stageTpl + QLatin1Char('/') + entry->targetExeRel;
            if (QFileInfo(stageExe).isFile()) {
                entry->targetExeInStage = stageExe;
                entry->pe = PeInspector::inspect(stageExe);
            } else {
                entry->unresolvedFields.append(QStringLiteral("target_exe_missing_in_template"));
            }
        }
        if (QFileInfo(stageTpl).isDir()) {
            entry->registry = RegistryInspector::extractUninstallInfo(
                stageTpl, entry->winEntryPath, entry->workRel, entry->displayName);
        }
    }
}

bool extractDebControl(const QString &debPath,
                       const QString &controlDir,
                       QString *errorOut,
                       const std::atomic<bool> *cancelFlag) {
    if (errorOut) errorOut->clear();
    QProcess proc;
    proc.start(QStringLiteral("dpkg-deb"), {QStringLiteral("-e"), debPath, controlDir});
    if (!proc.waitForStarted(5000)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to start dpkg-deb");
        return false;
    }
    QElapsedTimer timer;
    timer.start();
    while (!proc.waitForFinished(80)) {
        if (isCancelled(cancelFlag)) {
            proc.kill();
            proc.waitForFinished(2000);
            if (errorOut) *errorOut = QStringLiteral("Analysis cancelled by user");
            return false;
        }
        if (timer.elapsed() > 60000) {
            proc.kill();
            proc.waitForFinished(2000);
            if (errorOut) *errorOut = QStringLiteral("dpkg-deb -e timed out extracting control metadata");
            return false;
        }
    }
    if (proc.exitStatus() != QProcess::NormalExit || proc.exitCode() != 0) {
        if (errorOut) {
            *errorOut = QStringLiteral("dpkg-deb -e failed (exit=%1): %2")
                            .arg(proc.exitCode())
                            .arg(QString::fromUtf8(proc.readAllStandardError()).trimmed());
        }
        return false;
    }
    return true;
}

bool isAllZeroBlock(const char *blk, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        if (blk[i] != '\0') return false;
    }
    return true;
}

QString parseTarFixedString(const char *field, size_t len) {
    size_t actual = 0;
    while (actual < len && field[actual] != '\0') ++actual;
    return QString::fromUtf8(field, static_cast<int>(actual));
}

bool parseTarUnsignedField(const char *field, size_t len, quint64 *out) {
    if (!out) return false;
    *out = 0;
    if (!field || len == 0) return false;

    const auto first = static_cast<unsigned char>(field[0]);
    if ((first & 0x80u) != 0u) {
        // GNU base-256 extension (reject negative sizes)
        if ((first & 0x40u) != 0u) return false;
        quint64 val = static_cast<quint64>(first & 0x3fu);
        for (size_t i = 1; i < len; ++i) {
            if (val > (std::numeric_limits<quint64>::max() >> 8)) return false;
            val = (val << 8) | static_cast<unsigned char>(field[i]);
        }
        *out = val;
        return true;
    }

    size_t i = 0;
    while (i < len && (field[i] == ' ' || field[i] == '\0')) ++i;
    quint64 val = 0;
    while (i < len && field[i] != '\0' && field[i] != ' ') {
        if (field[i] < '0' || field[i] > '7') return false;
        if (val > (std::numeric_limits<quint64>::max() >> 3)) return false;
        val = (val << 3) | static_cast<quint64>(field[i] - '0');
        ++i;
    }
    *out = val;
    return true;
}

void parsePaxExtendedHeader(const QByteArray &blob,
                            QString *pathOut,
                            QString *linkPathOut,
                            bool *hasSizeOut,
                            quint64 *sizeOut,
                            bool *hasWineReparseXattrOut = nullptr) {
    const char *ptr = blob.constData();
    const char *end = ptr + blob.size();
    while (ptr < end) {
        // Format: "<decimal_len> <key>=<value>\n"
        const char *numStart = ptr;
        quint64 recLen = 0;
        while (ptr < end && *ptr >= '0' && *ptr <= '9') {
            const quint64 d = static_cast<quint64>(*ptr - '0');
            if (recLen > (std::numeric_limits<quint64>::max() - d) / 10u) return;
            recLen = recLen * 10u + d;
            ++ptr;
        }
        if (ptr == numStart || ptr >= end || *ptr != ' ') return;
        const quint64 avail = static_cast<quint64>(end - numStart);
        if (recLen < 3u || recLen > avail) return;

        const char *recEnd = numStart + recLen;
        const char *kvStart = ptr + 1;
        if (kvStart >= recEnd) return;
        const char *kvEnd = recEnd;
        if (kvEnd > kvStart && *(kvEnd - 1) == '\n') --kvEnd;

        const char *eq = static_cast<const char *>(std::memchr(kvStart, '=', static_cast<size_t>(kvEnd - kvStart)));
        if (eq && eq > kvStart) {
            const QByteArray key(kvStart, static_cast<int>(eq - kvStart));
            const QByteArray val(eq + 1, static_cast<int>(kvEnd - (eq + 1)));
            if (key == "path" && pathOut) {
                *pathOut = QString::fromUtf8(val);
            } else if (key == "linkpath" && linkPathOut) {
                *linkPathOut = QString::fromUtf8(val);
            } else if (key == "size" && hasSizeOut && sizeOut) {
                bool ok = false;
                const quint64 sz = QString::fromLatin1(val).toULongLong(&ok);
                if (ok) {
                    *hasSizeOut = true;
                    *sizeOut = sz;
                }
            } else if (hasWineReparseXattrOut
                       && key.contains("WINEREPARSE")) {
                *hasWineReparseXattrOut = true;
            }
        }
        ptr = recEnd;
    }
}

// Safely creates parent directories under stageRoot without ever traversing a symlink outside stageRoot.
bool safeEnsureParentDirs(const QString &stageRoot, const QString &virtPath) {
    const int lastSlash = virtPath.lastIndexOf('/');
    if (lastSlash <= 0) return true;
    const QString parentVirt = virtPath.left(lastSlash);
    const QStringList parts = parentVirt.split('/', wv::kSkipEmptyParts);
    QString cur = stageRoot;
    for (const QString &seg : parts) {
        cur += QLatin1Char('/') + seg;
        const QByteArray native = QFile::encodeName(cur);
        struct stat st{};
        if (::lstat(native.constData(), &st) == 0) {
            if (!S_ISDIR(st.st_mode)) {
                return false; // Refuse to follow symlink or overwrite non-dir parent
            }
        } else {
            if (::mkdir(native.constData(), 0755) != 0) {
                return false;
            }
        }
    }
    return true;
}

enum class ExtractDecision {
    Skip,
    ExtractFull,
    CreateMarkerOnly,
};

ExtractDecision decideAnalysisExtraction(const QString &virtPath,
                                         quint64 fileSize,
                                         quint64 mode,
                                         quint64 totalExtractedBytes) {
    constexpr quint64 kMaxTotalExtractedBytes = 512ULL * 1024 * 1024;
    constexpr quint64 kMaxExeBytes = 128ULL * 1024 * 1024;
    constexpr quint64 kMaxRegBytes = 64ULL * 1024 * 1024;
    constexpr quint64 kMaxMetaBytes = 2ULL * 1024 * 1024;

    const QString low = virtPath.toLower();
    const int slash = low.lastIndexOf('/');
    const QString base = (slash >= 0) ? low.mid(slash + 1) : low;
    const bool inDriveC = low.contains(QLatin1String("/drive_c/"));

    if (low.endsWith(QLatin1String("/wine/bin/wine"))) {
        if (fileSize <= kMaxMetaBytes && totalExtractedBytes + fileSize <= kMaxTotalExtractedBytes) {
            return ExtractDecision::ExtractFull;
        }
        return ExtractDecision::CreateMarkerOnly;
    }

    if (!inDriveC) {
        if (low.endsWith(QLatin1String(".desktop"))
            || low.endsWith(QLatin1String(".sh"))
            || base == QLatin1String("install-manifest.txt")
            || base == QLatin1String("info.json")) {
            return (fileSize <= kMaxMetaBytes && totalExtractedBytes + fileSize <= kMaxTotalExtractedBytes)
                       ? ExtractDecision::ExtractFull
                       : ExtractDecision::Skip;
        }
        if (base == QLatin1String("system.reg") || base == QLatin1String("user.reg")) {
            return (fileSize <= kMaxRegBytes && totalExtractedBytes + fileSize <= kMaxTotalExtractedBytes)
                       ? ExtractDecision::ExtractFull
                       : ExtractDecision::Skip;
        }
        // Launcher scripts & small executables outside drive_c (e.g. /usr/bin/*, /opt/exeharbor-apps/*/bin/*)
        const bool isLauncherDir = low.startsWith(QLatin1String("/usr/bin/"))
                                   || low.startsWith(QLatin1String("/usr/local/bin/"))
                                   || low.startsWith(QLatin1String("/bin/"))
                                   || low.contains(QLatin1String("/bin/"))
                                   || low.startsWith(QLatin1String("/opt/apps/"));
        const bool isSmallExec = ((mode & 0111u) != 0u) && fileSize <= kMaxMetaBytes;
        if ((isLauncherDir || isSmallExec)
            && !low.endsWith(QLatin1String(".so"))
            && !low.contains(QLatin1String(".so."))
            && !low.endsWith(QLatin1String(".dll"))
            && fileSize <= kMaxMetaBytes
            && totalExtractedBytes + fileSize <= kMaxTotalExtractedBytes) {
            return ExtractDecision::ExtractFull;
        }
    }

    // Target PE executables (e.g. WINWORD.EXE, EXCEL.EXE, app.exe) for PeInspector & fallback scan
    if (low.endsWith(QLatin1String(".exe")) && !isNoiseExeName(base)) {
        if (fileSize <= kMaxExeBytes && totalExtractedBytes + fileSize <= kMaxTotalExtractedBytes) {
            return ExtractDecision::ExtractFull;
        }
    }

    return ExtractDecision::Skip;
}

class TarPipeReader {
public:
    TarPipeReader(QProcess &proc, const std::atomic<bool> *cancelFlag)
        : m_proc(proc), m_cancelFlag(cancelFlag) {}

    bool readExact(char *dst, size_t n, bool *eofCleanOut = nullptr) {
        if (eofCleanOut) *eofCleanOut = false;
        size_t got = 0;
        while (got < n) {
            if (!refillIfEmpty(got == 0 ? eofCleanOut : nullptr)) {
                return false;
            }
            const size_t avail = static_cast<size_t>(m_buf.size() - m_pos);
            const size_t take = std::min(n - got, avail);
            if (dst) {
                std::memcpy(dst + got, m_buf.constData() + m_pos, take);
            }
            m_pos += static_cast<int>(take);
            got += take;
            m_totalRead += take;
        }
        return true;
    }

    bool skipExact(quint64 n) {
        quint64 left = n;
        while (left > 0) {
            if (!refillIfEmpty(nullptr)) {
                return false;
            }
            const quint64 avail = static_cast<quint64>(m_buf.size() - m_pos);
            const quint64 take = std::min(left, avail);
            m_pos += static_cast<int>(take);
            left -= take;
            m_totalRead += take;
        }
        return true;
    }

    bool copyExactToFile(QFile &outFile, quint64 n) {
        quint64 left = n;
        while (left > 0) {
            if (!refillIfEmpty(nullptr)) {
                return false;
            }
            const quint64 avail = static_cast<quint64>(m_buf.size() - m_pos);
            const quint64 take = std::min(left, avail);
            const qint64 written = outFile.write(m_buf.constData() + m_pos, static_cast<qint64>(take));
            if (written != static_cast<qint64>(take)) {
                m_error = QStringLiteral("Failed writing staged file %1: %2")
                              .arg(outFile.fileName(), outFile.errorString());
                return false;
            }
            m_pos += static_cast<int>(take);
            left -= take;
            m_totalRead += take;
        }
        return true;
    }

    quint64 totalBytesRead() const { return m_totalRead; }
    bool wasCancelled() const { return m_cancelled; }
    QString error() const { return m_error; }

private:
    bool refillIfEmpty(bool *eofCleanOut) {
        if (m_pos < m_buf.size()) return true;
        m_buf.clear();
        m_pos = 0;

        QElapsedTimer stallTimer;
        stallTimer.start();
        while (true) {
            if (isCancelled(m_cancelFlag)) {
                m_cancelled = true;
                m_error = QStringLiteral("Analysis cancelled by user");
                return false;
            }
            const QByteArray chunk = m_proc.read(256 * 1024);
            if (!chunk.isEmpty()) {
                m_buf = chunk;
                m_pos = 0;
                return true;
            }
            if (m_proc.state() == QProcess::NotRunning) {
                const QByteArray tail = m_proc.readAllStandardOutput();
                if (!tail.isEmpty()) {
                    m_buf = tail;
                    m_pos = 0;
                    return true;
                }
                if (eofCleanOut) *eofCleanOut = true;
                return false;
            }
            if (!m_proc.waitForReadyRead(80) && stallTimer.elapsed() > 120000) {
                m_error = QStringLiteral("dpkg-deb --fsys-tarfile stalled with no output for 120s");
                return false;
            }
        }
    }

    QProcess &m_proc;
    const std::atomic<bool> *m_cancelFlag = nullptr;
    QByteArray m_buf;
    int m_pos = 0;
    quint64 m_totalRead = 0;
    bool m_cancelled = false;
    QString m_error;
};

bool extractDebMetadataStreaming(const QString &debPath,
                                 const QString &stageRoot,
                                 quint64 expectedUncompressedBytes,
                                 QStringList *brokenReparseFilesOut,
                                 QString *errorOut,
                                 const AnalyzeProgressCallback &progressCb,
                                 const std::atomic<bool> *cancelFlag) {
    if (brokenReparseFilesOut) brokenReparseFilesOut->clear();
    if (errorOut) errorOut->clear();
    QProcess proc;
    proc.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--fsys-tarfile"), debPath});
    if (!proc.waitForStarted(5000)) {
        if (errorOut) *errorOut = QStringLiteral("Failed to start dpkg-deb --fsys-tarfile");
        return false;
    }

    TarPipeReader reader(proc, cancelFlag);
    char hdr[512];
    QString nextLongName;
    QString nextLongLink;
    QString paxPath;
    QString paxLinkPath;
    bool paxHasSize = false;
    quint64 paxSize = 0;
    bool paxHasWineReparse = false;
    QString globalPaxPath;
    QString globalPaxLinkPath;

    quint64 totalExtractedBytes = 0;
    int filesScanned = 0;
    QElapsedTimer emitTimer;
    emitTimer.start();

    auto emitScanProgress = [&](bool force) {
        if (!progressCb) return;
        if (!force && emitTimer.elapsed() < 110) return;
        emitTimer.restart();
        AnalyzeProgress p;
        p.stage = QStringLiteral("scanning");
        p.bytesProcessed = reader.totalBytesRead();
        p.bytesTotal = expectedUncompressedBytes;
        p.filesScanned = filesScanned;
        if (expectedUncompressedBytes > 0) {
            const quint64 clamped = std::min(p.bytesProcessed, expectedUncompressedBytes);
            p.percent = 24 + static_cast<int>((clamped * 70u) / expectedUncompressedBytes);
            p.detail = QStringLiteral("%1 / %2 · %3 files")
                           .arg(formatByteSize(p.bytesProcessed),
                                formatByteSize(expectedUncompressedBytes))
                           .arg(filesScanned);
        } else {
            p.percent = -1;
            p.detail = QStringLiteral("%1 · %2 files")
                           .arg(formatByteSize(p.bytesProcessed))
                           .arg(filesScanned);
        }
        progressCb(p);
    };
    emitScanProgress(true);

    bool sawAnyHeader = false;
    bool aborted = false;
    while (true) {
        bool eofClean = false;
        if (!reader.readExact(hdr, sizeof(hdr), &eofClean)) {
            if (eofClean && sawAnyHeader) {
                break;
            }
            aborted = true;
            break;
        }
        if (isAllZeroBlock(hdr, sizeof(hdr))) {
            // Standard tar end-of-archive marker; drain remaining padding quietly if small or finish
            break;
        }
        sawAnyHeader = true;

        quint64 fileSize = 0;
        quint64 mode = 0644;
        if (!parseTarUnsignedField(hdr + 124, 12, &fileSize)) {
            if (errorOut) *errorOut = QStringLiteral("Malformed tar size header in .deb payload");
            aborted = true;
            break;
        }
        (void)parseTarUnsignedField(hdr + 100, 8, &mode);
        const char typeflag = hdr[156];

        QString entryName = parseTarFixedString(hdr + 0, 100);
        if (std::memcmp(hdr + 257, "ustar", 5) == 0) {
            const QString prefix = parseTarFixedString(hdr + 345, 155);
            if (!prefix.isEmpty()) {
                entryName = prefix + QLatin1Char('/') + entryName;
            }
        }
        QString linkName = parseTarFixedString(hdr + 157, 100);

        constexpr quint64 kMaxTarEntryBytes = 32ULL * 1024 * 1024 * 1024;
        if (fileSize > kMaxTarEntryBytes) {
            if (errorOut) *errorOut = QStringLiteral("Tar entry size exceeds safety limit");
            aborted = true;
            break;
        }
        const quint64 rem = fileSize % 512u;
        const quint64 pad = (rem == 0u) ? 0u : (512u - rem);

        // GNU long name / long link / PAX extended metadata headers
        if (typeflag == 'L' || typeflag == 'K' || typeflag == 'x' || typeflag == 'g') {
            constexpr quint64 kMaxMetaHeaderBytes = 256u * 1024u;
            if (fileSize > kMaxMetaHeaderBytes) {
                if (!reader.skipExact(fileSize) || !reader.skipExact(pad)) {
                    aborted = true;
                    break;
                }
                continue;
            }
            QByteArray meta(static_cast<int>(fileSize), Qt::Uninitialized);
            if (fileSize > 0 && !reader.readExact(meta.data(), static_cast<size_t>(fileSize))) {
                aborted = true;
                break;
            }
            if (pad > 0 && !reader.skipExact(pad)) {
                aborted = true;
                break;
            }
            while (!meta.isEmpty() && meta.endsWith('\0')) meta.chop(1);
            if (typeflag == 'L') {
                nextLongName = QString::fromUtf8(meta);
            } else if (typeflag == 'K') {
                nextLongLink = QString::fromUtf8(meta);
            } else if (typeflag == 'x') {
                parsePaxExtendedHeader(meta, &paxPath, &paxLinkPath, &paxHasSize, &paxSize, &paxHasWineReparse);
            } else if (typeflag == 'g') {
                parsePaxExtendedHeader(meta, &globalPaxPath, &globalPaxLinkPath, nullptr, nullptr, nullptr);
            }
            continue;
        }

        if (!nextLongName.isEmpty()) entryName = nextLongName;
        if (!nextLongLink.isEmpty()) linkName = nextLongLink;
        if (!globalPaxPath.isEmpty()) entryName = globalPaxPath;
        if (!globalPaxLinkPath.isEmpty()) linkName = globalPaxLinkPath;
        if (!paxPath.isEmpty()) entryName = paxPath;
        if (!paxLinkPath.isEmpty()) linkName = paxLinkPath;
        if (paxHasSize) {
            fileSize = paxSize;
        }
        const bool entryHasWineReparse = paxHasWineReparse;
        nextLongName.clear();
        nextLongLink.clear();
        paxPath.clear();
        paxLinkPath.clear();
        paxHasSize = false;
        paxSize = 0;
        paxHasWineReparse = false;

        if (fileSize > kMaxTarEntryBytes) {
            if (errorOut) *errorOut = QStringLiteral("PAX tar entry size exceeds safety limit");
            aborted = true;
            break;
        }
        const quint64 actualRem = fileSize % 512u;
        const quint64 actualPad = (actualRem == 0u) ? 0u : (512u - actualRem);

        ++filesScanned;

        QString stripped = entryName;
        while (stripped.startsWith(QLatin1String("./"))) stripped = stripped.mid(2);
        while (stripped.startsWith('/')) stripped = stripped.mid(1);
        while (stripped.endsWith('/')) stripped.chop(1);

        QString virtPath;
        const bool validPath = !stripped.isEmpty()
                               && normalizeVirtualPath(QLatin1Char('/') + stripped, &virtPath)
                               && virtPath != QLatin1String("/");

        if (validPath && typeflag == '2') {
            // Materialize ALL symlinks (0 disk bytes) so resolvePackagePath symlink/loop/escape checks match dpkg-deb -x
            if (safeEnsureParentDirs(stageRoot, virtPath)) {
                const QString stagePath = stageRoot + virtPath;
                const QByteArray nativeDst = QFile::encodeName(stagePath);
                const QByteArray nativeTarget = QFile::encodeName(linkName);
                ::unlink(nativeDst.constData());
                (void)::symlink(nativeTarget.constData(), nativeDst.constData());
            }
            if ((fileSize > 0 && !reader.skipExact(fileSize)) || (actualPad > 0 && !reader.skipExact(actualPad))) {
                aborted = true;
                break;
            }
        } else if (validPath && typeflag == '1') {
            // Hardlink: create if target was materialized
            QString strippedTarget = linkName;
            while (strippedTarget.startsWith(QLatin1String("./"))) strippedTarget = strippedTarget.mid(2);
            while (strippedTarget.startsWith('/')) strippedTarget = strippedTarget.mid(1);
            QString targetVirt;
            if (!strippedTarget.isEmpty()
                && normalizeVirtualPath(QLatin1Char('/') + strippedTarget, &targetVirt)) {
                const QString targetStage = stageRoot + targetVirt;
                if (QFileInfo::exists(targetStage) && safeEnsureParentDirs(stageRoot, virtPath)) {
                    const QString stagePath = stageRoot + virtPath;
                    const QByteArray nativeDst = QFile::encodeName(stagePath);
                    ::unlink(nativeDst.constData());
                    (void)::link(QFile::encodeName(targetStage).constData(), nativeDst.constData());
                }
            }
            if ((fileSize > 0 && !reader.skipExact(fileSize)) || (actualPad > 0 && !reader.skipExact(actualPad))) {
                aborted = true;
                break;
            }
        } else if (validPath && (typeflag == '0' || typeflag == '\0')) {
            // Detect broken Wine 10/11 NTFS reparse-point placeholders stripped of user.WINEREPARSE xattr by dpkg-deb
            if (brokenReparseFilesOut
                && fileSize == 0
                && !entryHasWineReparse
                && virtPath.endsWith(QLatin1Char('?'))
                && virtPath.toLower().contains(QLatin1String("/drive_c/"))
                && brokenReparseFilesOut->size() < 12) {
                brokenReparseFilesOut->append(virtPath);
            }
            const ExtractDecision dec = decideAnalysisExtraction(virtPath, fileSize, mode, totalExtractedBytes);
            if (dec == ExtractDecision::ExtractFull && safeEnsureParentDirs(stageRoot, virtPath)) {
                const QString stagePath = stageRoot + virtPath;
                const QByteArray nativeDst = QFile::encodeName(stagePath);
                ::unlink(nativeDst.constData());
                QFile outF(stagePath);
                if (outF.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    if (fileSize > 0 && !reader.copyExactToFile(outF, fileSize)) {
                        outF.close();
                        aborted = true;
                        break;
                    }
                    outF.close();
                    totalExtractedBytes += fileSize;
                } else {
                    if (fileSize > 0 && !reader.skipExact(fileSize)) {
                        aborted = true;
                        break;
                    }
                }
                if (actualPad > 0 && !reader.skipExact(actualPad)) {
                    aborted = true;
                    break;
                }
            } else if (dec == ExtractDecision::CreateMarkerOnly && safeEnsureParentDirs(stageRoot, virtPath)) {
                const QString stagePath = stageRoot + virtPath;
                ::unlink(QFile::encodeName(stagePath).constData());
                QFile marker(stagePath);
                if (marker.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    marker.close();
                }
                if ((fileSize > 0 && !reader.skipExact(fileSize)) || (actualPad > 0 && !reader.skipExact(actualPad))) {
                    aborted = true;
                    break;
                }
            } else {
                if ((fileSize > 0 && !reader.skipExact(fileSize)) || (actualPad > 0 && !reader.skipExact(actualPad))) {
                    aborted = true;
                    break;
                }
            }
        } else {
            // Directories, FIFOs, devices, or invalid paths: skip payload cleanly
            if ((fileSize > 0 && !reader.skipExact(fileSize)) || (actualPad > 0 && !reader.skipExact(actualPad))) {
                aborted = true;
                break;
            }
        }

        emitScanProgress(false);
    }

    if (aborted) {
        proc.kill();
        proc.waitForFinished(2000);
        if (errorOut && errorOut->isEmpty()) {
            if (!reader.error().isEmpty()) {
                *errorOut = reader.error();
            } else {
                const QString stderrText = QString::fromUtf8(proc.readAllStandardError()).trimmed();
                *errorOut = stderrText.isEmpty()
                                ? QStringLiteral("Failed reading .deb tar payload")
                                : QStringLiteral("dpkg-deb --fsys-tarfile failed: %1").arg(stderrText);
            }
        }
        return false;
    }

    // Drain any trailing zero-blocks so dpkg-deb exits cleanly without SIGPIPE
    QElapsedTimer finishTimer;
    finishTimer.start();
    while (proc.state() != QProcess::NotRunning) {
        if (isCancelled(cancelFlag)) {
            proc.kill();
            proc.waitForFinished(2000);
            if (errorOut) *errorOut = QStringLiteral("Analysis cancelled by user");
            return false;
        }
        (void)proc.readAllStandardOutput();
        if (proc.waitForFinished(50)) break;
        if (finishTimer.elapsed() > 5000) {
            proc.terminate();
            proc.waitForFinished(1000);
            break;
        }
    }
    if (proc.exitStatus() == QProcess::NormalExit && proc.exitCode() != 0 && !sawAnyHeader) {
        if (errorOut) {
            *errorOut = QStringLiteral("dpkg-deb --fsys-tarfile failed (exit=%1): %2")
                            .arg(proc.exitCode())
                            .arg(QString::fromUtf8(proc.readAllStandardError()).trimmed());
        }
        return false;
    }

    emitScanProgress(true);
    return true;
}

} // namespace

bool PackageAnalyzer::resolvePackagePath(const QString &stageRoot,
                                         const QString &installedPath,
                                         QString *resolvedInstalledOut,
                                         QString *resolvedStageOut,
                                         QList<SymlinkHop> *hopsOut,
                                         QString *reasonCodeOut,
                                         QString *errorOut) {
    if (resolvedInstalledOut) resolvedInstalledOut->clear();
    if (resolvedStageOut) resolvedStageOut->clear();
    if (hopsOut) hopsOut->clear();
    if (reasonCodeOut) reasonCodeOut->clear();
    if (errorOut) errorOut->clear();

    QString curVirtual;
    if (!normalizeVirtualPath(installedPath, &curVirtual)) {
        if (reasonCodeOut) *reasonCodeOut = QStringLiteral("INVALID_ENTRY_PATH_ESCAPE");
        if (errorOut) *errorOut = QStringLiteral("Entry path must be an absolute in-package path without root escape: %1").arg(installedPath);
        return false;
    }

    QSet<QString> visited;
    constexpr int kMaxHops = 20;

    for (int hop = 0; hop < kMaxHops; ++hop) {
        if (visited.contains(curVirtual)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("INVALID_ENTRY_SYMLINK_LOOP");
            if (errorOut) *errorOut = QStringLiteral("Symlink loop detected in package at: %1").arg(curVirtual);
            return false;
        }
        visited.insert(curVirtual);

        const QString stagePath = stageRoot + curVirtual;
        const QByteArray native = QFile::encodeName(stagePath);
        struct stat st{};
        if (::lstat(native.constData(), &st) != 0) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("INVALID_ENTRY_BROKEN_LINK");
            if (errorOut) *errorOut = QStringLiteral("Target missing inside package root (host fallback forbidden): %1").arg(curVirtual);
            return false;
        }

        if (!S_ISLNK(st.st_mode)) {
            if (resolvedInstalledOut) *resolvedInstalledOut = curVirtual;
            if (resolvedStageOut) *resolvedStageOut = stagePath;
            return true;
        }

        char buf[4096];
        const ssize_t len = ::readlink(native.constData(), buf, sizeof(buf) - 1);
        if (len <= 0) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("INVALID_ENTRY_BROKEN_LINK");
            if (errorOut) *errorOut = QStringLiteral("Failed to read symlink target at: %1").arg(curVirtual);
            return false;
        }
        buf[len] = '\0';
        const QString rawTarget = QFile::decodeName(QByteArray(buf, static_cast<int>(len)));

        QString nextCandidate;
        if (rawTarget.startsWith('/')) {
            nextCandidate = rawTarget;
        } else {
            const int lastSlash = curVirtual.lastIndexOf('/');
            const QString parentDir = (lastSlash > 0) ? curVirtual.left(lastSlash) : QStringLiteral("");
            nextCandidate = parentDir + QLatin1Char('/') + rawTarget;
        }

        QString nextVirtual;
        if (!normalizeVirtualPath(nextCandidate, &nextVirtual)) {
            if (reasonCodeOut) *reasonCodeOut = QStringLiteral("INVALID_ENTRY_PATH_ESCAPE");
            if (errorOut) *errorOut = QStringLiteral("Symlink escapes package root: %1 -> %2").arg(curVirtual, rawTarget);
            return false;
        }

        if (hopsOut) {
            hopsOut->append(SymlinkHop{curVirtual, rawTarget, nextVirtual});
        }
        curVirtual = nextVirtual;
    }

    if (reasonCodeOut) *reasonCodeOut = QStringLiteral("INVALID_ENTRY_SYMLINK_LOOP");
    if (errorOut) *errorOut = QStringLiteral("Symlink depth exceeded limit (%1) starting from: %2").arg(kMaxHops).arg(installedPath);
    return false;
}

bool PackageAnalyzer::analyze(const QString &inputPath, AppManifest *manifestOut, QString *errorOut) {
    return analyze(inputPath, manifestOut, errorOut, AnalyzeProgressCallback{}, nullptr);
}

bool PackageAnalyzer::analyze(const QString &inputPath,
                              AppManifest *manifestOut,
                              QString *errorOut,
                              const AnalyzeProgressCallback &progressCb,
                              const std::atomic<bool> *cancelFlag) {
    if (!manifestOut) {
        if (errorOut) *errorOut = QStringLiteral("Null AppManifest output pointer");
        return false;
    }
    *manifestOut = AppManifest{};
    if (errorOut) errorOut->clear();

    if (isCancelled(cancelFlag)) {
        if (errorOut) *errorOut = QStringLiteral("Analysis cancelled by user");
        return false;
    }

    const QFileInfo fi(inputPath);
    if (!fi.exists()) {
        if (errorOut) *errorOut = QStringLiteral("Input path does not exist: %1").arg(inputPath);
        return false;
    }

    const QString lower = fi.fileName().toLower();
    const bool isDeb = lower.endsWith(QLatin1String(".deb"));

    manifestOut->inputPath = fi.absoluteFilePath();
    if (fi.isFile()) {
        QString hashErr;
        if (!hashFileStreaming(manifestOut->inputPath,
                               &manifestOut->inputSha256,
                               &hashErr,
                               progressCb,
                               0,
                               isDeb ? 20 : 80,
                               cancelFlag)) {
            *manifestOut = AppManifest{};
            if (errorOut) *errorOut = hashErr;
            return false;
        }
    }

    auto emitStage = [&](int pct, const QString &stage, const QString &detail) {
        if (!progressCb) return;
        AnalyzeProgress p;
        p.percent = pct;
        p.stage = stage;
        p.detail = detail;
        progressCb(p);
    };

    if (isDeb) {
        manifestOut->inputType = QStringLiteral("deb");
        QTemporaryDir tempDir(QDir::tempPath() + QStringLiteral("/wv-analyze-XXXXXX"));
        if (!tempDir.isValid()) {
            *manifestOut = AppManifest{};
            if (errorOut) *errorOut = QStringLiteral("Failed to create temporary inspection directory");
            return false;
        }
        const QString stageRoot = tempDir.filePath(QStringLiteral("rootfs"));
        const QString controlDir = tempDir.filePath(QStringLiteral("DEBIAN"));
        QDir().mkpath(stageRoot);
        QDir().mkpath(controlDir);

        emitStage(21, QStringLiteral("control"), fi.fileName());
        if (!extractDebControl(manifestOut->inputPath, controlDir, errorOut, cancelFlag)) {
            *manifestOut = AppManifest{};
            return false;
        }
        quint64 installedSizeKiB = 0;
        parseDebControl(controlDir + QStringLiteral("/control"), manifestOut, &installedSizeKiB);
        const quint64 expectedUncompressedBytes =
            (installedSizeKiB > 0 && installedSizeKiB <= (std::numeric_limits<quint64>::max() / 1024u))
                ? (installedSizeKiB * 1024u)
                : 0u;

        QStringList brokenReparseFiles;
        if (!extractDebMetadataStreaming(manifestOut->inputPath,
                                         stageRoot,
                                         expectedUncompressedBytes,
                                         &brokenReparseFiles,
                                         errorOut,
                                         progressCb,
                                         cancelFlag)) {
            *manifestOut = AppManifest{};
            return false;
        }
        if (!brokenReparseFiles.isEmpty()) {
            const QStringList preview = brokenReparseFiles.mid(0, 4);
            manifestOut->warnings.append(
                QStringLiteral("WINE_REPARSE_XATTR_MISSING: Detected %1 zero-byte Wine NTFS reparse-point file(s) "
                               "ending with '?' inside drive_c without user.WINEREPARSE xattr (e.g. %2). "
                               "Standard dpkg-deb strips Linux xattrs, which causes DLL load failure (0xC0000135 / exit 53) "
                               "when launched from the packaged .deb; package builder must materialize reparse targets or restore xattrs.")
                    .arg(brokenReparseFiles.size())
                    .arg(preview.join(QStringLiteral(", "))));
        }

        emitStage(95, QStringLiteral("parsing"), QStringLiteral("Inspecting desktop entries, launchers & PE metadata"));

        // Step 1: Discover all .desktop files under standard & /opt/apps desktop paths
        QStringList desktopFiles;
        const QStringList searchRoots = {
            stageRoot + QStringLiteral("/usr/share/applications"),
            stageRoot + QStringLiteral("/opt/apps"),
        };
        for (const QString &dir : searchRoots) {
            if (!QFileInfo(dir).isDir()) continue;
            QDirIterator it(dir, {QStringLiteral("*.desktop")}, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                desktopFiles.append(it.next());
            }
        }
        desktopFiles.sort();

        QSet<QString> usedIds;
        for (const QString &df : desktopFiles) {
            if (isCancelled(cancelFlag)) {
                *manifestOut = AppManifest{};
                if (errorOut) *errorOut = QStringLiteral("Analysis cancelled by user");
                return false;
            }
            const QString relDesktop = QLatin1Char('/') + QDir(stageRoot).relativeFilePath(df);
            const DesktopEntryData parsed = DesktopParser::parseFile(df);

            CandidateEntry entry;
            entry.entrySource = QStringLiteral("desktop");
            entry.desktopFile = relDesktop;
            QString baseId = slugifyEntryId(QFileInfo(df).completeBaseName());
            int dupIdx = 2;
            while (usedIds.contains(baseId)) {
                baseId = slugifyEntryId(QFileInfo(df).completeBaseName()) + QStringLiteral("-%1").arg(dupIdx++);
            }
            usedIds.insert(baseId);
            entry.entryId = baseId;

            if (!parsed.valid) {
                entry.valid = false;
                entry.reasonCode = QStringLiteral("INVALID_DESKTOP_ENTRY");
                entry.invalidReason = parsed.error;
                manifestOut->entries.append(entry);
                continue;
            }

            entry.displayName = parsed.name.isEmpty() ? entry.entryId : parsed.name;
            entry.rawExec = parsed.rawExec;
            entry.tryExec = parsed.tryExec;
            entry.workingDir = parsed.workingDir;
            entry.execTokens = parsed.execTokens;
            entry.categories = parsed.categories;
            entry.mimeTypes = parsed.mimeTypes;
            entry.terminal = parsed.terminal;
            entry.dbusActivatable = parsed.dbusActivatable;

            if (entry.dbusActivatable) {
                entry.valid = false;
                entry.reasonCode = QStringLiteral("LAUNCH_PLAN_REQUIRED");
                entry.invalidReason = QStringLiteral("DBusActivatable=true requires explicit LaunchPlan");
                manifestOut->entries.append(entry);
                continue;
            }

            const QString execHead = entry.execTokens.first();
            if (execHead.startsWith('/')) {
                QString resolvedInstalled;
                QString resolvedStage;
                QString reasonCode;
                QString resErr;
                if (!resolvePackagePath(stageRoot, execHead, &resolvedInstalled, &resolvedStage,
                                        &entry.symlinkChain, &reasonCode, &resErr)) {
                    entry.valid = false;
                    entry.reasonCode = reasonCode;
                    entry.invalidReason = resErr;
                    manifestOut->entries.append(entry);
                    continue;
                }
                entry.resolvedLauncher = resolvedInstalled;

                // Infer APP_ROOT from <APP_ROOT>/bin/<name>
                const QFileInfo launcherInfo(resolvedInstalled);
                if (launcherInfo.dir().dirName() == QLatin1String("bin")) {
                    QDir parent = launcherInfo.dir();
                    if (parent.cdUp()) {
                        entry.appRoot = parent.path();
                    }
                }

                // Check ExeHarbor install-manifest.txt or Deepin info.json near APP_ROOT
                if (!entry.appRoot.isEmpty()) {
                    const QString mPath = stageRoot + entry.appRoot + QStringLiteral("/install-manifest.txt");
                    if (QFileInfo(mPath).isFile() && manifestOut->manifestPath.isEmpty()) {
                        manifestOut->manifestPath = entry.appRoot + QStringLiteral("/install-manifest.txt");
                        manifestOut->packageManifestMeta = parseInstallManifest(mPath);
                    }
                }

                inspectWrapperScript(resolvedStage, stageRoot, &entry);
            } else {
                entry.unresolvedFields.append(QStringLiteral("exec_not_absolute_package_path"));
                entry.layoutType = QStringLiteral("external_launcher");
            }

            manifestOut->entries.append(entry);
        }

        // Fallback when no .desktop exists in the deb
        if (manifestOut->entries.isEmpty()) {
            manifestOut->warnings.append(QStringLiteral("No .desktop entries found in package; scanning fallback EXE candidates"));
            QDirIterator exeIt(stageRoot, {QStringLiteral("*.exe")}, QDir::Files, QDirIterator::Subdirectories);
            while (exeIt.hasNext()) {
                const QString exeStage = exeIt.next();
                if (isNoiseExeName(QFileInfo(exeStage).fileName())) continue;
                CandidateEntry entry;
                entry.entryId = slugifyEntryId(QFileInfo(exeStage).completeBaseName());
                entry.displayName = QFileInfo(exeStage).completeBaseName();
                entry.entrySource = QStringLiteral("fallback");
                entry.layoutType = QStringLiteral("direct_exe");
                entry.targetExeRel = QDir(stageRoot).relativeFilePath(exeStage);
                entry.pe = PeInspector::inspect(exeStage);
                entry.unresolvedFields.append(QStringLiteral("no_desktop_entry"));
                manifestOut->entries.append(entry);
            }
        }
        emitStage(100, QStringLiteral("done"), QStringLiteral("%1 entries").arg(manifestOut->entries.size()));
        return true;
    }

    if (lower.endsWith(QLatin1String(".exe"))) {
        emitStage(90, QStringLiteral("parsing"), fi.fileName());
        manifestOut->inputType = QStringLiteral("exe");
        CandidateEntry entry;
        entry.entryId = slugifyEntryId(fi.completeBaseName());
        entry.displayName = fi.completeBaseName();
        entry.entrySource = QStringLiteral("direct_exe");
        entry.layoutType = QStringLiteral("direct_exe");
        entry.resolvedLauncher = manifestOut->inputPath;
        entry.pe = PeInspector::inspect(manifestOut->inputPath);
        if (!entry.pe.valid) {
            entry.valid = false;
            entry.reasonCode = QStringLiteral("INVALID_PE_BINARY");
            entry.invalidReason = QStringLiteral("Input file is not a valid PE32/PE32+ binary");
        }
        manifestOut->entries.append(entry);
        emitStage(100, QStringLiteral("done"), QStringLiteral("1 entry"));
        return true;
    }

    if (lower.endsWith(QLatin1String(".desktop"))) {
        emitStage(90, QStringLiteral("parsing"), fi.fileName());
        manifestOut->inputType = QStringLiteral("desktop");
        const DesktopEntryData parsed = DesktopParser::parseFile(manifestOut->inputPath);
        CandidateEntry entry;
        entry.entryId = slugifyEntryId(fi.completeBaseName());
        entry.entrySource = QStringLiteral("desktop");
        entry.desktopFile = manifestOut->inputPath;
        if (!parsed.valid) {
            entry.valid = false;
            entry.reasonCode = QStringLiteral("INVALID_DESKTOP_ENTRY");
            entry.invalidReason = parsed.error;
        } else {
            entry.displayName = parsed.name.isEmpty() ? entry.entryId : parsed.name;
            entry.rawExec = parsed.rawExec;
            entry.tryExec = parsed.tryExec;
            entry.workingDir = parsed.workingDir;
            entry.execTokens = parsed.execTokens;
            entry.categories = parsed.categories;
            entry.terminal = parsed.terminal;
            entry.dbusActivatable = parsed.dbusActivatable;
            entry.resolvedLauncher = parsed.execTokens.first();
            if (QFileInfo(entry.resolvedLauncher).isFile()) {
                inspectWrapperScript(entry.resolvedLauncher, QString(), &entry);
            }
        }
        manifestOut->entries.append(entry);
        emitStage(100, QStringLiteral("done"), QStringLiteral("1 entry"));
        return true;
    }

    if (lower.endsWith(QLatin1String(".sh"))) {
        emitStage(90, QStringLiteral("parsing"), fi.fileName());
        manifestOut->inputType = QStringLiteral("script");
        CandidateEntry entry;
        entry.entryId = slugifyEntryId(fi.completeBaseName());
        entry.displayName = fi.completeBaseName();
        entry.entrySource = QStringLiteral("direct_script");
        entry.resolvedLauncher = manifestOut->inputPath;
        inspectWrapperScript(manifestOut->inputPath, QString(), &entry);
        manifestOut->entries.append(entry);
        emitStage(100, QStringLiteral("done"), QStringLiteral("1 entry"));
        return true;
    }

    if (errorOut) *errorOut = QStringLiteral("Unsupported input file type: %1").arg(fi.fileName());
    return false;
}

} // namespace wv
