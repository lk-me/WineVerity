#pragma once

#include <QImage>
#include <QList>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <atomic>

namespace wv {

struct WindowInfo {
    quint64 windowId = 0;
    qint64 pid = -1;
    QString title;
    QString wmClass;
    QRect geometry;
    bool supportsPing = false;
    bool supportsDelete = false;
    quint64 transientFor = 0;
    QString windowType; // e.g. "normal", "dialog", "utility", "splash", "toolbar"
};

struct PopupWindowInfo {
    quint64 windowId = 0;
    QRect geometry;
    QString wmClass;
    qint64 pid = -1;
    quint64 transientFor = 0;
    QString windowType; // e.g. "popup_menu", "dropdown_menu", "menu", "tooltip", "notification", "unknown"
    QString title;
    QString menuLabel;
    QStringList menuItems;
};

struct KeyComboResult {
    bool ok = false;
    QString reasonCode;
    QString detail;
    QStringList sentEvents; // Ordered audit trace, e.g. ["DOWN:Alt", "DOWN:F", "UP:F", "UP:Alt"]
};

struct FrameBlankAnalysis {
    bool valid = false;
    bool isBlank = true;
    bool mostlyWhite = false;
    bool mostlyBlack = false;
    double dominantColorRatio = 1.0;
    double lumaStdDev = 0.0;
};

class IDisplayDriver {
public:
    virtual ~IDisplayDriver() = default;

    virtual QString driverName() const = 0;
    virtual QStringList capabilities() const = 0;
    virtual QString displayName() const = 0;
    virtual QString xauthFile() const = 0;

    virtual bool start(int width, int height, QString *errorOut) = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;

    virtual QList<WindowInfo> listWindows() = 0;
    virtual QImage captureWindow(quint64 windowId) = 0;
    virtual QImage captureScreen() = 0;
    virtual QImage captureRegion(const QRect &rect);

    virtual bool pingWindow(quint64 windowId, int timeoutMs, int *elapsedMsOut = nullptr) = 0;
    virtual bool closeWindow(quint64 windowId) = 0;
    virtual bool activateWindow(quint64 windowId) = 0;
    virtual quint64 activeWindow() { return 0; }
    virtual bool resizeWindow(quint64 windowId, int width, int height) {
        Q_UNUSED(windowId);
        Q_UNUSED(width);
        Q_UNUSED(height);
        return false;
    }

    virtual bool sendKeySym(quint32 keysym) = 0;
    virtual bool sendKeyDown(quint32 keysym) { Q_UNUSED(keysym); return false; }
    virtual bool sendKeyUp(quint32 keysym) { Q_UNUSED(keysym); return false; }
    virtual bool sendAsciiChar(QChar ch);
    virtual bool sendUnicodeText(const QString &text,
                                 quint64 targetWindowId,
                                 const std::atomic<bool> *cancelFlag = nullptr) {
        Q_UNUSED(text);
        Q_UNUSED(targetWindowId);
        Q_UNUSED(cancelFlag);
        return false;
    }
    virtual bool sendText(const QString &text,
                          quint64 targetWindowId,
                          const std::atomic<bool> *cancelFlag = nullptr);
    virtual QString lastTextInputMode() const { return m_lastTextInputMode; }
    virtual bool supportsClipboard() const { return false; }
    virtual bool setClipboardText(const QString &text) { Q_UNUSED(text); return false; }
    virtual QString getClipboardText() { return {}; }
    virtual bool sendClick(int x, int y, int button = 1) = 0;
    virtual bool movePointer(int x, int y) {
        Q_UNUSED(x);
        Q_UNUSED(y);
        return false;
    }
    virtual void releaseAllKeys() = 0;

    virtual QList<PopupWindowInfo> listOverrideRedirectPopups() { return {}; }
    virtual bool supportsPopupObservation() const { return false; }

    KeyComboResult sendKeyCombo(const QStringList &keys,
                                quint64 targetWindowId,
                                const std::atomic<bool> *cancelFlag = nullptr);

    static bool keyNameToKeySym(const QString &keyName, quint32 *keysymOut);
    static bool isModifierKeyName(const QString &keyName);
    static FrameBlankAnalysis analyzeBlankness(const QImage &image);

protected:
    QString m_lastTextInputMode = QStringLiteral("unknown");
};

} // namespace wv
