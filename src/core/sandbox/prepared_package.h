#pragma once

#include "analyzer/package_analyzer.h"
#include "model/types.h"

#include <QString>

#include <atomic>

namespace wv {

// Content-addressed read-only cache uniting package static analysis and deb rootfs extraction.
// Invalidates automatically whenever input file content (SHA-256) changes; every run still
// allocates its own isolated writable sandbox directories (containers/home/task_files/logs).
class PreparedPackage {
public:
    QString inputPath;
    QString sha256;
    AppManifest manifest;
    QString readOnlyRootfsDir; // Populated for .deb inputs when cached extraction succeeded
    bool fromCache = false;

    static bool acquire(const QString &inputPath,
                        PreparedPackage *out,
                        QString *errorOut = nullptr,
                        const QString &cacheRootOverride = QString(),
                        const AnalyzeProgressCallback &progressCb = AnalyzeProgressCallback{},
                        const std::atomic<bool> *cancelFlag = nullptr,
                        const AppManifest *precomputedManifest = nullptr);

    static QString defaultCacheRoot();
};

} // namespace wv
