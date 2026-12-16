#pragma once

#include "model/types.h"

namespace wv {

class RegistryInspector {
public:
    static RegistryUninstallInfo extractUninstallInfo(const QString &prefixDir,
                                                      const QString &winEntryPath,
                                                      const QString &workRel,
                                                      const QString &hintName = {});
};

} // namespace wv
