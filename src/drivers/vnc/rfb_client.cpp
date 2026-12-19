#include "vnc/rfb_client.h"

#include <QElapsedTimer>
#include <QTcpSocket>
#include <QThread>
#include <QtEndian>

#include <algorithm>
#include <array>
#include <cstring>

namespace wv {

namespace {

// Self-contained RFC 6143 / FIPS 46-3 single-block DES ECB implementation for VncAuth (SecurityType 2).
// VncAuth reverses the bit order within each of the 8 password bytes before standard DES key schedule.
quint8 reverseBits8(quint8 b) {
    quint8 r = 0;
    for (int i = 0; i < 8; ++i) {
        r = static_cast<quint8>((r << 1) | ((b >> i) & 1u));
    }
    return r;
}

quint64 permuteBits(quint64 input, int inWidth, const int *table, int outWidth) {
    quint64 out = 0;
    for (int i = 0; i < outWidth; ++i) {
        const int shift = inWidth - table[i];
        out = (out << 1) | ((input >> shift) & 1ULL);
    }
    return out;
}

quint32 rotl28(quint32 val, int shift) {
    val &= 0x0FFFFFFFu;
    return ((val << shift) | (val >> (28 - shift))) & 0x0FFFFFFFu;
}

quint64 desEncryptBlock(quint64 block, quint64 key64) {
    static constexpr int kIP[64] = {
        58,50,42,34,26,18,10,2, 60,52,44,36,28,20,12,4,
        62,54,46,38,30,22,14,6, 64,56,48,40,32,24,16,8,
        57,49,41,33,25,17,9,1,  59,51,43,35,27,19,11,3,
        61,53,45,37,29,21,13,5, 63,55,47,39,31,23,15,7
    };
    static constexpr int kFP[64] = {
        40,8,48,16,56,24,64,32, 39,7,47,15,55,23,63,31,
        38,6,46,14,54,22,62,30, 37,5,45,13,53,21,61,29,
        36,4,44,12,52,20,60,28, 35,3,43,11,51,19,59,27,
        34,2,42,10,50,18,58,26, 33,1,41,9,49,17,57,25
    };
    static constexpr int kPC1[56] = {
        57,49,41,33,25,17,9,  1,58,50,42,34,26,18,
        10,2,59,51,43,35,27,  19,11,3,60,52,44,36,
        63,55,47,39,31,23,15, 7,62,54,46,38,30,22,
        14,6,61,53,45,37,29,  21,13,5,28,20,12,4
    };
    static constexpr int kPC2[48] = {
        14,17,11,24,1,5,  3,28,15,6,21,10,
        23,19,12,4,26,8,  16,7,27,20,13,2,
        41,52,31,37,47,55, 30,40,51,45,33,48,
        44,49,39,56,34,53, 46,42,50,36,29,32
    };
    static constexpr int kShifts[16] = {1,1,2,2,2,2,2,2,1,2,2,2,2,2,2,1};
    static constexpr int kE[48] = {
        32,1,2,3,4,5,     4,5,6,7,8,9,
        8,9,10,11,12,13,  12,13,14,15,16,17,
        16,17,18,19,20,21, 20,21,22,23,24,25,
        24,25,26,27,28,29, 28,29,30,31,32,1
    };
    static constexpr int kP[32] = {
        16,7,20,21,29,12,28,17, 1,15,23,26,5,18,31,10,
        2,8,24,14,32,27,3,9,    19,13,30,6,22,11,4,25
    };
    static constexpr quint8 kS[8][64] = {
        {14,4,13,1,2,15,11,8,3,10,6,12,5,9,0,7, 0,15,7,4,14,2,13,1,10,6,12,11,9,5,3,8,
         4,1,14,8,13,6,2,11,15,12,9,7,3,10,5,0, 15,12,8,2,4,9,1,7,5,11,3,14,10,0,6,13},
        {15,1,8,14,6,11,3,4,9,7,2,13,12,0,5,10, 3,13,4,7,15,2,8,14,12,0,1,10,6,9,11,5,
         0,14,7,11,10,4,13,1,5,8,12,6,9,3,2,15, 13,8,10,1,3,15,4,2,11,6,7,12,0,5,14,9},
        {10,0,9,14,6,3,15,5,1,13,12,7,11,4,2,8, 13,7,0,9,3,4,6,10,2,8,5,14,12,11,15,1,
         13,6,4,9,8,15,3,0,11,1,2,12,5,10,14,7, 1,10,13,0,6,9,8,7,4,15,14,3,11,5,2,12},
        {7,13,14,3,0,6,9,10,1,2,8,5,11,12,4,15, 13,8,11,5,6,15,0,3,4,7,2,12,1,10,14,9,
         10,6,9,0,12,11,7,13,15,1,3,14,5,2,8,4, 3,15,0,6,10,1,13,8,9,4,5,11,12,7,2,14},
        {2,12,4,1,7,10,11,6,8,5,3,15,13,0,14,9, 14,11,2,12,4,7,13,1,5,0,15,10,3,9,8,6,
         4,2,1,11,10,13,7,8,15,9,12,5,6,3,0,14, 11,8,12,7,1,14,2,13,6,15,0,9,10,4,5,3},
        {12,1,10,15,9,2,6,8,0,13,3,4,14,7,5,11, 10,15,4,2,7,12,9,5,6,1,13,14,0,11,3,8,
         9,14,15,5,2,8,12,3,7,0,4,10,1,13,11,6, 4,3,2,12,9,5,15,10,11,14,1,7,6,0,8,13},
        {4,11,2,14,15,0,8,13,3,12,9,7,5,10,6,1, 13,0,11,7,4,9,1,10,14,3,5,12,2,15,8,6,
         1,4,11,13,12,3,7,14,10,15,6,8,0,5,9,2, 6,11,13,8,1,4,10,7,9,5,0,15,14,2,3,12},
        {13,2,8,4,6,15,11,1,10,9,3,14,5,0,12,7, 1,15,13,8,10,3,7,4,12,5,6,11,0,14,9,2,
         7,11,4,1,9,12,14,2,0,6,10,13,15,3,5,8, 2,1,14,7,4,10,8,13,15,12,9,0,3,5,6,11}
    };

    const quint64 kp = permuteBits(key64, 64, kPC1, 56);
    quint32 c = static_cast<quint32>((kp >> 28) & 0x0FFFFFFFULL);
    quint32 d = static_cast<quint32>(kp & 0x0FFFFFFFULL);
    std::array<quint64, 16> subkeys{};
    for (int r = 0; r < 16; ++r) {
        c = rotl28(c, kShifts[r]);
        d = rotl28(d, kShifts[r]);
        const quint64 cd = (static_cast<quint64>(c) << 28) | static_cast<quint64>(d);
        subkeys[static_cast<size_t>(r)] = permuteBits(cd, 56, kPC2, 48);
    }

    const quint64 ip = permuteBits(block, 64, kIP, 64);
    quint32 left = static_cast<quint32>((ip >> 32) & 0xFFFFFFFFULL);
    quint32 right = static_cast<quint32>(ip & 0xFFFFFFFFULL);

    for (int r = 0; r < 16; ++r) {
        const quint64 er = permuteBits(static_cast<quint64>(right), 32, kE, 48) ^ subkeys[static_cast<size_t>(r)];
        quint32 sOut = 0;
        for (int b = 0; b < 8; ++b) {
            const quint8 six = static_cast<quint8>((er >> (42 - b * 6)) & 0x3Fu);
            const int row = ((six & 0x20u) >> 4) | (six & 0x01u);
            const int col = (six >> 1) & 0x0Fu;
            sOut = (sOut << 4) | kS[b][row * 16 + col];
        }
        const quint32 f = static_cast<quint32>(permuteBits(static_cast<quint64>(sOut), 32, kP, 32));
        const quint32 nextRight = left ^ f;
        left = right;
        right = nextRight;
    }

    const quint64 preOut = (static_cast<quint64>(right) << 32) | static_cast<quint64>(left);
    return permuteBits(preOut, 64, kFP, 64);
}

quint16 readU16BE(const uchar *p) {
    return static_cast<quint16>((static_cast<quint16>(p[0]) << 8) | static_cast<quint16>(p[1]));
}

quint32 readU32BE(const uchar *p) {
    return (static_cast<quint32>(p[0]) << 24)
         | (static_cast<quint32>(p[1]) << 16)
         | (static_cast<quint32>(p[2]) << 8)
         | static_cast<quint32>(p[3]);
}

void appendU16BE(QByteArray *buf, quint16 v) {
    buf->append(static_cast<char>((v >> 8) & 0xFF));
    buf->append(static_cast<char>(v & 0xFF));
}

void appendU32BE(QByteArray *buf, quint32 v) {
    buf->append(static_cast<char>((v >> 24) & 0xFF));
    buf->append(static_cast<char>((v >> 16) & 0xFF));
    buf->append(static_cast<char>((v >> 8) & 0xFF));
    buf->append(static_cast<char>(v & 0xFF));
}

constexpr int kMaxFbWidth = 8192;
constexpr int kMaxFbHeight = 8192;
constexpr qint64 kMaxRectBytes = 64LL * 1024LL * 1024LL;

} // namespace

RfbClient::RfbClient() = default;
RfbClient::~RfbClient() { disconnect(); }

QByteArray RfbClient::desEncryptVncChallenge(const QByteArray &challenge16, const QString &password) {
    if (challenge16.size() != 16) return {};
    const QByteArray pwdUtf8 = password.toUtf8();
    quint64 key64 = 0;
    for (int i = 0; i < 8; ++i) {
        const quint8 rawByte = (i < pwdUtf8.size()) ? static_cast<quint8>(pwdUtf8.at(i)) : 0u;
        key64 = (key64 << 8) | static_cast<quint64>(reverseBits8(rawByte));
    }

    QByteArray out(16, '\0');
    for (int blk = 0; blk < 2; ++blk) {
        quint64 plain = 0;
        for (int i = 0; i < 8; ++i) {
            plain = (plain << 8) | static_cast<quint8>(challenge16.at(blk * 8 + i));
        }
        const quint64 enc = desEncryptBlock(plain, key64);
        for (int i = 0; i < 8; ++i) {
            out[blk * 8 + i] = static_cast<char>((enc >> (56 - i * 8)) & 0xFFu);
        }
    }
    return out;
}

quint32 RfbClient::keyNameToKeysym(const QString &keyName) {
    const QString k = keyName.trimmed();
    if (k.isEmpty()) return 0;
    if (k.compare(QLatin1String("Ctrl"), Qt::CaseInsensitive) == 0
        || k.compare(QLatin1String("Control"), Qt::CaseInsensitive) == 0) return 0xFFE3u; // XK_Control_L
    if (k.compare(QLatin1String("Alt"), Qt::CaseInsensitive) == 0) return 0xFFE9u;        // XK_Alt_L
    if (k.compare(QLatin1String("Shift"), Qt::CaseInsensitive) == 0) return 0xFFE1u;      // XK_Shift_L
    if (k.compare(QLatin1String("Super"), Qt::CaseInsensitive) == 0
        || k.compare(QLatin1String("Win"), Qt::CaseInsensitive) == 0) return 0xFFEBu;     // XK_Super_L
    if (k.compare(QLatin1String("Return"), Qt::CaseInsensitive) == 0
        || k.compare(QLatin1String("Enter"), Qt::CaseInsensitive) == 0) return 0xFF0Du;   // XK_Return
    if (k.compare(QLatin1String("Escape"), Qt::CaseInsensitive) == 0
        || k.compare(QLatin1String("Esc"), Qt::CaseInsensitive) == 0) return 0xFF1Bu;     // XK_Escape
    if (k.compare(QLatin1String("Tab"), Qt::CaseInsensitive) == 0) return 0xFF09u;        // XK_Tab
    if (k.compare(QLatin1String("BackSpace"), Qt::CaseInsensitive) == 0
        || k.compare(QLatin1String("Backspace"), Qt::CaseInsensitive) == 0) return 0xFF08u;
    if (k.compare(QLatin1String("Delete"), Qt::CaseInsensitive) == 0
        || k.compare(QLatin1String("Del"), Qt::CaseInsensitive) == 0) return 0xFFFFu;
    if (k.compare(QLatin1String("Space"), Qt::CaseInsensitive) == 0) return 0x0020u;
    if (k.compare(QLatin1String("Home"), Qt::CaseInsensitive) == 0) return 0xFF50u;
    if (k.compare(QLatin1String("Left"), Qt::CaseInsensitive) == 0) return 0xFF51u;
    if (k.compare(QLatin1String("Up"), Qt::CaseInsensitive) == 0) return 0xFF52u;
    if (k.compare(QLatin1String("Right"), Qt::CaseInsensitive) == 0) return 0xFF53u;
    if (k.compare(QLatin1String("Down"), Qt::CaseInsensitive) == 0) return 0xFF54u;
    if (k.compare(QLatin1String("PageUp"), Qt::CaseInsensitive) == 0) return 0xFF55u;
    if (k.compare(QLatin1String("PageDown"), Qt::CaseInsensitive) == 0) return 0xFF56u;
    if (k.compare(QLatin1String("End"), Qt::CaseInsensitive) == 0) return 0xFF57u;
    if (k.compare(QLatin1String("Insert"), Qt::CaseInsensitive) == 0) return 0xFF63u;
    if (k.size() >= 2 && (k[0] == QLatin1Char('F') || k[0] == QLatin1Char('f'))) {
        bool ok = false;
        const int fnum = k.mid(1).toInt(&ok);
        if (ok && fnum >= 1 && fnum <= 12) {
            return static_cast<quint32>(0xFFBEu + static_cast<quint32>(fnum - 1)); // XK_F1..XK_F12
        }
    }
    if (k.size() == 1) {
        const uint cp = k.at(0).unicode();
        if (cp >= 0x20u && cp <= 0x7Eu) return cp;
        return 0x01000000u | cp; // X11 Unicode keysym
    }
    return 0;
}

bool RfbClient::isConnected() const {
    return m_socket && m_socket->state() == QAbstractSocket::ConnectedState;
}

void RfbClient::disconnect() {
    if (m_socket) {
        if (m_socket->state() != QAbstractSocket::UnconnectedState) {
            m_socket->disconnectFromHost();
            if (m_socket->state() != QAbstractSocket::UnconnectedState) {
                m_socket->abort();
            }
        }
        m_socket.reset();
    }
    m_fbSize = QSize();
    m_serverName.clear();
    m_minorVersion = 0;
    m_framebuffer = QImage();
}

bool RfbClient::readExact(QByteArray *out, int nBytes, int timeoutMs, QString *errorOut,
                          const std::atomic<bool> *cancelFlag) {
    if (out) out->clear();
    if (nBytes < 0 || !m_socket) {
        if (errorOut) *errorOut = QStringLiteral("RFB readExact invalid state");
        return false;
    }
    if (nBytes == 0) return true;

    QByteArray buf;
    buf.reserve(nBytes);
    QElapsedTimer timer;
    timer.start();
    while (buf.size() < nBytes) {
        if (cancelFlag && cancelFlag->load()) {
            if (errorOut) *errorOut = QStringLiteral("RFB read cancelled");
            return false;
        }
        const int need = nBytes - buf.size();
        const QByteArray chunk = m_socket->read(need);
        if (!chunk.isEmpty()) {
            buf.append(chunk);
            continue;
        }
        const int rem = std::max(0, timeoutMs - static_cast<int>(timer.elapsed()));
        if (rem <= 0) {
            if (errorOut) *errorOut = QStringLiteral("RFB timed out waiting for %1 byte(s) (got %2)").arg(nBytes).arg(buf.size());
            return false;
        }
        const int slice = std::min(rem, 200);
        if (!m_socket->waitForReadyRead(slice)) {
            if (m_socket->state() != QAbstractSocket::ConnectedState && m_socket->bytesAvailable() == 0) {
                if (errorOut) *errorOut = QStringLiteral("RFB connection closed by peer: %1").arg(m_socket->errorString());
                return false;
            }
        }
    }
    if (out) *out = buf;
    return true;
}

bool RfbClient::writeAll(const QByteArray &data, int timeoutMs, QString *errorOut) {
    if (!isConnected()) {
        if (errorOut) *errorOut = QStringLiteral("RFB socket not connected");
        return false;
    }
    qint64 totalWritten = 0;
    QElapsedTimer timer;
    timer.start();
    while (totalWritten < data.size()) {
        const qint64 n = m_socket->write(data.constData() + totalWritten, data.size() - totalWritten);
        if (n < 0) {
            if (errorOut) *errorOut = QStringLiteral("RFB write failed: %1").arg(m_socket->errorString());
            return false;
        }
        totalWritten += n;
        if (m_socket->bytesToWrite() > 0) {
            const int rem = std::max(1, timeoutMs - static_cast<int>(timer.elapsed()));
            if (!m_socket->waitForBytesWritten(rem)) {
                if (errorOut) *errorOut = QStringLiteral("RFB write timed out: %1").arg(m_socket->errorString());
                return false;
            }
        }
    }
    return true;
}

bool RfbClient::connectToHost(const QString &host,
                              quint16 port,
                              const QString &password,
                              int timeoutMs,
                              QString *errorOut,
                              const std::atomic<bool> *cancelFlag) {
    if (errorOut) errorOut->clear();
    disconnect();

    if (host.trimmed().isEmpty() || port == 0) {
        if (errorOut) *errorOut = QStringLiteral("Invalid VNC host/port (%1:%2)").arg(host).arg(port);
        return false;
    }

    m_socket = std::make_unique<QTcpSocket>();
    m_socket->connectToHost(host.trimmed(), port);
    if (!m_socket->waitForConnected(std::max(500, timeoutMs))) {
        if (errorOut) *errorOut = QStringLiteral("VNC connect to %1:%2 failed: %3")
                                      .arg(host).arg(port).arg(m_socket->errorString());
        disconnect();
        return false;
    }

    // 1. ProtocolVersion handshake (12 bytes: "RFB 003.008\n")
    QByteArray verBytes;
    if (!readExact(&verBytes, 12, timeoutMs, errorOut, cancelFlag)) {
        disconnect();
        return false;
    }
    if (!verBytes.startsWith("RFB ")) {
        if (errorOut) *errorOut = QStringLiteral("Invalid RFB server banner: %1").arg(QString::fromLatin1(verBytes.trimmed()));
        disconnect();
        return false;
    }
    const int srvMinor = verBytes.mid(8, 3).toInt();
    m_minorVersion = (srvMinor >= 8) ? 8 : ((srvMinor >= 7) ? 7 : 3);
    const QByteArray clientVer = QStringLiteral("RFB 003.00%1\n").arg(m_minorVersion).toLatin1();
    if (!writeAll(clientVer, timeoutMs, errorOut)) {
        disconnect();
        return false;
    }

    // 2. Security negotiation (RFB 3.7/3.8 security types list vs RFB 3.3 single u32)
    quint8 chosenSec = 0;
    if (m_minorVersion >= 7) {
        QByteArray cntByte;
        if (!readExact(&cntByte, 1, timeoutMs, errorOut, cancelFlag)) {
            disconnect();
            return false;
        }
        const quint8 numTypes = static_cast<quint8>(cntByte.at(0));
        if (numTypes == 0) {
            QByteArray rLen;
            QString reason = QStringLiteral("server offered 0 security types");
            if (readExact(&rLen, 4, timeoutMs, nullptr, cancelFlag)) {
                const quint32 len = std::min<quint32>(readU32BE(reinterpret_cast<const uchar *>(rLen.constData())), 4096u);
                QByteArray rTxt;
                if (len > 0 && readExact(&rTxt, static_cast<int>(len), timeoutMs, nullptr, cancelFlag)) {
                    reason = QString::fromUtf8(rTxt);
                }
            }
            if (errorOut) *errorOut = QStringLiteral("RFB handshake rejected: %1").arg(reason);
            disconnect();
            return false;
        }
        QByteArray types;
        if (!readExact(&types, static_cast<int>(numTypes), timeoutMs, errorOut, cancelFlag)) {
            disconnect();
            return false;
        }
        bool hasNone = false;
        bool hasVncAuth = false;
        for (int i = 0; i < types.size(); ++i) {
            const quint8 t = static_cast<quint8>(types.at(i));
            if (t == 1) hasNone = true;
            else if (t == 2) hasVncAuth = true;
        }
        if (hasNone && password.isEmpty()) chosenSec = 1;
        else if (hasVncAuth && !password.isEmpty()) chosenSec = 2;
        else if (hasNone) chosenSec = 1;
        else if (hasVncAuth) chosenSec = 2;
        else {
            if (errorOut) *errorOut = QStringLiteral("VNC server does not support None(1) or VncAuth(2)");
            disconnect();
            return false;
        }
        QByteArray secChoice(1, static_cast<char>(chosenSec));
        if (!writeAll(secChoice, timeoutMs, errorOut)) {
            disconnect();
            return false;
        }
    } else {
        QByteArray sec33;
        if (!readExact(&sec33, 4, timeoutMs, errorOut, cancelFlag)) {
            disconnect();
            return false;
        }
        const quint32 secType = readU32BE(reinterpret_cast<const uchar *>(sec33.constData()));
        if (secType != 1u && secType != 2u) {
            if (errorOut) *errorOut = QStringLiteral("RFB 3.3 unsupported security type: %1").arg(secType);
            disconnect();
            return false;
        }
        chosenSec = static_cast<quint8>(secType);
    }

    if (chosenSec == 2) {
        QByteArray challenge;
        if (!readExact(&challenge, 16, timeoutMs, errorOut, cancelFlag)) {
            disconnect();
            return false;
        }
        const QByteArray resp = desEncryptVncChallenge(challenge, password);
        if (resp.size() != 16 || !writeAll(resp, timeoutMs, errorOut)) {
            disconnect();
            return false;
        }
    }

    // SecurityResult (RFB 3.8 always sends SecurityResult; 3.3/3.7 sends it for VncAuth)
    if (m_minorVersion >= 8 || chosenSec == 2) {
        QByteArray secRes;
        if (!readExact(&secRes, 4, timeoutMs, errorOut, cancelFlag)) {
            disconnect();
            return false;
        }
        const quint32 status = readU32BE(reinterpret_cast<const uchar *>(secRes.constData()));
        if (status != 0u) {
            QString reason = QStringLiteral("authentication failed");
            if (m_minorVersion >= 8) {
                QByteArray rLen;
                if (readExact(&rLen, 4, timeoutMs, nullptr, cancelFlag)) {
                    const quint32 len = std::min<quint32>(readU32BE(reinterpret_cast<const uchar *>(rLen.constData())), 4096u);
                    QByteArray rTxt;
                    if (len > 0 && readExact(&rTxt, static_cast<int>(len), timeoutMs, nullptr, cancelFlag)) {
                        reason = QString::fromUtf8(rTxt);
                    }
                }
            }
            if (errorOut) *errorOut = QStringLiteral("VNC SecurityResult failed: %1").arg(reason);
            disconnect();
            return false;
        }
    }

    // 3. ClientInit (shared-flag = 1)
    if (!writeAll(QByteArray(1, '\x01'), timeoutMs, errorOut)) {
        disconnect();
        return false;
    }

    // 4. ServerInit (24 bytes header + name-length bytes)
    QByteArray srvInit;
    if (!readExact(&srvInit, 24, timeoutMs, errorOut, cancelFlag)) {
        disconnect();
        return false;
    }
    const uchar *hdr = reinterpret_cast<const uchar *>(srvInit.constData());
    const int fbW = static_cast<int>(readU16BE(hdr + 0));
    const int fbH = static_cast<int>(readU16BE(hdr + 2));
    const quint32 nameLen = readU32BE(hdr + 20);
    if (fbW <= 0 || fbH <= 0 || fbW > kMaxFbWidth || fbH > kMaxFbHeight) {
        if (errorOut) *errorOut = QStringLiteral("Invalid VNC framebuffer dimensions: %1x%2").arg(fbW).arg(fbH);
        disconnect();
        return false;
    }
    if (nameLen > 65536u) {
        if (errorOut) *errorOut = QStringLiteral("VNC server desktop name length too large: %1").arg(nameLen);
        disconnect();
        return false;
    }
    if (nameLen > 0) {
        QByteArray nameBytes;
        if (!readExact(&nameBytes, static_cast<int>(nameLen), timeoutMs, errorOut, cancelFlag)) {
            disconnect();
            return false;
        }
        m_serverName = QString::fromUtf8(nameBytes);
    }

    m_fbSize = QSize(fbW, fbH);
    m_framebuffer = QImage(m_fbSize, QImage::Format_RGB32);
    m_framebuffer.fill(Qt::black);

    if (!sendPixelFormatAndEncodings(errorOut)) {
        disconnect();
        return false;
    }
    return true;
}

bool RfbClient::sendPixelFormatAndEncodings(QString *errorOut) {
    // SetPixelFormat (msg type 0): 32bpp, depth 24, little-endian, truecolor BGRA (matches QImage::Format_RGB32 on LE)
    QByteArray pf;
    pf.reserve(20);
    pf.append(static_cast<char>(0)); // message-type = SetPixelFormat
    pf.append(3, '\0');              // padding
    pf.append(static_cast<char>(32)); // bits-per-pixel
    pf.append(static_cast<char>(24)); // depth
    pf.append(static_cast<char>(0));  // big-endian-flag = 0 (little-endian)
    pf.append(static_cast<char>(1));  // true-colour-flag = 1
    appendU16BE(&pf, 255);            // red-max
    appendU16BE(&pf, 255);            // green-max
    appendU16BE(&pf, 255);            // blue-max
    pf.append(static_cast<char>(16)); // red-shift
    pf.append(static_cast<char>(8));  // green-shift
    pf.append(static_cast<char>(0));  // blue-shift
    pf.append(3, '\0');               // padding
    if (!writeAll(pf, 3000, errorOut)) return false;

    // SetEncodings (msg type 2): Raw (0), CopyRect (1), DesktopSize (-223)
    QByteArray enc;
    enc.reserve(16);
    enc.append(static_cast<char>(2)); // message-type = SetEncodings
    enc.append(static_cast<char>(0)); // padding
    appendU16BE(&enc, 3);             // number-of-encodings
    appendU32BE(&enc, 0u);            // Raw
    appendU32BE(&enc, 1u);            // CopyRect
    appendU32BE(&enc, static_cast<quint32>(-223)); // DesktopSize pseudo-encoding
    return writeAll(enc, 3000, errorOut);
}

bool RfbClient::captureFramebuffer(QImage *outImage,
                                   bool incremental,
                                   int timeoutMs,
                                   QString *errorOut,
                                   const std::atomic<bool> *cancelFlag) {
    if (outImage) *outImage = QImage();
    if (errorOut) errorOut->clear();
    if (!isConnected() || !m_fbSize.isValid()) {
        if (errorOut) *errorOut = QStringLiteral("RFB client not connected");
        return false;
    }

    // Send FramebufferUpdateRequest (msg type 3)
    QByteArray req;
    req.reserve(10);
    req.append(static_cast<char>(3));
    req.append(static_cast<char>(incremental ? 1 : 0));
    appendU16BE(&req, 0);
    appendU16BE(&req, 0);
    appendU16BE(&req, static_cast<quint16>(m_fbSize.width()));
    appendU16BE(&req, static_cast<quint16>(m_fbSize.height()));
    if (!writeAll(req, timeoutMs, errorOut)) return false;

    QElapsedTimer timer;
    timer.start();
    while (true) {
        const int rem = std::max(0, timeoutMs - static_cast<int>(timer.elapsed()));
        if (rem <= 0) {
            if (errorOut) *errorOut = QStringLiteral("Timed out waiting for RFB FramebufferUpdate");
            return false;
        }
        QByteArray msgTypeByte;
        if (!readExact(&msgTypeByte, 1, rem, errorOut, cancelFlag)) return false;
        const quint8 msgType = static_cast<quint8>(msgTypeByte.at(0));

        if (msgType == 0) {
            // FramebufferUpdate: 1 byte padding + u16 numRectangles
            QByteArray hdr;
            if (!readExact(&hdr, 3, rem, errorOut, cancelFlag)) return false;
            const quint16 numRects = readU16BE(reinterpret_cast<const uchar *>(hdr.constData() + 1));
            for (quint16 r = 0; r < numRects; ++r) {
                QByteArray rhdr;
                if (!readExact(&rhdr, 12, rem, errorOut, cancelFlag)) return false;
                const uchar *rp = reinterpret_cast<const uchar *>(rhdr.constData());
                const int rx = static_cast<int>(readU16BE(rp + 0));
                const int ry = static_cast<int>(readU16BE(rp + 2));
                const int rw = static_cast<int>(readU16BE(rp + 4));
                const int rh = static_cast<int>(readU16BE(rp + 6));
                const qint32 encoding = static_cast<qint32>(readU32BE(rp + 8));

                if (encoding == -223) {
                    // DesktopSize pseudo-encoding
                    if (rw <= 0 || rh <= 0 || rw > kMaxFbWidth || rh > kMaxFbHeight) {
                        if (errorOut) *errorOut = QStringLiteral("Invalid DesktopSize resize %1x%2").arg(rw).arg(rh);
                        return false;
                    }
                    m_fbSize = QSize(rw, rh);
                    m_framebuffer = QImage(m_fbSize, QImage::Format_RGB32);
                    m_framebuffer.fill(Qt::black);
                    continue;
                }

                // Overflow-safe bounds check against current framebuffer dimensions
                if (rx < 0 || ry < 0 || rw <= 0 || rh <= 0
                    || rx > m_fbSize.width() || rw > m_fbSize.width() - rx
                    || ry > m_fbSize.height() || rh > m_fbSize.height() - ry) {
                    if (errorOut) {
                        *errorOut = QStringLiteral("RFB rectangle (%1,%2 %3x%4) out of bounds (%5x%6)")
                                        .arg(rx).arg(ry).arg(rw).arg(rh)
                                        .arg(m_fbSize.width()).arg(m_fbSize.height());
                    }
                    return false;
                }

                if (encoding == 0) {
                    // Raw 32-bit BGRA pixels
                    const qint64 needBytes = static_cast<qint64>(rw) * static_cast<qint64>(rh) * 4LL;
                    if (needBytes <= 0 || needBytes > kMaxRectBytes) {
                        if (errorOut) *errorOut = QStringLiteral("RFB Raw rect byte count %1 exceeds limit").arg(needBytes);
                        return false;
                    }
                    QByteArray pix;
                    if (!readExact(&pix, static_cast<int>(needBytes), rem, errorOut, cancelFlag)) return false;
                    const uchar *src = reinterpret_cast<const uchar *>(pix.constData());
                    const int rowBytes = rw * 4;
                    for (int y = 0; y < rh; ++y) {
                        uchar *dst = m_framebuffer.scanLine(ry + y) + rx * 4;
                        std::memcpy(dst, src + static_cast<qint64>(y) * rowBytes, static_cast<size_t>(rowBytes));
                    }
                } else if (encoding == 1) {
                    // CopyRect: 4 bytes src-x, src-y
                    QByteArray cr;
                    if (!readExact(&cr, 4, rem, errorOut, cancelFlag)) return false;
                    const uchar *cp = reinterpret_cast<const uchar *>(cr.constData());
                    const int sx = static_cast<int>(readU16BE(cp + 0));
                    const int sy = static_cast<int>(readU16BE(cp + 2));
                    if (sx < 0 || sy < 0 || sx > m_fbSize.width() || rw > m_fbSize.width() - sx
                        || sy > m_fbSize.height() || rh > m_fbSize.height() - sy) {
                        if (errorOut) *errorOut = QStringLiteral("RFB CopyRect source (%1,%2) out of bounds").arg(sx).arg(sy);
                        return false;
                    }
                    const QImage patch = m_framebuffer.copy(sx, sy, rw, rh);
                    for (int y = 0; y < rh; ++y) {
                        std::memcpy(m_framebuffer.scanLine(ry + y) + rx * 4,
                                    patch.constScanLine(y),
                                    static_cast<size_t>(rw) * 4u);
                    }
                } else {
                    if (errorOut) *errorOut = QStringLiteral("Unsupported RFB rectangle encoding: %1").arg(encoding);
                    return false;
                }
            }
            if (outImage) *outImage = m_framebuffer.copy();
            return true;
        } else if (msgType == 1) {
            // SetColourMapEntries: 1 pad + u16 first + u16 count + count*6 bytes
            QByteArray hdr;
            if (!readExact(&hdr, 5, rem, errorOut, cancelFlag)) return false;
            const quint16 count = readU16BE(reinterpret_cast<const uchar *>(hdr.constData() + 3));
            QByteArray skip;
            if (count > 0 && !readExact(&skip, static_cast<int>(count) * 6, rem, errorOut, cancelFlag)) return false;
        } else if (msgType == 2) {
            // Bell (0 payload bytes)
            continue;
        } else if (msgType == 3) {
            // ServerCutText: 3 pad + u32 length + text
            QByteArray hdr;
            if (!readExact(&hdr, 7, rem, errorOut, cancelFlag)) return false;
            const quint32 len = readU32BE(reinterpret_cast<const uchar *>(hdr.constData() + 3));
            if (len > static_cast<quint32>(kMaxRectBytes)) {
                if (errorOut) *errorOut = QStringLiteral("RFB ServerCutText exceeds limit: %1").arg(len);
                return false;
            }
            QByteArray skip;
            if (len > 0 && !readExact(&skip, static_cast<int>(len), rem, errorOut, cancelFlag)) return false;
        } else {
            if (errorOut) *errorOut = QStringLiteral("Unexpected RFB server message type: %1").arg(msgType);
            return false;
        }
    }
}

bool RfbClient::sendPointerEvent(int x, int y, quint8 buttonMask, QString *errorOut) {
    if (!isConnected()) {
        if (errorOut) *errorOut = QStringLiteral("RFB not connected");
        return false;
    }
    const int cx = std::clamp(x, 0, std::max(0, m_fbSize.width() - 1));
    const int cy = std::clamp(y, 0, std::max(0, m_fbSize.height() - 1));
    QByteArray pkt;
    pkt.reserve(6);
    pkt.append(static_cast<char>(5)); // PointerEvent
    pkt.append(static_cast<char>(buttonMask));
    appendU16BE(&pkt, static_cast<quint16>(cx));
    appendU16BE(&pkt, static_cast<quint16>(cy));
    return writeAll(pkt, 3000, errorOut);
}

bool RfbClient::sendClick(int x, int y, int button, QString *errorOut) {
    const quint8 mask = (button == 2) ? 0x02u : ((button == 3) ? 0x04u : 0x01u);
    if (!sendPointerEvent(x, y, 0x00u, errorOut)) return false;
    QThread::msleep(15);
    if (!sendPointerEvent(x, y, mask, errorOut)) return false;
    QThread::msleep(35);
    return sendPointerEvent(x, y, 0x00u, errorOut);
}

bool RfbClient::sendKeyEvent(quint32 keysym, bool down, QString *errorOut) {
    if (!isConnected()) {
        if (errorOut) *errorOut = QStringLiteral("RFB not connected");
        return false;
    }
    QByteArray pkt;
    pkt.reserve(8);
    pkt.append(static_cast<char>(4)); // KeyEvent
    pkt.append(static_cast<char>(down ? 1 : 0));
    pkt.append(2, '\0');              // padding
    appendU32BE(&pkt, keysym);
    return writeAll(pkt, 3000, errorOut);
}

bool RfbClient::sendKeyCombo(const QStringList &keys,
                             QString *errorOut,
                             const std::atomic<bool> *cancelFlag) {
    if (errorOut) errorOut->clear();
    QList<quint32> syms;
    for (const QString &k : keys) {
        const quint32 sym = keyNameToKeysym(k);
        if (sym == 0) {
            if (errorOut) *errorOut = QStringLiteral("Unsupported RFB key name: '%1'").arg(k);
            return false;
        }
        syms.append(sym);
    }
    if (syms.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Empty RFB key combo");
        return false;
    }
    QList<quint32> pressed;
    for (quint32 sym : syms) {
        if (cancelFlag && cancelFlag->load()) {
            for (int i = pressed.size() - 1; i >= 0; --i) (void)sendKeyEvent(pressed[i], false, nullptr);
            if (errorOut) *errorOut = QStringLiteral("RFB key combo cancelled");
            return false;
        }
        if (!sendKeyEvent(sym, true, errorOut)) {
            for (int i = pressed.size() - 1; i >= 0; --i) (void)sendKeyEvent(pressed[i], false, nullptr);
            return false;
        }
        pressed.append(sym);
        QThread::msleep(15);
    }
    QThread::msleep(25);
    bool releaseOk = true;
    for (int i = pressed.size() - 1; i >= 0; --i) {
        if (!sendKeyEvent(pressed[i], false, releaseOk ? errorOut : nullptr)) {
            releaseOk = false;
        }
        QThread::msleep(10);
    }
    return releaseOk;
}

bool RfbClient::sendClientCutText(const QString &text, QString *errorOut) {
    if (!isConnected()) {
        if (errorOut) *errorOut = QStringLiteral("RFB not connected");
        return false;
    }
    const QByteArray latin = text.toLatin1();
    QByteArray pkt;
    pkt.reserve(8 + latin.size());
    pkt.append(static_cast<char>(6)); // ClientCutText
    pkt.append(3, '\0');
    appendU32BE(&pkt, static_cast<quint32>(latin.size()));
    pkt.append(latin);
    return writeAll(pkt, 3000, errorOut);
}

bool RfbClient::sendText(const QString &text,
                         QString *errorOut,
                         const std::atomic<bool> *cancelFlag) {
    if (errorOut) errorOut->clear();
    if (!isConnected()) {
        if (errorOut) *errorOut = QStringLiteral("RFB not connected");
        return false;
    }
    for (const QChar ch : text) {
        if (cancelFlag && cancelFlag->load()) {
            if (errorOut) *errorOut = QStringLiteral("RFB text input cancelled");
            return false;
        }
        const uint cp = ch.unicode();
        quint32 sym = 0;
        if (cp == '\n' || cp == '\r') sym = 0xFF0Du;
        else if (cp == '\t') sym = 0xFF09u;
        else if (cp >= 0x20u && cp <= 0x7Eu) sym = cp;
        else sym = 0x01000000u | cp;
        if (!sendKeyEvent(sym, true, errorOut) || !sendKeyEvent(sym, false, errorOut)) {
            return false;
        }
        QThread::msleep(8);
    }
    return true;
}

} // namespace wv
