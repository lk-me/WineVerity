#pragma once

#include "report/result_aggregator.h"

#include <QJsonObject>
#include <QString>

namespace wv {

// Unified read-only loader for both Schema 0.3 and Legacy Schema 0.2 report directories.
// Never mutates legacy 0.2 files on disk; marks isLegacyReport=true and recomputes
// Schema 0.3 primary coverage/verification metrics cleanly for inspection & comparison.
class RunResultLoader {
public:
    static bool loadFromReportDir(const QString &reportDir,
                                  RunResult *out,
                                  QString *errorOut = nullptr);

    static bool loadFromJson(const QJsonObject &rootObj,
                             RunResult *out,
                             QString *errorOut = nullptr);
};

} // namespace wv
