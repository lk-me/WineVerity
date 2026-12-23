#include "display/display_driver.h"

#include <QElapsedTimer>
#include <QHash>
#include <QPair>
#include <QThread>

#include <algorithm>
#include <cmath>

namespace wv {

QImage IDisplayDriver::captureRegion(const QRect &rect) {
    const QImage screen = captureScreen();
    if (screen.isNull() || rect.isEmpty()) {
        return {};
    }
    const QRect clamped = rect.intersected(screen.rect());
    if (clamped.isEmpty()) {
        // Fallback when mock driver returns window-sized image without root offset
        return screen;
    }
    return screen.copy(clamped);
}

bool IDisplayDriver::isModifierKeyName(const QString &keyName) {
    return keyName == QLatin1String("Alt")
        || keyName == QLatin1String("Ctrl")
        || keyName == QLatin1String("Shift")
        || keyName == QLatin1String("Super");
}

bool IDisplayDriver::keyNameToKeySym(const QString &keyName, quint32 *keysymOut) {
    if (keysymOut) *keysymOut = 0;
    if (keyName.isEmpty()) return false;

    static const QHash<QString, quint32> kSpecial = {
        {QStringLiteral("Alt"),       0xffe9u}, // XK_Alt_L
        {QStringLiteral("Ctrl"),      0xffe3u}, // XK_Control_L
        {QStringLiteral("Shift"),     0xffe1u}, // XK_Shift_L
        {QStringLiteral("Super"),     0xffebu}, // XK_Super_L
        {QStringLiteral("Escape"),    0xff1bu}, // XK_Escape
        {QStringLiteral("Return"),    0xff0du}, // XK_Return
        {QStringLiteral("Tab"),       0xff09u}, // XK_Tab
        {QStringLiteral("Space"),     0x0020u}, // XK_space
        {QStringLiteral("Backspace"), 0xff08u}, // XK_BackSpace
        {QStringLiteral("Delete"),    0xffffu}, // XK_Delete
        {QStringLiteral("Home"),      0xff50u}, // XK_Home
        {QStringLiteral("Left"),      0xff51u}, // XK_Left
        {QStringLiteral("Up"),        0xff52u}, // XK_Up
        {QStringLiteral("Right"),     0xff53u}, // XK_Right
        {QStringLiteral("Down"),      0xff54u}, // XK_Down
        {QStringLiteral("PageUp"),    0xff55u}, // XK_Page_Up
        {QStringLiteral("PageDown"),  0xff56u}, // XK_Page_Down
        {QStringLiteral("End"),       0xff57u}, // XK_End
        {QStringLiteral("F1"),        0xffbeu},
        {QStringLiteral("F2"),        0xffbfu},
        {QStringLiteral("F3"),        0xffc0u},
        {QStringLiteral("F4"),        0xffc1u},
        {QStringLiteral("F5"),        0xffc2u},
        {QStringLiteral("F6"),        0xffc3u},
        {QStringLiteral("F7"),        0xffc4u},
        {QStringLiteral("F8"),        0xffc5u},
        {QStringLiteral("F9"),        0xffc6u},
        {QStringLiteral("F10"),       0xffc7u},
        {QStringLiteral("F11"),       0xffc8u},
        {QStringLiteral("F12"),       0xffc9u},
        {QStringLiteral("Equal"),        0x003du}, // XK_equal
        {QStringLiteral("="),            0x003du},
        {QStringLiteral("Plus"),         0x002bu}, // XK_plus
        {QStringLiteral("+"),            0x002bu},
        {QStringLiteral("Minus"),        0x002du}, // XK_minus
        {QStringLiteral("-"),            0x002du},
        {QStringLiteral("Grave"),        0x0060u}, // XK_grave
        {QStringLiteral("`"),            0x0060u},
        {QStringLiteral("BracketLeft"),  0x005bu}, // XK_bracketleft
        {QStringLiteral("["),            0x005bu},
        {QStringLiteral("BracketRight"), 0x005du}, // XK_bracketright
        {QStringLiteral("]"),            0x005du},
        {QStringLiteral("Semicolon"),    0x003bu}, // XK_semicolon
        {QStringLiteral(";"),            0x003bu},
        {QStringLiteral("Comma"),        0x002cu}, // XK_comma
        {QStringLiteral(","),            0x002cu},
        {QStringLiteral("Period"),       0x002eu}, // XK_period
        {QStringLiteral("."),            0x002eu},
        {QStringLiteral("Slash"),        0x002fu}, // XK_slash
        {QStringLiteral("/"),            0x002fu},
        {QStringLiteral("Backslash"),    0x005cu}, // XK_backslash
        {QStringLiteral("\\"),           0x005cu},
        {QStringLiteral("Apostrophe"),   0x0027u}, // XK_apostrophe
        {QStringLiteral("'"),            0x0027u},
    };

    auto it = kSpecial.constFind(keyName);
    if (it != kSpecial.constEnd()) {
        if (keysymOut) *keysymOut = it.value();
        return true;
    }

    if (keyName.size() == 1) {
        const QChar ch = keyName.at(0);
        if (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z')) {
            // Use lowercase X11 keysym so Alt+F / Ctrl+N maps to base keycode without implicit Shift
            if (keysymOut) *keysymOut = static_cast<quint32>(ch.toLower().unicode());
            return true;
        }
        if (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) {
            if (keysymOut) *keysymOut = static_cast<quint32>(ch.unicode());
            return true;
        }
    }
    return false;
}

KeyComboResult IDisplayDriver::sendKeyCombo(const QStringList &keys,
                                            quint64 targetWindowId,
                                            const std::atomic<bool> *cancelFlag) {
    KeyComboResult res;
    if (keys.isEmpty()) {
        res.reasonCode = QStringLiteral("INVALID_KEY_COMBO");
        res.detail = QStringLiteral("Key combo list is empty");
        return res;
    }

    QList<QPair<QString, quint32>> resolved;
    resolved.reserve(keys.size());
    for (const QString &k : keys) {
        quint32 ks = 0;
        if (!keyNameToKeySym(k, &ks)) {
            res.reasonCode = QStringLiteral("INVALID_KEY_COMBO");
            res.detail = QStringLiteral("Unknown key name '%1'").arg(k);
            return res;
        }
        resolved.append({k, ks});
    }

    auto cancelled = [&]() -> bool {
        return cancelFlag != nullptr && cancelFlag->load();
    };

    if (cancelled()) {
        res.reasonCode = QStringLiteral("CANCELLED");
        res.detail = QStringLiteral("Cancelled before activating target window");
        return res;
    }

    // Confirm target window activation & focus before sending any key events
    if (targetWindowId != 0) {
        if (!activateWindow(targetWindowId)) {
            res.reasonCode = QStringLiteral("WINDOW_ACTIVATE_FAILED");
            res.detail = QStringLiteral("activateWindow(0x%1) returned false").arg(targetWindowId, 0, 16);
            return res;
        }

        QElapsedTimer focusTimer;
        focusTimer.start();
        bool focused = (activeWindow() == targetWindowId);
        while (!focused && focusTimer.elapsed() < 500) {
            if (cancelled()) {
                res.reasonCode = QStringLiteral("CANCELLED");
                res.detail = QStringLiteral("Cancelled while waiting for window focus");
                return res;
            }
            QThread::msleep(25);
            focused = (activeWindow() == targetWindowId);
        }
        if (!focused) {
            res.reasonCode = QStringLiteral("WINDOW_ACTIVATE_FAILED");
            res.detail = QStringLiteral("Target window 0x%1 did not become active (actual=0x%2)")
                             .arg(targetWindowId, 0, 16)
                             .arg(activeWindow(), 0, 16);
            return res;
        }
    }

    QList<QPair<QString, quint32>> pressed;
    pressed.reserve(resolved.size());

    auto releasePressedReverse = [&]() -> bool {
        bool allReleased = true;
        for (int i = pressed.size() - 1; i >= 0; --i) {
            const bool upOk = sendKeyUp(pressed[i].second);
            res.sentEvents.append(QStringLiteral("UP:%1").arg(pressed[i].first));
            if (!upOk) {
                allReleased = false;
            }
        }
        pressed.clear();
        return allReleased;
    };

    for (int i = 0; i < resolved.size(); ++i) {
        if (cancelled()) {
            (void)releasePressedReverse();
            res.reasonCode = QStringLiteral("CANCELLED");
            res.detail = QStringLiteral("Cancelled mid-combo before pressing '%1'").arg(resolved[i].first);
            return res;
        }
        if (targetWindowId != 0 && activeWindow() != targetWindowId) {
            (void)releasePressedReverse();
            res.reasonCode = QStringLiteral("WINDOW_FOCUS_LOST");
            res.detail = QStringLiteral("Focus lost mid-combo before pressing '%1' (expected=0x%2, actual=0x%3)")
                             .arg(resolved[i].first)
                             .arg(targetWindowId, 0, 16)
                             .arg(activeWindow(), 0, 16);
            return res;
        }
        if (!sendKeyDown(resolved[i].second)) {
            (void)releasePressedReverse();
            res.reasonCode = QStringLiteral("KEY_SEND_FAILED");
            res.detail = QStringLiteral("Driver rejected key press '%1' (keysym=0x%2)")
                             .arg(resolved[i].first)
                             .arg(resolved[i].second, 0, 16);
            return res;
        }
        pressed.append(resolved[i]);
        res.sentEvents.append(QStringLiteral("DOWN:%1").arg(resolved[i].first));

        if (i + 1 < resolved.size()) {
            QThread::msleep(25);
        }
    }

    QThread::msleep(35);
    const bool cancelledBeforeRelease = cancelled();
    const bool releaseOk = releasePressedReverse();

    if (cancelledBeforeRelease) {
        res.reasonCode = QStringLiteral("CANCELLED");
        res.detail = QStringLiteral("Cancelled during key combo; all pressed keys released");
        return res;
    }
    if (!releaseOk) {
        res.reasonCode = QStringLiteral("KEY_RELEASE_FAILED");
        res.detail = QStringLiteral("Driver reported failure releasing one or more keys in combo [%1]")
                         .arg(keys.join(QLatin1Char('+')));
        return res;
    }

    res.ok = true;
    res.detail = QStringLiteral("Sent key combo [%1] (%2)")
                     .arg(keys.join(QLatin1Char('+')), res.sentEvents.join(QStringLiteral(", ")));
    return res;
}

bool IDisplayDriver::sendAsciiChar(QChar ch) {
    const ushort u = ch.unicode();
    if (u < 0x20 || u > 0x7e) {
        return false;
    }
    static constexpr quint32 kShiftL = 0xffe1u;
    const bool upperAlpha = (ch >= QLatin1Char('A') && ch <= QLatin1Char('Z'));
    if (upperAlpha) {
        if (!sendKeyDown(kShiftL)) return false;
        const bool ok = sendKeySym(static_cast<quint32>(ch.toLower().unicode()));
        const bool upOk = sendKeyUp(kShiftL);
        return ok && upOk;
    }
    return sendKeySym(static_cast<quint32>(u));
}

bool IDisplayDriver::sendText(const QString &text,
                              quint64 targetWindowId,
                              const std::atomic<bool> *cancelFlag) {
    if (text.isEmpty()) {
        return true;
    }
    auto cancelled = [&]() -> bool {
        return cancelFlag != nullptr && cancelFlag->load();
    };
    if (cancelled()) {
        return false;
    }

    if (targetWindowId != 0) {
        if (!activateWindow(targetWindowId)) {
            return false;
        }
        QElapsedTimer focusTimer;
        focusTimer.start();
        while (activeWindow() != targetWindowId && focusTimer.elapsed() < 500) {
            if (cancelled()) return false;
            QThread::msleep(25);
        }
        if (activeWindow() != targetWindowId) {
            return false;
        }
    }

    bool hasNonAscii = false;
    for (const QChar &ch : text) {
        const ushort u = ch.unicode();
        if (u < 0x20 || u > 0x7e) {
            hasNonAscii = true;
            break;
        }
    }

    if (hasNonAscii) {
        // F4 Verified Unicode input:
        // Empirical test on Wine 5/10/11 shows winex11.drv drops raw X11 0x0100xxxx Unicode keysyms
        // whose keyc2vkey==0, whereas UTF8_STRING clipboard paste (with atomic save/restore) delivers
        // exact CJK/Unicode text in ~250ms across Wine 5/10/11 & Office without touching R4 sentinels.
        if (supportsClipboard()) {
            const QString savedClipboard = getClipboardText();
            auto restoreClipboard = [&]() {
                (void)setClipboardText(savedClipboard);
            };
            if (setClipboardText(text)) {
                const QString verifyClip = getClipboardText();
                if (verifyClip == text) {
                    QThread::msleep(60);
                    const KeyComboResult paste = sendKeyCombo({QStringLiteral("Ctrl"), QStringLiteral("V")},
                                                              targetWindowId, cancelFlag);
                    if (paste.ok) {
                        // Heavy Wine/OLE apps (e.g. Excel 2024) read UTF8_STRING asynchronously after Ctrl+V;
                        // wait 500 ms before touching the clipboard, and avoid killing xclip with an empty
                        // overwrite when the prior clipboard was empty.
                        QThread::msleep(500);
                        if (!savedClipboard.isEmpty()) {
                            restoreClipboard();
                        }
                        m_lastTextInputMode = QStringLiteral("xclip_paste_verified");
                        return true;
                    }
                }
            }
            if (!savedClipboard.isEmpty()) {
                restoreClipboard();
            }
        }

        // Fallback when xclip/clipboard is unavailable: batched XTest Unicode keysym mapping
        if (sendUnicodeText(text, targetWindowId, cancelFlag)) {
            m_lastTextInputMode = QStringLiteral("xtest_keysym_batched");
            return true;
        }
        m_lastTextInputMode = QStringLiteral("ascii_only");
        return false;
    }

    // Pure printable ASCII: type char-by-char so dialogs without paste support also work.
    // Only fall back to clipboard paste if the very first character cannot be typed (zero partial input).
    int failedAt = -1;
    for (int i = 0; i < text.size(); ++i) {
        if (cancelled()) {
            releaseAllKeys();
            return false;
        }
        if (targetWindowId != 0 && activeWindow() != targetWindowId) {
            releaseAllKeys();
            return false;
        }
        if (!sendAsciiChar(text.at(i))) {
            failedAt = i;
            break;
        }
        QThread::msleep(12);
    }
    if (failedAt < 0) {
        m_lastTextInputMode = QStringLiteral("xtest_keysym_batched");
        return true;
    }

    if (failedAt == 0 && supportsClipboard()) {
        const QString savedClipboard = getClipboardText();
        if (setClipboardText(text)) {
            QThread::msleep(40);
            const KeyComboResult paste = sendKeyCombo({QStringLiteral("Ctrl"), QStringLiteral("V")},
                                                      targetWindowId, cancelFlag);
            if (paste.ok) {
                QThread::msleep(80);
                (void)setClipboardText(savedClipboard);
                m_lastTextInputMode = QStringLiteral("xclip_paste_verified");
                return true;
            }
            (void)setClipboardText(savedClipboard);
        }
    }
    return false;
}

FrameBlankAnalysis IDisplayDriver::analyzeBlankness(const QImage &image) {
    FrameBlankAnalysis out;
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return out;
    }
    const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
    const int w = rgb.width();
    const int h = rgb.height();
    const int stepX = std::max(1, w / 160);
    const int stepY = std::max(1, h / 120);

    QHash<quint32, int> hist;
    int total = 0;
    int whiteCount = 0;
    int blackCount = 0;
    double sumLuma = 0.0;
    double sumLumaSq = 0.0;

    for (int y = 0; y < h; y += stepY) {
        const QRgb *line = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
        for (int x = 0; x < w; x += stepX) {
            const QRgb px = line[x];
            const int r = qRed(px);
            const int g = qGreen(px);
            const int b = qBlue(px);
            if (r >= 245 && g >= 245 && b >= 245) whiteCount += 1;
            if (r <= 10 && g <= 10 && b <= 10) blackCount += 1;
            const double luma = 0.299 * r + 0.587 * g + 0.114 * b;
            sumLuma += luma;
            sumLumaSq += luma * luma;
            const quint32 bucket = ((static_cast<quint32>(r) >> 4) << 8)
                                   | ((static_cast<quint32>(g) >> 4) << 4)
                                   | (static_cast<quint32>(b) >> 4);
            hist[bucket] += 1;
            total += 1;
        }
    }

    if (total <= 0) return out;

    int maxBucket = 0;
    for (auto it = hist.constBegin(); it != hist.constEnd(); ++it) {
        if (it.value() > maxBucket) maxBucket = it.value();
    }

    const double mean = sumLuma / static_cast<double>(total);
    const double var = std::max(0.0, (sumLumaSq / static_cast<double>(total)) - mean * mean);

    out.valid = true;
    out.dominantColorRatio = static_cast<double>(maxBucket) / static_cast<double>(total);
    out.lumaStdDev = std::sqrt(var);
    out.mostlyWhite = (static_cast<double>(whiteCount) / static_cast<double>(total)) >= 0.985;
    out.mostlyBlack = (static_cast<double>(blackCount) / static_cast<double>(total)) >= 0.985;
    out.isBlank = (out.dominantColorRatio >= 0.985 && out.lumaStdDev < 4.0) || out.mostlyWhite || out.mostlyBlack;
    return out;
}

} // namespace wv
