#pragma once

#include <QByteArray>
#include <QImage>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <atomic>
#include <memory>

class QTcpSocket;

namespace wv {

// Pure-Qt5 RFB 3.8 (VNC) client with zero external libvncclient dependency
// (keeps Debian 10 GLIBC <= 2.28 and cross-architecture LoongArch/ARM64 packaging clean).
// Supports SecurityType None (1) and VncAuth (2, RFC 6143 bit-reversed DES ECB),
// Raw / CopyRect / DesktopSize framebuffer updates, pointer events, key events, and ClientCutText.
class RfbClient {
public:
    RfbClient();
    ~RfbClient();

    RfbClient(const RfbClient &) = delete;
    RfbClient &operator=(const RfbClient &) = delete;

    bool connectToHost(const QString &host,
                       quint16 port,
                       const QString &password = QString(),
                       int timeoutMs = 8000,
                       QString *errorOut = nullptr,
                       const std::atomic<bool> *cancelFlag = nullptr);

    void disconnect();
    bool isConnected() const;

    QSize framebufferSize() const { return m_fbSize; }
    QString serverName() const { return m_serverName; }
    int protocolMinorVersion() const { return m_minorVersion; }

    // Requests a framebuffer update and returns the latest full RGB32 image.
    bool captureFramebuffer(QImage *outImage,
                            bool incremental = false,
                            int timeoutMs = 6000,
                            QString *errorOut = nullptr,
                            const std::atomic<bool> *cancelFlag = nullptr);

    // Dispatches RFB PointerEvent (buttonMask bit0=left, bit1=middle, bit2=right).
    bool sendPointerEvent(int x, int y, quint8 buttonMask, QString *errorOut = nullptr);
    bool sendClick(int x, int y, int button = 1, QString *errorOut = nullptr);

    // Dispatches RFB KeyEvent (X11 keysym) and convenience combo / text helpers.
    bool sendKeyEvent(quint32 keysym, bool down, QString *errorOut = nullptr);
    bool sendKeyCombo(const QStringList &keys,
                      QString *errorOut = nullptr,
                      const std::atomic<bool> *cancelFlag = nullptr);
    bool sendClientCutText(const QString &text, QString *errorOut = nullptr);
    bool sendText(const QString &text,
                  QString *errorOut = nullptr,
                  const std::atomic<bool> *cancelFlag = nullptr);

    // RFC 6143 VncAuth 16-byte challenge encryption (56-bit DES ECB with bit-reversed key bytes).
    static QByteArray desEncryptVncChallenge(const QByteArray &challenge16, const QString &password);
    // Maps logical key names ("Ctrl", "Alt", "Return", "F12", "A", ...) to X11 keysyms.
    static quint32 keyNameToKeysym(const QString &keyName);

private:
    bool readExact(QByteArray *out, int nBytes, int timeoutMs, QString *errorOut,
                   const std::atomic<bool> *cancelFlag = nullptr);
    bool writeAll(const QByteArray &data, int timeoutMs, QString *errorOut);
    bool sendPixelFormatAndEncodings(QString *errorOut);

    std::unique_ptr<QTcpSocket> m_socket;
    QSize m_fbSize;
    QString m_serverName;
    int m_minorVersion = 0;
    QImage m_framebuffer;
};

} // namespace wv
