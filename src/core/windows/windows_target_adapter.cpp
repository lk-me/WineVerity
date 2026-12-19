#include "windows/windows_target_adapter.h"

#include "vnc/rfb_client.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalSocket>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcess>
#include <QStandardPaths>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

#include <algorithm>

namespace wv {

QString toString(WindowsAdapterType t) {
    switch (t) {
    case WindowsAdapterType::DirectVnc:  return QStringLiteral("direct_vnc");
    case WindowsAdapterType::Qemu:       return QStringLiteral("qemu");
    case WindowsAdapterType::VirtualBox: return QStringLiteral("virtualbox");
    case WindowsAdapterType::Vmware:     return QStringLiteral("vmware");
    }
    return QStringLiteral("direct_vnc");
}

bool parseWindowsAdapterType(const QString &s, WindowsAdapterType *out) {
    if (!out) return false;
    const QString low = s.trimmed().toLower();
    if (low == QLatin1String("direct_vnc") || low == QLatin1String("vnc") || low == QLatin1String("directvnc")) {
        *out = WindowsAdapterType::DirectVnc;
        return true;
    }
    if (low == QLatin1String("qemu") || low == QLatin1String("kvm")) {
        *out = WindowsAdapterType::Qemu;
        return true;
    }
    if (low == QLatin1String("virtualbox") || low == QLatin1String("vbox")) {
        *out = WindowsAdapterType::VirtualBox;
        return true;
    }
    if (low == QLatin1String("vmware") || low == QLatin1String("vmrun")) {
        *out = WindowsAdapterType::Vmware;
        return true;
    }
    return false;
}

QJsonObject WindowsTargetConfig::toJson() const {
    QJsonArray argsArr;
    for (const QString &a : guestExeArgs) argsArr.append(a);
    return QJsonObject{
        {"adapter_type", toString(adapterType)},
        {"vnc_host", vncHost},
        {"vnc_port", static_cast<int>(vncPort)},
        {"has_vnc_password", !vncPassword.isEmpty()},
        {"qmp_endpoint", qmpEndpoint},
        {"qga_endpoint", qgaEndpoint},
        {"vm_identifier", vmIdentifier},
        {"snapshot_name", snapshotName},
        {"guest_user", guestUser},
        {"guest_work_dir", guestWorkDir},
        {"guest_exe_path", guestExePath},
        {"guest_exe_args", argsArr},
        {"win_agent_url", winAgentUrl},
        {"connect_timeout_ms", connectTimeoutMs},
        {"command_timeout_ms", commandTimeoutMs},
    };
}

WindowsTargetConfig WindowsTargetConfig::fromJson(const QJsonObject &o) {
    WindowsTargetConfig c;
    WindowsAdapterType t = WindowsAdapterType::DirectVnc;
    if (parseWindowsAdapterType(o.value(QLatin1String("adapter_type")).toString(), &t)) {
        c.adapterType = t;
    }
    c.vncHost = o.value(QLatin1String("vnc_host")).toString(QStringLiteral("127.0.0.1"));
    c.vncPort = static_cast<quint16>(o.value(QLatin1String("vnc_port")).toInt(5900));
    c.vncPassword = o.value(QLatin1String("vnc_password")).toString();
    c.qmpEndpoint = o.value(QLatin1String("qmp_endpoint")).toString();
    c.qgaEndpoint = o.value(QLatin1String("qga_endpoint")).toString();
    c.vmIdentifier = o.value(QLatin1String("vm_identifier")).toString();
    c.snapshotName = o.value(QLatin1String("snapshot_name")).toString();
    c.guestUser = o.value(QLatin1String("guest_user")).toString();
    c.guestPassword = o.value(QLatin1String("guest_password")).toString();
    c.guestWorkDir = o.value(QLatin1String("guest_work_dir")).toString(QStringLiteral("C:\\WineVerity"));
    c.guestExePath = o.value(QLatin1String("guest_exe_path")).toString();
    for (const QJsonValue &v : o.value(QLatin1String("guest_exe_args")).toArray()) {
        c.guestExeArgs.append(v.toString());
    }
    c.winAgentUrl = o.value(QLatin1String("win_agent_url")).toString();
    c.vboxManagePath = o.value(QLatin1String("vboxmanage_path")).toString();
    c.vmrunPath = o.value(QLatin1String("vmrun_path")).toString();
    c.connectTimeoutMs = o.value(QLatin1String("connect_timeout_ms")).toInt(8000);
    c.commandTimeoutMs = o.value(QLatin1String("command_timeout_ms")).toInt(20000);
    return c;
}

QJsonObject WindowsCapabilities::toJson() const {
    QJsonArray missArr;
    for (const QString &m : missingReasons) missArr.append(m);
    return QJsonObject{
        {"adapter_type", toString(adapterType)},
        {"reachable", reachable},
        {"vnc_display", vncDisplay},
        {"keyboard_mouse", keyboardMouse},
        {"snapshot_revert", snapshotRevert},
        {"file_transfer", fileTransfer},
        {"guest_exec", guestExec},
        {"window_control_tree", windowControlTree},
        {"process_telemetry", processTelemetry},
        {"screen_width", screenSize.width()},
        {"screen_height", screenSize.height()},
        {"desktop_name", desktopName},
        {"qmp_status", qmpStatus},
        {"qga_responsive", qgaResponsive},
        {"missing_reasons", missArr},
        {"summary", summary},
    };
}

namespace {

bool runExternalProcess(const QString &program,
                        const QStringList &args,
                        int timeoutMs,
                        QString *stdoutOut,
                        QString *stderrOut,
                        int *exitCodeOut,
                        QString *errorOut) {
    if (stdoutOut) stdoutOut->clear();
    if (stderrOut) stderrOut->clear();
    if (exitCodeOut) *exitCodeOut = -1;
    if (errorOut) errorOut->clear();

    QProcess p;
    p.start(program, args);
    if (!p.waitForStarted(std::min(5000, timeoutMs))) {
        if (errorOut) *errorOut = QStringLiteral("Failed to start '%1': %2").arg(program, p.errorString());
        return false;
    }
    if (!p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(1000);
        if (errorOut) *errorOut = QStringLiteral("Command '%1 %2' timed out after %3 ms")
                                      .arg(program, args.join(QLatin1Char(' '))).arg(timeoutMs);
        return false;
    }
    if (stdoutOut) *stdoutOut = QString::fromUtf8(p.readAllStandardOutput());
    if (stderrOut) *stderrOut = QString::fromUtf8(p.readAllStandardError());
    if (exitCodeOut) *exitCodeOut = p.exitCode();
    return (p.exitStatus() == QProcess::NormalExit && p.exitCode() == 0);
}

// Probes optional wv-win-agent HTTP endpoint (/health) for Windows UIA & process telemetry capabilities.
bool probeOptionalWinAgent(const QString &agentUrl,
                           int timeoutMs,
                           bool *hasControlTreeOut,
                           bool *hasTelemetryOut,
                           QString *detailOut) {
    if (hasControlTreeOut) *hasControlTreeOut = false;
    if (hasTelemetryOut) *hasTelemetryOut = false;
    if (detailOut) detailOut->clear();
    if (agentUrl.trimmed().isEmpty()) return false;

    QString base = agentUrl.trimmed();
    while (base.endsWith(QLatin1Char('/'))) base.chop(1);
    const QUrl url(base + QStringLiteral("/health"));
    if (!url.isValid()) {
        if (detailOut) *detailOut = QStringLiteral("Invalid win_agent_url: %1").arg(agentUrl);
        return false;
    }

    QNetworkAccessManager nam;
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("WineVerity-M3/0.2"));
    QEventLoop loop;
    QTimer timer;
    timer.setSingleShot(true);
    QNetworkReply *reply = nam.get(req);
    QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
    QObject::connect(reply, &QNetworkReply::finished, &loop, &QEventLoop::quit);
    timer.start(std::max(500, std::min(timeoutMs, 4000)));
    loop.exec();

    if (!reply->isFinished()) {
        reply->abort();
        reply->deleteLater();
        if (detailOut) *detailOut = QStringLiteral("win-agent /health timed out");
        return false;
    }
    const QByteArray body = reply->readAll();
    const bool ok = (reply->error() == QNetworkReply::NoError);
    reply->deleteLater();
    if (!ok) {
        if (detailOut) *detailOut = QStringLiteral("win-agent unreachable");
        return false;
    }
    const QJsonObject obj = QJsonDocument::fromJson(body).object();
    if (hasControlTreeOut) *hasControlTreeOut = obj.value(QLatin1String("window_control_tree")).toBool(true);
    if (hasTelemetryOut) *hasTelemetryOut = obj.value(QLatin1String("process_telemetry")).toBool(true);
    if (detailOut) *detailOut = QStringLiteral("win-agent ready");
    return true;
}

// Line-delimited JSON-RPC client for QEMU QMP and QEMU Guest Agent over Unix domain socket or tcp:host:port.
bool sendQemuJsonRpc(const QString &endpoint,
                     const QList<QJsonObject> &commands,
                     bool expectGreeting,
                     int timeoutMs,
                     QList<QJsonObject> *responsesOut,
                     QString *errorOut) {
    if (responsesOut) responsesOut->clear();
    if (errorOut) errorOut->clear();
    const QString ep = endpoint.trimmed();
    if (ep.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("QEMU socket endpoint is empty");
        return false;
    }

    std::unique_ptr<QIODevice> dev;
    std::unique_ptr<QLocalSocket> localSock;
    std::unique_ptr<QTcpSocket> tcpSock;

    if (ep.startsWith(QLatin1String("tcp:"), Qt::CaseInsensitive)) {
        const QString hostPort = ep.mid(4);
        const int colon = hostPort.lastIndexOf(QLatin1Char(':'));
        if (colon <= 0) {
            if (errorOut) *errorOut = QStringLiteral("Invalid tcp endpoint '%1' (expected tcp:host:port)").arg(ep);
            return false;
        }
        const QString host = hostPort.left(colon);
        const quint16 port = static_cast<quint16>(hostPort.mid(colon + 1).toInt());
        tcpSock = std::make_unique<QTcpSocket>();
        tcpSock->connectToHost(host, port);
        if (!tcpSock->waitForConnected(std::min(timeoutMs, 5000))) {
            if (errorOut) *errorOut = QStringLiteral("TCP connect to %1 failed: %2").arg(ep, tcpSock->errorString());
            return false;
        }
    } else {
        localSock = std::make_unique<QLocalSocket>();
        localSock->connectToServer(ep);
        if (!localSock->waitForConnected(std::min(timeoutMs, 5000))) {
            if (errorOut) *errorOut = QStringLiteral("Unix socket connect to '%1' failed: %2").arg(ep, localSock->errorString());
            return false;
        }
    }

    QIODevice *io = tcpSock ? static_cast<QIODevice *>(tcpSock.get()) : static_cast<QIODevice *>(localSock.get());
    QByteArray rxBuf;

    auto readJsonLine = [&](QJsonObject *outObj) -> bool {
        if (outObj) *outObj = QJsonObject{};
        QElapsedTimer t;
        t.start();
        while (true) {
            const int nl = rxBuf.indexOf('\n');
            if (nl >= 0) {
                const QByteArray line = rxBuf.left(nl).trimmed();
                rxBuf.remove(0, nl + 1);
                if (line.isEmpty()) continue;
                QJsonParseError pe;
                const QJsonDocument doc = QJsonDocument::fromJson(line, &pe);
                if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
                    if (errorOut) *errorOut = QStringLiteral("Invalid JSON-RPC line: %1").arg(QString::fromUtf8(line.left(120)));
                    return false;
                }
                const QJsonObject obj = doc.object();
                // Skip asynchronous QMP event lines while awaiting command reply
                if (obj.contains(QLatin1String("event")) && !obj.contains(QLatin1String("return")) && !obj.contains(QLatin1String("error")) && !obj.contains(QLatin1String("QMP"))) {
                    continue;
                }
                if (outObj) *outObj = obj;
                return true;
            }
            const int rem = std::max(0, timeoutMs - static_cast<int>(t.elapsed()));
            if (rem <= 0) {
                if (errorOut) *errorOut = QStringLiteral("Timed out waiting for JSON-RPC response on '%1'").arg(ep);
                return false;
            }
            if (io->bytesAvailable() > 0) {
                rxBuf.append(io->readAll());
                continue;
            }
            const bool ready = tcpSock ? tcpSock->waitForReadyRead(std::min(rem, 250))
                                       : localSock->waitForReadyRead(std::min(rem, 250));
            if (ready || io->bytesAvailable() > 0) {
                rxBuf.append(io->readAll());
            } else {
                const bool closed = tcpSock ? (tcpSock->state() != QAbstractSocket::ConnectedState)
                                            : (localSock->state() != QLocalSocket::ConnectedState);
                if (closed && io->bytesAvailable() == 0) {
                    if (errorOut) *errorOut = QStringLiteral("JSON-RPC peer closed connection on '%1'").arg(ep);
                    return false;
                }
            }
        }
    };

    if (expectGreeting) {
        QJsonObject greet;
        if (!readJsonLine(&greet) || !greet.contains(QLatin1String("QMP"))) {
            if (errorOut && errorOut->isEmpty()) *errorOut = QStringLiteral("Missing QMP greeting on '%1'").arg(ep);
            return false;
        }
    }

    for (const QJsonObject &cmd : commands) {
        const QByteArray wire = QJsonDocument(cmd).toJson(QJsonDocument::Compact) + '\n';
        if (io->write(wire) != wire.size()) {
            if (errorOut) *errorOut = QStringLiteral("Failed writing JSON-RPC command on '%1'").arg(ep);
            return false;
        }
        if (tcpSock) tcpSock->waitForBytesWritten(2000);
        else localSock->waitForBytesWritten(2000);

        QJsonObject resp;
        if (!readJsonLine(&resp)) return false;
        if (responsesOut) responsesOut->append(resp);
        if (resp.contains(QLatin1String("error"))) {
            const QJsonObject eo = resp.value(QLatin1String("error")).toObject();
            if (errorOut) {
                *errorOut = QStringLiteral("JSON-RPC error (%1): %2")
                                .arg(eo.value(QLatin1String("class")).toString(),
                                     eo.value(QLatin1String("desc")).toString());
            }
            return false;
        }
    }
    return true;
}

class VncBackedAdapterBase : public IWindowsTargetAdapter {
public:
    explicit VncBackedAdapterBase(WindowsTargetConfig cfg) : m_cfg(std::move(cfg)) {}
    ~VncBackedAdapterBase() override { disconnect(); }

    WindowsAdapterType adapterType() const override { return m_cfg.adapterType; }
    const WindowsTargetConfig &config() const override { return m_cfg; }

    bool captureScreen(QImage *outImage,
                       QString *errorOut = nullptr,
                       const std::atomic<bool> *cancelFlag = nullptr) override {
        if (outImage) *outImage = QImage();
        if (!ensureVncConnected(errorOut, cancelFlag)) return false;
        return m_rfb.captureFramebuffer(outImage, false, m_cfg.connectTimeoutMs, errorOut, cancelFlag);
    }

    bool sendClick(int x, int y, int button = 1, QString *errorOut = nullptr) override {
        if (!ensureVncConnected(errorOut, nullptr)) return false;
        return m_rfb.sendClick(x, y, button, errorOut);
    }

    bool sendKeyCombo(const QStringList &keys,
                      QString *errorOut = nullptr,
                      const std::atomic<bool> *cancelFlag = nullptr) override {
        if (!ensureVncConnected(errorOut, cancelFlag)) return false;
        return m_rfb.sendKeyCombo(keys, errorOut, cancelFlag);
    }

    bool typeText(const QString &text,
                  QString *errorOut = nullptr,
                  const std::atomic<bool> *cancelFlag = nullptr) override {
        if (!ensureVncConnected(errorOut, cancelFlag)) return false;
        return m_rfb.sendText(text, errorOut, cancelFlag);
    }

    void disconnect() override {
        m_rfb.disconnect();
    }

protected:
    bool ensureVncConnected(QString *errorOut, const std::atomic<bool> *cancelFlag) {
        if (m_rfb.isConnected()) return true;
        return m_rfb.connectToHost(m_cfg.vncHost, m_cfg.vncPort, m_cfg.vncPassword,
                                   m_cfg.connectTimeoutMs, errorOut, cancelFlag);
    }

    void probeVncAndAgent(WindowsCapabilities *caps, const std::atomic<bool> *cancelFlag) {
        QString vncErr;
        if (ensureVncConnected(&vncErr, cancelFlag)) {
            caps->reachable = true;
            caps->vncDisplay = true;
            caps->keyboardMouse = true;
            caps->screenSize = m_rfb.framebufferSize();
            caps->desktopName = m_rfb.serverName();
        } else {
            caps->missingReasons.append(QStringLiteral("vnc_display: %1").arg(vncErr));
        }

        if (!m_cfg.winAgentUrl.trimmed().isEmpty()) {
            bool hasTree = false, hasTel = false;
            QString agDet;
            if (probeOptionalWinAgent(m_cfg.winAgentUrl, m_cfg.connectTimeoutMs, &hasTree, &hasTel, &agDet)) {
                caps->windowControlTree = hasTree;
                caps->processTelemetry = hasTel;
            } else {
                caps->missingReasons.append(QStringLiteral("win_agent: %1").arg(agDet));
            }
        } else {
            caps->missingReasons.append(QStringLiteral("process_telemetry: pure VNC has no process telemetry agent"));
            caps->missingReasons.append(QStringLiteral("window_control_tree: no wv-win-agent configured"));
        }
    }

    WindowsTargetConfig m_cfg;
    RfbClient m_rfb;
};

// 1. DirectVncAdapter (RFB display + keyboard/mouse, optional wv-win-agent)
class DirectVncAdapter final : public VncBackedAdapterBase {
public:
    explicit DirectVncAdapter(WindowsTargetConfig cfg) : VncBackedAdapterBase(std::move(cfg)) {
        m_cfg.adapterType = WindowsAdapterType::DirectVnc;
    }

    QString adapterName() const override { return QStringLiteral("DirectVncAdapter"); }

    bool preflight(WindowsCapabilities *outCaps, QString *errorOut,
                   const std::atomic<bool> *cancelFlag) override {
        if (errorOut) errorOut->clear();
        WindowsCapabilities caps;
        caps.adapterType = WindowsAdapterType::DirectVnc;
        probeVncAndAgent(&caps, cancelFlag);
        caps.missingReasons.append(QStringLiteral("snapshot_revert: DirectVNC does not manage VM snapshots"));
        caps.missingReasons.append(QStringLiteral("file_transfer: DirectVNC requires optional win-agent for file transfer"));
        caps.missingReasons.append(QStringLiteral("guest_exec: DirectVNC uses an already-ready interactive desktop"));
        caps.summary = caps.vncDisplay
            ? QStringLiteral("DirectVNC ready (%1:%2, %3x%4, desktop='%5')")
                  .arg(m_cfg.vncHost).arg(m_cfg.vncPort)
                  .arg(caps.screenSize.width()).arg(caps.screenSize.height()).arg(caps.desktopName)
            : QStringLiteral("DirectVNC unreachable (%1:%2)").arg(m_cfg.vncHost).arg(m_cfg.vncPort);
        if (outCaps) *outCaps = caps;
        if (!caps.vncDisplay) {
            if (errorOut) *errorOut = caps.missingReasons.join(QStringLiteral("; "));
            return false;
        }
        return true;
    }

    bool revertSnapshot(const QString &, QString *errorOut, const std::atomic<bool> *) override {
        if (errorOut) *errorOut = QStringLiteral("DirectVncAdapter does not support snapshot revert");
        return false;
    }
    bool pushFile(const QString &, const QString &, QString *errorOut, const std::atomic<bool> *) override {
        if (errorOut) *errorOut = QStringLiteral("DirectVncAdapter does not support direct file transfer");
        return false;
    }
    bool pullFile(const QString &, const QString &, QString *errorOut, const std::atomic<bool> *) override {
        if (errorOut) *errorOut = QStringLiteral("DirectVncAdapter does not support direct file transfer");
        return false;
    }
    bool launchGuestProcess(const QString &, const QStringList &, qint64 *pidOut,
                            QString *errorOut, const std::atomic<bool> *) override {
        if (pidOut) *pidOut = -1;
        if (errorOut) *errorOut = QStringLiteral("DirectVncAdapter expects target app running on interactive desktop");
        return false;
    }
};

// 2. QemuAdapter (QMP snapshot/status + QGA file transfer/guest-exec + RFB VNC screen/input)
class QemuAdapter final : public VncBackedAdapterBase {
public:
    explicit QemuAdapter(WindowsTargetConfig cfg) : VncBackedAdapterBase(std::move(cfg)) {
        m_cfg.adapterType = WindowsAdapterType::Qemu;
    }

    QString adapterName() const override { return QStringLiteral("QemuAdapter"); }

    bool preflight(WindowsCapabilities *outCaps, QString *errorOut,
                   const std::atomic<bool> *cancelFlag) override {
        if (errorOut) errorOut->clear();
        WindowsCapabilities caps;
        caps.adapterType = WindowsAdapterType::Qemu;
        probeVncAndAgent(&caps, cancelFlag);

        // Probe QMP
        if (!m_cfg.qmpEndpoint.trimmed().isEmpty()) {
            QList<QJsonObject> resps;
            QString qmpErr;
            const QList<QJsonObject> cmds = {
                QJsonObject{{"execute", QStringLiteral("qmp_capabilities")}},
                QJsonObject{{"execute", QStringLiteral("query-status")}},
            };
            if (sendQemuJsonRpc(m_cfg.qmpEndpoint, cmds, true, m_cfg.connectTimeoutMs, &resps, &qmpErr)
                && resps.size() >= 2) {
                caps.snapshotRevert = true;
                caps.qmpStatus = resps.last().value(QLatin1String("return")).toObject()
                                     .value(QLatin1String("status")).toString(QStringLiteral("running"));
                caps.reachable = true;
            } else {
                caps.missingReasons.append(QStringLiteral("snapshot_revert(QMP): %1").arg(qmpErr));
            }
        } else {
            caps.missingReasons.append(QStringLiteral("snapshot_revert: qmp_endpoint not configured"));
        }

        // Probe QGA (QEMU Guest Agent)
        if (!m_cfg.qgaEndpoint.trimmed().isEmpty()) {
            QList<QJsonObject> resps;
            QString qgaErr;
            if (sendQemuJsonRpc(m_cfg.qgaEndpoint, {QJsonObject{{"execute", QStringLiteral("guest-ping")}}},
                                false, m_cfg.connectTimeoutMs, &resps, &qgaErr)) {
                caps.qgaResponsive = true;
                caps.fileTransfer = true;
                caps.guestExec = true;
                caps.reachable = true;
            } else {
                caps.missingReasons.append(QStringLiteral("file_transfer/guest_exec(QGA): %1").arg(qgaErr));
            }
        } else {
            caps.missingReasons.append(QStringLiteral("file_transfer/guest_exec: qga_endpoint not configured"));
        }

        caps.summary = QStringLiteral("QEMU preflight: VNC=%1 (%2x%3), QMP=%4 (%5), QGA=%6")
                           .arg(caps.vncDisplay ? QStringLiteral("OK") : QStringLiteral("NO"))
                           .arg(caps.screenSize.width()).arg(caps.screenSize.height())
                           .arg(caps.snapshotRevert ? QStringLiteral("OK") : QStringLiteral("NO"),
                                caps.qmpStatus.isEmpty() ? QStringLiteral("n/a") : caps.qmpStatus,
                                caps.qgaResponsive ? QStringLiteral("OK") : QStringLiteral("NO"));
        if (outCaps) *outCaps = caps;
        if (!caps.vncDisplay) {
            if (errorOut) *errorOut = caps.missingReasons.join(QStringLiteral("; "));
            return false;
        }
        return true;
    }

    bool revertSnapshot(const QString &snapshotName, QString *errorOut,
                        const std::atomic<bool> *) override {
        if (m_cfg.qmpEndpoint.trimmed().isEmpty() || snapshotName.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("QEMU QMP endpoint or snapshot name is empty");
            return false;
        }
        // Snapshot name safety check: reject shell/HMP metacharacters
        const QString snap = snapshotName.trimmed();
        for (const QChar ch : snap) {
            if (!(ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('-') || ch == QLatin1Char('.'))) {
                if (errorOut) *errorOut = QStringLiteral("Invalid QEMU snapshot name '%1'").arg(snap);
                return false;
            }
        }
        const QList<QJsonObject> cmds = {
            QJsonObject{{"execute", QStringLiteral("qmp_capabilities")}},
            QJsonObject{{"execute", QStringLiteral("human-monitor-command")},
                        {"arguments", QJsonObject{{"command-line", QStringLiteral("loadvm ") + snap}}}},
        };
        QList<QJsonObject> resps;
        if (!sendQemuJsonRpc(m_cfg.qmpEndpoint, cmds, true, m_cfg.commandTimeoutMs, &resps, errorOut)) {
            return false;
        }
        const QString hmpOut = resps.isEmpty() ? QString() : resps.last().value(QLatin1String("return")).toString();
        if (hmpOut.contains(QLatin1String("Error"), Qt::CaseInsensitive)
            || hmpOut.contains(QLatin1String("Could not find"), Qt::CaseInsensitive)) {
            if (errorOut) *errorOut = QStringLiteral("QEMU loadvm failed: %1").arg(hmpOut.trimmed());
            return false;
        }
        return true;
    }

    bool pushFile(const QString &localPath, const QString &guestPath,
                  QString *errorOut, const std::atomic<bool> *) override {
        if (m_cfg.qgaEndpoint.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("QEMU QGA endpoint not configured");
            return false;
        }
        QFile f(localPath);
        if (!f.open(QIODevice::ReadOnly)) {
            if (errorOut) *errorOut = QStringLiteral("Cannot open local file '%1'").arg(localPath);
            return false;
        }
        const QByteArray data = f.readAll();
        QList<QJsonObject> openResps;
        if (!sendQemuJsonRpc(m_cfg.qgaEndpoint,
                             {QJsonObject{{"execute", QStringLiteral("guest-file-open")},
                                          {"arguments", QJsonObject{{"path", guestPath}, {"mode", QStringLiteral("wb")}}}}},
                             false, m_cfg.commandTimeoutMs, &openResps, errorOut)) {
            return false;
        }
        const qint64 handle = openResps.last().value(QLatin1String("return")).toVariant().toLongLong();
        bool ok = true;
        constexpr int kChunk = 32768;
        for (int off = 0; off < data.size(); off += kChunk) {
            const QByteArray b64 = data.mid(off, kChunk).toBase64();
            QList<QJsonObject> wr;
            if (!sendQemuJsonRpc(m_cfg.qgaEndpoint,
                                 {QJsonObject{{"execute", QStringLiteral("guest-file-write")},
                                              {"arguments", QJsonObject{{"handle", handle},
                                                                        {"buf-b64", QString::fromLatin1(b64)}}}}},
                                 false, m_cfg.commandTimeoutMs, &wr, errorOut)) {
                ok = false;
                break;
            }
        }
        QList<QJsonObject> cl;
        (void)sendQemuJsonRpc(m_cfg.qgaEndpoint,
                              {QJsonObject{{"execute", QStringLiteral("guest-file-close")},
                                           {"arguments", QJsonObject{{"handle", handle}}}}},
                              false, 5000, &cl, nullptr);
        return ok;
    }

    bool pullFile(const QString &guestPath, const QString &localPath,
                  QString *errorOut, const std::atomic<bool> *) override {
        if (m_cfg.qgaEndpoint.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("QEMU QGA endpoint not configured");
            return false;
        }
        QList<QJsonObject> openResps;
        if (!sendQemuJsonRpc(m_cfg.qgaEndpoint,
                             {QJsonObject{{"execute", QStringLiteral("guest-file-open")},
                                          {"arguments", QJsonObject{{"path", guestPath}, {"mode", QStringLiteral("rb")}}}}},
                             false, m_cfg.commandTimeoutMs, &openResps, errorOut)) {
            return false;
        }
        const qint64 handle = openResps.last().value(QLatin1String("return")).toVariant().toLongLong();
        QByteArray outBytes;
        bool ok = true;
        for (int iter = 0; iter < 4096; ++iter) {
            QList<QJsonObject> rd;
            if (!sendQemuJsonRpc(m_cfg.qgaEndpoint,
                                 {QJsonObject{{"execute", QStringLiteral("guest-file-read")},
                                              {"arguments", QJsonObject{{"handle", handle}, {"count", 32768}}}}},
                                 false, m_cfg.commandTimeoutMs, &rd, errorOut)) {
                ok = false;
                break;
            }
            const QJsonObject r = rd.last().value(QLatin1String("return")).toObject();
            const QByteArray chunk = QByteArray::fromBase64(r.value(QLatin1String("buf-b64")).toString().toLatin1());
            outBytes.append(chunk);
            if (r.value(QLatin1String("eof")).toBool(true) || chunk.isEmpty()) break;
        }
        QList<QJsonObject> cl;
        (void)sendQemuJsonRpc(m_cfg.qgaEndpoint,
                              {QJsonObject{{"execute", QStringLiteral("guest-file-close")},
                                           {"arguments", QJsonObject{{"handle", handle}}}}},
                              false, 5000, &cl, nullptr);
        if (!ok) return false;
        QFile outFile(localPath);
        if (!outFile.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            if (errorOut) *errorOut = QStringLiteral("Cannot write pulled file '%1'").arg(localPath);
            return false;
        }
        outFile.write(outBytes);
        return true;
    }

    bool launchGuestProcess(const QString &guestExePath, const QStringList &args,
                            qint64 *pidOut, QString *errorOut, const std::atomic<bool> *) override {
        if (pidOut) *pidOut = -1;
        if (m_cfg.qgaEndpoint.trimmed().isEmpty() || guestExePath.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("QEMU QGA endpoint or guest_exe_path is empty");
            return false;
        }
        QJsonArray argArr;
        for (const QString &a : args) argArr.append(a);
        QList<QJsonObject> resps;
        if (!sendQemuJsonRpc(m_cfg.qgaEndpoint,
                             {QJsonObject{{"execute", QStringLiteral("guest-exec")},
                                          {"arguments", QJsonObject{{"path", guestExePath},
                                                                    {"arg", argArr},
                                                                    {"capture-output", false}}}}},
                             false, m_cfg.commandTimeoutMs, &resps, errorOut)) {
            return false;
        }
        if (pidOut) {
            *pidOut = resps.last().value(QLatin1String("return")).toObject()
                          .value(QLatin1String("pid")).toVariant().toLongLong();
        }
        return true;
    }
};

// 3. VirtualBoxAdapter (VBoxManage snapshot + guestcontrol + RFB VNC/VRDE)
class VirtualBoxAdapter final : public VncBackedAdapterBase {
public:
    explicit VirtualBoxAdapter(WindowsTargetConfig cfg) : VncBackedAdapterBase(std::move(cfg)) {
        m_cfg.adapterType = WindowsAdapterType::VirtualBox;
    }

    QString adapterName() const override { return QStringLiteral("VirtualBoxAdapter"); }

    QString vboxBin() const {
        if (!m_cfg.vboxManagePath.trimmed().isEmpty()) return m_cfg.vboxManagePath.trimmed();
        return QStandardPaths::findExecutable(QStringLiteral("VBoxManage"));
    }

    bool preflight(WindowsCapabilities *outCaps, QString *errorOut,
                   const std::atomic<bool> *cancelFlag) override {
        if (errorOut) errorOut->clear();
        WindowsCapabilities caps;
        caps.adapterType = WindowsAdapterType::VirtualBox;
        probeVncAndAgent(&caps, cancelFlag);

        const QString bin = vboxBin();
        if (bin.isEmpty()) {
            caps.missingReasons.append(QStringLiteral("snapshot_revert/guestcontrol: VBoxManage binary not found"));
        } else if (m_cfg.vmIdentifier.trimmed().isEmpty()) {
            caps.missingReasons.append(QStringLiteral("snapshot_revert/guestcontrol: vm_identifier not configured"));
        } else {
            QString out, err, procErr;
            int rc = -1;
            if (runExternalProcess(bin, {QStringLiteral("showvminfo"), m_cfg.vmIdentifier, QStringLiteral("--machinereadable")},
                                   m_cfg.connectTimeoutMs, &out, &err, &rc, &procErr)) {
                caps.snapshotRevert = true;
                caps.reachable = true;
                if (!m_cfg.guestUser.trimmed().isEmpty()) {
                    caps.fileTransfer = true;
                    caps.guestExec = true;
                } else {
                    caps.missingReasons.append(QStringLiteral("guestcontrol: guest_user not configured"));
                }
            } else {
                caps.missingReasons.append(QStringLiteral("VBoxManage showvminfo failed: %1").arg(procErr.isEmpty() ? err.trimmed() : procErr));
            }
        }
        caps.summary = QStringLiteral("VirtualBox preflight: VNC=%1, VBoxManage=%2, guestcontrol=%3")
                           .arg(caps.vncDisplay ? QStringLiteral("OK") : QStringLiteral("NO"),
                                caps.snapshotRevert ? QStringLiteral("OK") : QStringLiteral("NO"),
                                caps.guestExec ? QStringLiteral("OK") : QStringLiteral("NO"));
        if (outCaps) *outCaps = caps;
        if (!caps.vncDisplay) {
            if (errorOut) *errorOut = caps.missingReasons.join(QStringLiteral("; "));
            return false;
        }
        return true;
    }

    bool revertSnapshot(const QString &snapshotName, QString *errorOut, const std::atomic<bool> *) override {
        const QString bin = vboxBin();
        if (bin.isEmpty() || m_cfg.vmIdentifier.trimmed().isEmpty() || snapshotName.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("VBoxManage binary, vm_identifier, or snapshot_name missing");
            return false;
        }
        QString out, err;
        int rc = -1;
        if (!runExternalProcess(bin, {QStringLiteral("snapshot"), m_cfg.vmIdentifier, QStringLiteral("restore"), snapshotName},
                                m_cfg.commandTimeoutMs, &out, &err, &rc, errorOut)) {
            if (errorOut && errorOut->isEmpty()) *errorOut = err.trimmed();
            return false;
        }
        return true;
    }

    bool pushFile(const QString &localPath, const QString &guestPath, QString *errorOut, const std::atomic<bool> *) override {
        const QString bin = vboxBin();
        if (bin.isEmpty() || m_cfg.vmIdentifier.trimmed().isEmpty() || m_cfg.guestUser.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("VBoxManage guestcontrol copyto requires vm_identifier and guest_user");
            return false;
        }
        QStringList args = {QStringLiteral("guestcontrol"), m_cfg.vmIdentifier, QStringLiteral("copyto"),
                            QStringLiteral("--username"), m_cfg.guestUser};
        if (!m_cfg.guestPassword.isEmpty()) args << QStringLiteral("--password") << m_cfg.guestPassword;
        args << QStringLiteral("--target-directory") << guestPath << localPath;
        QString out, err;
        int rc = -1;
        return runExternalProcess(bin, args, m_cfg.commandTimeoutMs, &out, &err, &rc, errorOut);
    }

    bool pullFile(const QString &guestPath, const QString &localPath, QString *errorOut, const std::atomic<bool> *) override {
        const QString bin = vboxBin();
        if (bin.isEmpty() || m_cfg.vmIdentifier.trimmed().isEmpty() || m_cfg.guestUser.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("VBoxManage guestcontrol copyfrom requires vm_identifier and guest_user");
            return false;
        }
        QStringList args = {QStringLiteral("guestcontrol"), m_cfg.vmIdentifier, QStringLiteral("copyfrom"),
                            QStringLiteral("--username"), m_cfg.guestUser};
        if (!m_cfg.guestPassword.isEmpty()) args << QStringLiteral("--password") << m_cfg.guestPassword;
        args << QStringLiteral("--target-directory") << localPath << guestPath;
        QString out, err;
        int rc = -1;
        return runExternalProcess(bin, args, m_cfg.commandTimeoutMs, &out, &err, &rc, errorOut);
    }

    bool launchGuestProcess(const QString &guestExePath, const QStringList &exeArgs,
                            qint64 *pidOut, QString *errorOut, const std::atomic<bool> *) override {
        if (pidOut) *pidOut = -1;
        const QString bin = vboxBin();
        if (bin.isEmpty() || m_cfg.vmIdentifier.trimmed().isEmpty() || m_cfg.guestUser.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("VBoxManage guestcontrol run requires vm_identifier and guest_user");
            return false;
        }
        QStringList args = {QStringLiteral("guestcontrol"), m_cfg.vmIdentifier, QStringLiteral("start"),
                            QStringLiteral("--username"), m_cfg.guestUser};
        if (!m_cfg.guestPassword.isEmpty()) args << QStringLiteral("--password") << m_cfg.guestPassword;
        args << QStringLiteral("--exe") << guestExePath << QStringLiteral("--") << guestExePath;
        args.append(exeArgs);
        QString out, err;
        int rc = -1;
        return runExternalProcess(bin, args, m_cfg.commandTimeoutMs, &out, &err, &rc, errorOut);
    }
};

// 4. VmwareAdapter (vmrun revertToSnapshot / copyFileFromHostToGuest / runProgramInGuest + RFB VNC)
class VmwareAdapter final : public VncBackedAdapterBase {
public:
    explicit VmwareAdapter(WindowsTargetConfig cfg) : VncBackedAdapterBase(std::move(cfg)) {
        m_cfg.adapterType = WindowsAdapterType::Vmware;
    }

    QString adapterName() const override { return QStringLiteral("VmwareAdapter"); }

    QString vmrunBin() const {
        if (!m_cfg.vmrunPath.trimmed().isEmpty()) return m_cfg.vmrunPath.trimmed();
        return QStandardPaths::findExecutable(QStringLiteral("vmrun"));
    }

    bool preflight(WindowsCapabilities *outCaps, QString *errorOut,
                   const std::atomic<bool> *cancelFlag) override {
        if (errorOut) errorOut->clear();
        WindowsCapabilities caps;
        caps.adapterType = WindowsAdapterType::Vmware;
        probeVncAndAgent(&caps, cancelFlag);

        const QString bin = vmrunBin();
        if (bin.isEmpty()) {
            caps.missingReasons.append(QStringLiteral("snapshot_revert/guest: vmrun binary not found"));
        } else if (m_cfg.vmIdentifier.trimmed().isEmpty()) {
            caps.missingReasons.append(QStringLiteral("snapshot_revert/guest: .vmx path not configured"));
        } else {
            QString out, err, procErr;
            int rc = -1;
            if (runExternalProcess(bin, {QStringLiteral("listSnapshots"), m_cfg.vmIdentifier},
                                   m_cfg.connectTimeoutMs, &out, &err, &rc, &procErr)) {
                caps.snapshotRevert = true;
                caps.reachable = true;
                if (!m_cfg.guestUser.trimmed().isEmpty()) {
                    caps.fileTransfer = true;
                    caps.guestExec = true;
                } else {
                    caps.missingReasons.append(QStringLiteral("vmrun guest ops: guest_user not configured"));
                }
            } else {
                caps.missingReasons.append(QStringLiteral("vmrun listSnapshots failed: %1").arg(procErr.isEmpty() ? err.trimmed() : procErr));
            }
        }
        caps.summary = QStringLiteral("VMware preflight: VNC=%1, vmrun=%2, guest=%3")
                           .arg(caps.vncDisplay ? QStringLiteral("OK") : QStringLiteral("NO"),
                                caps.snapshotRevert ? QStringLiteral("OK") : QStringLiteral("NO"),
                                caps.guestExec ? QStringLiteral("OK") : QStringLiteral("NO"));
        if (outCaps) *outCaps = caps;
        if (!caps.vncDisplay) {
            if (errorOut) *errorOut = caps.missingReasons.join(QStringLiteral("; "));
            return false;
        }
        return true;
    }

    QStringList guestAuthArgs() const {
        QStringList a;
        if (!m_cfg.guestUser.isEmpty()) a << QStringLiteral("-gu") << m_cfg.guestUser;
        if (!m_cfg.guestPassword.isEmpty()) a << QStringLiteral("-gp") << m_cfg.guestPassword;
        return a;
    }

    bool revertSnapshot(const QString &snapshotName, QString *errorOut, const std::atomic<bool> *) override {
        const QString bin = vmrunBin();
        if (bin.isEmpty() || m_cfg.vmIdentifier.trimmed().isEmpty() || snapshotName.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("vmrun binary, .vmx path, or snapshot_name missing");
            return false;
        }
        QString out, err;
        int rc = -1;
        return runExternalProcess(bin, {QStringLiteral("revertToSnapshot"), m_cfg.vmIdentifier, snapshotName},
                                  m_cfg.commandTimeoutMs, &out, &err, &rc, errorOut);
    }

    bool pushFile(const QString &localPath, const QString &guestPath, QString *errorOut, const std::atomic<bool> *) override {
        const QString bin = vmrunBin();
        if (bin.isEmpty() || m_cfg.vmIdentifier.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("vmrun binary or .vmx path missing");
            return false;
        }
        QStringList args = guestAuthArgs();
        args << QStringLiteral("copyFileFromHostToGuest") << m_cfg.vmIdentifier << localPath << guestPath;
        QString out, err;
        int rc = -1;
        return runExternalProcess(bin, args, m_cfg.commandTimeoutMs, &out, &err, &rc, errorOut);
    }

    bool pullFile(const QString &guestPath, const QString &localPath, QString *errorOut, const std::atomic<bool> *) override {
        const QString bin = vmrunBin();
        if (bin.isEmpty() || m_cfg.vmIdentifier.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("vmrun binary or .vmx path missing");
            return false;
        }
        QStringList args = guestAuthArgs();
        args << QStringLiteral("copyFileFromGuestToHost") << m_cfg.vmIdentifier << guestPath << localPath;
        QString out, err;
        int rc = -1;
        return runExternalProcess(bin, args, m_cfg.commandTimeoutMs, &out, &err, &rc, errorOut);
    }

    bool launchGuestProcess(const QString &guestExePath, const QStringList &exeArgs,
                            qint64 *pidOut, QString *errorOut, const std::atomic<bool> *) override {
        if (pidOut) *pidOut = -1;
        const QString bin = vmrunBin();
        if (bin.isEmpty() || m_cfg.vmIdentifier.trimmed().isEmpty()) {
            if (errorOut) *errorOut = QStringLiteral("vmrun binary or .vmx path missing");
            return false;
        }
        QStringList args = guestAuthArgs();
        args << QStringLiteral("runProgramInGuest") << m_cfg.vmIdentifier
             << QStringLiteral("-noWait") << QStringLiteral("-interactive")
             << guestExePath;
        args.append(exeArgs);
        QString out, err;
        int rc = -1;
        return runExternalProcess(bin, args, m_cfg.commandTimeoutMs, &out, &err, &rc, errorOut);
    }
};

} // namespace

std::unique_ptr<IWindowsTargetAdapter> createWindowsTargetAdapter(const WindowsTargetConfig &cfg) {
    switch (cfg.adapterType) {
    case WindowsAdapterType::DirectVnc:  return std::make_unique<DirectVncAdapter>(cfg);
    case WindowsAdapterType::Qemu:       return std::make_unique<QemuAdapter>(cfg);
    case WindowsAdapterType::VirtualBox: return std::make_unique<VirtualBoxAdapter>(cfg);
    case WindowsAdapterType::Vmware:     return std::make_unique<VmwareAdapter>(cfg);
    }
    return std::make_unique<DirectVncAdapter>(cfg);
}

} // namespace wv
