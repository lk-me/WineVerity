#include "sandbox/prepared_package.h"

#include "analyzer/package_analyzer.h"
#include "util/qt_compat.h"

#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUuid>

#include <cerrno>
#include <sys/stat.h>
#include <sys/xattr.h>

namespace wv {

namespace {

QMutex &cacheMutex() {
    static QMutex m;
    return m;
}

bool isCancelled(const std::atomic<bool> *cancelFlag) {
    return cancelFlag && cancelFlag->load();
}

QString unquoteShellToken(QString tok) {
    tok = tok.trimmed();
    if (tok.size() >= 2 && ((tok.startsWith('"') && tok.endsWith('"'))
                            || (tok.startsWith('\'') && tok.endsWith('\'')))) {
        tok = tok.mid(1, tok.size() - 2);
    }
    return tok;
}

QByteArray decodeSetfattrValue(const QString &rawVal) {
    const QString v = unquoteShellToken(rawVal);
    if (v.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
        return QByteArray::fromHex(v.mid(2).toLatin1());
    }
    if (v.startsWith(QLatin1String("0s"), Qt::CaseInsensitive)) {
        return QByteArray::fromBase64(v.mid(2).toLatin1());
    }
    return v.toUtf8();
}

QStringList tokenizeShellLine(const QString &line) {
    QStringList tokens;
    QString cur;
    bool inSingle = false;
    bool inDouble = false;
    bool escaped = false;
    for (int i = 0; i < line.size(); ++i) {
        const QChar ch = line.at(i);
        if (escaped) {
            cur.append(ch);
            escaped = false;
            continue;
        }
        if (ch == QLatin1Char('\\') && !inSingle) {
            escaped = true;
            continue;
        }
        if (ch == QLatin1Char('\'') && !inDouble) {
            inSingle = !inSingle;
            continue;
        }
        if (ch == QLatin1Char('"') && !inSingle) {
            inDouble = !inDouble;
            continue;
        }
        if (ch.isSpace() && !inSingle && !inDouble) {
            if (!cur.isEmpty()) {
                tokens.append(cur);
                cur.clear();
            }
            continue;
        }
        if (ch == QLatin1Char('#') && !inSingle && !inDouble && cur.isEmpty()) {
            break;
        }
        cur.append(ch);
    }
    if (!cur.isEmpty()) tokens.append(cur);
    return tokens;
}

bool isSafePathInsideRootfs(const QString &rootfsCanonical, const QString &absInDeb, QString *hostPathOut) {
    if (hostPathOut) hostPathOut->clear();
    if (rootfsCanonical.isEmpty() || !absInDeb.startsWith(QLatin1Char('/')) || absInDeb.contains(QChar('\0'))) {
        return false;
    }
    const QStringList segs = absInDeb.split(QLatin1Char('/'), kSkipEmptyParts);
    for (const QString &seg : segs) {
        if (seg == QLatin1String("..") || seg == QLatin1String(".")) {
            return false;
        }
    }
    const QString candidate = QDir::cleanPath(rootfsCanonical + QLatin1Char('/') + segs.join(QLatin1Char('/')));
    if (!candidate.startsWith(rootfsCanonical + QLatin1Char('/'))) {
        return false;
    }
    struct stat st{};
    const QByteArray native = QFile::encodeName(candidate);
    if (::lstat(native.constData(), &st) != 0) {
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        return false;
    }
    // Verify parent directory canonical path still lies inside rootfsCanonical (no symlink escape)
    const QString parentCanon = QFileInfo(QFileInfo(candidate).absolutePath()).canonicalFilePath();
    if (parentCanon.isEmpty()
        || (parentCanon != rootfsCanonical && !parentCanon.startsWith(rootfsCanonical + QLatin1Char('/')))) {
        return false;
    }
    if (hostPathOut) *hostPathOut = candidate;
    return true;
}

} // namespace

bool PreparedPackage::supportsUserXattr(const QString &dirPath) {
    if (dirPath.trimmed().isEmpty()) return false;
    QDir().mkpath(dirPath);
    const QString probeFile = QDir(dirPath).filePath(
        QStringLiteral(".wv_xattr_probe_%1").arg(QUuid::createUuid().toString(QUuid::Id128).left(12)));
    QFile f(probeFile);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    f.close();
    const QByteArray native = QFile::encodeName(probeFile);
    const int rc = ::lsetxattr(native.constData(), "user.wv_probe", "1", 1, 0);
    if (rc == 0) {
        (void)::lremovexattr(native.constData(), "user.wv_probe");
    }
    QFile::remove(probeFile);
    return rc == 0;
}

void PreparedPackage::auditTemplateReparseHealth(const QString &rootfsDir, XattrRestoreReport *report) {
    if (!report || rootfsDir.isEmpty() || !QFileInfo(rootfsDir).isDir()) return;
    // Scan template/drive_c subtrees for Wine 10+/11+ 0-byte '*?' NTFS reparse stubs missing user.WINEREPARSE.
    // Bounded to 8000 entries to stay fast even on multi-GB Office bundles.
    QDirIterator it(rootfsDir, QDir::Files | QDir::NoSymLinks, QDirIterator::Subdirectories);
    int scanned = 0;
    while (it.hasNext() && scanned < 25000) {
        const QString fp = it.next();
        ++scanned;
        if (!fp.endsWith(QLatin1Char('?'))) continue;
        if (!fp.contains(QLatin1String("/drive_c/"))) continue;
        struct stat st{};
        const QByteArray native = QFile::encodeName(fp);
        if (::lstat(native.constData(), &st) != 0) continue;
        if (!S_ISREG(st.st_mode) || st.st_size != 0) continue;

        const ssize_t xlen = ::lgetxattr(native.constData(), "user.WINEREPARSE", nullptr, 0);
        if (xlen < 0 && (errno == ENODATA || errno == ENOTSUP || errno == EOPNOTSUPP)) {
            report->orphanedReparseStubCount += 1;
            if (report->orphanedReparseExamples.size() < 5) {
                report->orphanedReparseExamples.append(QDir(rootfsDir).relativeFilePath(fp));
            }
        }
    }

    if (report->orphanedReparseStubCount > 0) {
        if (report->declaredCount == 0) {
            report->health = QStringLiteral("PACKAGE_MISSING_XATTR");
            report->isPackageDefect = true;
            report->detail = QStringLiteral(
                "ExeHarbor packaging defect (PACKAGE): %1 zero-byte Wine reparse stub(s) (%2) lack user.WINEREPARSE "
                "and DEBIAN/postinst contains zero setfattr restoration directives")
                .arg(report->orphanedReparseStubCount)
                .arg(report->orphanedReparseExamples.join(QStringLiteral(", ")));
            report->postinstAdvice = QStringLiteral(
                "ExeHarbor 打包修复建议（postinst 恢复 xattr）："
                "(1) 在打包阶段通过 getfattr -h -d -m '^user\\.WINEREPARSE$' 或 Python os.getxattr 扫描 template 内全部 0 字节 '*?' 重解析点，输出清单（如 /opt/exeharbor-apps/<pkg>/reparse-xattrs.tsv，格式为 <relpath>\\t0x<hex>），"
                "并在 DEBIAN/control 中增加 Depends: attr，在 DEBIAN/postinst 的 configure 阶段逐行执行 setfattr -h -n user.WINEREPARSE -v \"$val\" \"$APP_ROOT/$rel\"（并先检测目标文件系统支持 ext4/user.* xattr）；"
                "或 (2) 更推荐仿照 microsoft-office-2024 包在打包阶段将 ClickToRun/AppV 重解析点（如 Office16/AppvIsvSubsystems32.dll?、C2R32.dll?）直接实体化为去掉末尾 '?' 的标准 POSIX 相对符号链接，从根本上避免 dpkg-deb/tar 剥离 xattr。");
        } else if (report->health == QLatin1String("OK") || report->health == QLatin1String("RESTORED")) {
            report->health = QStringLiteral("MISSING");
            report->detail = QStringLiteral(
                "%1 zero-byte Wine reparse stub(s) (%2) still lack user.WINEREPARSE after postinst xattr restore")
                .arg(report->orphanedReparseStubCount)
                .arg(report->orphanedReparseExamples.join(QStringLiteral(", ")));
        }
    }
}

XattrRestoreReport PreparedPackage::restoreXattrsFromDeb(const QString &debPath,
                                                         const QString &rootfsDir) {
    XattrRestoreReport rep;
    if (debPath.isEmpty() || rootfsDir.isEmpty() || !QFileInfo(debPath).isFile() || !QFileInfo(rootfsDir).isDir()) {
        return rep;
    }

    const QString rootfsCanon = QFileInfo(rootfsDir).canonicalFilePath();
    if (rootfsCanon.isEmpty()) {
        return rep;
    }

    QTemporaryDir ctrlTmp;
    if (!ctrlTmp.isValid()) {
        return rep;
    }
    const QString ctrlDir = ctrlTmp.filePath(QStringLiteral("DEBIAN"));
    QProcess dpkg;
    dpkg.start(QStringLiteral("dpkg-deb"), {QStringLiteral("-e"), debPath, ctrlDir});
    if (!dpkg.waitForStarted(3000) || !dpkg.waitForFinished(30000) || dpkg.exitCode() != 0) {
        return rep;
    }

    const QString postinstPath = ctrlDir + QStringLiteral("/postinst");
    QFile pf(postinstPath);
    if (!pf.open(QIODevice::ReadOnly)) {
        auditTemplateReparseHealth(rootfsCanon, &rep);
        return rep;
    }
    const QString content = QString::fromUtf8(pf.read(2 * 1024 * 1024));
    pf.close();

    // Collect simple top-level shell variable assignments (e.g. APP_ROOT="/opt/exeharbor-apps/...")
    QHash<QString, QString> shellVars;
    static const QRegularExpression varRx(QStringLiteral(R"(^\s*([A-Za-z_][A-Za-z0-9_]*)\s*=\s*(.+)$)"));
    bool fsUnsupported = false;

    const QStringList lines = content.split('\n');
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#'))) continue;

        const auto vm = varRx.match(line);
        if (vm.hasMatch() && !line.contains(QLatin1String("setfattr"))) {
            shellVars.insert(vm.captured(1), unquoteShellToken(vm.captured(2)));
            continue;
        }
        if (!line.contains(QLatin1String("setfattr"))) continue;

        // Handle chained commands separated by && or ;
        const QStringList subCmds = line.split(QRegularExpression(QStringLiteral(R"(\s*(?:&&|;)\s*)")), kSkipEmptyParts);
        for (const QString &cmd : subCmds) {
            if (!cmd.contains(QLatin1String("setfattr"))) continue;
            const QStringList toks = tokenizeShellLine(cmd);
            int sfIdx = -1;
            for (int i = 0; i < toks.size(); ++i) {
                const QString base = QFileInfo(toks[i]).fileName();
                if (base == QLatin1String("setfattr")) {
                    sfIdx = i;
                    break;
                }
            }
            if (sfIdx < 0) continue;

            QString attrName;
            QString attrValRaw;
            QStringList targetPaths;
            for (int i = sfIdx + 1; i < toks.size(); ++i) {
                const QString &t = toks[i];
                if ((t == QLatin1String("-n") || t == QLatin1String("--name")) && i + 1 < toks.size()) {
                    attrName = toks[++i];
                } else if (t.startsWith(QLatin1String("--name="))) {
                    attrName = t.mid(7);
                } else if ((t == QLatin1String("-v") || t == QLatin1String("--value")) && i + 1 < toks.size()) {
                    attrValRaw = toks[++i];
                } else if (t.startsWith(QLatin1String("--value="))) {
                    attrValRaw = t.mid(8);
                } else if (t == QLatin1String("-h") || t == QLatin1String("--no-dereference")
                           || t == QLatin1String("--")) {
                    continue;
                } else if (t.startsWith(QLatin1Char('-'))) {
                    continue;
                } else {
                    targetPaths.append(t);
                }
            }

            // Only allow safe user.* namespace attributes (specifically user.WINEREPARSE, etc.)
            if (!attrName.startsWith(QLatin1String("user.")) || targetPaths.isEmpty()) {
                continue;
            }
            const QByteArray valBytes = decodeSetfattrValue(attrValRaw);

            for (QString tp : targetPaths) {
                for (auto vit = shellVars.constBegin(); vit != shellVars.constEnd(); ++vit) {
                    tp.replace(QStringLiteral("${%1}").arg(vit.key()), vit.value());
                    tp.replace(QStringLiteral("$%1").arg(vit.key()), vit.value());
                }
                rep.declaredCount += 1;
                QString hostTarget;
                if (!isSafePathInsideRootfs(rootfsCanon, tp, &hostTarget)) {
                    rep.rejectedUnsafePaths += 1;
                    continue;
                }
                const QByteArray hostNative = QFile::encodeName(hostTarget);
                const QByteArray attrUtf8 = attrName.toUtf8();
                if (::lsetxattr(hostNative.constData(), attrUtf8.constData(),
                                valBytes.constData(), static_cast<size_t>(valBytes.size()), 0) == 0) {
                    rep.restoredCount += 1;
                } else {
                    rep.failedCount += 1;
                    if (errno == ENOTSUP || errno == EOPNOTSUPP) {
                        fsUnsupported = true;
                    }
                }
            }
        }
    }

    if (fsUnsupported) {
        rep.health = QStringLiteral("FS_UNSUPPORTED");
        rep.detail = QStringLiteral("Filesystem hosting cache/rootfs does not support user.* extended attributes");
    } else if (rep.failedCount > 0) {
        rep.health = QStringLiteral("MISSING");
        rep.detail = QStringLiteral("Restored %1/%2 user.* xattr(s); %3 failed")
                         .arg(rep.restoredCount).arg(rep.declaredCount).arg(rep.failedCount);
    } else if (rep.restoredCount > 0) {
        rep.health = QStringLiteral("RESTORED");
        rep.detail = QStringLiteral("Restored %1 user.* xattr(s) from DEBIAN/postinst (rejected %2 unsafe path(s))")
                         .arg(rep.restoredCount).arg(rep.rejectedUnsafePaths);
    } else {
        rep.health = QStringLiteral("OK");
    }
    auditTemplateReparseHealth(rootfsCanon, &rep);
    return rep;
}

QString PreparedPackage::defaultCacheRoot() {
    QString base = QString::fromUtf8(qgetenv("XDG_CACHE_HOME")).trimmed();
    if (base.isEmpty()) {
        base = QStandardPaths::writableLocation(QStandardPaths::GenericCacheLocation);
    }
    if (base.isEmpty()) {
        base = QDir::homePath() + QStringLiteral("/.cache");
    }
    if (base.isEmpty()) {
        base = QDir::tempPath() + QStringLiteral("/wineverity-cache");
    }
    return QDir::cleanPath(base + QStringLiteral("/WineVerity/prepared_packages"));
}

bool PreparedPackage::acquire(const QString &inputPath,
                              PreparedPackage *out,
                              QString *errorOut,
                              const QString &cacheRootOverride,
                              const AnalyzeProgressCallback &progressCb,
                              const std::atomic<bool> *cancelFlag,
                              const AppManifest *precomputedManifest) {
    if (out) *out = PreparedPackage{};
    if (errorOut) errorOut->clear();

    if (isCancelled(cancelFlag)) {
        if (errorOut) *errorOut = QStringLiteral("Package preparation cancelled by user");
        return false;
    }

    const QFileInfo fi(inputPath);
    if (!fi.exists() || !fi.isFile()) {
        if (errorOut) *errorOut = QStringLiteral("Input path does not exist or is not a file: %1").arg(inputPath);
        return false;
    }

    AppManifest manifest;
    const bool canReuseManifest = precomputedManifest
                                  && precomputedManifest->inputPath == fi.absoluteFilePath()
                                  && !precomputedManifest->inputSha256.isEmpty()
                                  && !precomputedManifest->entries.isEmpty();
    if (canReuseManifest) {
        manifest = *precomputedManifest;
        if (progressCb) {
            AnalyzeProgress p;
            p.percent = 40;
            p.stage = QStringLiteral("parse_cached");
            p.detail = QStringLiteral("Reusing static analysis manifest (%1 entries)").arg(manifest.entries.size());
            progressCb(p);
        }
    } else {
        QString analyzeErr;
        auto scaledAnalyzeCb = [&](const AnalyzeProgress &ap) {
            if (!progressCb) return;
            AnalyzeProgress scaled = ap;
            if (ap.percent >= 0) {
                scaled.percent = (ap.percent * 50) / 100;
            }
            progressCb(scaled);
        };
        if (!PackageAnalyzer::analyze(fi.absoluteFilePath(), &manifest, &analyzeErr, scaledAnalyzeCb, cancelFlag)) {
            if (errorOut) *errorOut = analyzeErr;
            return false;
        }
    }

    const QString sha = manifest.inputSha256;
    if (sha.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Failed to compute SHA-256 for input: %1").arg(fi.absoluteFilePath());
        return false;
    }

    PreparedPackage pkg;
    pkg.inputPath = fi.absoluteFilePath();
    pkg.sha256 = sha;
    pkg.manifest = manifest;

    if (manifest.inputType == QLatin1String("deb")) {
        const QString cacheRoot = cacheRootOverride.isEmpty() ? defaultCacheRoot() : cacheRootOverride;
        const QString entryDir = cacheRoot + QLatin1Char('/') + sha;
        const QString rootfsDir = entryDir + QStringLiteral("/rootfs");
        const QString readyMarker = entryDir + QStringLiteral("/.ready");
        const QString xattrMarker = entryDir + QStringLiteral("/.xattr_v2");

        QMutexLocker lock(&cacheMutex());
        if (QFileInfo(readyMarker).isFile() && QFileInfo(rootfsDir).isDir()) {
            QFile mf(readyMarker);
            if (mf.open(QIODevice::ReadOnly) && QString::fromUtf8(mf.readAll()).trimmed() == sha) {
                pkg.readOnlyRootfsDir = rootfsDir;
                pkg.fromCache = true;
                bool needRestoreXattr = !QFileInfo(xattrMarker).isFile();
                if (!needRestoreXattr) {
                    QFile xf(xattrMarker);
                    if (xf.open(QIODevice::ReadOnly)) {
                        const QString cachedHealth = QString::fromUtf8(xf.readAll()).trimmed();
                        if (cachedHealth != QLatin1String("OK") && cachedHealth != QLatin1String("RESTORED")) {
                            needRestoreXattr = true;
                        }
                    } else {
                        needRestoreXattr = true;
                    }
                }
                if (needRestoreXattr) {
                    // Restore declared user.WINEREPARSE xattrs & audit orphan '*?' stubs with full postinst metadata
                    pkg.xattrReport = restoreXattrsFromDeb(fi.absoluteFilePath(), rootfsDir);
                    QFile xf(xattrMarker);
                    if (xf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                        xf.write(pkg.xattrReport.health.toUtf8());
                        xf.close();
                    }
                } else {
                    auditTemplateReparseHealth(rootfsDir, &pkg.xattrReport);
                }
                if (progressCb) {
                    AnalyzeProgress p;
                    p.percent = 100;
                    p.stage = QStringLiteral("unpack_cache");
                    p.detail = QStringLiteral("Hit local read-only rootfs cache");
                    progressCb(p);
                }
            }
        }

        if (pkg.readOnlyRootfsDir.isEmpty()) {
            if (!QDir().mkpath(cacheRoot)) {
                if (errorOut) *errorOut = QStringLiteral("Failed to create package cache directory: %1").arg(cacheRoot);
                return false;
            }
            const QString stageDir = cacheRoot + QStringLiteral("/.stage-")
                                     + QUuid::createUuid().toString(QUuid::WithoutBraces);
            const QString stageRootfs = stageDir + QStringLiteral("/rootfs");
            if (!QDir().mkpath(stageRootfs)) {
                if (errorOut) *errorOut = QStringLiteral("Failed to create staging directory: %1").arg(stageRootfs);
                return false;
            }

            if (progressCb) {
                AnalyzeProgress p;
                p.percent = -1;
                p.stage = QStringLiteral("unpacking");
                p.detail = QStringLiteral("Extracting .deb rootfs into read-only cache...");
                progressCb(p);
            }

            QProcess dpkg;
            dpkg.start(QStringLiteral("dpkg-deb"),
                       {QStringLiteral("-v"), QStringLiteral("-x"), fi.absoluteFilePath(), stageRootfs});
            if (!dpkg.waitForStarted(5000)) {
                QDir(stageDir).removeRecursively();
                if (errorOut) *errorOut = QStringLiteral("Failed to start dpkg-deb for rootfs extraction");
                return false;
            }

            int extractedEntries = 0;
            QByteArray pendingLine;
            QElapsedTimer stallTimer;
            stallTimer.start();
            QElapsedTimer emitTimer;
            emitTimer.start();

            while (dpkg.state() != QProcess::NotRunning) {
                if (isCancelled(cancelFlag)) {
                    dpkg.kill();
                    dpkg.waitForFinished(2000);
                    QDir(stageDir).removeRecursively();
                    if (errorOut) *errorOut = QStringLiteral("Package extraction cancelled by user");
                    return false;
                }
                const QByteArray chunk = dpkg.readAllStandardOutput();
                if (!chunk.isEmpty()) {
                    stallTimer.restart();
                    pendingLine.append(chunk);
                    int nl = -1;
                    while ((nl = pendingLine.indexOf('\n')) >= 0) {
                        ++extractedEntries;
                        pendingLine.remove(0, nl + 1);
                    }
                    if (progressCb && emitTimer.elapsed() >= 150) {
                        emitTimer.restart();
                        AnalyzeProgress p;
                        p.percent = -1;
                        p.stage = QStringLiteral("unpacking");
                        p.filesScanned = extractedEntries;
                        p.detail = QStringLiteral("Extracted %1 entries into read-only cache...").arg(extractedEntries);
                        progressCb(p);
                    }
                } else {
                    (void)dpkg.waitForReadyRead(80);
                    if (stallTimer.elapsed() > 300000) {
                        dpkg.kill();
                        dpkg.waitForFinished(2000);
                        QDir(stageDir).removeRecursively();
                        if (errorOut) *errorOut = QStringLiteral("dpkg-deb rootfs extraction stalled for 300s");
                        return false;
                    }
                }
            }
            const QByteArray tail = dpkg.readAllStandardOutput();
            if (!tail.isEmpty()) {
                extractedEntries += tail.count('\n');
            }

            if (dpkg.exitStatus() != QProcess::NormalExit || dpkg.exitCode() != 0) {
                const QString stderrText = QString::fromUtf8(dpkg.readAllStandardError()).trimmed();
                QDir(stageDir).removeRecursively();
                if (errorOut) {
                    *errorOut = QStringLiteral("dpkg-deb -x failed (exit=%1): %2")
                                    .arg(dpkg.exitCode())
                                    .arg(stderrText);
                }
                return false;
            }

            // F9: Safely restore user.WINEREPARSE xattrs declared in DEBIAN/postinst without executing postinst
            pkg.xattrReport = restoreXattrsFromDeb(fi.absoluteFilePath(), stageRootfs);

            // Pre-create ExeHarbor containers mountpoint inside read-only rootfs
            for (const auto &e : manifest.entries) {
                if (e.layoutType == QLatin1String("exeharbor")
                    && e.releaseMode != QLatin1String("home_xdg")
                    && !e.appRoot.isEmpty()) {
                    QDir().mkpath(stageRootfs + e.appRoot + QStringLiteral("/containers"));
                }
            }
            QFile xf(stageDir + QStringLiteral("/.xattr_v2"));
            if (xf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                xf.write(pkg.xattrReport.health.toUtf8());
                xf.close();
            }
            QFile rf(stageDir + QStringLiteral("/.ready"));
            if (rf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                rf.write(sha.toUtf8());
                rf.close();
            }
            if (QFileInfo::exists(entryDir)) {
                QDir(entryDir).removeRecursively();
            }
            if (QDir().rename(stageDir, entryDir)) {
                pkg.readOnlyRootfsDir = rootfsDir;
                pkg.fromCache = false;
                if (progressCb) {
                    AnalyzeProgress p;
                    p.percent = 100;
                    p.stage = QStringLiteral("unpacking");
                    p.filesScanned = extractedEntries;
                    p.detail = QStringLiteral("Extracted %1 entries (cached)").arg(extractedEntries);
                    progressCb(p);
                }
            } else {
                QDir(stageDir).removeRecursively();
                if (errorOut) *errorOut = QStringLiteral("Failed to publish cached rootfs at %1").arg(entryDir);
                return false;
            }
        }
    }

    if (out) *out = pkg;
    return true;
}

} // namespace wv
