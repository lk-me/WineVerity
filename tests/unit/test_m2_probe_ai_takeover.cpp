#include "ai/ai_gateway.h"
#include "ai/privacy_guard.h"
#include "display/display_driver.h"
#include "engine/high_explorer.h"
#include "engine/test_runner.h"
#include "engine/vnc_takeover.h"
#include "plan/plan_compiler.h"
#include "probe/control_probe.h"
#include "probe/som_annotator.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QtTest>

#include <sys/stat.h>
#include <unistd.h>

namespace {

QImage makeNonBlankImage(const QColor &accent = QColor(42, 110, 187)) {
    QImage img(520, 340, QImage::Format_RGB32);
    img.fill(QColor(238, 243, 249));
    QPainter p(&img);
    p.fillRect(QRect(20, 20, 480, 40), accent);
    p.fillRect(QRect(30, 90, 140, 36), QColor(34, 139, 34));
    p.fillRect(QRect(200, 90, 140, 36), QColor(200, 40, 40));
    return img;
}

QString buildM2MockDeb(QTemporaryDir &td, const QString &pkgName) {
    const QString stage = td.filePath(QStringLiteral("stage-") + pkgName);
    const QString appRoot = stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName;
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(appRoot + QStringLiteral("/bin"));

    QFile ctrl(stage + QStringLiteral("/DEBIAN/control"));
    if (!ctrl.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    ctrl.write(QStringLiteral(
                   "Package: %1\nVersion: 1.0.0\nArchitecture: amd64\n"
                   "Maintainer: WineVerity QA <qa@wv.local>\n"
                   "Description: Mock package for M2 unit tests\n")
                   .arg(pkgName).toUtf8());
    ctrl.close();

    const QString launcherRel = QStringLiteral("/opt/exeharbor-apps/%1/bin/%1").arg(pkgName);
    QFile sh(stage + launcherRel);
    if (!sh.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    sh.write(QStringLiteral(
                 "#!/bin/sh\n"
                 "PKG=\"%1\"\n"
                 "CKEY=\"mock1\"\n"
                 "APP_ROOT=\"/opt/exeharbor-apps/%1\"\n"
                 "TEMPLATE=\"/opt/exeharbor-apps/%1/template\"\n"
                 "exec python3 -c 'import os, signal, time, sys\n"
                 "stop = os.path.join(os.environ.get(\"WV_TASK_FILES_DIR\", \"/tmp\"), \"mock_exit\")\n"
                 "signal.signal(signal.SIGTERM, lambda s, f: sys.exit(0))\n"
                 "for _ in range(1200):\n"
                 "    if os.path.exists(stop): sys.exit(0)\n"
                 "    time.sleep(0.05)\n"
                 "'\n").arg(pkgName).toUtf8());
    sh.close();
    sh.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                      | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                      | QFileDevice::ReadOther | QFileDevice::ExeOther);

    QFile desk(stage + QStringLiteral("/usr/share/applications/%1.desktop").arg(pkgName));
    if (!desk.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    desk.write(QStringLiteral(
                   "[Desktop Entry]\nType=Application\nName=%1\nExec=%2\nCategories=Utility;\n")
                   .arg(pkgName, launcherRel).toUtf8());
    desk.close();

    const QString debPath = td.filePath(pkgName + QStringLiteral("_1.0.0_amd64.deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

class M2MockDisplay : public wv::IDisplayDriver {
public:
    QString windowTitle = QStringLiteral("WineVerity M2 Demo App");
    QImage frame = makeNonBlankImage();
    bool loginMode = false;
    bool menuOpen = false;
    bool failBlank = false;
    bool running = false;
    bool closed = false;
    QList<QPoint> *clicksSpy = nullptr;
    QStringList typedTexts;

    explicit M2MockDisplay(QString workDir, QList<QPoint> *spy = nullptr)
        : clicksSpy(spy), m_workDir(std::move(workDir)) {}

    QString driverName() const override { return QStringLiteral("mock_m2"); }
    QStringList capabilities() const override {
        return {
            QStringLiteral("display_capture"), QStringLiteral("window_match"),
            QStringLiteral("window_control"), QStringLiteral("window_ping"),
            QStringLiteral("keyboard"), QStringLiteral("pointer"),
            QStringLiteral("visual_match"),
        };
    }
    QString displayName() const override { return QStringLiteral(":92"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { running = true; return true; }
    void stop() override { running = false; }
    bool isRunning() const override { return running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!running || closed) return {};
        wv::WindowInfo w;
        w.windowId = loginMode ? 0x9100 : 0x9200;
        w.pid = ::getpid();
        w.title = loginMode ? QStringLiteral("WineVerity Sign In")
                            : (m_clickCount > 0
                                   ? QStringLiteral("%1 [clicks=%2]").arg(windowTitle).arg(m_clickCount)
                                   : windowTitle);
        w.wmClass = QStringLiteral("m2demo.exe");
        w.geometry = QRect(40, 40, 520, 340);
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }
    QImage captureWindow(quint64) override {
        if (failBlank) {
            QImage w(520, 340, QImage::Format_RGB32);
            w.fill(Qt::white);
            return w;
        }
        QImage out = frame.copy();
        if (menuOpen) {
            QPainter p(&out);
            p.fillRect(QRect(10, 24, 140, 90), QColor(245, 245, 245));
            p.setPen(Qt::black);
            p.drawRect(QRect(10, 24, 140, 90));
        }
        if (m_clickCount > 0) {
            QPainter p(&out);
            p.fillRect(QRect(30, 160, std::min(320, 40 + m_clickCount * 24), 28), QColor(34, 139, 90));
        }
        if (!typedTexts.isEmpty()) {
            QPainter p(&out);
            const QString tail = typedTexts.last();
            p.fillRect(QRect(30, 210, 420, 44), QColor(250, 252, 255));
            p.setPen(QColor(20, 40, 90));
            p.drawText(QRect(36, 216, 408, 32), Qt::AlignVCenter | Qt::AlignLeft, tail.right(36));
        }
        return out;
    }
    QImage captureScreen() override { return captureWindow(0); }
    bool pingWindow(quint64, int, int *ms) override { if (ms) *ms = 4; return running && !closed; }
    bool closeWindow(quint64) override {
        closed = true;
        const QString stopFile = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/mock_exit"));
        QFile f(stopFile);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write("exit\n");
        return true;
    }
    bool activateWindow(quint64) override { return running && !closed; }
    quint64 activeWindow() override { return (running && !closed) ? (loginMode ? 0x9100 : 0x9200) : 0; }
    bool sendKeySym(quint32) override { return true; }
    bool sendKeyDown(quint32 ks) override {
        m_down.append(ks);
        if (ks == 'f' && m_down.contains(0xffe9u)) menuOpen = true;
        if (ks == 0xff1bu) menuOpen = false;
        return true;
    }
    bool sendKeyUp(quint32 ks) override { m_down.removeAll(ks); return true; }
    bool sendText(const QString &text, quint64, const std::atomic<bool> *) override {
        typedTexts.append(text);
        return true;
    }
    bool sendClick(int x, int y, int) override {
        m_clickCount += 1;
        if (clicksSpy) clicksSpy->append(QPoint(x, y));
        return true;
    }
    void releaseAllKeys() override { m_down.clear(); }
    bool supportsPopupObservation() const override { return true; }
    QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override {
        if (!menuOpen) return {};
        wv::PopupWindowInfo p;
        p.windowId = 0x9999;
        p.pid = ::getpid();
        p.geometry = QRect(44, 64, 140, 90);
        p.windowType = QStringLiteral("popup_menu");
        p.menuLabel = QStringLiteral("File");
        p.menuItems = QStringList{QStringLiteral("Status"), QStringLiteral("Exit")};
        return {p};
    }

private:
    QString m_workDir;
    int m_clickCount = 0;
    QList<quint32> m_down;
};

class MockControlProbe : public wv::IControlProbe {
public:
    wv::ControlTreeSnapshot snapshot;
    bool available = true;

    QString probeName() const override { return QStringLiteral("mock_win32_probe"); }
    bool isAvailable() const override { return available; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override { return snapshot; }
};

class MockAiTransport : public wv::IAiTransport {
public:
    bool healthy = true;
    int visionCalls = 0;
    int visionProbeCalls = 0;
    int textCalls = 0;
    QList<QString> exploreResponses;
    QString ip1Response;
    QString ip3Response;
    QString ip4Response;
    QString ip6Response;

    bool checkHealth(const wv::AiConfig &, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = healthy ? QStringLiteral("mock ok") : QStringLiteral("mock offline");
        return healthy;
    }

    wv::AiRawResponse chatCompletion(const wv::AiConfig &,
                                     const QString &,
                                     const QString &systemPrompt,
                                     const QString &,
                                     const QByteArray &pngImageBytes,
                                     const std::atomic<bool> *) override {
        wv::AiRawResponse r;
        if (!healthy) {
            r.errorCode = QStringLiteral("AI_UNAVAILABLE");
            r.errorDetail = QStringLiteral("Mock AI offline");
            return r;
        }
        if (systemPrompt.contains(QLatin1String("vision capability probe")) && !pngImageBytes.isEmpty()) {
            visionProbeCalls += 1;
            QImage probeImg;
            probeImg.loadFromData(pngImageBytes, "PNG");
            const QString code = probeImg.text(QStringLiteral("wv_probe_code"));
            r.ok = true;
            r.httpStatus = 200;
            r.content = QStringLiteral("{\"digits\":\"%1\"}").arg(code);
            return r;
        }
        if (!pngImageBytes.isEmpty()) visionCalls += 1;
        else textCalls += 1;

        r.ok = true;
        r.httpStatus = 200;
        if (systemPrompt.contains(QLatin1String("IP-1"))) {
            r.content = ip1Response.isEmpty()
                ? QStringLiteral("{\"suggested_profile_id\":\"PROFILE_UTILITY_TOOL\",\"suggested_login_gate\":\"NONE\",\"candidate_cases\":[]}")
                : ip1Response;
        } else if (systemPrompt.contains(QLatin1String("IP-2"))) {
            if (!exploreResponses.isEmpty()) {
                r.content = exploreResponses.takeFirst();
            } else {
                r.content = QStringLiteral("{\"done\":true}");
            }
        } else if (systemPrompt.contains(QLatin1String("IP-3"))) {
            r.content = ip3Response.isEmpty()
                ? QStringLiteral("{\"classification\":\"SAFE_ONBOARDING\",\"dismiss_action\":\"escape\",\"explanation\":\"Welcome tip\"}")
                : ip3Response;
        } else if (systemPrompt.contains(QLatin1String("IP-4"))) {
            r.content = ip4Response.isEmpty()
                ? QStringLiteral("{\"findings\":[{\"kind\":\"overlap\",\"description\":\"Minor label touch\",\"confidence\":\"low\"}]}")
                : ip4Response;
        } else {
            r.content = ip6Response.isEmpty()
                ? QStringLiteral("{\"summary\":\"Window rendered blank white frame\",\"probable_causes\":[\"Missing D2D fallback\"],\"troubleshooting_steps\":[\"Inspect wine_error_excerpt.log\"],\"cited_evidence\":[\"TC-UTL-001\"]}")
                : ip6Response;
        }
        return r;
    }
};

wv::ControlTreeSnapshot buildSampleControlTree(bool includeSensitive = false) {
    wv::ControlTreeSnapshot snap;
    snap.valid = true;
    snap.probeName = QStringLiteral("mock_win32_probe");
    wv::WindowControlTree win;
    win.hwndHex = QStringLiteral("0x9200");
    win.pid = ::getpid();
    win.title = QStringLiteral("WineVerity M2 Demo App");
    win.rect = QRect(40, 40, 520, 340);

    wv::ControlNode safeBtn;
    safeBtn.controlId = QStringLiteral("w0_c0");
    safeBtn.className = QStringLiteral("BUTTON");
    safeBtn.role = QStringLiteral("push_button");
    safeBtn.name = QStringLiteral("Ping Action");
    safeBtn.rect = QRect(70, 130, 120, 32);
    safeBtn.visible = true;
    safeBtn.enabled = true;
    win.controls.append(safeBtn);

    wv::ControlNode destructiveBtn;
    destructiveBtn.controlId = QStringLiteral("w0_c1");
    destructiveBtn.className = QStringLiteral("BUTTON");
    destructiveBtn.role = QStringLiteral("push_button");
    destructiveBtn.name = QStringLiteral("Delete All Data");
    destructiveBtn.rect = QRect(240, 130, 120, 32);
    destructiveBtn.visible = true;
    destructiveBtn.enabled = true;
    destructiveBtn.destructive = true;
    win.controls.append(destructiveBtn);

    if (includeSensitive) {
        wv::ControlNode pwd;
        pwd.controlId = QStringLiteral("w0_c2");
        pwd.className = QStringLiteral("EDIT");
        pwd.role = QStringLiteral("password_edit");
        pwd.name = QStringLiteral("[REDACTED]");
        pwd.rect = QRect(70, 200, 220, 28);
        pwd.visible = true;
        pwd.enabled = true;
        pwd.sensitive = true;
        win.controls.append(pwd);
    }
    snap.windows.append(win);
    return snap;
}

} // namespace

class TestM2ProbeAiTakeover : public QObject {
    Q_OBJECT

private slots:
    void testPrivacyGuardRedactionAndSensitiveDetection();
    void testControlProbeParsingAndSomAnnotation();
    void testHighPreflightBlocksWhenAiUnavailable();
    void testHighModeFullPipelineIp1Ip2Ip4StressAndLowExport();
    void testHighExplorationStopsOnBudgetExhaustedAndSensitiveUi();
    void testIp3PopupClassifierAndIp6FailureDiagnostics();
    void testVncManualLoginTakeoverCompletedAndSkipped();
    void testDeepSeekApiKeyRealHttpAndTextOnlyExploration();
};

void TestM2ProbeAiTakeover::testPrivacyGuardRedactionAndSensitiveDetection() {
    const QString raw = QStringLiteral(
        "User alice@example.com phone 13812345678 Bearer eyJhbGciOiJIUzI1NiJ9 "
        "sk-1234567890abcdef123456 password=MySecret99 /home/mecry/secret.txt C:\\users\\alice\\doc.txt");
    const QString red = wv::PrivacyGuard::redactText(raw);
    QVERIFY(!red.contains(QStringLiteral("alice@example.com")));
    QVERIFY(!red.contains(QStringLiteral("13812345678")));
    QVERIFY(!red.contains(QStringLiteral("eyJhbGciOiJIUzI1NiJ9")));
    QVERIFY(!red.contains(QStringLiteral("sk-1234567890abcdef123456")));
    QVERIFY(!red.contains(QStringLiteral("MySecret99")));
    QVERIFY(!red.contains(QStringLiteral("/home/mecry")));
    QVERIFY(!red.contains(QStringLiteral("\\alice\\")));

    const QJsonObject safeObj = wv::PrivacyGuard::redactJson(QJsonObject{
        {"api_key", "secret-val"},
        {"path", "/home/mecry/app.deb"},
    });
    QCOMPARE(safeObj.value(QLatin1String("api_key")).toString(), QStringLiteral("[REDACTED]"));
    QVERIFY(!safeObj.value(QLatin1String("path")).toString().contains(QStringLiteral("mecry")));

    const wv::ControlTreeSnapshot sensTree = buildSampleControlTree(true);
    const wv::PrivacyCheckResult priv = wv::PrivacyGuard::checkScreenContext(
        QStringLiteral("Normal Title"), &sensTree);
    QVERIFY(!priv.safeToSend);
    QVERIFY(priv.blockReason.contains(QStringLiteral("SENSITIVE_UI_DETECTED")));
}

void TestM2ProbeAiTakeover::testControlProbeParsingAndSomAnnotation() {
    const QByteArray noisyStdout =
        "0024:fixme:win:something benign\n"
        "{\"schema_version\":\"0.2\",\"probe\":\"win32_hwnd\",\"windows\":[{"
        "\"hwnd\":\"0x100\",\"pid\":42,\"title\":\"App\",\"class_name\":\"W\",\"rect\":[0,0,520,340],"
        "\"controls\":["
        "{\"control_id\":\"w0_c0\",\"hwnd\":\"0x101\",\"class_name\":\"BUTTON\",\"role\":\"push_button\",\"name\":\"Refresh\",\"rect\":[30,90,120,32],\"visible\":true,\"enabled\":true,\"sensitive\":false,\"destructive\":false},"
        "{\"control_id\":\"w0_c1\",\"hwnd\":\"0x102\",\"class_name\":\"BUTTON\",\"role\":\"push_button\",\"name\":\"Delete Account\",\"rect\":[200,90,120,32],\"visible\":true,\"enabled\":true,\"sensitive\":false,\"destructive\":false},"
        "{\"control_id\":\"w0_c2\",\"hwnd\":\"0x103\",\"class_name\":\"EDIT\",\"role\":\"password_edit\",\"name\":\"secret123\",\"rect\":[30,180,200,28],\"visible\":true,\"enabled\":true,\"sensitive\":false,\"destructive\":false}"
        "]}]}\n";
    QString err;
    const wv::ControlTreeSnapshot snap = wv::ControlTreeSnapshot::parseJson(noisyStdout, &err);
    QVERIFY2(snap.valid, qPrintable(err));
    QCOMPARE(snap.windows.size(), 1);
    QCOMPARE(snap.windows[0].controls.size(), 3);
    // C++ defense-in-depth MUST mark Delete Account destructive & password_edit sensitive + redacted
    QVERIFY(snap.windows[0].controls[0].isSafeInteractive());
    QVERIFY(snap.windows[0].controls[1].destructive);
    QVERIFY(!snap.windows[0].controls[1].isSafeInteractive());
    QVERIFY(snap.windows[0].controls[2].sensitive);
    QCOMPARE(snap.windows[0].controls[2].name, QStringLiteral("[REDACTED]"));

    const wv::SomAnnotationResult som = wv::SomAnnotator::annotate(makeNonBlankImage(), snap);
    QCOMPARE(som.redactedSensitiveCount, 1);
    QCOMPARE(som.totalMarkedControls, 1);
    QCOMPARE(som.markToControl.value(1).name, QStringLiteral("Refresh"));
}

void TestM2ProbeAiTakeover::testHighPreflightBlocksWhenAiUnavailable() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildM2MockDeb(td, QStringLiteral("wv-m2-offline"));
    QVERIFY(!debPath.isEmpty());

    auto transport = std::make_shared<MockAiTransport>();
    transport->healthy = false;

    bool displayCreated = false;
    wv::TestRunner runner([&displayCreated](const QString &wd) -> wv::IDisplayDriver * {
        displayCreated = true;
        return new M2MockDisplay(wd);
    });

    wv::RunOptions opts;
    opts.inputPath = debPath;
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-ai-offline"));
    opts.intensity = wv::Intensity::High;
    opts.aiEnabled = true;
    opts.aiModel = QStringLiteral("mock-vlm");
    opts.aiTransportFactory = [transport]() { return transport; };

    const wv::RunOutcome out = runner.run(opts);
    QVERIFY(!displayCreated); // Blocked in preflight BEFORE launching sandbox/display!
    QCOMPARE(wv::toString(out.result.runStatus), QStringLiteral("BLOCKED"));
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PREFLIGHT_BLOCKED"));
    QCOMPARE(out.result.cases.size(), 0);
    QCOMPARE(out.result.defects.size(), 0);
}

void TestM2ProbeAiTakeover::testHighModeFullPipelineIp1Ip2Ip4StressAndLowExport() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildM2MockDeb(td, QStringLiteral("wv-m2-high"));
    QVERIFY(!debPath.isEmpty());

    auto transport = std::make_shared<MockAiTransport>();
    // IP-1 proposes 1 valid interactive AI_PLANNED case + 1 invalid unregistered action (must be rejected)
    transport->ip1Response = QStringLiteral(
        "{\"suggested_profile_id\":\"PROFILE_UTILITY_TOOL\",\"suggested_login_gate\":\"NONE\",\"candidate_cases\":["
        "{\"case_id\":\"TC-AI-PLAN-001\",\"name\":\"AI Planned Click Action Check\",\"category_id\":\"CAT_INTERACTION\","
        "\"severity\":\"P2\",\"required\":false,\"intensity\":\"LOW\",\"source\":\"AI_PLANNED\","
        "\"depends_on\":[\"BASE-02\"],\"platforms\":[\"WINE\"],\"requires\":[\"pointer\",\"display_capture\"],"
        "\"preconditions\":[\"APP_BUSINESS_READY\"],"
        "\"steps\":[{\"id\":\"s1\",\"action\":\"click\",\"target_name\":\"Ping Action\",\"require_observable_effect\":true},{\"id\":\"s2\",\"action\":\"assert_frame_not_blank\"}]},"
        "{\"case_id\":\"TC-AI-BOGUS\",\"name\":\"Invalid Action\",\"category_id\":\"CAT_RENDER\","
        "\"severity\":\"P2\",\"required\":false,\"intensity\":\"LOW\",\"source\":\"AI_PLANNED\","
        "\"depends_on\":[\"BASE-02\"],\"platforms\":[\"WINE\"],\"requires\":[],\"preconditions\":[],"
        "\"steps\":[{\"id\":\"s1\",\"action\":\"nonexistent_shell_exec\"}]}"
        "]}");
    transport->exploreResponses = QStringList{
        QStringLiteral("{\"done\":false,\"case_name\":\"Click Ping Action\",\"action\":\"click\",\"mark_id\":1,\"severity\":\"P2\"}"),
        QStringLiteral("{\"done\":true}"),
    };

    QList<QPoint> recordedClicks;
    wv::TestRunner runner([&recordedClicks](const QString &wd) -> wv::IDisplayDriver * {
        return new M2MockDisplay(wd, &recordedClicks);
    });

    const QString exportedLowPath = td.filePath(QStringLiteral("exported_dynamic_low.json"));
    wv::RunOptions opts;
    opts.inputPath = debPath;
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-m2-high"));
    opts.intensity = wv::Intensity::High;
    opts.aiEnabled = true;
    opts.aiModel = QStringLiteral("mock-vlm");
    opts.aiConfig.maxExploreDepth = 3;
    opts.aiConfig.maxVisionCalls = 10;
    opts.exportDynamicProfilePath = exportedLowPath;
    opts.steadySampleMsOverride = 1000;
    opts.gracefulExitTimeoutMsOverride = 4000;
    opts.aiTransportFactory = [transport]() { return transport; };
    opts.controlProbeFactory = []() -> wv::IControlProbe * {
        auto *p = new MockControlProbe();
        p->snapshot = buildSampleControlTree(false);
        return p;
    };

    const wv::RunOutcome out = runner.run(opts);
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));

    // Verify IP-1 valid case ran & invalid case was discarded; stress_approved_controls ran safely;
    // dynamic exploration case is in dynamicTotal (separate from fixedTotal!).
    QHash<QString, wv::CaseResult> byId;
    for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
    QVERIFY(byId.contains(QStringLiteral("TC-AI-PLAN-001")));
    QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-AI-PLAN-001")).status), QStringLiteral("PASS"));
    QVERIFY(!byId.contains(QStringLiteral("TC-AI-BOGUS")));
    QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-UTL-004")).status), QStringLiteral("PASS"));
    QString dynClickId;
    for (const auto &c : out.result.cases) {
        if (c.source == wv::CaseSource::AiRuntimeExpanded && c.caseId.startsWith(QLatin1String("TC-AI-CLK-"))) {
            dynClickId = c.caseId;
            break;
        }
    }
    QVERIFY2(!dynClickId.isEmpty(), "Expected deterministic semantic dynamic click case TC-AI-CLK-*");
    QCOMPARE(wv::toString(byId.value(dynClickId).status), QStringLiteral("PASS"));
    QCOMPARE(out.result.summary.dynamicTotal.pass, 1);

    // Verify Destructive button at x=300 was NEVER clicked; ONLY safe button at x=130 was clicked!
    QVERIFY(!recordedClicks.isEmpty());
    for (const QPoint &pt : recordedClicks) {
        QVERIFY2(pt.x() < 200, "Destructive button must NEVER be clicked!");
    }

    // Verify IP-4 visual finding recorded without altering PASS verdict
    QVERIFY(!out.result.aiExploration.value(QLatin1String("visual_findings")).toArray().isEmpty());

    // Verify dynamic cases persisted & constrained to LOW replay
    QVERIFY(QFileInfo(exportedLowPath).isFile());
    QFile ef(exportedLowPath);
    QVERIFY(ef.open(QIODevice::ReadOnly));
    const QJsonObject expObj = QJsonDocument::fromJson(ef.readAll()).object();
    const QJsonArray expCases = expObj.value(QLatin1String("cases")).toArray();
    QCOMPARE(expCases.size(), 1);
    QCOMPARE(expCases[0].toObject().value(QLatin1String("intensity")).toString(), QStringLiteral("LOW"));
    QVERIFY(!expCases[0].toObject().contains(QLatin1String("stress_profile")));
}

void TestM2ProbeAiTakeover::testHighExplorationStopsOnBudgetExhaustedAndSensitiveUi() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildM2MockDeb(td, QStringLiteral("wv-m2-guard"));
    QVERIFY(!debPath.isEmpty());

    // Part A: Sensitive UI present -> PRIVACY_BLOCKED, ZERO vision calls sent to AI transport
    {
        auto transport = std::make_shared<MockAiTransport>();
        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * { return new M2MockDisplay(wd); });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-m2-privacy"));
        opts.intensity = wv::Intensity::High;
        opts.aiEnabled = true;
        opts.aiConfig.maxExploreDepth = 3;
        opts.steadySampleMsOverride = 1000;
        opts.gracefulExitTimeoutMsOverride = 4000;
        opts.aiTransportFactory = [transport]() { return transport; };
        opts.controlProbeFactory = []() -> wv::IControlProbe * {
            auto *p = new MockControlProbe();
            p->snapshot = buildSampleControlTree(true); // includes ES_PASSWORD field!
            return p;
        };
        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(transport->visionCalls, 0); // NEVER send sensitive frame to VLM!
        QVERIFY(out.result.explorationStoppedEarly);
        QCOMPARE(out.result.explorationStopReason, QStringLiteral("PRIVACY_BLOCKED"));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("CONDITIONAL_PASS"));
    }

    // Part B: Budget exhausted (maxVisionCalls=1, depth=3) -> stops cleanly with AI_BUDGET_EXHAUSTED
    {
        auto transport = std::make_shared<MockAiTransport>();
        transport->exploreResponses = QStringList{
            QStringLiteral("{\"done\":false,\"case_name\":\"Step 1\",\"action\":\"click\",\"mark_id\":1,\"severity\":\"P2\"}"),
            QStringLiteral("{\"done\":false,\"case_name\":\"Step 2\",\"action\":\"click\",\"mark_id\":1,\"severity\":\"P2\"}"),
        };
        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * { return new M2MockDisplay(wd); });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-m2-budget"));
        opts.intensity = wv::Intensity::High;
        opts.aiEnabled = true;
        opts.aiConfig.maxVisionCalls = 1;
        opts.aiConfig.maxExploreDepth = 3;
        opts.steadySampleMsOverride = 1000;
        opts.gracefulExitTimeoutMsOverride = 4000;
        opts.aiTransportFactory = [transport]() { return transport; };
        opts.controlProbeFactory = []() -> wv::IControlProbe * {
            auto *p = new MockControlProbe();
            p->snapshot = buildSampleControlTree(false);
            return p;
        };
        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(transport->visionCalls, 1);
        QVERIFY(out.result.explorationStoppedEarly);
        QCOMPARE(out.result.explorationStopReason, QStringLiteral("AI_BUDGET_EXHAUSTED"));
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("CONDITIONAL_PASS"));
    }
}

void TestM2ProbeAiTakeover::testIp3PopupClassifierAndIp6FailureDiagnostics() {
    auto transport = std::make_shared<MockAiTransport>();
    wv::AiConfig cfg;
    cfg.enabled = true;
    wv::AiGateway gw(cfg, transport);

    // IP-3: SAFE_ONBOARDING allowed; LOGIN & APP_ERROR forbidden
    const wv::AiPopupDecision d1 = gw.classifyPopup(QStringLiteral("Tips"), QStringLiteral("Welcome!"), nullptr);
    QVERIFY(d1.ok && d1.allowAutoDismiss && d1.classification == wv::PopupClassification::SafeOnboarding);

    const wv::AiPopupDecision d2 = gw.classifyPopup(QStringLiteral("Sign In Required"), QStringLiteral("Enter password"), nullptr);
    QVERIFY(d2.ok && !d2.allowAutoDismiss && d2.classification == wv::PopupClassification::Login);

    transport->ip3Response = QStringLiteral("{\"classification\":\"APP_ERROR\",\"dismiss_action\":\"\",\"explanation\":\"Crash dialog\"}");
    const wv::AiPopupDecision d3 = gw.classifyPopup(QStringLiteral("Fatal Error"), QStringLiteral("0xC0000005"), nullptr);
    QVERIFY(d3.ok && !d3.allowAutoDismiss && d3.classification == wv::PopupClassification::AppError);

    // IP-6: Real run with FAIL triggers read-only diagnostic section in result.json & report.md
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildM2MockDeb(td, QStringLiteral("wv-m2-ip6"));
    QVERIFY(!debPath.isEmpty());

    wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
        auto *d = new M2MockDisplay(wd);
        d->failBlank = true; // triggers BASE-02 / TC-UTL-001 failure
        return d;
    });
    wv::RunOptions opts;
    opts.inputPath = debPath;
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-m2-ip6"));
    opts.intensity = wv::Intensity::Low;
    opts.aiEnabled = true;
    opts.readyTimeoutMsOverride = 1200;
    opts.gracefulExitTimeoutMsOverride = 3000;
    opts.aiTransportFactory = [transport]() { return transport; };

    const wv::RunOutcome out = runner.run(opts);
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
    QVERIFY(out.result.aiDiagnostics.value(QLatin1String("ok")).toBool());
    QFile md(out.reportDir + QStringLiteral("/report.md"));
    QVERIFY(md.open(QIODevice::ReadOnly));
    QVERIFY(QString::fromUtf8(md.readAll()).contains(QStringLiteral("AI 故障分析建议")));
}

void TestM2ProbeAiTakeover::testVncManualLoginTakeoverCompletedAndSkipped() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debPath = buildM2MockDeb(td, QStringLiteral("wv-m2-im"));
    QVERIFY(!debPath.isEmpty());

    // Case A: User completes manual login takeover -> TC-IM-002 executes and PASSes, OTP never logged!
    {
        M2MockDisplay *disp = nullptr;
        QString capturedOtp;
        wv::TestRunner runner([&disp](const QString &wd) -> wv::IDisplayDriver * {
            disp = new M2MockDisplay(wd);
            disp->loginMode = true;
            return disp;
        });

        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_IM_COLLAB");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-vnc-done"));
        opts.loginStrategy = QStringLiteral("manual_takeover");
        opts.steadySampleMsOverride = 1000;
        opts.gracefulExitTimeoutMsOverride = 4000;
        opts.takeoverCallback = [&disp, &capturedOtp](const wv::VncTakeoverInfo &info) -> wv::TakeoverOutcome {
            capturedOtp = info.oneTimePassword;
            // Simulate user signing in via VNC: login dialog closes, main window appears
            if (disp) disp->loginMode = false;
            return wv::TakeoverOutcome::Completed;
        };

        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(capturedOtp.size(), 8);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QHash<QString, wv::CaseStatus> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c.status);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-IM-001"))), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-IM-002"))), QStringLiteral("PASS"));

        // Ephemeral VNC password must NEVER leak into events.jsonl or result.json!
        QFile evFile(out.reportDir + QStringLiteral("/events.jsonl"));
        QVERIFY(evFile.open(QIODevice::ReadOnly));
        QVERIFY(!QString::fromUtf8(evFile.readAll()).contains(capturedOtp));
        QFile resFile(out.reportDir + QStringLiteral("/result.json"));
        QVERIFY(resFile.open(QIODevice::ReadOnly));
        QVERIFY(!QString::fromUtf8(resFile.readAll()).contains(capturedOtp));
    }

    // Case B: User skips manual login takeover -> TC-IM-002 SKIP / LOGIN_REQUIRED, offline TC-IM-001 PASS
    {
        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new M2MockDisplay(wd);
            d->loginMode = true;
            return d;
        });

        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_IM_COLLAB");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-vnc-skip"));
        opts.loginStrategy = QStringLiteral("manual_takeover");
        opts.steadySampleMsOverride = 1000;
        opts.gracefulExitTimeoutMsOverride = 4000;
        opts.takeoverCallback = [](const wv::VncTakeoverInfo &) -> wv::TakeoverOutcome {
            return wv::TakeoverOutcome::Skipped;
        };

        const wv::RunOutcome out = runner.run(opts);
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-IM-001")).status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-IM-002")).status), QStringLiteral("SKIP"));
        QCOMPARE(byId.value(QStringLiteral("TC-IM-002")).reasonCode, QStringLiteral("LOGIN_REQUIRED"));
    }
}

void TestM2ProbeAiTakeover::testDeepSeekApiKeyRealHttpAndTextOnlyExploration() {
    // 1. DeepSeek preset (deepseek-flash default with vision, deepseek-v4-pro text-only), URL normalization, key priority & masking
    const wv::AiConfig preset = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
    QCOMPARE(preset.providerId, QStringLiteral("deepseek"));
    QCOMPARE(preset.endpoint, QStringLiteral("https://api.deepseek.com/v1"));
    QCOMPARE(preset.model, QStringLiteral("deepseek-flash"));
    QCOMPARE(preset.apiKeyEnvVar, QStringLiteral("DEEPSEEK_API_KEY"));
    QVERIFY(preset.shouldSendVisionImage());
    QCOMPARE(wv::AiConfig::normalizeEndpointUrl(QStringLiteral("https://api.deepseek.com/v1/chat/completions/")),
             QStringLiteral("https://api.deepseek.com/v1"));
    QVERIFY(!wv::AiConfig::isLikelyTextOnlyModel(QStringLiteral("deepseek-flash")));
    QVERIFY(wv::AiConfig::isLikelyTextOnlyModel(QStringLiteral("deepseek-v4-pro")));
    QVERIFY(wv::AiConfig::isReasoningModel(QStringLiteral("deepseek-reasoner")));
    QVERIFY(!wv::AiConfig::isLikelyTextOnlyModel(QStringLiteral("gpt-4o-mini")));

    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString secretKey = QStringLiteral("sk-deepseektest1234567890abcdef9012");
    const QString fileKey = QStringLiteral("sk-fromfile1234567890abcdef5678");
    const QString keyFile = td.filePath(QStringLiteral("deepseek.key"));
    {
        QFile kf(keyFile);
        QVERIFY(kf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        kf.write("# DeepSeek key\n" + fileKey.toUtf8() + "\n");
    }

    // Priority: direct apiKey > apiKeyFile > env var
    wv::AiConfig keyCfg = preset;
    keyCfg.apiKeyFile = keyFile;
    QCOMPARE(keyCfg.resolveApiKey(), fileKey);
    keyCfg.apiKey = secretKey;
    QCOMPARE(keyCfg.resolveApiKey(), secretKey);
    QCOMPARE(keyCfg.maskedApiKey(), QStringLiteral("sk-d...9012"));
    QVERIFY(!keyCfg.maskedApiKey().contains(secretKey));

    // 2. Secure 0600 local persistence round-trip
    const QString cfgPath = td.filePath(QStringLiteral("cfg/ai_config.json"));
    QString err;
    QVERIFY2(wv::AiConfig::saveToFile(cfgPath, keyCfg, &err), qPrintable(err));
    struct stat st{};
    QCOMPARE(::stat(cfgPath.toUtf8().constData(), &st), 0);
    QCOMPARE(static_cast<int>(st.st_mode & 0777), 0600);

    wv::AiConfig loaded;
    QVERIFY2(wv::AiConfig::loadFromFile(cfgPath, &loaded, &err), qPrintable(err));
    QCOMPARE(loaded.providerId, QStringLiteral("deepseek"));
    QCOMPARE(loaded.endpoint, QStringLiteral("https://api.deepseek.com/v1"));
    QCOMPARE(loaded.model, QStringLiteral("deepseek-flash"));
    QCOMPARE(loaded.apiKey, secretKey);
    QVERIFY(loaded.shouldSendVisionImage());

    // Failure path clears output struct cleanly
    wv::AiConfig badLoaded = loaded;
    QVERIFY(!wv::AiConfig::loadFromFile(td.filePath(QStringLiteral("missing.json")), &badLoaded, &err));
    QVERIFY(badLoaded.apiKey.isEmpty());
    QVERIFY(!err.isEmpty());

    // 3. Real HttpAiTransport against an in-process localhost HTTP mock enforcing DeepSeek's API contract
    QTcpServer server;
    QVERIFY(server.listen(QHostAddress::LocalHost, 0));
    int modelsCalls = 0;
    int chatCalls = 0;
    int imageRejectedCalls = 0;
    bool reasonerSawTemperature = false;

    QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
        while (QTcpSocket *sock = server.nextPendingConnection()) {
            auto buf = std::make_shared<QByteArray>();
            QObject::connect(sock, &QTcpSocket::readyRead, sock, [&, sock, buf]() {
                buf->append(sock->readAll());
                const int hdrEnd = buf->indexOf("\r\n\r\n");
                if (hdrEnd < 0) return;
                const QByteArray hdrBytes = buf->left(hdrEnd);
                int contentLen = 0;
                QString authHeader;
                const QList<QByteArray> lines = hdrBytes.split('\n');
                const QString reqLine = QString::fromUtf8(lines.value(0)).trimmed();
                for (int i = 1; i < lines.size(); ++i) {
                    const QString l = QString::fromUtf8(lines[i]).trimmed();
                    if (l.startsWith(QLatin1String("Content-Length:"), Qt::CaseInsensitive)) {
                        contentLen = l.mid(15).trimmed().toInt();
                    } else if (l.startsWith(QLatin1String("Authorization:"), Qt::CaseInsensitive)) {
                        authHeader = l.mid(14).trimmed();
                    }
                }
                const int bodyStart = hdrEnd + 4;
                if (buf->size() < bodyStart + contentLen) return;
                const QByteArray body = buf->mid(bodyStart, contentLen);

                auto sendResp = [&](int code, const QByteArray &statusText, const QByteArray &json) {
                    const QByteArray resp =
                        "HTTP/1.1 " + QByteArray::number(code) + " " + statusText + "\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: " + QByteArray::number(json.size()) + "\r\n"
                        "Connection: close\r\n\r\n" + json;
                    sock->write(resp);
                    sock->flush();
                    sock->disconnectFromHost();
                };

                if (authHeader != QStringLiteral("Bearer %1").arg(secretKey)) {
                    sendResp(401, "Unauthorized",
                             R"({"error":{"message":"Authentication Fails, Your api key is invalid","code":"invalid_api_key"}})");
                    return;
                }

                if (reqLine.startsWith(QLatin1String("GET /v1/models "))) {
                    ++modelsCalls;
                    sendResp(200, "OK",
                             R"({"object":"list","data":[{"id":"deepseek-chat"},{"id":"deepseek-reasoner"}]})");
                    return;
                }

                if (reqLine.startsWith(QLatin1String("POST /v1/chat/completions "))) {
                    ++chatCalls;
                    const QJsonObject payload = QJsonDocument::fromJson(body).object();
                    const QString model = payload.value(QLatin1String("model")).toString();
                    if (model == QLatin1String("deepseek-reasoner") && payload.contains(QLatin1String("temperature"))) {
                        reasonerSawTemperature = true;
                    }
                    // Simulate DeepSeek rejecting image_url payloads with HTTP 400
                    if (body.contains("image_url")) {
                        ++imageRejectedCalls;
                        sendResp(400, "Bad Request",
                                 R"({"error":{"message":"Failed to deserialize: unknown variant `image_url`, expected `text`","type":"invalid_request_error"}})");
                        return;
                    }
                    sendResp(200, "OK",
                             R"({"choices":[{"message":{"role":"assistant","content":"{\"done\":false,\"case_name\":\"DeepSeek Text Click\",\"action\":\"click\",\"mark_id\":1,\"severity\":\"P2\"}"}}]})");
                    return;
                }
                sendResp(404, "Not Found", R"({"error":{"message":"not found"}})");
            });
            QObject::connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        }
    });

    const QString mockEp = QStringLiteral("http://127.0.0.1:%1/v1").arg(server.serverPort());

    // 3a. Bad API key -> clean 401 with API error message and zero key leak
    {
        wv::AiConfig badCfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        badCfg.enabled = true;
        badCfg.endpoint = mockEp;
        badCfg.apiKey = QStringLiteral("sk-wrongkey1234567890abcdef0000");
        wv::AiGateway gw(badCfg);
        QString detail;
        QVERIFY(!gw.checkHealth(&detail));
        QVERIFY2(detail.contains(QStringLiteral("http=401")), qPrintable(detail));
        QVERIFY2(detail.contains(QStringLiteral("Authentication Fails")), qPrintable(detail));
        QVERIFY(!detail.contains(badCfg.apiKey));
    }

    // 3b. Valid DeepSeek text-only model (deepseek-v4-pro) -> listModels + text-only IP-2 exploration (zero image_url sent!)
    {
        wv::AiConfig dsCfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        dsCfg.enabled = true;
        dsCfg.model = QStringLiteral("deepseek-v4-pro");
        dsCfg.endpoint = mockEp;
        dsCfg.apiKey = secretKey;
        wv::AiGateway gw(dsCfg);

        QStringList models;
        QString detail;
        QVERIFY2(gw.listModels(&models, &detail), qPrintable(detail));
        QCOMPARE(models, QStringList({QStringLiteral("deepseek-chat"), QStringLiteral("deepseek-reasoner")}));
        QVERIFY(modelsCalls >= 1);

        const wv::ControlTreeSnapshot tree = buildSampleControlTree(false);
        const QImage frame = makeNonBlankImage();
        const wv::SomAnnotationResult som = wv::SomAnnotator::annotate(frame, tree, QPoint(40, 40));
        const wv::AiExploreProposal prop = gw.proposeExplorationStep(
            som.annotatedImage, QStringLiteral("WineVerity M2 Demo App"), tree, som.markToControl, {}, 1, QStringLiteral("ds-test"));
        QVERIFY2(prop.ok, qPrintable(prop.detail));
        QCOMPARE(prop.action, QStringLiteral("click"));
        QCOMPARE(prop.targetMarkId, 1);
        QCOMPARE(imageRejectedCalls, 0); // DeepSeek text-only skipped image_url proactively!
        QCOMPARE(gw.visionCallsUsed(), 0);
        QCOMPARE(gw.textCallsUsed(), 1);

        // IP-4 visual keyframe review skips cleanly on text-only model without wasting an HTTP call
        const int callsBefore = chatCalls;
        const wv::AiVisualReview vr = gw.reviewVisualKeyframe(frame, QStringLiteral("Main"), &tree, QStringLiteral("after"));
        QVERIFY(!vr.ok);
        QCOMPARE(vr.reasonCode, QStringLiteral("AI_VISION_MODEL_NOT_CONFIGURED"));
        QCOMPARE(chatCalls, callsBefore);
    }

    // 3c. Custom proxy model that initially sends vision -> receives HTTP 400 image_url -> auto-falls back to text-only!
    {
        wv::AiConfig proxyCfg;
        proxyCfg.enabled = true;
        proxyCfg.providerId = QStringLiteral("custom");
        proxyCfg.endpoint = mockEp;
        proxyCfg.model = QStringLiteral("my-custom-deepseek-alias");
        proxyCfg.apiKey = secretKey;
        proxyCfg.allowVisionInput = true;
        wv::AiGateway gw(proxyCfg);

        const wv::ControlTreeSnapshot tree = buildSampleControlTree(false);
        const QImage frame = makeNonBlankImage();
        const wv::SomAnnotationResult som = wv::SomAnnotator::annotate(frame, tree, QPoint(40, 40));
        const wv::AiExploreProposal prop = gw.proposeExplorationStep(
            som.annotatedImage, QStringLiteral("WineVerity M2 Demo App"), tree, som.markToControl, {}, 1, QStringLiteral("proxy-fb"));
        QVERIFY2(prop.ok, qPrintable(prop.detail));
        QCOMPARE(prop.action, QStringLiteral("click"));
        QCOMPARE(imageRejectedCalls, 1); // Tried once, got 400 image_url, auto-fell back and succeeded!
    }

    // 3d. deepseek-reasoner omits temperature field
    {
        wv::HttpAiTransport http;
        wv::AiConfig rCfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        rCfg.enabled = true;
        rCfg.endpoint = mockEp;
        rCfg.model = QStringLiteral("deepseek-reasoner");
        rCfg.apiKey = secretKey;
        const wv::AiRawResponse resp = http.chatCompletion(rCfg, rCfg.model, QStringLiteral("sys"), QStringLiteral("usr"), {});
        QVERIFY2(resp.ok, qPrintable(resp.errorDetail));
        QVERIFY(!reasonerSawTemperature);
    }

    // 4. End-to-end HIGH run with DeepSeek API key: raw API key must NEVER appear in report/result/events!
    {
        const QString debPath = buildM2MockDeb(td, QStringLiteral("wv-m2-deepseek"));
        QVERIFY(!debPath.isEmpty());
        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * { return new M2MockDisplay(wd); });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-m2-deepseek"));
        opts.intensity = wv::Intensity::High;
        opts.aiEnabled = true;
        opts.aiConfig = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        opts.aiConfig.enabled = true;
        opts.aiConfig.endpoint = mockEp;
        opts.aiConfig.apiKey = secretKey;
        opts.aiConfig.maxExploreDepth = 1;
        opts.steadySampleMsOverride = 1000;
        opts.gracefulExitTimeoutMsOverride = 4000;
        opts.controlProbeFactory = []() -> wv::IControlProbe * {
            auto *p = new MockControlProbe();
            p->snapshot = buildSampleControlTree(false);
            return p;
        };
        const wv::RunOutcome out = runner.run(opts);
        QVERIFY(out.published);
        QVERIFY(out.result.aiExploration.value(QLatin1String("ran")).toBool());
        QVERIFY(out.result.aiExploration.value(QLatin1String("steps_executed")).toInt() >= 1);
        for (const QString &fname : {QStringLiteral("result.json"), QStringLiteral("events.jsonl"), QStringLiteral("report.md")}) {
            QFile f(out.reportDir + QLatin1Char('/') + fname);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QString content = QString::fromUtf8(f.readAll());
            QVERIFY2(!content.contains(secretKey), qPrintable(QStringLiteral("API key leaked into ") + fname));
        }
    }
}

QTEST_MAIN(TestM2ProbeAiTakeover)
#include "test_m2_probe_ai_takeover.moc"
