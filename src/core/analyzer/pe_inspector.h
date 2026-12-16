#pragma once

#include "model/types.h"

namespace wv {

class PeInspector {
public:
    static PeInfo inspect(const QString &pePath);
};

} // namespace wv
