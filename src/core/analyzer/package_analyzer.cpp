#include "analyzer/package_analyzer.h"

#include "analyzer/desktop_parser.h"
#include "analyzer/pe_inspector.h"
#include "analyzer/registry_inspector.h"
#include "arch/arch_probe.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QTemporaryDir>

#include <sys/stat.h>
#include <unistd.h>

namespace wv {

namespace {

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

void parseDebControl(const QString &controlPath, AppManifest *manifest) {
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
        else if (key == QLatin1String("Depends")) {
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

bool extractDebToTemp(const QString &debPath, const QString &stageRoot, const QString &controlDir, QString *errorOut) {
    auto runDpkg = [&](const QStringList &args) -> bool {
        QProcess proc;
        proc.start(QStringLiteral("dpkg-deb"), args);
        if (!proc.waitForStarted(5000)) {
            if (errorOut) *errorOut = QStringLiteral("Failed to start dpkg-deb");
            return false;
        }
        if (!proc.waitForFinished(120000) || proc.exitCode() != 0) {
            if (errorOut) {
                *errorOut = QStringLiteral("dpkg-deb failed (exit=%1): %2")
                                .arg(proc.exitCode())
                                .arg(QString::fromUtf8(proc.readAllStandardError()).trimmed());
            }
            return false;
        }
        return true;
    };

    if (!runDpkg({QStringLiteral("-e"), debPath, controlDir})) {
        return false;
    }
    if (!runDpkg({QStringLiteral("-x"), debPath, stageRoot})) {
        return false;
    }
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
    if (!manifestOut) {
        if (errorOut) *errorOut = QStringLiteral("Null AppManifest output pointer");
        return false;
    }
    *manifestOut = AppManifest{};
    if (errorOut) errorOut->clear();

    const QFileInfo fi(inputPath);
    if (!fi.exists()) {
        if (errorOut) *errorOut = QStringLiteral("Input path does not exist: %1").arg(inputPath);
        return false;
    }

    manifestOut->inputPath = fi.absoluteFilePath();
    if (fi.isFile()) {
        manifestOut->inputSha256 = ArchProbe::sha256File(manifestOut->inputPath);
    }

    const QString lower = fi.fileName().toLower();
    if (lower.endsWith(QLatin1String(".deb"))) {
        manifestOut->inputType = QStringLiteral("deb");
        QTemporaryDir tempDir(QDir::tempPath() + QStringLiteral("/wv-analyze-XXXXXX"));
        if (!tempDir.isValid()) {
            if (errorOut) *errorOut = QStringLiteral("Failed to create temporary inspection directory");
            return false;
        }
        const QString stageRoot = tempDir.filePath(QStringLiteral("rootfs"));
        const QString controlDir = tempDir.filePath(QStringLiteral("DEBIAN"));
        QDir().mkpath(stageRoot);
        QDir().mkpath(controlDir);

        if (!extractDebToTemp(manifestOut->inputPath, stageRoot, controlDir, errorOut)) {
            return false;
        }
        parseDebControl(controlDir + QStringLiteral("/control"), manifestOut);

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
        return true;
    }

    if (lower.endsWith(QLatin1String(".exe"))) {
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
        return true;
    }

    if (lower.endsWith(QLatin1String(".desktop"))) {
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
        return true;
    }

    if (lower.endsWith(QLatin1String(".sh"))) {
        manifestOut->inputType = QStringLiteral("script");
        CandidateEntry entry;
        entry.entryId = slugifyEntryId(fi.completeBaseName());
        entry.displayName = fi.completeBaseName();
        entry.entrySource = QStringLiteral("direct_script");
        entry.resolvedLauncher = manifestOut->inputPath;
        inspectWrapperScript(manifestOut->inputPath, QString(), &entry);
        manifestOut->entries.append(entry);
        return true;
    }

    if (errorOut) *errorOut = QStringLiteral("Unsupported input file type: %1").arg(fi.fileName());
    return false;
}

} // namespace wv
