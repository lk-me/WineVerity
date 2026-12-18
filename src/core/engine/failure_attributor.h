#pragma once

#include "model/types.h"

#include <QJsonObject>
#include <QString>

namespace wv {

struct AttributionDecision {
    FailureAttribution attribution = FailureAttribution::None;
    QString normalizedReason;
    QString fixSuggestion;
    bool countAsAppDefect = false;
    bool isFatalEnvBlock = false;
};

// A5: Four-class failure attributor (APP / ENV / FRAMEWORK / TEST_DESIGN)
// plus strict session-destructive scope classification (Review-7 #6).
class FailureAttributor {
public:
    static AttributionDecision classifyFailure(const QString &reasonCode,
                                               const QString &detail,
                                               const QString &wineLogExcerpt = QString(),
                                               bool precededBySessionDestructiveAction = false,
                                               qint64 msSinceLastAction = -1);

    // Strictly TRUE only for actions that terminate/lose the app session
    // (Alt+F4, Ctrl+Q, Ctrl+F4, request_graceful_exit, closing window/app, logout, switch account).
    // Data operations ("删除行", "删除列", "删除批注", "清除格式") MUST return FALSE.
    static bool isSessionDestructiveAction(const QString &action, const QJsonObject &params);
    static bool isSessionDestructiveLabel(const QString &label);

    // Identifies dependency-chain cascades excluded from circuit breaker counting (Review-7 #5).
    static bool isDependencyChainBlock(const QString &reasonCode, const QString &detail = QString());
};

} // namespace wv
