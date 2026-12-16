#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace wv {

enum class StepOutcome {
    Pass,
    Fail,
    Blocked,
    Skip,
    Cancelled
};

inline QString toString(StepOutcome o) {
    switch (o) {
    case StepOutcome::Pass:      return QStringLiteral("PASS");
    case StepOutcome::Fail:      return QStringLiteral("FAIL");
    case StepOutcome::Blocked:   return QStringLiteral("BLOCKED");
    case StepOutcome::Skip:      return QStringLiteral("SKIP");
    case StepOutcome::Cancelled: return QStringLiteral("SKIP");
    }
    return QStringLiteral("BLOCKED");
}

struct StepResult {
    QString stepId;
    QString action;
    StepOutcome outcome = StepOutcome::Blocked;
    QString reasonCode;
    QString expected;
    QString observed;
    qint64 durationMs = 0;
    bool isAssertion = false;
    bool assertionExecuted = false;
    QStringList evidencePaths;
    QJsonObject extra;
};

} // namespace wv
