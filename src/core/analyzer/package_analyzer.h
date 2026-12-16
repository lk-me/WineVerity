#pragma once

#include "model/types.h"

namespace wv {

class PackageAnalyzer {
public:
    // Inspects a .deb, .desktop, .sh, .exe, or launch-plan .json without executing package code.
    static bool analyze(const QString &inputPath, AppManifest *manifestOut, QString *errorOut);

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
