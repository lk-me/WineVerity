#pragma once

#include "model/types.h"

namespace wv {

class ArchProbe {
public:
    static HostEnvironment probeHost();
    static QString probeWineVersion(const QString &wineExecutable);
    static QString sha256File(const QString &filePath);
};

} // namespace wv
