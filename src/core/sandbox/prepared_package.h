#pragma once

#include "model/types.h"

#include <QString>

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
                        const QString &cacheRootOverride = QString());

    static QString defaultCacheRoot();
};

} // namespace wv
