#include "sandbox/prepared_package.h"

#include "analyzer/package_analyzer.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMutex>
#include <QProcess>
#include <QStandardPaths>
#include <QUuid>

namespace wv {

namespace {

QMutex &cacheMutex() {
    static QMutex m;
    return m;
}

bool isCancelled(const std::atomic<bool> *cancelFlag) {
    return cancelFlag && cancelFlag->load();
}

} // namespace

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

        QMutexLocker lock(&cacheMutex());
        if (QFileInfo(readyMarker).isFile() && QFileInfo(rootfsDir).isDir()) {
            QFile mf(readyMarker);
            if (mf.open(QIODevice::ReadOnly) && QString::fromUtf8(mf.readAll()).trimmed() == sha) {
                pkg.readOnlyRootfsDir = rootfsDir;
                pkg.fromCache = true;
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

            // Pre-create ExeHarbor containers mountpoint inside read-only rootfs
            for (const auto &e : manifest.entries) {
                if (e.layoutType == QLatin1String("exeharbor")
                    && e.releaseMode != QLatin1String("home_xdg")
                    && !e.appRoot.isEmpty()) {
                    QDir().mkpath(stageRootfs + e.appRoot + QStringLiteral("/containers"));
                }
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
