#pragma once

#include <QImage>
#include <QJsonObject>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <atomic>
#include <memory>

namespace wv {

enum class WindowsAdapterType {
    DirectVnc,
    Qemu,
    VirtualBox,
    Vmware
};

QString toString(WindowsAdapterType t);
bool parseWindowsAdapterType(const QString &s, WindowsAdapterType *out);

struct WindowsTargetConfig {
    WindowsAdapterType adapterType = WindowsAdapterType::DirectVnc;

    // VNC / RFB connection (used by all 4 adapters for live interactive screen & input)
    QString vncHost = QStringLiteral("127.0.0.1");
    quint16 vncPort = 5900;
    QString vncPassword;

    // QEMU QMP & QEMU Guest Agent sockets (Unix socket path OR "tcp:host:port")
    QString qmpEndpoint;
    QString qgaEndpoint;

    // VirtualBox VM name/UUID or VMware .vmx file path
    QString vmIdentifier;
    QString snapshotName;

    // Optional guest credentials & paths (VirtualBox guestcontrol / VMware vmrun / QEMU QGA)
    QString guestUser;
    QString guestPassword;
    QString guestWorkDir = QStringLiteral("C:\\WineVerity");
    QString guestExePath;
    QStringList guestExeArgs;

    // Optional Windows helper agent HTTP URL (e.g. http://192.168.122.50:18765) for Win32 UIA & process telemetry
    QString winAgentUrl;

    // Explicit binary overrides (primarily for testing / custom installations)
    QString vboxManagePath;
    QString vmrunPath;

    int connectTimeoutMs = 8000;
    int commandTimeoutMs = 20000;

    QJsonObject toJson() const;
    static WindowsTargetConfig fromJson(const QJsonObject &o);
};

// Explicitly declared & preflight-verified capabilities of a Windows target adapter (ARCHITECTURE.md §4.7.2).
// Pure visual VNC MUST NEVER claim processTelemetry or windowControlTree without a live agent.
struct WindowsCapabilities {
    WindowsAdapterType adapterType = WindowsAdapterType::DirectVnc;
    bool reachable = false;
    bool vncDisplay = false;
    bool keyboardMouse = false;
    bool snapshotRevert = false;
    bool fileTransfer = false;
    bool guestExec = false;
    bool windowControlTree = false;
    bool processTelemetry = false;

    QSize screenSize;
    QString desktopName;
    QString qmpStatus;
    bool qgaResponsive = false;
    QStringList missingReasons;
    QString summary;

    QJsonObject toJson() const;
};

class IWindowsTargetAdapter {
public:
    virtual ~IWindowsTargetAdapter() = default;

    virtual WindowsAdapterType adapterType() const = 0;
    virtual QString adapterName() const = 0;
    virtual const WindowsTargetConfig &config() const = 0;

    // Independently probes every capability (VNC, snapshot, file transfer, guest exec, optional agent).
    virtual bool preflight(WindowsCapabilities *outCaps,
                           QString *errorOut = nullptr,
                           const std::atomic<bool> *cancelFlag = nullptr) = 0;

    virtual bool revertSnapshot(const QString &snapshotName,
                                QString *errorOut = nullptr,
                                const std::atomic<bool> *cancelFlag = nullptr) = 0;

    virtual bool pushFile(const QString &localPath,
                          const QString &guestPath,
                          QString *errorOut = nullptr,
                          const std::atomic<bool> *cancelFlag = nullptr) = 0;

    virtual bool pullFile(const QString &guestPath,
                          const QString &localPath,
                          QString *errorOut = nullptr,
                          const std::atomic<bool> *cancelFlag = nullptr) = 0;

    virtual bool launchGuestProcess(const QString &guestExePath,
                                    const QStringList &args,
                                    qint64 *pidOut = nullptr,
                                    QString *errorOut = nullptr,
                                    const std::atomic<bool> *cancelFlag = nullptr) = 0;

    virtual bool captureScreen(QImage *outImage,
                               QString *errorOut = nullptr,
                               const std::atomic<bool> *cancelFlag = nullptr) = 0;

    virtual bool sendClick(int x, int y, int button = 1, QString *errorOut = nullptr) = 0;
    virtual bool sendKeyCombo(const QStringList &keys,
                              QString *errorOut = nullptr,
                              const std::atomic<bool> *cancelFlag = nullptr) = 0;
    virtual bool typeText(const QString &text,
                          QString *errorOut = nullptr,
                          const std::atomic<bool> *cancelFlag = nullptr) = 0;

    virtual void disconnect() = 0;
};

std::unique_ptr<IWindowsTargetAdapter> createWindowsTargetAdapter(const WindowsTargetConfig &cfg);

} // namespace wv
