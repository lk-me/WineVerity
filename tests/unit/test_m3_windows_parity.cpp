#include <QtTest/QtTest>

#include "ai/ai_gateway.h"
#include "display/xvfb_display_driver.h"
#include "parity/parity_comparator.h"
#include "report/report_writer.h"
#include "report/result_aggregator.h"
#include "vnc/rfb_client.h"
#include "windows/windows_replay_runner.h"
#include "windows/windows_target_adapter.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QPainter>
#include <QProcess>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QThread>

#include <atomic>
#include <memory>
#include <mutex>
#include <thread>

namespace {

void appendU16(QByteArray *b, quint16 v) {
    b->append(static_cast<char>((v >> 8) & 0xFF));
    b->append(static_cast<char>(v & 0xFF));
}

void appendU32(QByteArray *b, quint32 v) {
    b->append(static_cast<char>((v >> 24) & 0xFF));
    b->append(static_cast<char>((v >> 16) & 0xFF));
    b->append(static_cast<char>((v >> 8) & 0xFF));
    b->append(static_cast<char>(v & 0xFF));
}

// Real in-process TCP RFB 3.8 server running on a background thread.
// Supports None(1) & VncAuth(2), Raw & CopyRect rectangles, malicious OOB rect testing,
// and dynamically mutates the framebuffer whenever real KeyEvent/PointerEvent packets arrive!
class MiniRfbServer {
public:
    QString password; // Empty => SecurityType 1 (None); Non-empty => SecurityType 2 (VncAuth)
    bool sendOobRect = false;
    int width = 320;
    int height = 200;
    std::atomic<int> pointerEvents{0};
    std::atomic<int> keyEvents{0};
    std::atomic<int> frameMutateCounter{0};

    quint16 start() {
        m_stop.store(false);
        std::atomic<quint16> boundPort{0};
        m_thread = std::thread([this, &boundPort]() {
            QTcpServer srv;
            if (!srv.listen(QHostAddress::LocalHost, 0)) {
                boundPort.store(1);
                return;
            }
            boundPort.store(srv.serverPort());
            while (!m_stop.load()) {
                if (!srv.waitForNewConnection(80)) continue;
                std::unique_ptr<QTcpSocket> sock(srv.nextPendingConnection());
                if (!sock) continue;
                handleClient(sock.get());
            }
        });
        while (boundPort.load() == 0) QThread::msleep(10);
        return boundPort.load();
    }

    void stop() {
        m_stop.store(true);
        if (m_thread.joinable()) m_thread.join();
    }

    ~MiniRfbServer() { stop(); }

private:
    bool readExact(QTcpSocket *s, QByteArray *out, int n) {
        out->clear();
        QElapsedTimer t;
        t.start();
        while (out->size() < n && !m_stop.load() && t.elapsed() < 3000) {
            if (s->bytesAvailable() > 0) {
                out->append(s->read(n - out->size()));
                continue;
            }
            if (!s->waitForReadyRead(100) && s->state() != QAbstractSocket::ConnectedState) return false;
        }
        return out->size() == n;
    }

    QImage buildCurrentFrame() const {
        QImage img(width, height, QImage::Format_RGB32);
        img.fill(QColor(242, 245, 250));
        QPainter p(&img);
        p.fillRect(0, 0, width, 32, QColor(30, 82, 168));
        p.fillRect(20, 50, 120, 44, QColor(220, 70, 55));
        const int mut = frameMutateCounter.load();
        if (mut > 0) {
            // Paint distinct visible visual change after real RFB key/click dispatch
            p.fillRect(150, 50 + (mut % 4) * 24, 140, 22, QColor(34, 165, 89));
        }
        return img;
    }

    void handleClient(QTcpSocket *s) {
        s->write("RFB 003.008\n");
        s->waitForBytesWritten(1000);
        QByteArray cver;
        if (!readExact(s, &cver, 12)) return;

        if (password.isEmpty()) {
            s->write(QByteArray("\x01\x01", 2));
            s->waitForBytesWritten(1000);
            QByteArray choice;
            if (!readExact(s, &choice, 1)) return;
            QByteArray ok(4, '\0');
            s->write(ok);
            s->waitForBytesWritten(1000);
        } else {
            s->write(QByteArray("\x01\x02", 2));
            s->waitForBytesWritten(1000);
            QByteArray choice;
            if (!readExact(s, &choice, 1) || static_cast<quint8>(choice[0]) != 2u) return;
            const QByteArray challenge = QByteArray::fromHex("0123456789abcdef1032547698badcfe");
            s->write(challenge);
            s->waitForBytesWritten(1000);
            QByteArray resp;
            if (!readExact(s, &resp, 16)) return;
            const QByteArray expected = wv::RfbClient::desEncryptVncChallenge(challenge, password);
            if (resp != expected) {
                QByteArray fail;
                appendU32(&fail, 1u);
                const QByteArray msg("Invalid VNC password");
                appendU32(&fail, static_cast<quint32>(msg.size()));
                fail.append(msg);
                s->write(fail);
                s->waitForBytesWritten(1000);
                return;
            }
            s->write(QByteArray(4, '\0'));
            s->waitForBytesWritten(1000);
        }

        // ClientInit
        QByteArray cinit;
        if (!readExact(s, &cinit, 1)) return;

        // ServerInit
        QByteArray sinit;
        appendU16(&sinit, static_cast<quint16>(width));
        appendU16(&sinit, static_cast<quint16>(height));
        // 16-byte pixel format
        sinit.append(static_cast<char>(32));
        sinit.append(static_cast<char>(24));
        sinit.append(static_cast<char>(0));
        sinit.append(static_cast<char>(1));
        appendU16(&sinit, 255);
        appendU16(&sinit, 255);
        appendU16(&sinit, 255);
        sinit.append(static_cast<char>(16));
        sinit.append(static_cast<char>(8));
        sinit.append(static_cast<char>(0));
        sinit.append(3, '\0');
        const QByteArray name("Win10-TestDesktop");
        appendU32(&sinit, static_cast<quint32>(name.size()));
        sinit.append(name);
        s->write(sinit);
        s->waitForBytesWritten(1000);

        while (!m_stop.load() && s->state() == QAbstractSocket::ConnectedState) {
            QByteArray msgType;
            if (!readExact(s, &msgType, 1)) break;
            const quint8 mt = static_cast<quint8>(msgType[0]);
            if (mt == 0) {
                QByteArray pf;
                if (!readExact(s, &pf, 19)) break;
            } else if (mt == 2) {
                QByteArray hdr;
                if (!readExact(s, &hdr, 3)) break;
                const quint16 cnt = static_cast<quint16>((static_cast<quint8>(hdr[1]) << 8) | static_cast<quint8>(hdr[2]));
                QByteArray enc;
                if (!readExact(s, &enc, static_cast<int>(cnt) * 4)) break;
            } else if (mt == 3) {
                QByteArray req;
                if (!readExact(s, &req, 9)) break;
                QByteArray upd;
                upd.append(static_cast<char>(0)); // FramebufferUpdate
                upd.append(static_cast<char>(0));
                if (sendOobRect) {
                    appendU16(&upd, 1);
                    appendU16(&upd, static_cast<quint16>(width - 4));
                    appendU16(&upd, 0);
                    appendU16(&upd, 16); // OOB: (width-4) + 16 > width!
                    appendU16(&upd, 16);
                    appendU32(&upd, 0u);
                } else {
                    const QImage frame = buildCurrentFrame();
                    appendU16(&upd, 2); // 1 Raw rect + 1 CopyRect
                    // Rect 0: full Raw
                    appendU16(&upd, 0);
                    appendU16(&upd, 0);
                    appendU16(&upd, static_cast<quint16>(width));
                    appendU16(&upd, static_cast<quint16>(height));
                    appendU32(&upd, 0u); // Raw
                    for (int y = 0; y < height; ++y) {
                        upd.append(reinterpret_cast<const char *>(frame.constScanLine(y)), width * 4);
                    }
                    // Rect 1: CopyRect (copy 16x16 blue header corner to bottom-right)
                    appendU16(&upd, static_cast<quint16>(width - 16));
                    appendU16(&upd, static_cast<quint16>(height - 16));
                    appendU16(&upd, 16);
                    appendU16(&upd, 16);
                    appendU32(&upd, 1u); // CopyRect
                    appendU16(&upd, 0);
                    appendU16(&upd, 0);
                }
                s->write(upd);
                s->waitForBytesWritten(3000);
            } else if (mt == 4) {
                QByteArray ke;
                if (!readExact(s, &ke, 7)) break;
                keyEvents.fetch_add(1);
                if (ke[0] == '\x01') frameMutateCounter.fetch_add(1);
            } else if (mt == 5) {
                QByteArray pe;
                if (!readExact(s, &pe, 5)) break;
                pointerEvents.fetch_add(1);
                if (pe[0] != '\x00') frameMutateCounter.fetch_add(1);
            } else if (mt == 6) {
                QByteArray hdr;
                if (!readExact(s, &hdr, 7)) break;
                const quint32 len = (static_cast<quint32>(static_cast<quint8>(hdr[3])) << 24)
                                  | (static_cast<quint32>(static_cast<quint8>(hdr[4])) << 16)
                                  | (static_cast<quint32>(static_cast<quint8>(hdr[5])) << 8)
                                  | static_cast<quint32>(static_cast<quint8>(hdr[6]));
                QByteArray txt;
                if (len > 0 && !readExact(s, &txt, static_cast<int>(len))) break;
            }
        }
    }

    std::atomic<bool> m_stop{false};
    std::thread m_thread;
};

// Real in-process Unix-socket QMP + QGA JSON-RPC server for QemuAdapter end-to-end verification.
class MiniQemuSocketServer {
public:
    bool isQmp = true;
    QStringList receivedCommands;
    QByteArray guestFileStore;
    std::mutex mu;

    bool start(const QString &sockPath) {
        QLocalServer::removeServer(sockPath);
        m_stop.store(false);
        std::atomic<int> ready{0};
        m_thread = std::thread([this, sockPath, &ready]() {
            QLocalServer srv;
            if (!srv.listen(sockPath)) {
                ready.store(-1);
                return;
            }
            ready.store(1);
            while (!m_stop.load()) {
                if (!srv.waitForNewConnection(80)) continue;
                std::unique_ptr<QLocalSocket> s(srv.nextPendingConnection());
                if (!s) continue;
                if (isQmp) {
                    s->write("{\"QMP\":{\"version\":{\"qemu\":{\"major\":8,\"minor\":2,\"micro\":0}}}}\n");
                    s->waitForBytesWritten(1000);
                }
                QByteArray buf;
                while (!m_stop.load() && s->state() == QLocalSocket::ConnectedState) {
                    if (s->bytesAvailable() == 0 && !s->waitForReadyRead(80)) continue;
                    buf.append(s->readAll());
                    int nl = -1;
                    while ((nl = buf.indexOf('\n')) >= 0) {
                        const QByteArray ln = buf.left(nl).trimmed();
                        buf.remove(0, nl + 1);
                        if (ln.isEmpty()) continue;
                        const QJsonObject req = QJsonDocument::fromJson(ln).object();
                        const QString exec = req.value(QLatin1String("execute")).toString();
                        const QJsonObject arg = req.value(QLatin1String("arguments")).toObject();
                        {
                            std::lock_guard<std::mutex> lk(mu);
                            receivedCommands.append(exec);
                        }
                        QJsonObject resp;
                        if (exec == QLatin1String("qmp_capabilities") || exec == QLatin1String("guest-ping")) {
                            resp.insert(QStringLiteral("return"), QJsonObject{});
                        } else if (exec == QLatin1String("query-status")) {
                            resp.insert(QStringLiteral("return"), QJsonObject{{"running", true}, {"status", QStringLiteral("running")}});
                        } else if (exec == QLatin1String("human-monitor-command")) {
                            resp.insert(QStringLiteral("return"), QStringLiteral(""));
                        } else if (exec == QLatin1String("guest-file-open")) {
                            if (arg.value(QLatin1String("mode")).toString().startsWith(QLatin1Char('w'))) {
                                std::lock_guard<std::mutex> lk(mu);
                                guestFileStore.clear();
                            }
                            resp.insert(QStringLiteral("return"), 1001);
                        } else if (exec == QLatin1String("guest-file-write")) {
                            const QByteArray chunk = QByteArray::fromBase64(arg.value(QLatin1String("buf-b64")).toString().toLatin1());
                            {
                                std::lock_guard<std::mutex> lk(mu);
                                guestFileStore.append(chunk);
                            }
                            resp.insert(QStringLiteral("return"), QJsonObject{{"count", chunk.size()}, {"eof", false}});
                        } else if (exec == QLatin1String("guest-file-read")) {
                            QByteArray data;
                            {
                                std::lock_guard<std::mutex> lk(mu);
                                data = guestFileStore;
                            }
                            resp.insert(QStringLiteral("return"), QJsonObject{
                                {"count", data.size()},
                                {"buf-b64", QString::fromLatin1(data.toBase64())},
                                {"eof", true},
                            });
                        } else if (exec == QLatin1String("guest-file-close")) {
                            resp.insert(QStringLiteral("return"), QJsonObject{});
                        } else if (exec == QLatin1String("guest-exec")) {
                            resp.insert(QStringLiteral("return"), QJsonObject{{"pid", 4242}});
                        } else {
                            resp.insert(QStringLiteral("error"), QJsonObject{{"class", QStringLiteral("CommandNotFound")}, {"desc", exec}});
                        }
                        s->write(QJsonDocument(resp).toJson(QJsonDocument::Compact) + '\n');
                        s->waitForBytesWritten(1000);
                    }
                }
            }
        });
        while (ready.load() == 0) QThread::msleep(10);
        return ready.load() == 1;
    }

    void stop() {
        m_stop.store(true);
        if (m_thread.joinable()) m_thread.join();
    }

    ~MiniQemuSocketServer() { stop(); }

private:
    std::atomic<bool> m_stop{false};
    std::thread m_thread;
};

class MockIp5AiTransport final : public wv::IAiTransport {
public:
    int calls = 0;
    bool receivedImage = false;

    bool checkHealth(const wv::AiConfig &, QString *d, const std::atomic<bool> *) override {
        if (d) *d = QStringLiteral("ok");
        return true;
    }
    bool listModels(const wv::AiConfig &, QStringList *m, QString *, const std::atomic<bool> *) override {
        if (m) *m = QStringList{QStringLiteral("deepseek-flash")};
        return true;
    }
    wv::AiRawResponse chatCompletion(const wv::AiConfig &,
                                     const QString &,
                                     const QString &,
                                     const QString &,
                                     const QByteArray &pngImageBytes,
                                     const std::atomic<bool> *) override {
        ++calls;
        if (!pngImageBytes.isEmpty()) receivedImage = true;
        wv::AiRawResponse r;
        r.ok = true;
        r.content = QStringLiteral(
            "{\"summary\":\"Wine and native Windows rendered equivalent core toolbar layout with minor font metrics delta.\","
            "\"environment_differences\":[\"Linux Wine 10.0 vs Native Windows 10 VNC\"],"
            "\"layout_differences\":[\"Slight green highlight block offset after hotkey\"],"
            "\"suspected_compat_gaps\":[\"Verify GDI font fallback metrics before filing a Wine defect\"],"
            "\"recommended_checks\":[\"Re-run at matching 96 DPI with identical ClearType setting\"]}");
        return r;
    }
};

QString fileSha256(const QString &path) {
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return {};
    return QString::fromLatin1(QCryptographicHash::hash(f.readAll(), QCryptographicHash::Sha256).toHex());
}

QString createPublishedWineReport(const QString &baseDir, const QString &payloadSha256) {
    const QString runDir = baseDir + QStringLiteral("/wine_baseline_run");
    QString err;
    if (!wv::ReportWriter::ensureReportTree(runDir, &err)) return {};

    // Save baseline Wine screenshots matching our MiniRfbServer dimensions (320x200)
    QImage img(320, 200, QImage::Format_RGB32);
    img.fill(QColor(242, 245, 250));
    {
        QPainter p(&img);
        p.fillRect(0, 0, 320, 32, QColor(30, 82, 168));
        p.fillRect(20, 50, 120, 44, QColor(220, 70, 55));
        p.fillRect(150, 74, 140, 22, QColor(34, 165, 89));
    }
    const QString shotRel = QStringLiteral("assets/screenshots/base02_wine.png");
    img.save(runDir + QLatin1Char('/') + shotRel, "PNG");
    const QString shot2Rel = QStringLiteral("assets/screenshots/tc_win_01_wine.png");
    img.save(runDir + QLatin1Char('/') + shot2Rel, "PNG");

    wv::RunResult r;
    r.schemaVersion = QStringLiteral("0.3");
    r.runId = QStringLiteral("wine_baseline_0001");
    r.entryId = QStringLiteral("sample-win-app");
    r.appName = QStringLiteral("SampleWinApp");
    r.appVersion = QStringLiteral("1.0.0");
    r.targetPlatform = QStringLiteral("WINE");
    r.executionMode = QStringLiteral("standard_low");
    r.displayMode = QStringLiteral("headless_xvfb");
    r.intensity = wv::Intensity::Low;
    r.manifest.inputSha256 = payloadSha256;
    r.plan.appProfile = QStringLiteral("PROFILE_UTILITY_TOOL");
    r.plan.templateVersion = QStringLiteral("0.2");
    r.hostEnv.osPrettyName = QStringLiteral("Debian GNU/Linux 11");
    r.hostEnv.hostArch = QStringLiteral("x86_64");
    r.hostEnv.systemWineVersion = QStringLiteral("wine-10.0");
    r.telemetry.firstReadyMs = 1200;

    auto addSpec = [&](const QString &cid, const QString &name, wv::Severity sev, bool req, const QList<wv::StepSpec> &steps) {
        wv::TestCaseSpec tc;
        tc.caseId = cid;
        tc.name = name;
        tc.category = (cid.startsWith(QLatin1String("BASE-"))) ? wv::CategoryId::Lifecycle : wv::CategoryId::Interaction;
        tc.severity = sev;
        tc.required = req;
        tc.source = wv::CaseSource::Fixed;
        tc.platforms = QStringList{QStringLiteral("WINE"), QStringLiteral("WINDOWS")};
        tc.steps = steps;
        r.plan.cases.append(tc);
    };

    addSpec(QStringLiteral("BASE-01"), QStringLiteral("Sandbox"), wv::Severity::P0, true, {});
    addSpec(QStringLiteral("BASE-02"), QStringLiteral("Launch Ready"), wv::Severity::P0, true, {});
    addSpec(QStringLiteral("BASE-04"), QStringLiteral("Memory Trend"), wv::Severity::P1, true, {});

    wv::StepSpec hk;
    hk.id = QStringLiteral("s1");
    hk.action = QStringLiteral("hotkey");
    hk.params = QJsonObject{{"keys", QJsonArray{QStringLiteral("Ctrl"), QStringLiteral("N")}},
                            {"require_observable_effect", true}};
    addSpec(QStringLiteral("TC-WIN-01"), QStringLiteral("Hotkey New"), wv::Severity::P1, true, {hk});

    wv::StepSpec clk;
    clk.id = QStringLiteral("s1");
    clk.action = QStringLiteral("click");
    clk.params = QJsonObject{{"x", 60}, {"y", 70}, {"button", 1}, {"require_observable_effect", true}};
    addSpec(QStringLiteral("TC-WIN-02"), QStringLiteral("Click Button"), wv::Severity::P1, false, {clk});

    auto addPass = [&](const QString &cid, const QString &ev) {
        wv::CaseResult cr;
        cr.caseId = cid;
        cr.name = cid;
        cr.severity = wv::Severity::P1;
        cr.required = (cid != QLatin1String("TC-WIN-02"));
        cr.status = wv::CaseStatus::Pass;
        cr.dispatchStatus = wv::DispatchStatus::Dispatched;
        cr.verificationStatus = wv::VerificationStatus::Verified;
        cr.businessAssertionVerified = true;
        cr.assertionsPassed = 1;
        if (!ev.isEmpty()) cr.evidencePaths.append(ev);
        r.cases.append(cr);
    };
    addPass(QStringLiteral("BASE-01"), {});
    addPass(QStringLiteral("BASE-02"), shotRel);
    addPass(QStringLiteral("BASE-04"), {});
    addPass(QStringLiteral("TC-WIN-01"), shot2Rel);
    addPass(QStringLiteral("TC-WIN-02"), shot2Rel);

    wv::ResultAggregator::reconcileWithFrozenPlan(&r);
    r.summary = wv::ResultAggregator::aggregate(r);
    if (!wv::ReportWriter::publish(runDir, r, &err)) return {};
    return runDir;
}

} // namespace

class TestM3WindowsParity : public QObject {
    Q_OBJECT

private slots:
    // 1. Pure-Qt5 RFB 3.8 real TCP handshake + VncAuth DES challenge + Raw/CopyRect + OOB guard
    void test1_Rfb38RealTcpVncAuthFramebufferAndOobGuard() {
        MiniRfbServer srv;
        srv.password = QStringLiteral("wvPass99");
        const quint16 port = srv.start();
        QVERIFY(port > 1);

        // Wrong password MUST fail cleanly
        wv::RfbClient badClient;
        QString badErr;
        QVERIFY(!badClient.connectToHost(QStringLiteral("127.0.0.1"), port, QStringLiteral("wrongPwd"), 3000, &badErr));
        QVERIFY(badErr.contains(QStringLiteral("SecurityResult"), Qt::CaseInsensitive)
                || badErr.contains(QStringLiteral("Invalid"), Qt::CaseInsensitive));

        // Correct password succeeds & captures exact Raw + CopyRect pixels
        wv::RfbClient client;
        QString err;
        QVERIFY2(client.connectToHost(QStringLiteral("127.0.0.1"), port, QStringLiteral("wvPass99"), 3000, &err),
                 qPrintable(err));
        QCOMPARE(client.framebufferSize(), QSize(320, 200));
        QCOMPARE(client.serverName(), QStringLiteral("Win10-TestDesktop"));

        QImage frame;
        QVERIFY2(client.captureFramebuffer(&frame, false, 3000, &err), qPrintable(err));
        QCOMPARE(frame.size(), QSize(320, 200));
        // Header pixel (10,10) is blue (30,82,168); CopyRect copied it to bottom-right (310,190) too!
        QCOMPARE(frame.pixelColor(10, 10), QColor(30, 82, 168));
        QCOMPARE(frame.pixelColor(310, 190), QColor(30, 82, 168));
        QCOMPARE(frame.pixelColor(50, 65), QColor(220, 70, 55));

        // Dispatch real RFB PointerEvent & KeyEvent & verify framebuffer updates visibly
        QVERIFY2(client.sendClick(60, 70, 1, &err), qPrintable(err));
        QVERIFY2(client.sendKeyCombo({QStringLiteral("Ctrl"), QStringLiteral("S")}, &err), qPrintable(err));
        QVERIFY2(client.sendText(QStringLiteral("Hi"), &err), qPrintable(err));
        QThread::msleep(120);
        QVERIFY(srv.pointerEvents.load() >= 3);
        QVERIFY(srv.keyEvents.load() >= 4);

        QImage frame2;
        QVERIFY2(client.captureFramebuffer(&frame2, false, 3000, &err), qPrintable(err));
        QVERIFY(frame2 != frame);
        client.disconnect();

        // Out-of-bounds rectangle MUST be rejected cleanly with zero crash
        srv.sendOobRect = true;
        QVERIFY(client.connectToHost(QStringLiteral("127.0.0.1"), port, QStringLiteral("wvPass99"), 3000, &err));
        QImage oobImg;
        QVERIFY(!client.captureFramebuffer(&oobImg, false, 3000, &err));
        QVERIFY(err.contains(QStringLiteral("out of bounds"), Qt::CaseInsensitive));
        QVERIFY(oobImg.isNull());
        client.disconnect();
        srv.stop();
    }

    // 2. QemuAdapter end-to-end over real Unix QMP + Unix QGA + TCP RFB sockets
    void test2_QemuAdapterRealQmpQgaAndVncEndToEnd() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString qmpSock = td.filePath(QStringLiteral("qmp.sock"));
        const QString qgaSock = td.filePath(QStringLiteral("qga.sock"));

        MiniQemuSocketServer qmpSrv;
        qmpSrv.isQmp = true;
        QVERIFY(qmpSrv.start(qmpSock));

        MiniQemuSocketServer qgaSrv;
        qgaSrv.isQmp = false;
        QVERIFY(qgaSrv.start(qgaSock));

        MiniRfbServer vncSrv;
        const quint16 vncPort = vncSrv.start();
        QVERIFY(vncPort > 1);

        wv::WindowsTargetConfig cfg;
        cfg.adapterType = wv::WindowsAdapterType::Qemu;
        cfg.vncHost = QStringLiteral("127.0.0.1");
        cfg.vncPort = vncPort;
        cfg.qmpEndpoint = qmpSock;
        cfg.qgaEndpoint = qgaSock;

        auto adapter = wv::createWindowsTargetAdapter(cfg);
        wv::WindowsCapabilities caps;
        QString err;
        QVERIFY2(adapter->preflight(&caps, &err), qPrintable(err));
        QVERIFY(caps.vncDisplay);
        QVERIFY(caps.keyboardMouse);
        QVERIFY(caps.snapshotRevert);
        QVERIFY(caps.fileTransfer);
        QVERIFY(caps.guestExec);
        QVERIFY(!caps.processTelemetry); // No win-agent configured -> honestly false!
        QCOMPARE(caps.qmpStatus, QStringLiteral("running"));

        // Reject unsafe snapshot name with HMP injection
        QVERIFY(!adapter->revertSnapshot(QStringLiteral("clean; quit"), &err));
        QVERIFY2(adapter->revertSnapshot(QStringLiteral("clean_win10"), &err), qPrintable(err));

        // Round-trip file transfer via QGA guest-file-open/write/read/close
        const QString srcFile = td.filePath(QStringLiteral("payload.txt"));
        const QString dstFile = td.filePath(QStringLiteral("pulled.txt"));
        {
            QFile f(srcFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("WineVerity M3 QGA roundtrip payload!");
        }
        QVERIFY2(adapter->pushFile(srcFile, QStringLiteral("C:\\WineVerity\\payload.txt"), &err), qPrintable(err));
        QVERIFY2(adapter->pullFile(QStringLiteral("C:\\WineVerity\\payload.txt"), dstFile, &err), qPrintable(err));
        {
            QFile f(dstFile);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QCOMPARE(f.readAll(), QByteArray("WineVerity M3 QGA roundtrip payload!"));
        }

        // Launch guest process via QGA guest-exec
        qint64 guestPid = -1;
        QVERIFY2(adapter->launchGuestProcess(QStringLiteral("C:\\app\\demo.exe"), {QStringLiteral("--test")}, &guestPid, &err),
                 qPrintable(err));
        QCOMPARE(guestPid, qint64(4242));

        adapter->disconnect();
        vncSrv.stop();
        qgaSrv.stop();
        qmpSrv.stop();
    }

    // 3. VirtualBoxAdapter & VmwareAdapter CLI integration (VBoxManage & vmrun)
    void test3_VirtualBoxAndVmwareAdaptersPreflightAndOps() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        MiniRfbServer vncSrv;
        const quint16 vncPort = vncSrv.start();

        auto makeMockCli = [&](const QString &name, const QString &logPath) {
            const QString script = td.filePath(name);
            QFile f(script);
            if (f.open(QIODevice::WriteOnly)) {
                f.write("#!/bin/sh\n");
                f.write(("echo \"$@\" >> \"" + logPath + "\"\n").toUtf8());
                f.write("exit 0\n");
            }
            QFile::setPermissions(script, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
            return script;
        };

        // VirtualBoxAdapter
        const QString vbLog = td.filePath(QStringLiteral("vbox.log"));
        wv::WindowsTargetConfig vbCfg;
        vbCfg.adapterType = wv::WindowsAdapterType::VirtualBox;
        vbCfg.vncPort = vncPort;
        vbCfg.vmIdentifier = QStringLiteral("Win10-Office");
        vbCfg.guestUser = QStringLiteral("tester");
        vbCfg.vboxManagePath = makeMockCli(QStringLiteral("mock_vboxmanage.sh"), vbLog);
        auto vb = wv::createWindowsTargetAdapter(vbCfg);
        wv::WindowsCapabilities vbCaps;
        QString err;
        QVERIFY2(vb->preflight(&vbCaps, &err), qPrintable(err));
        QVERIFY(vbCaps.vncDisplay && vbCaps.snapshotRevert && vbCaps.guestExec);
        QVERIFY2(vb->revertSnapshot(QStringLiteral("snap1"), &err), qPrintable(err));
        QVERIFY2(vb->launchGuestProcess(QStringLiteral("C:\\app.exe"), {}, nullptr, &err), qPrintable(err));
        vb->disconnect();

        // VmwareAdapter
        const QString vmLog = td.filePath(QStringLiteral("vmrun.log"));
        wv::WindowsTargetConfig vmCfg;
        vmCfg.adapterType = wv::WindowsAdapterType::Vmware;
        vmCfg.vncPort = vncPort;
        vmCfg.vmIdentifier = td.filePath(QStringLiteral("Win10.vmx"));
        vmCfg.guestUser = QStringLiteral("tester");
        vmCfg.vmrunPath = makeMockCli(QStringLiteral("mock_vmrun.sh"), vmLog);
        auto vm = wv::createWindowsTargetAdapter(vmCfg);
        wv::WindowsCapabilities vmCaps;
        QVERIFY2(vm->preflight(&vmCaps, &err), qPrintable(err));
        QVERIFY(vmCaps.vncDisplay && vmCaps.snapshotRevert && vmCaps.guestExec);
        QVERIFY2(vm->revertSnapshot(QStringLiteral("clean"), &err), qPrintable(err));
        QVERIFY2(vm->pushFile(vbLog, QStringLiteral("C:\\in.log"), &err), qPrintable(err));
        vm->disconnect();
        vncSrv.stop();
    }

    // 4. Full WindowsReplayRunner + Cross-Platform ParityComparator + IP-5 AI Diff (zero original mutation!)
    void test4_WindowsReplayRunnerDirectVncParityAndIp5AdvisoryDiff() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString payloadPath = td.filePath(QStringLiteral("sample_app.exe"));
        {
            QFile pf(payloadPath);
            QVERIFY(pf.open(QIODevice::WriteOnly));
            pf.write("MZ_SAMPLE_WINDOWS_EXE_PAYLOAD_V1");
        }
        const QString payloadSha = fileSha256(payloadPath);
        const QString wineDir = createPublishedWineReport(td.path(), payloadSha);
        QVERIFY(!wineDir.isEmpty());
        const QString origResSha = fileSha256(wineDir + QStringLiteral("/result.json"));
        const QString origMdSha = fileSha256(wineDir + QStringLiteral("/report.md"));

        MiniRfbServer vncSrv;
        const quint16 vncPort = vncSrv.start();

        // 4a. Payload SHA-256 mismatch MUST refuse same-version replay when allowPayloadMismatch=false
        const QString badPayload = td.filePath(QStringLiteral("tampered.exe"));
        {
            QFile bf(badPayload);
            QVERIFY(bf.open(QIODevice::WriteOnly));
            bf.write("TAMPERED_BINARY");
        }
        wv::WindowsReplayOptions badOpts;
        badOpts.sourceWineReportDir = wineDir;
        badOpts.outputReportBaseDir = td.filePath(QStringLiteral("bad_replays"));
        badOpts.localPayloadPath = badPayload;
        badOpts.targetConfig.vncPort = vncPort;
        const wv::WindowsReplayOutcome badOut = wv::WindowsReplayRunner::run(badOpts);
        QVERIFY(!badOut.ok);
        QCOMPARE(badOut.payloadVerificationStatus, QStringLiteral("sha256_mismatch"));

        // 4b. Valid DirectVNC replay + automatic Wine-vs-Windows ParityComparator + IP-5 AI diff
        auto mockAi = std::make_shared<MockIp5AiTransport>();
        wv::AiConfig aiCfg;
        aiCfg.enabled = true;
        aiCfg.endpoint = QStringLiteral("https://mock.local/v1");
        aiCfg.model = QStringLiteral("deepseek-flash");
        aiCfg.allowVisionInput = true;
        wv::AiGateway gw(aiCfg, mockAi);

        wv::WindowsReplayOptions opts;
        opts.sourceWineReportDir = wineDir;
        opts.outputReportBaseDir = td.filePath(QStringLiteral("win_replays"));
        opts.compareOutputDir = td.filePath(QStringLiteral("wine_vs_win_cmp"));
        opts.localPayloadPath = payloadPath;
        opts.selectedCaseIds = QStringList{QStringLiteral("BASE-02"), QStringLiteral("TC-WIN-01"), QStringLiteral("TC-WIN-02")};
        opts.targetConfig.adapterType = wv::WindowsAdapterType::DirectVnc;
        opts.targetConfig.vncHost = QStringLiteral("127.0.0.1");
        opts.targetConfig.vncPort = vncPort;
        opts.aiGateway = &gw;

        const wv::WindowsReplayOutcome out = wv::WindowsReplayRunner::run(opts);
        QVERIFY2(out.ok, qPrintable(out.errorMessage));
        QCOMPARE(out.payloadVerificationStatus, QStringLiteral("verified_local_source"));
        QVERIFY(out.capabilities.vncDisplay);
        QVERIFY(!out.capabilities.processTelemetry);

        // Original Wine report MUST remain byte-for-byte untouched!
        QCOMPARE(fileSha256(wineDir + QStringLiteral("/result.json")), origResSha);
        QCOMPARE(fileSha256(wineDir + QStringLiteral("/report.md")), origMdSha);

        // Verify honest Windows case statuses:
        // BASE-01 = NOT_SUPPORTED (WINE_SANDBOX_ONLY), BASE-04 = BLOCKED (no process_telemetry),
        // BASE-02 / TC-WIN-01 / TC-WIN-02 = PASS!
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.windowsResult.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("BASE-01")).status), QStringLiteral("NOT_SUPPORTED"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("BASE-04")).status), QStringLiteral("BLOCKED"));
        QVERIFY(byId.value(QStringLiteral("BASE-04")).reasonCode.contains(QStringLiteral("process_telemetry")));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("BASE-02")).status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-WIN-01")).status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-WIN-02")).status), QStringLiteral("PASS"));

        // Verify automatic cross-platform comparison + side-by-side images + IP-5 advisory analysis
        QVERIFY(out.comparisonExecuted);
        QVERIFY(out.comparisonReport.crossPlatformMode);
        QCOMPARE(out.comparisonReport.platformA, QStringLiteral("WINE"));
        QCOMPARE(out.comparisonReport.platformB, QStringLiteral("WINDOWS"));
        QVERIFY(out.comparisonReport.functionalComparable);
        QVERIFY(out.comparisonReport.visualComparable);
        QVERIFY(out.comparisonReport.regressionGatePassed);
        QVERIFY(mockAi->calls >= 1);
        QVERIFY(mockAi->receivedImage);
        QVERIFY(out.comparisonReport.aiDiffAnalysis.value(QLatin1String("ok")).toBool());
        QVERIFY(out.comparisonReport.aiDiffAnalysis.value(QLatin1String("advisory_only")).toBool());

        // Verify paired screenshotAPath, screenshotBPath, and diffImageRelPath exist on disk
        bool sawPaired = false;
        for (const auto &ci : out.comparisonReport.cases) {
            if (ci.caseId == QLatin1String("BASE-02")) {
                QVERIFY(QFileInfo::exists(ci.screenshotAPath));
                QVERIFY(QFileInfo::exists(ci.screenshotBPath));
                QVERIFY(QFileInfo::exists(out.comparisonDir + QLatin1Char('/') + ci.diffImageRelPath));
                QVERIFY(ci.visualComparable);
                QVERIFY(ci.visualSsim > 0.85);
                sawPaired = true;
            }
        }
        QVERIFY(sawPaired);

        // Verify Markdown report includes Section 3 IP-5 advisory section
        QFile mdFile(out.comparisonDir + QStringLiteral("/comparison_report.md"));
        QVERIFY(mdFile.open(QIODevice::ReadOnly));
        const QString mdText = QString::fromUtf8(mdFile.readAll());
        QVERIFY(mdText.contains(QStringLiteral("IP-5")));

        vncSrv.stop();
    }

    // 5. Real-world interoperability test: Pure-Qt5 RfbClient against live Xvfb + real x11vnc!
    void test5_RealX11VncOnXvfbLiveInteroperability() {
        const QString x11vncBin = QStandardPaths::findExecutable(QStringLiteral("x11vnc"));
        if (x11vncBin.isEmpty()) {
            QSKIP("x11vnc not installed on host");
        }
        QTemporaryDir td;
        QVERIFY(td.isValid());
        wv::XvfbDisplayDriver xvfb(td.path());
        QString err;
        if (!xvfb.start(640, 400, &err)) {
            QSKIP(qPrintable(QStringLiteral("Xvfb unavailable: %1").arg(err)));
        }

        // Pick an unused localhost port
        QTcpServer probe;
        QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
        const quint16 vncPort = probe.serverPort();
        probe.close();

        QProcess vncProc;
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("DISPLAY"), xvfb.displayName());
        if (!xvfb.xauthFile().isEmpty()) {
            env.insert(QStringLiteral("XAUTHORITY"), xvfb.xauthFile());
        }
        vncProc.setProcessEnvironment(env);
        vncProc.start(x11vncBin, {QStringLiteral("-display"), xvfb.displayName(),
                                  QStringLiteral("-rfbport"), QString::number(vncPort),
                                  QStringLiteral("-localhost"), QStringLiteral("-nopw"),
                                  QStringLiteral("-forever"), QStringLiteral("-shared"),
                                  QStringLiteral("-noxdamage"), QStringLiteral("-quiet")});
        QVERIFY2(vncProc.waitForStarted(3000), "Failed to start x11vnc");

        wv::RfbClient client;
        bool connected = false;
        for (int i = 0; i < 20; ++i) {
            if (client.connectToHost(QStringLiteral("127.0.0.1"), vncPort, QString(), 1500, &err)) {
                connected = true;
                break;
            }
            QThread::msleep(150);
        }
        QVERIFY2(connected, qPrintable(QStringLiteral("RfbClient failed connecting to real x11vnc: %1").arg(err)));
        QCOMPARE(client.framebufferSize(), QSize(640, 400));

        QImage liveFrame;
        QVERIFY2(client.captureFramebuffer(&liveFrame, false, 4000, &err), qPrintable(err));
        QCOMPARE(liveFrame.size(), QSize(640, 400));
        QVERIFY2(client.sendClick(100, 100, 1, &err), qPrintable(err));
        QVERIFY2(client.sendKeyCombo({QStringLiteral("Escape")}, &err), qPrintable(err));

        client.disconnect();
        vncProc.terminate();
        if (!vncProc.waitForFinished(2000)) {
            vncProc.kill();
            vncProc.waitForFinished(1000);
        }
        xvfb.stop();
    }
};

QTEST_MAIN(TestM3WindowsParity)
#include "test_m3_windows_parity.moc"
