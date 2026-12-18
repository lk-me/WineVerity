#include "ai/ai_gateway.h"
#include "ai/app_case_author.h"
#include "display/display_driver.h"
#include "display/xvfb_display_driver.h"
#include "engine/failure_attributor.h"
#include "engine/test_runner.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "probe/capability_probe.h"
#include "probe/control_probe.h"
#include "report/report_writer.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

QImage makeNonBlankImage(int w, int h, QColor bg = QColor(235, 242, 250), QColor bar = QColor(42, 110, 187)) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(bg);
    QPainter p(&img);
    p.fillRect(20, 20, std::max(40, w - 40), 42, bar);
    p.setPen(QColor(255, 255, 255));
    p.drawText(30, 48, QStringLiteral("WineVerity Batch1 Window %1x%2").arg(w).arg(h));
    return img;
}

QString buildFixtureDeb(QTemporaryDir &td, const QString &pkgName, const QString &extraArgs = QString()) {
    const QString exePath = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/build/fixtures/wv-fixture-gui-x86.exe");
    const QString script = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/tests/fixtures/build_test_deb.py");
    if (!QFileInfo::exists(exePath)) return {};
    const QString outDir = td.filePath(QStringLiteral("debs_") + pkgName);
    QDir().mkpath(outDir);
    QStringList args{
        script,
        QStringLiteral("--exe"), exePath,
        QStringLiteral("--output-dir"), outDir,
        QStringLiteral("--package"), pkgName,
        QStringLiteral("--layout"), QStringLiteral("default"),
    };
    if (!extraArgs.isEmpty()) {
        args << (QStringLiteral("--extra-args=") + extraArgs);
    }
    QProcess p;
    p.start(QStringLiteral("python3"), args);
    if (!p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return outDir + QStringLiteral("/%1_default_1.0.0_amd64.deb").arg(pkgName);
}

QString buildMockShellDeb(QTemporaryDir &td, const QString &pkgName, const QString &scriptBody = QStringLiteral("sleep 30")) {
    const QString stage = td.filePath(QStringLiteral("stage_") + pkgName);
    const QString appBinDir = stage + QStringLiteral("/opt/exeharbor-apps/%1/bin").arg(pkgName);
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(appBinDir);
    QDir().mkpath(stage + QStringLiteral("/opt/exeharbor-apps/%1/prefix_template/drive_c/app").arg(pkgName));

    {
        QFile cf(stage + QStringLiteral("/DEBIAN/control"));
        if (!cf.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        cf.write(QStringLiteral("Package: %1\nVersion: 1.0.0\nArchitecture: amd64\nMaintainer: test\nDescription: Batch1 mock\n")
                     .arg(pkgName).toUtf8());
    }
    {
        QFile lf(appBinDir + QLatin1Char('/') + pkgName);
        if (!lf.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        lf.write(QStringLiteral("#!/usr/bin/env bash\nset -e\n%1\n").arg(scriptBody).toUtf8());
        lf.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                          | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                          | QFileDevice::ReadOther | QFileDevice::ExeOther);
    }
    {
        QFile df(stage + QStringLiteral("/usr/share/applications/%1.desktop").arg(pkgName));
        if (!df.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        df.write(QStringLiteral("[Desktop Entry]\nType=Application\nName=%1\nExec=/opt/exeharbor-apps/%1/bin/%1\nCategories=Office;\n")
                     .arg(pkgName).toUtf8());
    }
    const QString debPath = td.filePath(pkgName + QStringLiteral("_1.0.0_amd64.deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

// Configurable mock display driver for deterministic F1, F2, F5, F8, A3 tests
class Batch1MockDisplay : public wv::IDisplayDriver {
public:
    explicit Batch1MockDisplay(QString wd) : m_wd(std::move(wd)) {
        frame = makeNonBlankImage(960, 680);
    }

    bool running = false;
    bool windowAlive = true;
    bool rejectKeyDown = false;
    bool closeWindowOnAltF4 = false;
    bool closeWindowOnSecondHotkey = false;
    bool ignoreCtrlN = false;
    bool changeFrameOnHotkey = false;
    int hotkeyCount = 0;
    int relaunchResetCount = 0;
    quint64 winId = 0x4100;
    QString winTitle = QStringLiteral("Mock Excel 2024 - Book1");
    QRect winGeom = QRect(40, 40, 960, 680);
    QImage frame;
    QString clipText;

    QString driverName() const override { return QStringLiteral("batch1_mock"); }
    QStringList capabilities() const override {
        return QStringList{
            QStringLiteral("display_capture"), QStringLiteral("window_match"),
            QStringLiteral("window_control"), QStringLiteral("window_ping"),
            QStringLiteral("keyboard"), QStringLiteral("pointer"),
            QStringLiteral("visual_match"),
        };
    }
    QString displayName() const override { return QStringLiteral(":91"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { running = true; return true; }
    void stop() override { running = false; }
    bool isRunning() const override { return running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!running || !windowAlive) return {};
        wv::WindowInfo w;
        w.windowId = winId;
        w.pid = 0;
        w.title = winTitle;
        w.wmClass = QStringLiteral("excel.exe");
        w.geometry = winGeom;
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }
    QImage captureWindow(quint64 id) override {
        if (!running || !windowAlive || id != winId) return {};
        return frame;
    }
    QImage captureScreen() override {
        return running ? makeNonBlankImage(1280, 800, QColor(30, 35, 45), QColor(180, 60, 60)) : QImage();
    }
    bool pingWindow(quint64 id, int, int *elapsedMsOut) override {
        if (elapsedMsOut) *elapsedMsOut = 3;
        return running && windowAlive && id == winId;
    }
    bool closeWindow(quint64 id) override {
        if (id == winId) {
            windowAlive = false;
            return true;
        }
        return false;
    }
    bool activateWindow(quint64 id) override { return running && windowAlive && id == winId; }
    quint64 activeWindow() override { return (running && windowAlive) ? winId : 0; }
    bool sendKeySym(quint32) override { return !rejectKeyDown && windowAlive; }
    bool sendKeyDown(quint32 keysym) override {
        if (rejectKeyDown || !windowAlive) return false;
        m_downSyms.append(keysym);
        return true;
    }
    bool sendKeyUp(quint32 keysym) override {
        if (rejectKeyDown) return false;
        const bool hadAlt = m_downSyms.contains(0xffe9u);
        const bool hadCtrl = m_downSyms.contains(0xffe3u);
        if (keysym == 0xffc1u && hadAlt && closeWindowOnAltF4) {
            windowAlive = false;
        }
        if ((keysym == 'b' || keysym == 'B' || keysym == 'n' || keysym == 'N') && hadCtrl) {
            ++hotkeyCount;
            if (closeWindowOnSecondHotkey && hotkeyCount >= 2) {
                windowAlive = false;
            }
            if ((keysym == 'n' || keysym == 'N') && !ignoreCtrlN) {
                winTitle = QStringLiteral("Mock Excel 2024 - Book2");
                frame = makeNonBlankImage(960, 680, QColor(255, 255, 240), QColor(20, 140, 80));
            } else if ((keysym == 'b' || keysym == 'B') && changeFrameOnHotkey) {
                frame = makeNonBlankImage(960, 680, QColor(235, 242, 250), QColor(200, 90, 20));
            }
        }
        m_downSyms.removeAll(keysym);
        return true;
    }
    bool sendClick(int, int, int) override { return running && windowAlive; }
    void releaseAllKeys() override { m_downSyms.clear(); }
    bool supportsClipboard() const override { return true; }
    bool setClipboardText(const QString &t) override { clipText = t; return true; }
    QString getClipboardText() override { return clipText; }

private:
    QString m_wd;
    QList<quint32> m_downSyms;
};

class EmptyRibbonControlProbe : public wv::IControlProbe {
public:
    QString probeName() const override { return QStringLiteral("empty_ribbon_probe"); }
    bool isAvailable() const override { return true; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = QStringLiteral("win32_mock_empty");
        wv::WindowControlTree pw;
        pw.title = QStringLiteral("Mock Excel 2024 - Book1");
        pw.className = QStringLiteral("XLMAIN");
        pw.rect = QRect(40, 40, 960, 680);
        // Only 1 generic container control, 0 ribbon buttons -> control_tree_usable MUST be false!
        wv::ControlNode c1;
        c1.name = QStringLiteral("MsoCommandBarDock");
        c1.role = QStringLiteral("control");
        c1.rect = QRect(40, 64, 960, 120);
        c1.visible = true;
        c1.enabled = true;
        pw.controls.append(c1);
        snap.windows.append(pw);
        return snap;
    }
};

class VisionProbeMockTransport : public wv::IAiTransport {
public:
    bool answerAccurately = true;
    bool returnHttp400VisionUnsupported = false;
    QByteArray lastImageBytes;
    QString lastModel;
    QString lastUserText;
    int visionCalls = 0;

    bool checkHealth(const wv::AiConfig &, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = QStringLiteral("mock healthy");
        return true;
    }

    wv::AiRawResponse chatCompletion(const wv::AiConfig &,
                                     const QString &model,
                                     const QString &,
                                     const QString &userText,
                                     const QByteArray &pngImageBytes,
                                     const std::atomic<bool> *) override {
        wv::AiRawResponse r;
        lastModel = model;
        lastUserText = userText;
        if (!pngImageBytes.isEmpty()) {
            ++visionCalls;
            lastImageBytes = pngImageBytes;
            if (returnHttp400VisionUnsupported) {
                r.ok = false;
                r.httpStatus = 400;
                r.visionUnsupported = true;
                r.errorCode = QStringLiteral("AI_HTTP_ERROR");
                r.errorDetail = QStringLiteral("unknown variant `image_url`, expected `text`");
                return r;
            }
            // Extract expected code from test helper callback if provided, or fail with wrong code
            r.ok = true;
            r.httpStatus = 200;
            if (answerAccurately && codeResolver) {
                r.content = QStringLiteral("{\"digits\":\"%1\"}").arg(codeResolver(pngImageBytes));
            } else {
                r.content = QStringLiteral("{\"digits\":\"0000\"}");
            }
            return r;
        }
        r.ok = true;
        r.httpStatus = 200;
        r.content = QStringLiteral("{\"cases\":[]}");
        return r;
    }

    std::function<QString(const QByteArray &)> codeResolver;
};

} // namespace

class TestReview7Batch1 : public QObject {
    Q_OBJECT

private slots:
    // 1. F1: Optional runtime failure MUST be BLOCKED (never SKIP), events.jsonl also BLOCKED, no fake <50ms PASS
    void testF1_OptionalRuntimeBlockedNeverSkipAndNoFakeFastPass() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString debPath = buildMockShellDeb(td, QStringLiteral("wv-b1-f1"));
        QVERIFY(!debPath.isEmpty());

        const QString profDir = td.filePath(QStringLiteral("profiles"));
        QDir().mkpath(profDir);
        const QString srcProf = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        for (const QString &fn : QStringList{QStringLiteral("action_registry.json"), QStringLiteral("baseline_l0.json")}) {
            QVERIFY(QFile::copy(srcProf + QLatin1Char('/') + fn, profDir + QLatin1Char('/') + fn));
        }

        // Custom profile with optional click (missing target) and optional hotkey (driver rejects key)
        QJsonObject profObj{
            {"schema_version", QStringLiteral("0.2")},
            {"profile_id", QStringLiteral("PROFILE_B1_F1")},
            {"display_name", QStringLiteral("Batch1 F1 Test")},
            {"default_lifecycle", QStringLiteral("GUI")},
            {"cases", QJsonArray{
                QJsonObject{
                    {"case_id", QStringLiteral("TC-F1-OPT-CLICK")},
                    {"name", QStringLiteral("Optional semantic click missing target")},
                    {"category_id", QStringLiteral("CAT_INTERACTION")},
                    {"severity", QStringLiteral("P2")},
                    {"required", false},
                    {"intensity", QStringLiteral("LOW")},
                    {"source", QStringLiteral("FIXED")},
                    {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
                    {"platforms", QJsonArray{QStringLiteral("WINE")}},
                    {"steps", QJsonArray{
                        QJsonObject{{"id", "s1"}, {"action", "click"}, {"target_name", "NonExistentRibbonBtn"}, {"timeout_ms", 1000}},
                        QJsonObject{{"id", "s2"}, {"action", "assert_frame_not_blank"}, {"timeout_ms", 1000}},
                    }},
                },
                QJsonObject{
                    {"case_id", QStringLiteral("TC-F1-OPT-KEY")},
                    {"name", QStringLiteral("Optional hotkey send failed")},
                    {"category_id", QStringLiteral("CAT_INTERACTION")},
                    {"severity", QStringLiteral("P2")},
                    {"required", false},
                    {"intensity", QStringLiteral("LOW")},
                    {"source", QStringLiteral("FIXED")},
                    {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
                    {"platforms", QJsonArray{QStringLiteral("WINE")}},
                    {"steps", QJsonArray{
                        QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Ctrl", "B"}}, {"timeout_ms", 1000}},
                        QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}, {"timeout_ms", 1000}},
                    }},
                },
            }},
        };
        {
            QFile pf(profDir + QStringLiteral("/b1_f1.json"));
            QVERIFY(pf.open(QIODevice::WriteOnly | QIODevice::Truncate));
            pf.write(QJsonDocument(profObj).toJson(QJsonDocument::Indented));
        }

        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new Batch1MockDisplay(wd);
            d->rejectKeyDown = true;
            return d;
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_B1_F1");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_f1"));
        opts.steadySampleMsOverride = 120;
        opts.gracefulExitTimeoutMsOverride = 1500;
        opts.disableProcessTelemetry = true;
        opts.controlProbeFactory = []() -> wv::IControlProbe * { return new EmptyRibbonControlProbe(); };

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);

        // F1: BOTH optional runtime failures MUST be BLOCKED, NEVER SKIP!
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-F1-OPT-CLICK")).status), QStringLiteral("BLOCKED"));
        QVERIFY(!byId.value(QStringLiteral("TC-F1-OPT-CLICK")).required);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-F1-OPT-KEY")).status), QStringLiteral("BLOCKED"));
        QVERIFY(!byId.value(QStringLiteral("TC-F1-OPT-KEY")).required);

        // events.jsonl MUST also record BLOCKED (not SKIP) for TC-F1-OPT-KEY step
        QFile ef(out.reportDir + QStringLiteral("/events.jsonl"));
        QVERIFY(ef.open(QIODevice::ReadOnly));
        const QString evText = QString::fromUtf8(ef.readAll());
        QVERIFY2(!evText.contains(QStringLiteral("\"case_id\":\"TC-F1-OPT-KEY\",\"step_id\":\"s1\",\"status\":\"SKIP\"")),
                 "F1 BUG: events.jsonl still rewrote optional step BLOCKED into SKIP!");
    }

    // 2. F2: Session loss single root-cause, controlled relaunch recovery, and anti-masking spontaneous crash
    void testF2_SessionLossSingleRootCauseControlledRelaunchAndAntiMasking() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString debPath = buildMockShellDeb(td, QStringLiteral("wv-b1-f2"));
        QVERIFY(!debPath.isEmpty());

        const QString profDir = td.filePath(QStringLiteral("profiles"));
        QDir().mkpath(profDir);
        const QString srcProf = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        for (const QString &fn : QStringList{QStringLiteral("action_registry.json"), QStringLiteral("baseline_l0.json")}) {
            QVERIFY(QFile::copy(srcProf + QLatin1Char('/') + fn, profDir + QLatin1Char('/') + fn));
        }

        // Profile with 3 cases: TC-1 causes session loss (window disappears), TC-2 and TC-3 follow.
        // With maxAutoRelaunchOverride=0: TC-2 & TC-3 MUST short-circuit with single root cause APP_SESSION_LOST
        // and rootCauseCase="TC-KILL-01" instead of blindly failing with WINDOW_ACTIVATE_FAILED!
        QJsonObject profObj{
            {"schema_version", QStringLiteral("0.2")},
            {"profile_id", QStringLiteral("PROFILE_B1_F2")},
            {"display_name", QStringLiteral("Batch1 F2 Test")},
            {"default_lifecycle", QStringLiteral("GUI")},
            {"cases", QJsonArray{
                QJsonObject{
                    {"case_id", QStringLiteral("TC-KILL-01")},
                    {"name", QStringLiteral("Triggers window loss")},
                    {"category_id", QStringLiteral("CAT_INTERACTION")},
                    {"severity", QStringLiteral("P1")},
                    {"required", false},
                    {"intensity", QStringLiteral("LOW")},
                    {"source", QStringLiteral("FIXED")},
                    {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
                    {"platforms", QJsonArray{QStringLiteral("WINE")}},
                    {"steps", QJsonArray{
                        QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Alt", "F4"}}, {"timeout_ms", 1000}},
                        QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}, {"timeout_ms", 1000}},
                    }},
                },
                QJsonObject{
                    {"case_id", QStringLiteral("TC-AFTER-01")},
                    {"name", QStringLiteral("Post-loss case 1")},
                    {"category_id", QStringLiteral("CAT_INTERACTION")},
                    {"severity", QStringLiteral("P2")},
                    {"required", false},
                    {"intensity", QStringLiteral("LOW")},
                    {"source", QStringLiteral("FIXED")},
                    {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
                    {"platforms", QJsonArray{QStringLiteral("WINE")}},
                    {"steps", QJsonArray{
                        QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Ctrl", "B"}}, {"timeout_ms", 1000}},
                        QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}, {"timeout_ms", 1000}},
                    }},
                },
                QJsonObject{
                    {"case_id", QStringLiteral("TC-AFTER-02")},
                    {"name", QStringLiteral("Post-loss case 2")},
                    {"category_id", QStringLiteral("CAT_INTERACTION")},
                    {"severity", QStringLiteral("P2")},
                    {"required", false},
                    {"intensity", QStringLiteral("LOW")},
                    {"source", QStringLiteral("FIXED")},
                    {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
                    {"platforms", QJsonArray{QStringLiteral("WINE")}},
                    {"steps", QJsonArray{
                        QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Ctrl", "B"}}, {"timeout_ms", 1000}},
                        QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}, {"timeout_ms", 1000}},
                    }},
                },
            }},
        };
        {
            QFile pf(profDir + QStringLiteral("/b1_f2.json"));
            QVERIFY(pf.open(QIODevice::WriteOnly | QIODevice::Truncate));
            pf.write(QJsonDocument(profObj).toJson(QJsonDocument::Indented));
        }

        // 2a. Session loss with relaunch disabled -> single root cause APP_SESSION_LOST attributed to TC-KILL-01
        {
            wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
                auto *d = new Batch1MockDisplay(wd);
                d->closeWindowOnAltF4 = true;
                return d;
            });
            wv::RunOptions opts;
            opts.inputPath = debPath;
            opts.explicitProfileId = QStringLiteral("PROFILE_B1_F2");
            opts.profilesDir = profDir;
            opts.reportBaseDir = td.filePath(QStringLiteral("rep_f2_norelaunch"));
            opts.steadySampleMsOverride = 100;
            opts.gracefulExitTimeoutMsOverride = 1200;
            opts.maxAutoRelaunchOverride = 0;
            opts.disableProcessTelemetry = true;

            const wv::RunOutcome out = runner.run(opts);
            QVERIFY2(out.published, qPrintable(out.publishError));
            QHash<QString, wv::CaseResult> byId;
            for (const auto &c : out.result.cases) byId.insert(c.caseId, c);

            QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-AFTER-01")).status), QStringLiteral("BLOCKED"));
            QCOMPARE(byId.value(QStringLiteral("TC-AFTER-01")).reasonCode, QStringLiteral("APP_SESSION_LOST"));
            QCOMPARE(byId.value(QStringLiteral("TC-AFTER-01")).rootCauseCase, QStringLiteral("TC-KILL-01"));
            QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-AFTER-02")).status), QStringLiteral("BLOCKED"));
            QCOMPARE(byId.value(QStringLiteral("TC-AFTER-02")).reasonCode, QStringLiteral("APP_SESSION_LOST"));
            QCOMPARE(byId.value(QStringLiteral("TC-AFTER-02")).rootCauseCase, QStringLiteral("TC-KILL-01"));
        }

        // 2b. Spontaneous crash on harmless Ctrl+B (non-destructive) MUST record APP defect even if relaunch enabled!
        {
            const QString debCrash = buildFixtureDeb(td, QStringLiteral("wv-b1-crash"),
                                                     QStringLiteral("--crash-after-clicks 1"));
            if (!debCrash.isEmpty()) {
                QJsonObject crashProf{
                    {"schema_version", QStringLiteral("0.2")},
                    {"profile_id", QStringLiteral("PROFILE_B1_CRASH")},
                    {"display_name", QStringLiteral("Batch1 Spontaneous Crash")},
                    {"default_lifecycle", QStringLiteral("GUI")},
                    {"cases", QJsonArray{
                        QJsonObject{
                            {"case_id", QStringLiteral("TC-HARMLESS-CLICK")},
                            {"name", QStringLiteral("Harmless click triggers spontaneous app crash")},
                            {"category_id", QStringLiteral("CAT_INTERACTION")},
                            {"severity", QStringLiteral("P1")},
                            {"required", false},
                            {"intensity", QStringLiteral("LOW")},
                            {"source", QStringLiteral("FIXED")},
                            {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
                            {"platforms", QJsonArray{QStringLiteral("WINE")}},
                            {"steps", QJsonArray{
                                QJsonObject{{"id", "s1"}, {"action", "click"}, {"target_name", "Ping Action"},
                                            {"target_role", "push_button"}, {"target_class", "Button"}, {"timeout_ms", 4000}},
                                QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}, {"timeout_ms", 1500}},
                            }},
                        },
                        QJsonObject{
                            {"case_id", QStringLiteral("TC-POST-CRASH")},
                            {"name", QStringLiteral("Case after spontaneous crash")},
                            {"category_id", QStringLiteral("CAT_INTERACTION")},
                            {"severity", QStringLiteral("P2")},
                            {"required", false},
                            {"intensity", QStringLiteral("LOW")},
                            {"source", QStringLiteral("FIXED")},
                            {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
                            {"platforms", QJsonArray{QStringLiteral("WINE")}},
                            {"steps", QJsonArray{
                                QJsonObject{{"id", "s1"}, {"action", "capture_frame"}, {"tag", "post_crash"}, {"timeout_ms", 2000}},
                                QJsonObject{{"id", "s2"}, {"action", "assert_frame_not_blank"}, {"timeout_ms", 2000}},
                            }},
                        },
                    }},
                };
                QFile pf(profDir + QStringLiteral("/b1_crash.json"));
                QVERIFY(pf.open(QIODevice::WriteOnly | QIODevice::Truncate));
                pf.write(QJsonDocument(crashProf).toJson(QJsonDocument::Indented));
                pf.close();

                wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
                    return new wv::XvfbDisplayDriver(wd);
                });
                wv::RunOptions opts;
                opts.inputPath = debCrash;
                opts.explicitProfileId = QStringLiteral("PROFILE_B1_CRASH");
                opts.profilesDir = profDir;
                opts.reportBaseDir = td.filePath(QStringLiteral("rep_f2_crash"));
                opts.steadySampleMsOverride = 300;
                opts.stableWindowMsOverride = 300;
                opts.maxAutoRelaunchOverride = 1;
                opts.gracefulExitTimeoutMsOverride = 4000;

                const wv::RunOutcome out = runner.run(opts);
                QVERIFY2(out.published, qPrintable(out.publishError));
                // Anti-masking: spontaneous crash MUST record an APP defect and verdict MUST be FAIL!
                bool hasAppCrashDefect = false;
                for (const auto &d : out.result.defects) {
                    if (d.attribution == wv::FailureAttribution::App) hasAppCrashDefect = true;
                }
                QStringList cDump;
                for (const auto &c : out.result.cases) {
                    cDump << QStringLiteral("%1=%2(%3:%4)").arg(c.caseId, wv::toString(c.status), c.reasonCode, c.detail.left(80));
                }
                QVERIFY2(hasAppCrashDefect, qPrintable(QStringLiteral("F2 ANTI-MASKING BUG! warnings=%1 cases=%2")
                                                           .arg(out.result.warnings.join(';'), cDump.join(QStringLiteral(" | ")))));
                QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("FAIL"));
                // And controlled relaunch MUST have recovered TC-POST-CRASH and logged APP_SESSION_RELAUNCHED!
                QFile ef(out.reportDir + QStringLiteral("/events.jsonl"));
                QVERIFY(ef.open(QIODevice::ReadOnly));
                QVERIFY2(QString::fromUtf8(ef.readAll()).contains(QStringLiteral("APP_SESSION_RELAUNCHED")),
                         "F2 BUG: Controlled relaunch did not record APP_SESSION_RELAUNCHED in events.jsonl!");
                QHash<QString, wv::CaseResult> byId;
                for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
                QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-POST-CRASH")).status), QStringLiteral("PASS"));
            }
        }
    }

    // 3. F3: BASE-02 ignores 400x248 splash ("Opening Banner" for 1600ms) and waits for stable 800x600 main window
    void testF3_Base02IgnoresSplashAndWaitsForStableMainWindow() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        // Use a non-localized title "Excel Banner" (not matched by legacy Chinese-only title filter!)
        // so ONLY size + continuous stable_window_ms + splash detection prevents premature lock-on!
        const QString debSplash = buildFixtureDeb(
            td, QStringLiteral("wv-b1-splash"),
            QStringLiteral("--splash 1600 --splash-title \"Excel Startup\""));
        QVERIFY2(!debSplash.isEmpty(), "Failed to build --splash fixture deb");

        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
            return new wv::XvfbDisplayDriver(wd);
        });
        wv::RunOptions opts;
        opts.inputPath = debSplash;
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_f3_splash"));
        opts.steadySampleMsOverride = 300;
        opts.stableWindowMsOverride = 800; // require 800ms continuous stable main window!
        opts.gracefulExitTimeoutMsOverride = 5000;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        const wv::CaseResult base02 = byId.value(QStringLiteral("BASE-02"));
        QCOMPARE(wv::toString(base02.status), QStringLiteral("PASS"));
        QVERIFY2(!base02.evidencePaths.isEmpty(), "BASE-02 missing screenshot evidence");

        // Primary BASE-02 screenshot MUST be the 800x600 main window, NEVER the 400x248 splash!
        const QString firstShot = out.reportDir + QLatin1Char('/') + base02.evidencePaths.first();
        const QImage img(firstShot);
        QVERIFY2(!img.isNull(), qPrintable(QStringLiteral("Unreadable BASE-02 screenshot: %1").arg(firstShot)));
        QVERIFY2(img.width() >= 700 && img.height() >= 500,
                 qPrintable(QStringLiteral("F3 BUG: BASE-02 captured splash (%1x%2) instead of 800x600 main window!")
                                .arg(img.width()).arg(img.height())));
    }

    // 4. F4: Batched Unicode keysym input + R4-safe clipboard preservation on REAL Wine + Ctrl+N observable check
    void testF4_BatchedUnicodeKeysymR4SafeAndCtrlNObservableChange() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString debUni = buildFixtureDeb(td, QStringLiteral("wv-b1-unicode"), QStringLiteral("--unicode-edit"));
        QVERIFY2(!debUni.isEmpty(), "Failed to build --unicode-edit fixture deb");

        // 4a. Real Wine + Xvfb Unicode input + R4 clipboard sentinel preservation
        {
            wv::XvfbDisplayDriver drv(td.filePath(QStringLiteral("xvfb_uni")));
            QString err;
            QVERIFY2(drv.start(1280, 800, &err), qPrintable(err));

            const QString docsDir = td.filePath(QStringLiteral("docs_uni"));
            QDir().mkpath(docsDir);
            const QString prefixDir = td.filePath(QStringLiteral("wineprefix_uni"));
            QDir().mkpath(prefixDir);

            QProcess wineProc;
            struct WineCleanupGuard {
                QProcess *proc = nullptr;
                wv::XvfbDisplayDriver *drv = nullptr;
                ~WineCleanupGuard() {
                    if (proc && proc->state() != QProcess::NotRunning) {
                        proc->kill();
                        proc->waitForFinished(1500);
                    }
                    if (drv) drv->stop();
                }
            } cleanupGuard{&wineProc, &drv};
            QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
            env.insert(QStringLiteral("DISPLAY"), drv.displayName());
            if (!drv.xauthFile().isEmpty()) env.insert(QStringLiteral("XAUTHORITY"), drv.xauthFile());
            env.insert(QStringLiteral("WINEPREFIX"), prefixDir);
            env.insert(QStringLiteral("WINEDEBUG"), QStringLiteral("-all"));
            env.insert(QStringLiteral("WV_TASK_DOCS_DIR"), docsDir);
            wineProc.setProcessEnvironment(env);
            const QString exePath = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/build/fixtures/wv-fixture-gui-x86.exe");
            wineProc.start(QStringLiteral("wine"), {exePath, QStringLiteral("--unicode-edit")});
            QVERIFY(wineProc.waitForStarted(5000));

            // Wait for Wine fixture window
            quint64 winId = 0;
            QElapsedTimer wt;
            wt.start();
            while (wt.elapsed() < 20000 && winId == 0) {
                for (const auto &w : drv.listWindows()) {
                    if (w.title.contains(QStringLiteral("Unicode Edit"), Qt::CaseInsensitive)
                        && w.geometry.width() >= 400) {
                        winId = w.windowId;
                        break;
                    }
                }
                if (winId == 0) QThread::msleep(150);
            }
            QVERIFY2(winId != 0, "Wine --unicode-edit window did not appear");

            // Plant an R4 clipboard sentinel BEFORE sendText to prove ZERO R4 clipboard interference!
            const QString r4Sentinel = QStringLiteral("__R4_CLIPBOARD_SENTINEL_UNTOUCHED__");
            if (drv.supportsClipboard()) {
                QVERIFY(drv.setClipboardText(r4Sentinel));
            }

            const QString testToken = QStringLiteral("WineVerity中文验证-自动化2026测试数据！");
            QElapsedTimer typeTimer;
            typeTimer.start();
            const bool typedOk = drv.sendText(testToken, winId);
            const qint64 typeMs = typeTimer.elapsed();
            QVERIFY2(typedOk, "F4 BUG: sendText failed on mixed Chinese+ASCII string!");
            QVERIFY2(drv.lastTextInputMode() == QLatin1String("xtest_keysym_batched")
                         || drv.lastTextInputMode() == QLatin1String("xclip_paste_verified"),
                     qPrintable(QStringLiteral("Unexpected unicode input mode: %1").arg(drv.lastTextInputMode())));

            // R4 invariant: clipboard sentinel MUST still be intact right after sendText!
            if (drv.supportsClipboard()) {
                QCOMPARE(drv.getClipboardText(), r4Sentinel);
            }

            // Trigger Ctrl+S to save wv_roundtrip.docx and verify UTF-8 readback matches 100%!
            QThread::msleep(150);
            const auto saveRes = drv.sendKeyCombo({QStringLiteral("Ctrl"), QStringLiteral("S")}, winId);
            QVERIFY2(saveRes.ok, qPrintable(saveRes.detail));

            const QString savedDocx = docsDir + QStringLiteral("/wv_roundtrip.docx");
            QElapsedTimer st;
            st.start();
            while (st.elapsed() < 5000 && !QFileInfo::exists(savedDocx)) QThread::msleep(100);
            QVERIFY2(QFileInfo::exists(savedDocx), "wv_roundtrip.docx was not saved by fixture");

            QProcess uz;
            uz.start(QStringLiteral("unzip"), {QStringLiteral("-p"), savedDocx, QStringLiteral("word/document.xml")});
            QVERIFY(uz.waitForFinished(5000));
            const QString xml = QString::fromUtf8(uz.readAllStandardOutput());
            QVERIFY2(xml.contains(testToken),
                     qPrintable(QStringLiteral("F4 BUG: Saved XML missing Chinese token (mode=%1, %2ms)! xml=%3")
                                    .arg(drv.lastTextInputMode()).arg(typeMs).arg(xml)));

            // Cleanup Wine process cleanly
            (void)drv.closeWindow(winId);
            if (!wineProc.waitForFinished(3000)) {
                wineProc.kill();
                wineProc.waitForFinished(1000);
            }
            drv.stop();
        }

        // 4b. Ctrl+N with require_observable_effect=true when app ignores Ctrl+N -> MUST NOT pass silently!
        {
            const QString debMock = buildMockShellDeb(td, QStringLiteral("wv-b1-f4b"));
            const QString profDir = td.filePath(QStringLiteral("prof_f4b"));
            QDir().mkpath(profDir);
            const QString srcProf = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
            for (const QString &fn : QStringList{QStringLiteral("action_registry.json"), QStringLiteral("baseline_l0.json")}) {
                QVERIFY(QFile::copy(srcProf + QLatin1Char('/') + fn, profDir + QLatin1Char('/') + fn));
            }
            QJsonObject prof{
                {"schema_version", QStringLiteral("0.2")},
                {"profile_id", QStringLiteral("PROFILE_B1_CTRLN")},
                {"display_name", QStringLiteral("Ctrl+N Observable Test")},
                {"default_lifecycle", QStringLiteral("GUI")},
                {"cases", QJsonArray{
                    QJsonObject{
                        {"case_id", QStringLiteral("TC-CTRLN-01")},
                        {"name", QStringLiteral("Ctrl+N must produce observable doc change")},
                        {"category_id", QStringLiteral("CAT_INTERACTION")},
                        {"severity", QStringLiteral("P0")},
                        {"required", true},
                        {"intensity", QStringLiteral("LOW")},
                        {"source", QStringLiteral("FIXED")},
                        {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
                        {"platforms", QJsonArray{QStringLiteral("WINE")}},
                        {"steps", QJsonArray{
                            QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Ctrl", "N"}},
                                        {"require_observable_effect", true}, {"timeout_ms", 2000}},
                            QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}, {"timeout_ms", 1000}},
                        }},
                    },
                }},
            };
            QFile pf(profDir + QStringLiteral("/ctrln.json"));
            QVERIFY(pf.open(QIODevice::WriteOnly | QIODevice::Truncate));
            pf.write(QJsonDocument(prof).toJson(QJsonDocument::Indented));
            pf.close();

            wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
                auto *d = new Batch1MockDisplay(wd);
                d->ignoreCtrlN = true;
                return d;
            });
            wv::RunOptions opts;
            opts.inputPath = debMock;
            opts.explicitProfileId = QStringLiteral("PROFILE_B1_CTRLN");
            opts.profilesDir = profDir;
            opts.reportBaseDir = td.filePath(QStringLiteral("rep_f4b"));
            opts.steadySampleMsOverride = 100;
            opts.gracefulExitTimeoutMsOverride = 1200;
            opts.disableProcessTelemetry = true;

            const wv::RunOutcome out = runner.run(opts);
            QVERIFY(out.published);
            QHash<QString, wv::CaseResult> byId;
            for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
            QVERIFY2(byId.contains(QStringLiteral("TC-CTRLN-01")),
                     qPrintable(QStringLiteral("TC-CTRLN-01 missing! runStatus=%1 warnings=%2")
                                    .arg(wv::toString(out.result.runStatus), out.result.warnings.join(';'))));
            QVERIFY2(byId.value(QStringLiteral("TC-CTRLN-01")).status != wv::CaseStatus::Pass,
                     "F4 BUG: Ignored Ctrl+N falsely passed without observable change!");
            QCOMPARE(byId.value(QStringLiteral("TC-CTRLN-01")).reasonCode, QStringLiteral("NEW_DOC_NOT_OPENED"));
        }
    }

    // 5. F5 & F8: Hotkey + ping-only -> DISPATCHED_UNVERIFIED (never PASS) + before/after screenshots + failure evidence trio
    void testF5AndF8_HotkeyDispatchedUnverifiedAndFailureEvidenceTrio() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString debPath = buildMockShellDeb(td, QStringLiteral("wv-b1-f5f8"));
        QVERIFY(!debPath.isEmpty());

        const QString profDir = td.filePath(QStringLiteral("prof_f5f8"));
        QDir().mkpath(profDir);
        const QString srcProf = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        for (const QString &fn : QStringList{QStringLiteral("action_registry.json"), QStringLiteral("baseline_l0.json")}) {
            QVERIFY(QFile::copy(srcProf + QLatin1Char('/') + fn, profDir + QLatin1Char('/') + fn));
        }

        QJsonObject prof{
            {"schema_version", QStringLiteral("0.2")},
            {"profile_id", QStringLiteral("PROFILE_B1_F5F8")},
            {"display_name", QStringLiteral("Batch1 F5/F8 Test")},
            {"default_lifecycle", QStringLiteral("GUI")},
            {"cases", QJsonArray{
                // Interactive hotkey with ONLY window ping (no frame/title change) -> MUST be DISPATCHED_UNVERIFIED!
                QJsonObject{
                    {"case_id", QStringLiteral("TC-PING-ONLY")},
                    {"name", QStringLiteral("Hotkey followed only by ping")},
                    {"category_id", QStringLiteral("CAT_INTERACTION")},
                    {"severity", QStringLiteral("P2")},
                    {"required", false},
                    {"intensity", QStringLiteral("LOW")},
                    {"source", QStringLiteral("AI_PLANNED")},
                    {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
                    {"platforms", QJsonArray{QStringLiteral("WINE")}},
                    {"steps", QJsonArray{
                        QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Ctrl", "B"}}, {"timeout_ms", 1000}},
                        QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}, {"timeout_ms", 1000}},
                    }},
                },
                // Failing/blocked click case -> MUST write F8 failure evidence trio (root PNG + windows.json + processes.json)!
                QJsonObject{
                    {"case_id", QStringLiteral("TC-F8-FAIL-EVID")},
                    {"name", QStringLiteral("Blocked click generates F8 evidence trio")},
                    {"category_id", QStringLiteral("CAT_INTERACTION")},
                    {"severity", QStringLiteral("P2")},
                    {"required", false},
                    {"intensity", QStringLiteral("LOW")},
                    {"source", QStringLiteral("FIXED")},
                    {"depends_on", QJsonArray{QStringLiteral("BASE-02")}},
                    {"platforms", QJsonArray{QStringLiteral("WINE")}},
                    {"steps", QJsonArray{
                        QJsonObject{{"id", "s1"}, {"action", "click"}, {"target_name", "MissingTargetF8"}, {"timeout_ms", 1000}},
                        QJsonObject{{"id", "s2"}, {"action", "assert_frame_not_blank"}, {"timeout_ms", 1000}},
                    }},
                },
            }},
        };
        QFile pf(profDir + QStringLiteral("/f5f8.json"));
        QVERIFY(pf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        pf.write(QJsonDocument(prof).toJson(QJsonDocument::Indented));
        pf.close();

        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new Batch1MockDisplay(wd);
            d->changeFrameOnHotkey = false;
            return d;
        });
        wv::RunOptions opts;
        opts.inputPath = debPath;
        opts.explicitProfileId = QStringLiteral("PROFILE_B1_F5F8");
        opts.profilesDir = profDir;
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_f5f8"));
        opts.steadySampleMsOverride = 100;
        opts.gracefulExitTimeoutMsOverride = 1200;
        opts.disableProcessTelemetry = true;
        opts.controlProbeFactory = []() -> wv::IControlProbe * { return new EmptyRibbonControlProbe(); };

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY2(out.published, qPrintable(out.publishError));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);

        // F5: TC-PING-ONLY MUST be DISPATCHED_UNVERIFIED (NEVER PASS!) and carry before/after screenshots!
        const auto pingCase = byId.value(QStringLiteral("TC-PING-ONLY"));
        QVERIFY2(wv::toString(pingCase.status) == QLatin1String("DISPATCHED_UNVERIFIED"),
                 qPrintable(QStringLiteral("TC-PING-ONLY status=%1 rc=%2 detail=%3 warnings=%4")
                                .arg(wv::toString(pingCase.status), pingCase.reasonCode, pingCase.detail, out.result.warnings.join(';'))));
        QCOMPARE(wv::toString(pingCase.dispatchStatus), QStringLiteral("DISPATCHED"));
        QCOMPARE(wv::toString(pingCase.verificationStatus), QStringLiteral("UNVERIFIED"));
        QVERIFY2(pingCase.evidencePaths.size() >= 2, "F5 BUG: Expected before/after frame screenshots on hotkey case");

        // F8: TC-F8-FAIL-EVID MUST have root fullscreen PNG + windows.json + processes.json on disk!
        const auto f8Case = byId.value(QStringLiteral("TC-F8-FAIL-EVID"));
        QCOMPARE(wv::toString(f8Case.status), QStringLiteral("BLOCKED"));
        bool hasRootPng = false, hasWinJson = false, hasProcJson = false;
        for (const QString &rel : f8Case.evidencePaths) {
            const QFileInfo fi(out.reportDir + QLatin1Char('/') + rel);
            QVERIFY2(fi.exists() && fi.size() > 0, qPrintable(QStringLiteral("Missing F8 evidence file: %1").arg(rel)));
            if (rel.contains(QStringLiteral("root")) && rel.endsWith(QStringLiteral(".png"))) hasRootPng = true;
            if (rel.contains(QStringLiteral("windows")) && rel.endsWith(QStringLiteral(".json"))) hasWinJson = true;
            if (rel.contains(QStringLiteral("processes")) && rel.endsWith(QStringLiteral(".json"))) hasProcJson = true;
        }
        QVERIFY2(hasRootPng && hasWinJson && hasProcJson,
                 qPrintable(QStringLiteral("F8 BUG: Incomplete failure evidence trio: %1")
                                .arg(f8Case.evidencePaths.join(QStringLiteral(", ")))));
    }

    // 6. A3 + User Addendum (4 items):
    //    (1) DeepSeek preset -> deepseek-flash (default, vision) / deepseek-v4-pro (text-only)
    //    (2) Active 64x64 PNG random-digit vision probe (overrides model-name guessing!)
    //    (3) Split ai_parsed_case_count vs doc_derived_case_count; BOTH pass capability resolution -> NOT_SUPPORTED
    //    (4) PrivacyGuard vision disclosure line in report header when vision enabled
    void testA3AndAddendum_DeepSeekPresetActiveVisionProbeTwoStagePlanAndPrivacyHeader() {
        // 6a. DeepSeek official preset check (Addendum #1)
        wv::AiProviderPreset dsPreset;
        QVERIFY(wv::AiConfig::findProviderPreset(QStringLiteral("deepseek"), &dsPreset));
        QCOMPARE(dsPreset.endpoint, QStringLiteral("https://api.deepseek.com/v1"));
        QCOMPARE(dsPreset.defaultModel, QStringLiteral("deepseek-flash"));
        QVERIFY(dsPreset.suggestedModels.contains(QStringLiteral("deepseek-flash")));
        QVERIFY(dsPreset.suggestedModels.contains(QStringLiteral("deepseek-v4-pro")));
        QVERIFY(!dsPreset.suggestedModels.contains(QStringLiteral("deepseek-chat")));
        QVERIFY(dsPreset.supportsVisionByDefault);

        const wv::AiConfig dsCfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        QCOMPARE(dsCfg.model, QStringLiteral("deepseek-flash"));
        QVERIFY(dsCfg.allowVisionInput);

        // 6b. Active 64x64 PNG vision probe (Addendum #2)
        // Case 1: Model answers random digits accurately -> PROBED_SUPPORTED
        {
            auto tr = std::make_shared<VisionProbeMockTransport>();
            tr->answerAccurately = true;
            wv::AiConfig cfg = dsCfg;
            cfg.enabled = true;
            cfg.apiKey = QStringLiteral("sk-test-probe-123456");
            wv::AiGateway gw(cfg, tr);

            // Let's also verify transport receives a real 64x64 PNG image!
            // Since the probe embeds random digits visually, simulate a real VLM reading it via a test hook OR
            // verify the prompt/expectedCode by capturing what probeVisionCapability returns when transport answers wrong vs right.
            tr->codeResolver = [&](const QByteArray &pngBytes) -> QString {
                const QImage img = QImage::fromData(pngBytes, "PNG");
                if (img.width() != 64 || img.height() != 64) return QStringLiteral("BAD_SIZE");
                // Read exact expected digits from PNG text chunk metadata "wv_probe_test_oracle" ONLY in unit test?
                // Even better: check img.size() == 64x64 and non-blank, and return wrong digits in Case 2 below!
                return img.text(QStringLiteral("wv_probe_code"));
            };
            const wv::VisionProbeResult vrOk = gw.probeVisionCapability();
            QCOMPARE(tr->visionCalls, 1);
            const QImage sentImg = QImage::fromData(tr->lastImageBytes, "PNG");
            QVERIFY2(!sentImg.isNull(), "Active vision probe did not send a valid PNG");
            QCOMPARE(sentImg.width(), 64);
            QCOMPARE(sentImg.height(), 64);
            QVERIFY2(vrOk.supported, qPrintable(vrOk.detail));
            QCOMPARE(vrOk.status, QStringLiteral("PROBED_SUPPORTED"));
            QCOMPARE(vrOk.model, QStringLiteral("deepseek-flash"));
            QVERIFY(vrOk.latencyMs >= 0);
        }

        // Case 2: Model named "deepseek-flash" (looks multimodal by name!) FAILS probe (answers wrong digits) -> MUST be unsupported!
        {
            auto tr = std::make_shared<VisionProbeMockTransport>();
            tr->answerAccurately = false;
            wv::AiConfig cfg = dsCfg;
            cfg.enabled = true;
            cfg.model = QStringLiteral("deepseek-flash");
            cfg.apiKey = QStringLiteral("sk-test-probe-123456");
            wv::AiGateway gw(cfg, tr);
            const wv::VisionProbeResult vrBad = gw.probeVisionCapability();
            QVERIFY2(!vrBad.supported, "Addendum #2 BUG: Wrong-answer model was falsely marked vision_model_available=true!");
            QCOMPARE(vrBad.status, QStringLiteral("PROBED_UNSUPPORTED"));
        }

        // Case 3: deepseek-v4-pro returns HTTP 400 image unsupported -> PROBED_UNSUPPORTED
        {
            auto tr = std::make_shared<VisionProbeMockTransport>();
            tr->returnHttp400VisionUnsupported = true;
            wv::AiConfig cfg = dsCfg;
            cfg.enabled = true;
            cfg.model = QStringLiteral("deepseek-v4-pro");
            cfg.apiKey = QStringLiteral("sk-test-probe-123456");
            wv::AiGateway gw(cfg, tr);
            const wv::VisionProbeResult vrText = gw.probeVisionCapability();
            QVERIFY(!vrText.supported);
            QCOMPARE(vrText.status, QStringLiteral("PROBED_UNSUPPORTED"));
            QCOMPARE(vrText.model, QStringLiteral("deepseek-v4-pro"));
        }

        // 6c. A3 Stage-2 PlanCompiler::resolveDynamicPlan + Addendum #3 (ai_parsed vs doc_derived split, BOTH filtered to NOT_SUPPORTED!)
        {
            wv::TestPlan staticPlan;
            staticPlan.appProfile = QStringLiteral("PROFILE_OFFICE");
            staticPlan.intensity = wv::Intensity::High;
            wv::TestCaseSpec base01;
            base01.caseId = QStringLiteral("BASE-01");
            base01.name = QStringLiteral("Sandbox prepare");
            staticPlan.cases.append(base01);

            QList<wv::TestCaseSpec> dynCandidates;
            // 1 AI-parsed click case (unlocatable under empty control tree + no OCR + no vision)
            {
                wv::TestCaseSpec c;
                c.caseId = QStringLiteral("TC-AI-PARSED-01");
                c.name = QStringLiteral("AI-parsed click insert pivot");
                c.source = wv::CaseSource::AiPlanned;
                c.caseOrigin = QStringLiteral("ai_parsed");
                c.required = false;
                wv::StepSpec st;
                st.id = QStringLiteral("s1");
                st.action = QStringLiteral("click");
                st.params = QJsonObject{{"target_name", "数据透视表"}};
                c.steps.append(st);
                dynCandidates.append(c);
            }
            // 2 Built-in checklist (doc_derived) click cases -> MUST ALSO pass capability check & become NOT_SUPPORTED!
            for (int i = 1; i <= 2; ++i) {
                wv::TestCaseSpec c;
                c.caseId = QStringLiteral("TC-DOC-DERIVED-%1").arg(i);
                c.name = QStringLiteral("Checklist click %1").arg(i);
                c.source = wv::CaseSource::AiPlanned;
                c.caseOrigin = QStringLiteral("doc_derived");
                c.required = false;
                wv::StepSpec st;
                st.id = QStringLiteral("s1");
                st.action = QStringLiteral("click");
                st.params = QJsonObject{{"target_name", QStringLiteral("条件格式-%1").arg(i)}};
                c.steps.append(st);
                dynCandidates.append(c);
            }
            // 1 Unguarded destructive AI case (Alt+F4) -> MUST be rejected at plan time!
            {
                wv::TestCaseSpec c;
                c.caseId = QStringLiteral("TC-LIFE-012");
                c.name = QStringLiteral("AI Alt+F4 close app");
                c.source = wv::CaseSource::AiPlanned;
                c.caseOrigin = QStringLiteral("ai_parsed");
                c.required = false;
                wv::StepSpec st;
                st.id = QStringLiteral("s1");
                st.action = QStringLiteral("hotkey");
                st.params = QJsonObject{{"keys", QJsonArray{"Alt", "F4"}}};
                c.steps.append(st);
                dynCandidates.append(c);
            }

            wv::CapabilityReport caps;
            caps.controlTreeControlsCount = 2;
            caps.ribbonControlsCount = 0;
            caps.controlTreeUsable = false;
            caps.keytipsAvailable = false;
            caps.offlineOcrAvailable = false;
            caps.visionModelAvailable = false;
            caps.somAvailable = false;

            const wv::DynamicPlanResolution res = wv::PlanCompiler::resolveDynamicPlan(staticPlan, dynCandidates, caps);
            QVERIFY(!res.staticPlanSha256.isEmpty());
            QVERIFY(!res.dynamicPlanSha256.isEmpty());
            QCOMPARE(res.rejectedDestructiveCases.size(), 1);
            QCOMPARE(res.aiParsedCaseCount, 1);
            QCOMPARE(res.docDerivedCaseCount, 2);
            QCOMPARE(res.notSupportedFilteredCount, 3);
            QCOMPARE(res.notSupportedCases.size(), 3);
            for (const auto &ns : res.notSupportedCases) {
                QVERIFY(ns.planNotSupported);
                QCOMPARE(ns.planNotSupportedReason, QStringLiteral("CAPABILITY_MISSING"));
            }
        }

        // 6d. Addendum #4: Report header privacy disclosure when vision enabled vs disabled
        {
            wv::RunResult rVision;
            rVision.runId = QStringLiteral("r_vis_hdr");
            rVision.appName = QStringLiteral("Excel");
            rVision.aiEnabled = true;
            rVision.aiModel = QStringLiteral("deepseek-flash");
            rVision.capabilityReport = QJsonObject{
                {"vision_model_available", true},
                {"vision_probe_status", QStringLiteral("PROBED_SUPPORTED")},
                {"vision_probe_model", QStringLiteral("deepseek-flash")},
                {"vision_probe_latency_ms", 420},
            };
            rVision.planPhases = QJsonObject{
                {"static_plan_sha256", QStringLiteral("aaaa")},
                {"dynamic_plan_sha256", QStringLiteral("bbbb")},
                {"ai_parsed_case_count", 12},
                {"doc_derived_case_count", 156},
                {"not_supported_filtered_count", 140},
            };
            rVision.summary = wv::ResultAggregator::aggregate(rVision);
            const QString mdVision = wv::ReportWriter::renderMarkdown(rVision);
            QVERIFY2(mdVision.contains(QStringLiteral("截图已经过 PrivacyGuard 脱敏，并上传给 deepseek-flash")),
                     "Addendum #4 BUG: Vision report header missing PrivacyGuard disclosure!");
            QVERIFY2(mdVision.contains(QStringLiteral("12")) && mdVision.contains(QStringLiteral("156")),
                     "Addendum #3 BUG: Report missing split ai_parsed_case_count / doc_derived_case_count!");

            wv::RunResult rNoVision = rVision;
            rNoVision.aiModel = QStringLiteral("deepseek-v4-pro");
            rNoVision.capabilityReport.insert(QStringLiteral("vision_model_available"), false);
            rNoVision.capabilityReport.insert(QStringLiteral("vision_probe_model"), QStringLiteral("deepseek-v4-pro"));
            const QString mdNoVision = wv::ReportWriter::renderMarkdown(rNoVision);
            QVERIFY2(!mdNoVision.contains(QStringLiteral("并上传给")),
                     "Addendum #4 BUG: Non-vision report falsely claimed screenshots were uploaded!");
        }
    }
};

QTEST_MAIN(TestReview7Batch1)
#include "test_review7_batch1.moc"
