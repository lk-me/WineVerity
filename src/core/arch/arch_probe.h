#pragma once

#include "model/types.h"

#include <QList>

namespace wv {

struct EffectiveWineInfo {
    QString winePath;       // Logical in-sandbox / installed path (e.g. /opt/exeharbor-apps/.../wine/bin/wine)
    QString hostExecPath;   // Actual host path executed to query --version (may reside inside rootfs cache)
    QString wineVersion;
    QString source;         // "proc_exe" | "bundled_manifest" | "launcher_script" | "system_default"
};

class ArchProbe {
public:
    static HostEnvironment probeHost();
    static QString probeWineVersion(const QString &wineExecutable);
    static QString sha256File(const QString &filePath);

    // F11: Resolve actual runtime Wine binary & version from running process /proc/<pid>/exe,
    // WINELOADER, ExeHarbor install-manifest.txt, launcher script, or fallback to system Wine.
    static EffectiveWineInfo resolveEffectiveWine(const CandidateEntry &entry,
                                                  const QString &rootfsDir,
                                                  const QList<qint64> &candidatePids,
                                                  const HostEnvironment &hostEnv,
                                                  bool useInstalledAppRoot = false);
};

} // namespace wv
