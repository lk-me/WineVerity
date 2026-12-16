#pragma once

#include "probe/control_probe.h"

#include <QImage>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace wv {

struct PrivacyCheckResult {
    bool safeToSend = true;
    QString blockReason;
    QStringList matchedSignals;
};

// Local privacy & sensitive-data gate executed BEFORE any prompt, log excerpt,
// control tree, or screenshot is sent to an external or local AI model (Section 5.3).
class PrivacyGuard {
public:
    static QString redactText(const QString &input);
    static QJsonObject redactJson(const QJsonObject &obj);

    // Checks window title, control tree, and optional OCR text for login/password/payment/OTP UI.
    static PrivacyCheckResult checkScreenContext(const QString &windowTitle,
                                                 const ControlTreeSnapshot *controls = nullptr,
                                                 const QString &ocrExcerpt = QString());

    // Masks sensitive rectangles on a copy of the frame (solid dark box + [REDACTED]).
    static QImage redactImageRegions(const QImage &frame,
                                     const QList<QRect> &sensitiveRects,
                                     const QPoint &frameOrigin = QPoint(0, 0));
};

} // namespace wv
