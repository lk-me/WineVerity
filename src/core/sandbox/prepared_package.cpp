#include "sandbox/prepared_package.h"

#include "analyzer/package_analyzer.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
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

bool hashFileSha256(const QString &path, QString *shaOut, QString *errorOut) {
    if (shaOut) shaOut->clear();
    if (errorOut) errorOut->clear();
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot open input for hashing: %1").arg(path);
        return false;
    }
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) {
        if (errorOut) *errorOut = QStringLiteral("Failed reading input for hashing: %1").arg(path);
        return false;
    }
    if (shaOut) *shaOut = QString::fromLatin1(h.result().toHex());
    return true;
}

} // namespace

QString PreparedPackage::defaultCacheRoot() {
    QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (base.isEmpty()) {
        base = QDir::tempPath() + QStringLiteral("/wineverity-cache");
    }
    return base + QStringLiteral("/prepared_packages");
}

bool PreparedPackage::acquire(const QString &inputPath,
                              PreparedPackage *out,
                              QString *errorOut,
                              const QString &cacheRootOverride) {
    if (out) *out = PreparedPackage{};
    if (errorOut) errorOut->clear();

    const QFileInfo fi(inputPath);
    if (!fi.exists() || !fi.isFile()) {
        if (errorOut) *errorOut = QStringLiteral("Input path does not exist or is not a file: %1").arg(inputPath);
        return false;
    }

    QString sha;
    if (!hashFileSha256(fi.absoluteFilePath(), &sha, errorOut)) {
        return false;
    }

    AppManifest manifest;
    QString analyzeErr;
    if (!PackageAnalyzer::analyze(fi.absoluteFilePath(), &manifest, &analyzeErr)) {
        if (errorOut) *errorOut = analyzeErr;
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
            }
        }

        if (pkg.readOnlyRootfsDir.isEmpty()) {
            if (QDir().mkpath(cacheRoot)) {
                const QString stageDir = cacheRoot + QStringLiteral("/.stage-")
                                         + QUuid::createUuid().toString(QUuid::WithoutBraces);
                const QString stageRootfs = stageDir + QStringLiteral("/rootfs");
                if (QDir().mkpath(stageRootfs)) {
                    QProcess dpkg;
                    dpkg.start(QStringLiteral("dpkg-deb"),
                               {QStringLiteral("-x"), fi.absoluteFilePath(), stageRootfs});
                    if (dpkg.waitForStarted(5000) && dpkg.waitForFinished(180000) && dpkg.exitCode() == 0) {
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
                        } else {
                            QDir(stageDir).removeRecursively();
                        }
                    } else {
                        QDir(stageDir).removeRecursively();
                    }
                }
            }
        }
    }

    if (out) *out = pkg;
    return true;
}

} // namespace wv
