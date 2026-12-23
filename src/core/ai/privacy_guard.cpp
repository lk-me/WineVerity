#include "ai/privacy_guard.h"

#include <QColor>
#include <QJsonArray>
#include <QPainter>
#include <QRegularExpression>

namespace wv {

namespace {

bool isSensitiveKeyName(const QString &key) {
    const QString k = key.toLower();
    static const QStringList kNames = {
        QStringLiteral("password"), QStringLiteral("passwd"), QStringLiteral("pwd"),
        QStringLiteral("secret"), QStringLiteral("token"), QStringLiteral("api_key"),
        QStringLiteral("apikey"), QStringLiteral("authorization"), QStringLiteral("cookie"),
        QStringLiteral("credential"), QStringLiteral("session_id"), QStringLiteral("private_key")
    };
    for (const QString &s : kNames) {
        if (k.contains(s)) return true;
    }
    return false;
}

QJsonValue redactJsonValue(const QJsonValue &v) {
    if (v.isString()) {
        return PrivacyGuard::redactText(v.toString());
    }
    if (v.isObject()) {
        return PrivacyGuard::redactJson(v.toObject());
    }
    if (v.isArray()) {
        QJsonArray out;
        for (const QJsonValue &el : v.toArray()) {
            out.append(redactJsonValue(el));
        }
        return out;
    }
    return v;
}

} // namespace

QString PrivacyGuard::redactText(const QString &input) {
    if (input.isEmpty()) return input;
    QString s = input;

    // Mask Bearer / sk-* / ghp_* API tokens
    static const QRegularExpression bearerRe(QStringLiteral("(Bearer\\s+)[A-Za-z0-9._\\-+/=]{8,}"),
                                             QRegularExpression::CaseInsensitiveOption);
    s.replace(bearerRe, QStringLiteral("\\1[REDACTED_TOKEN]"));

    static const QRegularExpression apiKeyRe(QStringLiteral("\\b(sk|ghp|gho|AIza)[A-Za-z0-9_\\-]{12,}\\b"));
    s.replace(apiKeyRe, QStringLiteral("[REDACTED_KEY]"));

    // Mask key=value / key:value password/secret/token pairs
    static const QRegularExpression kvSecretRe(
        QStringLiteral("((?:password|passwd|pwd|secret|token|api[_-]?key|cookie)\\s*[:=]\\s*)([^\\s,;\"'&]+)"),
        QRegularExpression::CaseInsensitiveOption);
    s.replace(kvSecretRe, QStringLiteral("\\1[REDACTED]"));

    // Mask email addresses
    static const QRegularExpression emailRe(QStringLiteral("\\b[A-Za-z0-9._%+\\-]+@[A-Za-z0-9.\\-]+\\.[A-Za-z]{2,}\\b"));
    s.replace(emailRe, QStringLiteral("[REDACTED_EMAIL]"));

    // Mask 11-digit Chinese mobile numbers
    static const QRegularExpression phoneRe(QStringLiteral("\\b1[3-9]\\d{9}\\b"));
    s.replace(phoneRe, QStringLiteral("[REDACTED_PHONE]"));

    // Mask local Linux/Windows home usernames in file paths
    static const QRegularExpression linuxHomeRe(QStringLiteral("(/home/)([^/\\s]+)"));
    s.replace(linuxHomeRe, QStringLiteral("\\1[REDACTED_USER]"));
    static const QRegularExpression winUserRe(QStringLiteral("(C:\\\\users\\\\)([^\\\\\\s]+)"),
                                              QRegularExpression::CaseInsensitiveOption);
    s.replace(winUserRe, QStringLiteral("\\1[REDACTED_USER]"));

    return s;
}

QJsonObject PrivacyGuard::redactJson(const QJsonObject &obj) {
    QJsonObject out;
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        if (isSensitiveKeyName(it.key())) {
            out.insert(it.key(), QStringLiteral("[REDACTED]"));
        } else {
            out.insert(it.key(), redactJsonValue(it.value()));
        }
    }
    return out;
}

PrivacyCheckResult PrivacyGuard::checkScreenContext(const QString &windowTitle,
                                                    const ControlTreeSnapshot *controls,
                                                    const QString &ocrExcerpt) {
    PrivacyCheckResult res;
    const QString titleLow = windowTitle.toLower();
    const QString ocrLow = ocrExcerpt.toLower();

    // Window titles explicitly naming a login/auth/payment dialog always block outbound vision/AI
    static const QStringList kSensitiveTitlePhrases = {
        QStringLiteral("sign in"), QStringLiteral("log in"), QStringLiteral("login"),
        QStringLiteral("password"), QStringLiteral("verification code"), QStringLiteral("captcha"),
        QStringLiteral("two-factor"), QStringLiteral("2fa"), QStringLiteral("credit card"),
        QStringLiteral("payment"), QStringLiteral("checkout"),
        QStringLiteral("登录"), QStringLiteral("密码"), QStringLiteral("验证码"),
        QStringLiteral("身份验证"), QStringLiteral("扫码登录"), QStringLiteral("支付"),
        QStringLiteral("付款"), QStringLiteral("银行卡")
    };
    for (const QString &kw : kSensitiveTitlePhrases) {
        if (titleLow.contains(kw)) {
            res.matchedSignals.append(QStringLiteral("title:%1").arg(kw));
        }
    }

    // OCR body check focuses on genuine credential/QR-login/payment forms so a harmless corner
    // "立即登录" button on a normal document workspace/hub does not falsely disable vision for the whole run.
    static const QStringList kSensitiveOcrPhrases = {
        QStringLiteral("password"), QStringLiteral("verification code"), QStringLiteral("captcha"),
        QStringLiteral("two-factor"), QStringLiteral("2fa"), QStringLiteral("credit card"),
        QStringLiteral("payment"), QStringLiteral("checkout"),
        QStringLiteral("密码"), QStringLiteral("验证码"), QStringLiteral("身份验证"),
        QStringLiteral("扫码登录"), QStringLiteral("微信扫码"), QStringLiteral("登录一下"),
        QStringLiteral("账号登录"), QStringLiteral("手机登录"), QStringLiteral("支付"),
        QStringLiteral("付款"), QStringLiteral("银行卡")
    };
    for (const QString &kw : kSensitiveOcrPhrases) {
        if (ocrLow.contains(kw)) {
            res.matchedSignals.append(QStringLiteral("ocr:%1").arg(kw));
        }
    }

    if (controls && controls->valid && controls->hasAnySensitiveControl()) {
        res.matchedSignals.append(QStringLiteral("control:sensitive_field"));
    }

    if (!res.matchedSignals.isEmpty()) {
        res.safeToSend = false;
        res.blockReason = QStringLiteral("SENSITIVE_UI_DETECTED (%1)")
                              .arg(res.matchedSignals.join(QStringLiteral(", ")));
    }
    return res;
}

QImage PrivacyGuard::redactImageRegions(const QImage &frame,
                                        const QList<QRect> &sensitiveRects,
                                        const QPoint &frameOrigin) {
    if (frame.isNull() || sensitiveRects.isEmpty()) return frame;
    QImage out = frame.convertToFormat(QImage::Format_RGB32);
    QPainter p(&out);
    const QRect bounds = out.rect();
    for (const QRect &r : sensitiveRects) {
        const QRect local = r.translated(-frameOrigin).intersected(bounds);
        if (!local.isEmpty()) {
            // Solid dark mask + red border without QFont/drawText so headless QCoreApplication CLI never aborts
            p.fillRect(local, QColor(16, 16, 20));
            p.setPen(QColor(220, 80, 80));
            p.drawRect(local.adjusted(0, 0, -1, -1));
        }
    }
    return out;
}

} // namespace wv
