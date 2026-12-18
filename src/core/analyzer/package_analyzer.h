#pragma once

#include "model/types.h"

#include <atomic>
#include <functional>

namespace wv {

struct AnalyzeProgress {
    int percent = -1; // 0..100, or -1 if indeterminate
    QString stage;    // "hashing" | "control" | "scanning" | "parsing" | "done"
    QString detail;
    quint64 bytesProcessed = 0;
    quint64 bytesTotal = 0;
    int filesScanned = 0;
};

using AnalyzeProgressCallback = std::function<void(const AnalyzeProgress &)>;

class PackageAnalyzer {
public:
    // Inspects a .deb, .desktop, .sh, .exe, or launch-plan .json without executing package code.
    static bool analyze(const QString &inputPath, AppManifest *manifestOut, QString *errorOut);

    // Streaming, cancellable overload reporting real-time progress for large packages (e.g. multi-GB Office .deb).
    static bool analyze(const QString &inputPath,
                        AppManifest *manifestOut,
                        QString *errorOut,
                        const AnalyzeProgressCallback &progressCb,
                        const std::atomic<bool> *cancelFlag = nullptr);

    // Resolves a package-internal absolute path (e.g. "/usr/bin/foo") inside stageRoot without escaping.
    static bool resolvePackagePath(const QString &stageRoot,
                                   const QString &installedPath,
                                   QString *resolvedInstalledOut,
                                   QString *resolvedStageOut,
                                   QList<SymlinkHop> *hopsOut,
                                   QString *reasonCodeOut,
                                   QString *errorOut);
};

} // namespace wv
