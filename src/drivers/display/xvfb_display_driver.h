#pragma once

#include "display_driver.h"

#include <QProcess>

struct xcb_connection_t;

namespace wv {

class XvfbDisplayDriver : public IDisplayDriver {
public:
    explicit XvfbDisplayDriver(QString workDir);
    ~XvfbDisplayDriver() override;

    QString driverName() const override { return QStringLiteral("headless_xvfb"); }
    QStringList capabilities() const override;
    QString displayName() const override { return m_display; }
    QString xauthFile() const override { return m_xauthPath; }

    bool start(int width, int height, QString *errorOut) override;
    void stop() override;
    bool isRunning() const override;

    QList<WindowInfo> listWindows() override;
    QImage captureWindow(quint64 windowId) override;
    QImage captureScreen() override;
    QImage captureRegion(const QRect &rect) override;

    bool pingWindow(quint64 windowId, int timeoutMs, int *elapsedMsOut = nullptr) override;
    bool closeWindow(quint64 windowId) override;
    bool activateWindow(quint64 windowId) override;
    quint64 activeWindow() override;
    bool resizeWindow(quint64 windowId, int width, int height) override;

    bool sendKeySym(quint32 keysym) override;
    bool sendKeyDown(quint32 keysym) override;
    bool sendKeyUp(quint32 keysym) override;
    bool sendAsciiChar(QChar ch) override;
    bool sendUnicodeText(const QString &text,
                         quint64 targetWindowId,
                         const std::atomic<bool> *cancelFlag = nullptr) override;
    bool supportsClipboard() const override;
    bool setClipboardText(const QString &text) override;
    QString getClipboardText() override;
    bool sendClick(int x, int y, int button = 1) override;
    bool movePointer(int x, int y) override;
    void releaseAllKeys() override;

    QList<PopupWindowInfo> listOverrideRedirectPopups() override;
#if defined(WINEVERITY_HAS_XCB) && !WINEVERITY_HAS_XCB
    bool supportsPopupObservation() const override { return false; }
#else
    bool supportsPopupObservation() const override { return true; }
#endif

protected:
    bool prepareXauthAndPipe(int pipeFds[2], QString *errorOut);
    bool finishServerStartup(int pipeReadFd, QString *errorOut);
    bool createXauthCookie(const QString &dispNum, QString *errorOut);
    bool connectXcb(QString *errorOut);
    QString queryWindowTitle(quint32 win);
    QString queryWindowClass(quint32 win);
    void queryWindowProtocols(quint32 win, bool *supportsPing, bool *supportsDelete);
    quint32 internAtom(const char *name);
    quint8 keysymToKeycode(quint32 keysym);
    quint8 keysymToKeycodeWithShift(quint32 keysym, bool *needShiftOut);

    QString m_workDir;
    QString m_display;
    QString m_xauthPath;
    int m_width = 1280;
    int m_height = 800;

    QProcess m_xvfb;
    QProcess m_openbox;
    QProcess m_clipboardOwner;
    xcb_connection_t *m_conn = nullptr;
    void *m_ewmh = nullptr;
    quint32 m_rootWin = 0;
    QList<quint8> m_pressedKeycodes;
};

} // namespace wv
