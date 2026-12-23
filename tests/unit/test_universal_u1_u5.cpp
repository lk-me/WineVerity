#include "ai/ai_gateway.h"
#include "ai/app_case_author.h"
#include "ai/privacy_guard.h"
#include "display/display_driver.h"
#include "engine/run_health_monitor.h"
#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "engine/workspace_bootstrap.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "probe/capability_probe.h"
#include "probe/control_probe.h"
#include "probe/locator_chain.h"

#include <QColor>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

QImage makeSolidUiFrame(int w, int h, const QColor &barColor, int variant = 0) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(QColor(250, 251, 253));
    QPainter p(&img);
    p.fillRect(0, 0, w, 44, barColor);
    p.fillRect(20 + variant * 18, 60, 140, 28, QColor(40, 95, 180));
    return img;
}

class WpsBootstrapMockDisplay final : public wv::IDisplayDriver {
public:
    enum class Stage {
        QrLoginOverlay,
        SkipLoginConfirmModal,
        HomeHub,
        NewDocPicker,
        WriterEditor
    };
    Stage stage = Stage::QrLoginOverlay;
    bool altResponds = false;
    bool altActive = false;
    QString currentTab = QStringLiteral("开始");

    QString driverName() const override { return QStringLiteral("universal_mock"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("pointer"), QStringLiteral("keyboard"),
                QStringLiteral("window_control"), QStringLiteral("window_ping")};
    }
    QString displayName() const override { return QStringLiteral(":94"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { return true; }
    void stop() override {}
    bool isRunning() const override { return true; }

    bool soleTitlelessQrOverlay = false; // Simulates WPS 12 launching ONLY titleless 800x600 QR window first!
    bool twoStepSkipLoginConfirm = false; // Closing QR overlay opens "提示" modal with [登录] and [暂不登录]!
    bool ocrMissesColoredButtons = false; // Simulates Tesseract missing white-on-blue "+ 新建" & icon-only "文字"!
    bool ignoreCloseOnQr = false; // Forces click on top-right '×' to close frameless QR modal!
    int clickedLoginButtonCount = 0;

    QList<wv::WindowInfo> listWindows() override {
        QList<wv::WindowInfo> out;
        if (!((stage == Stage::QrLoginOverlay || stage == Stage::SkipLoginConfirmModal) && soleTitlelessQrOverlay)) {
            wv::WindowInfo hub;
            hub.windowId = 0x9001;
            hub.title = (stage == Stage::WriterEditor) ? QStringLiteral("文字文稿1 - WPS Office") : QStringLiteral("WPS Office");
            hub.wmClass = QStringLiteral("wps.exe");
            hub.geometry = QRect(0, 0, 1000, 640);
            hub.supportsPing = true;
            out.append(hub);
        }
        if (stage == Stage::QrLoginOverlay || stage == Stage::SkipLoginConfirmModal) {
            wv::WindowInfo qr;
            qr.windowId = 0x9002;
            qr.title = QString(); // Titleless QR login overlay just like WPS 12!
            qr.wmClass = QStringLiteral("wps.exe");
            qr.geometry = QRect(100, 40, 800, 600);
            qr.supportsPing = true;
            out.append(qr);
        }
        if (stage == Stage::SkipLoginConfirmModal) {
            wv::WindowInfo tip;
            tip.windowId = 0x9004;
            tip.title = QStringLiteral("提示");
            tip.wmClass = QStringLiteral("wps.exe");
            tip.geometry = QRect(260, 100, 480, 420);
            tip.supportsPing = true;
            out.append(tip);
        } else if (stage == Stage::NewDocPicker) {
            wv::WindowInfo pk;
            pk.windowId = 0x9003;
            pk.title = QStringLiteral("新建");
            pk.wmClass = QStringLiteral("wps.exe");
            pk.geometry = QRect(120, 60, 760, 520);
            pk.supportsPing = true;
            out.append(pk);
        }
        return out;
    }

    quint64 activeWindow() override {
        if (stage == Stage::SkipLoginConfirmModal) return 0x9004;
        if (stage == Stage::QrLoginOverlay) return 0x9002;
        if (stage == Stage::NewDocPicker) return 0x9003;
        return 0x9001;
    }
    bool activateWindow(quint64) override { return true; }
    bool closeWindow(quint64 wid) override {
        if (stage == Stage::QrLoginOverlay && wid == 0x9002 && !ignoreCloseOnQr) {
            stage = twoStepSkipLoginConfirm ? Stage::SkipLoginConfirmModal : Stage::HomeHub;
            return true;
        }
        if (stage == Stage::SkipLoginConfirmModal && wid == 0x9004) {
            stage = Stage::QrLoginOverlay;
            return true;
        }
        return true;
    }
    bool pingWindow(quint64, int, int *rtt) override { if (rtt) *rtt = 3; return true; }
    QImage captureScreen() override { return captureWindow(activeWindow()); }
    QImage captureWindow(quint64) override {
        if (altActive) {
            QImage img = makeSolidUiFrame(1000, 640, QColor(33, 115, 70), 4);
            QPainter p(&img);
            p.fillRect(10, 4, 240, 28, Qt::black);
            return img;
        }
        return makeSolidUiFrame(1000, 640, QColor(210, 60, 55), static_cast<int>(stage));
    }
    QImage captureRegion(const QRect &r) override { return captureScreen().copy(r.intersected(QRect(0, 0, 1000, 640))); }
    bool sendKeySym(quint32 ks) override {
        if (ks == 0xffe9u && altResponds) altActive = true;
        else if (ks == 0xff1bu) {
            altActive = false;
            if (stage == Stage::SkipLoginConfirmModal) stage = Stage::QrLoginOverlay;
        }
        return true;
    }
    bool sendKeyDown(quint32 ks) override { return sendKeySym(ks); }
    bool sendKeyUp(quint32) override { return true; }
    void releaseAllKeys() override {}
    bool sendClick(int x, int y, int) override {
        if (stage == Stage::QrLoginOverlay && QRect(860, 40, 40, 40).contains(x, y)) {
            stage = twoStepSkipLoginConfirm ? Stage::SkipLoginConfirmModal : Stage::HomeHub;
        } else if (stage == Stage::SkipLoginConfirmModal && QRect(520, 440, 110, 36).contains(x, y)) {
            stage = Stage::HomeHub;
        } else if (stage == Stage::HomeHub && QRect(860, 80, 90, 32).contains(x, y)) {
            ++clickedLoginButtonCount;
        } else if (stage == Stage::HomeHub && QRect(100, 120, 180, 44).contains(x, y)) {
            stage = Stage::NewDocPicker;
        } else if (stage == Stage::NewDocPicker && QRect(200, 180, 80, 60).contains(x, y)) {
            stage = Stage::WriterEditor;
        } else if (stage == Stage::WriterEditor && QRect(140, 48, 60, 28).contains(x, y)) {
            currentTab = QStringLiteral("插入");
        }
        return true;
    }
};

class WpsBootstrapMockProbe final : public wv::IControlProbe {
public:
    WpsBootstrapMockDisplay *disp = nullptr;
    explicit WpsBootstrapMockProbe(WpsBootstrapMockDisplay *d) : disp(d) {}

    QString probeName() const override { return QStringLiteral("wps_stage_mock"); }
    bool isAvailable() const override { return true; }

    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = probeName();
        wv::WindowControlTree wt;
        wt.hwndHex = QStringLiteral("0x9001");
        wt.rect = QRect(0, 0, 1000, 640);

        auto add = [&](const QString &name, const QRect &r, const QString &role = QStringLiteral("push_button"),
                       bool sens = false, bool dest = false) {
            wv::ControlNode c;
            c.name = name;
            c.role = role;
            c.sourceLayer = QStringLiteral("ocr");
            c.rect = r;
            c.visible = true;
            c.enabled = true;
            c.sensitive = sens;
            c.destructive = dest;
            wt.controls.append(c);
        };

        if (!disp) {
            snap.windows.append(wt);
            return snap;
        }
        switch (disp->stage) {
        case WpsBootstrapMockDisplay::Stage::QrLoginOverlay:
            if (disp->soleTitlelessQrOverlay) {
                // Only OCR-sensitive "[REDACTED]" (exact real WPS 12 behavior after ControlProbe redacts "微信扫码登录")
                add(QStringLiteral("[REDACTED]"), QRect(500, 200, 140, 36), QStringLiteral("push_button"), true, false);
            } else {
                add(QStringLiteral("登录一下"), QRect(140, 120, 140, 36), QStringLiteral("push_button"), false, true);
                add(QStringLiteral("[REDACTED]"), QRect(500, 200, 140, 36), QStringLiteral("push_button"), true, false);
            }
            break;
        case WpsBootstrapMockDisplay::Stage::SkipLoginConfirmModal: {
            // Also include the occluded background 800x600 "账号登录" container window just like real WPS 12!
            wv::WindowControlTree bgWin;
            bgWin.hwndHex = QStringLiteral("0x9002");
            bgWin.title = QStringLiteral("账号登录");
            bgWin.rect = QRect(100, 40, 800, 600);
            wv::ControlNode bgContainer;
            bgContainer.name = QStringLiteral("账号登录");
            bgContainer.role = QStringLiteral("control");
            bgContainer.sourceLayer = QStringLiteral("hwnd");
            bgContainer.rect = QRect(100, 40, 800, 600);
            bgContainer.visible = true;
            bgContainer.enabled = true;
            bgContainer.destructive = true;
            bgWin.controls.append(bgContainer);
            snap.windows.append(bgWin);

            wt.hwndHex = QStringLiteral("0x9004");
            wt.title = QStringLiteral("提示");
            wt.rect = QRect(260, 100, 480, 420);
            add(QStringLiteral("提示"), QRect(280, 120, 60, 24));
            add(QStringLiteral("未登录仅支持使用部分功能"), QRect(280, 160, 220, 24));
            add(QStringLiteral("登录"), QRect(400, 440, 90, 36), QStringLiteral("push_button"), false, true);
            if (!disp->ocrMissesColoredButtons) {
                add(QStringLiteral("暂不登录"), QRect(520, 440, 110, 36));
            }
            break;
        }
        case WpsBootstrapMockDisplay::Stage::HomeHub:
            if (!disp->ocrMissesColoredButtons) {
                add(QStringLiteral("+ 新建"), QRect(100, 120, 180, 44));
            }
            add(QStringLiteral("打开"), QRect(100, 180, 180, 44));
            add(QStringLiteral("暂无打开记录"), QRect(600, 300, 160, 28));
            add(QStringLiteral("最近"), QRect(120, 240, 60, 24));
            add(QStringLiteral("立即登录"), QRect(860, 80, 90, 32), QStringLiteral("push_button"), false, true);
            break;
        case WpsBootstrapMockDisplay::Stage::NewDocPicker:
            add(QStringLiteral("Office文档"), QRect(180, 130, 100, 24));
            if (!disp->ocrMissesColoredButtons) {
                add(QStringLiteral("文字"), QRect(200, 180, 80, 60));
                add(QStringLiteral("演示"), QRect(300, 180, 80, 60));
                add(QStringLiteral("表格"), QRect(400, 180, 80, 60));
                add(QStringLiteral("PDF"), QRect(500, 180, 80, 60));
            } else {
                add(QStringLiteral("今日精选"), QRect(180, 360, 100, 24));
            }
            break;
        case WpsBootstrapMockDisplay::Stage::WriterEditor:
            add(QStringLiteral("开始"), QRect(60, 48, 60, 28), QStringLiteral("tab_item"));
            add(QStringLiteral("插入"), QRect(140, 48, 60, 28), QStringLiteral("tab_item"));
            add(QStringLiteral("页面"), QRect(220, 48, 60, 28), QStringLiteral("tab_item"));
            add(QStringLiteral("审阅"), QRect(300, 48, 60, 28), QStringLiteral("tab_item"));
            add(QStringLiteral("视图"), QRect(380, 48, 60, 28), QStringLiteral("tab_item"));
            if (disp->currentTab == QStringLiteral("插入")) {
                add(QStringLiteral("表格"), QRect(80, 100, 64, 30));
                add(QStringLiteral("图片"), QRect(160, 100, 64, 30));
            } else {
                add(QStringLiteral("加粗"), QRect(80, 100, 64, 30));
                add(QStringLiteral("对齐"), QRect(160, 100, 64, 30));
            }
            break;
        }
        snap.windows.append(wt);
        return snap;
    }
};

class UniversalAiMockTransport final : public wv::IAiTransport {
public:
    QStringList seenSystemPrompts;
    QStringList seenUserPrompts;
    QString grounderReply;
    QStringList bootstrapReplies;
    int bootstrapReplyIdx = 0;

    bool checkHealth(const wv::AiConfig &, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = QStringLiteral("ok");
        return true;
    }

    wv::AiRawResponse chatCompletion(const wv::AiConfig &,
                                     const QString &,
                                     const QString &systemPrompt,
                                     const QString &userText,
                                     const QByteArray &pngImageBytes,
                                     const std::atomic<bool> *) override {
        seenSystemPrompts.append(systemPrompt);
        seenUserPrompts.append(userText);
        wv::AiRawResponse r;
        r.ok = true;
        r.httpStatus = 200;

        if (systemPrompt.contains(QLatin1String("vision capability probe")) && !pngImageBytes.isEmpty()) {
            QImage probeImg;
            probeImg.loadFromData(pngImageBytes, "PNG");
            r.content = QStringLiteral("{\"digits\":\"%1\"}").arg(probeImg.text(QStringLiteral("wv_probe_code")));
            return r;
        }
        if (systemPrompt.contains(QLatin1String("Visual UI Grounder"))) {
            r.content = grounderReply.isEmpty()
                ? QStringLiteral("{\"found\":true,\"mark_id\":1,\"confidence\":0.88,\"reason\":\"exact match\"}")
                : grounderReply;
            return r;
        }
        if (systemPrompt.contains(QLatin1String("Universal Workspace Bootstrapper"))) {
            if (bootstrapReplyIdx < bootstrapReplies.size()) {
                r.content = bootstrapReplies.at(bootstrapReplyIdx++);
            } else {
                r.content = QStringLiteral("{\"state\":\"WORKSPACE\",\"action\":\"none\",\"mark_id\":-1,\"reason\":\"ready\"}");
            }
            return r;
        }
        if (systemPrompt.contains(QLatin1String("Senior QA Architect"))) {
            r.content = QStringLiteral("{\"product_doc_markdown\":\"# WPS Doc\",\"modules\":[]}");
            return r;
        }
        QJsonArray arr;
        for (int k = 1; k <= 10; ++k) {
            arr.append(QJsonObject{
                {"case_id", QStringLiteral("TC-UNI-%1-%2").arg(seenUserPrompts.size()).arg(k)},
                {"name", QStringLiteral("通用实机可见交互用例#%1-%2").arg(seenUserPrompts.size()).arg(k)},
                {"category_id", QStringLiteral("CAT_INTERACTION")},
                {"severity", QStringLiteral("P1")},
                {"steps", QJsonArray{
                    QJsonObject{{"action", "click"}, {"target_name", QStringLiteral("插入")}, {"target_path", QStringLiteral("插入")}, {"require_observable_effect", true}},
                    QJsonObject{{"action", "hotkey"}, {"keys", QJsonArray{"Escape"}}},
                    QJsonObject{{"action", "assert_business_process_alive"}}
                }}
            });
        }
        r.content = QString::fromUtf8(QJsonDocument(QJsonObject{{"cases", arr}}).toJson(QJsonDocument::Compact));
        return r;
    }
};

} // namespace

class TestUniversalU1U5 : public QObject {
    Q_OBJECT
private slots:
    void testU1_PrivacyGuardCornerLoginVsRealPasswordAndLiveKeytipsProbe();
    void testU2_UniversalWorkspaceBootstrapWpsFlowAndOptionalOverlay();
    void testU2b_SoleTitlelessQrOverlayAndVlmClickPointWithDestructiveGuard();
    void testU3_GroundedLiveUiAuthoringNoKeytipsHallucination();
    void testU4_UniversalParentTabPathWalkingAndVisionSomGrounder();
    void testU5_CircuitBreakerIgnoresSlowLocatorMissButCatchesFastFailStorm();
};

void TestUniversalU1U5::testU1_PrivacyGuardCornerLoginVsRealPasswordAndLiveKeytipsProbe() {
    // 1. Corner "立即登录" button on WPS Hub -> marked destructive (never clicked), NOT sensitive (does NOT kill vision!)
    const QByteArray hubJson =
        R"({"schema_version":"0.2","probe":"win32_hwnd","windows":[{
            "hwnd":"0x9001","pid":100,"title":"WPS Office","class_name":"wps","rect":[0,0,1000,640],
            "controls":[
                {"control_id":"c0","hwnd":"0x1","class_name":"BTN","role":"push_button","name":"立即登录","rect":[860,80,90,32],"visible":true,"enabled":true,"sensitive":false,"destructive":false},
                {"control_id":"c1","hwnd":"0x2","class_name":"BTN","role":"push_button","name":"+ 新建","rect":[100,120,180,44],"visible":true,"enabled":true,"sensitive":false,"destructive":false}
            ]}]})";
    QString err;
    const wv::ControlTreeSnapshot hubSnap = wv::ControlTreeSnapshot::parseJson(hubJson, &err);
    QVERIFY2(hubSnap.valid, qPrintable(err));
    QCOMPARE(hubSnap.windows[0].controls.size(), 2);
    QVERIFY2(!hubSnap.windows[0].controls[0].sensitive, "Corner '立即登录' button must NOT poison workspace as password screen");
    QVERIFY2(hubSnap.windows[0].controls[0].destructive, "Corner '立即登录' button must be marked destructive so automation never clicks it");
    QVERIFY(!hubSnap.windows[0].controls[0].isSafeInteractive());
    QVERIFY(wv::PrivacyGuard::checkScreenContext(QStringLiteral("WPS Office"), &hubSnap).safeToSend);

    // 1b. "暂不登录" button MUST NOT be marked destructive or sensitive!
    const QByteArray skipJson =
        R"({"schema_version":"0.2","probe":"win32_hwnd","windows":[{
            "hwnd":"0x9004","pid":100,"title":"提示","class_name":"wps","rect":[260,100,480,420],
            "controls":[
                {"control_id":"c0","hwnd":"0x1","class_name":"BTN","role":"push_button","name":"登录","rect":[400,440,90,36],"visible":true,"enabled":true,"sensitive":false,"destructive":false},
                {"control_id":"c1","hwnd":"0x2","class_name":"BTN","role":"push_button","name":"暂不登录","rect":[520,440,110,36],"visible":true,"enabled":true,"sensitive":false,"destructive":false}
            ]}]})";
    const wv::ControlTreeSnapshot skipSnap = wv::ControlTreeSnapshot::parseJson(skipJson, &err);
    QVERIFY2(skipSnap.valid, qPrintable(err));
    QVERIFY2(skipSnap.windows[0].controls[0].destructive, "'登录' button must remain destructive");
    QVERIFY2(!skipSnap.windows[0].controls[1].destructive, "'暂不登录' skip-login button MUST NOT be marked destructive!");
    QVERIFY2(!skipSnap.windows[0].controls[1].sensitive, "'暂不登录' skip-login button MUST NOT be marked sensitive!");
    QVERIFY(skipSnap.windows[0].controls[1].isSafeInteractive());

    // 2. Genuine QR login OCR ("微信扫码登录") and real password_edit MUST still block PrivacyGuard!
    QVERIFY(!wv::PrivacyGuard::checkScreenContext(QString(), nullptr, QStringLiteral("登录一下 微信扫码登录")).safeToSend);
    const QByteArray pwdJson =
        R"({"schema_version":"0.2","probe":"win32_hwnd","windows":[{
            "hwnd":"0x9002","pid":100,"title":"","class_name":"wps","rect":[0,0,800,600],
            "controls":[
                {"control_id":"c0","hwnd":"0x1","class_name":"EDIT","role":"password_edit","name":"pwd","rect":[200,200,180,30],"visible":true,"enabled":true,"sensitive":false,"destructive":false}
            ]}]})";
    const wv::ControlTreeSnapshot pwdSnap = wv::ControlTreeSnapshot::parseJson(pwdJson, &err);
    QVERIFY(pwdSnap.valid && pwdSnap.hasAnySensitiveControl());
    QVERIFY(!wv::PrivacyGuard::checkScreenContext(QStringLiteral("Normal"), &pwdSnap).safeToSend);

    // 3. CapabilityProbe: WPS 12 MUST get keytipsAvailable=false (honest!) & visionModelAvailable=true (64x64 synthetic probe not blocked!)
    QTemporaryDir td;
    QVERIFY(td.isValid());
    auto transport = std::make_shared<UniversalAiMockTransport>();
    wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
    cfg.enabled = true;
    cfg.apiKey = QStringLiteral("sk-mock");
    wv::AiGateway gw(cfg, transport);

    auto *disp = new WpsBootstrapMockDisplay();
    disp->stage = WpsBootstrapMockDisplay::Stage::HomeHub;
    disp->altResponds = false;

    wv::RunOptions opts;
    opts.inputPath = td.filePath(QStringLiteral("wps.deb"));
    opts.reportBaseDir = td.filePath(QStringLiteral("rep_u1"));
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.disableProcessTelemetry = true;
    opts.controlProbeFactory = [disp]() -> wv::IControlProbe * { return new WpsBootstrapMockProbe(disp); };

    wv::RunSession session(opts, [disp](const QString &) -> wv::IDisplayDriver * { return disp; });
    QString derr;
    (void)session.createDisplayDriver(&derr);
    session.availableCaps.insert(QStringLiteral("keyboard"));
    session.availableCaps.insert(QStringLiteral("display_capture"));
    session.mainWindowReady = true;
    session.mainWindow.windowId = 0x9001;
    session.mainWindow.title = QStringLiteral("WPS Office");
    session.mainWindow.geometry = QRect(0, 0, 1000, 640);
    session.result().appName = QStringLiteral("WPS Office");
    session.result().appVersion = QStringLiteral("12.1.0");
    // Attach MS Office 2024 keytips_map from office.json — CapabilityProbe MUST reject it for WPS 12!
    QFile pf(QStringLiteral(WV_SOURCE_DIR "/profiles/office.json"));
    QVERIFY(pf.open(QIODevice::ReadOnly));
    session.result().plan.keytipsMap = QJsonDocument::fromJson(pf.readAll()).object().value(QLatin1String("keytips_map")).toObject();

    const wv::CapabilityReport wpsCap = wv::CapabilityProbe::probeRuntime(session, &gw, nullptr);
    QVERIFY2(!wpsCap.keytipsAvailable, "WPS Office 12 MUST report keytipsAvailable=false instead of assuming MS Office KeyTips!");
    QVERIFY2(wpsCap.visionModelAvailable, "64x64 synthetic vision probe MUST succeed on WPS Hub!");
    QCOMPARE(wpsCap.visionProbeStatus, QStringLiteral("PROBED_SUPPORTED"));

    // 4. MS Office 2024 with responsive Alt MUST report keytipsAvailable=true!
    disp->altResponds = true;
    session.result().appName = QStringLiteral("Microsoft Excel 2024");
    session.result().appVersion = QStringLiteral("16.0.17928");
    const wv::CapabilityReport officeCap = wv::CapabilityProbe::probeRuntime(session, &gw, nullptr);
    QVERIFY2(officeCap.keytipsAvailable, "MS Office 2024 with responsive Alt MUST report keytipsAvailable=true!");
}

void TestUniversalU1U5::testU2_UniversalWorkspaceBootstrapWpsFlowAndOptionalOverlay() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    auto *disp = new WpsBootstrapMockDisplay();
    disp->stage = WpsBootstrapMockDisplay::Stage::QrLoginOverlay;

    wv::RunOptions opts;
    opts.inputPath = td.filePath(QStringLiteral("wps.deb"));
    opts.reportBaseDir = td.filePath(QStringLiteral("rep_u2"));
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.loginStrategy = QStringLiteral("skip");
    opts.disableProcessTelemetry = true;
    opts.controlProbeFactory = [disp]() -> wv::IControlProbe * { return new WpsBootstrapMockProbe(disp); };

    wv::RunSession session(opts, [disp](const QString &) -> wv::IDisplayDriver * { return disp; });
    wv::RunRecorder recorder(session);
    QString err;
    (void)session.createDisplayDriver(&err);
    session.mainWindowReady = true;
    session.mainWindow.windowId = 0x9002;
    session.mainWindow.geometry = QRect(100, 40, 800, 600);
    session.result().appName = QStringLiteral("WPS Office");
    session.result().plan.appProfile = QStringLiteral("PROFILE_OFFICE");

    const wv::WorkspaceBootstrapResult boot = wv::WorkspaceBootstrap::enterInteractiveWorkspace(session, recorder, nullptr);

    QVERIFY2(boot.dismissedOptionalOverlay, "Must dismiss optional QR login overlay when loginStrategy=skip");
    QVERIFY2(boot.reachedInteractiveWorkspace, qPrintable(boot.summary));
    QVERIFY2(boot.documentWorkspaceReady, qPrintable(boot.summary));
    QVERIFY2(!boot.mandatoryLoginGateDetected, "Optional dismissible QR overlay should not lock run as mandatory login");
    QVERIFY2(session.satisfiedPreconditions.contains(QStringLiteral("NEW_DOC_OPENED")),
             "Entering WPS Writer editor MUST satisfy NEW_DOC_OPENED");
    QCOMPARE(static_cast<int>(disp->stage), static_cast<int>(WpsBootstrapMockDisplay::Stage::WriterEditor));
    QVERIFY2(boot.visibleLabels.contains(QStringLiteral("插入")), "Final live scan must capture real editor Ribbon labels");
}

void TestUniversalU1U5::testU2b_SoleTitlelessQrOverlayAndVlmClickPointWithDestructiveGuard() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    // Part A: Sole titleless QR overlay -> closing pops up 2-step "提示" confirmation dialog with [登录] + [暂不登录]
    // -> VLM clicks "暂不登录" (OCR missed it!) -> reveals Home Hub -> VLM clicks "+ 新建" -> VLM clicks "文字" -> WriterEditor!
    {
        auto transport = std::make_shared<UniversalAiMockTransport>();
        transport->bootstrapReplies = QStringList{
            QStringLiteral("{\"state\":\"OPTIONAL_OVERLAY\",\"action\":\"click_point\",\"mark_id\":-1,\"x_norm\":656,\"y_norm\":852,\"reason\":\"click 暂不登录\"}"),
            QStringLiteral("{\"state\":\"HUB_OR_START\",\"action\":\"click_point\",\"mark_id\":-1,\"x_norm\":190,\"y_norm\":222,\"reason\":\"blue + New button\"}"),
            QStringLiteral("{\"state\":\"HUB_OR_START\",\"action\":\"click_point\",\"mark_id\":-1,\"x_norm\":158,\"y_norm\":288,\"reason\":\"Writer icon\"}"),
        };
        wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        cfg.enabled = true;
        cfg.apiKey = QStringLiteral("sk-mock");
        wv::AiGateway gw(cfg, transport);
        const auto vp = gw.probeVisionCapability();
        QVERIFY(vp.supported);

        auto *disp = new WpsBootstrapMockDisplay();
        disp->stage = WpsBootstrapMockDisplay::Stage::QrLoginOverlay;
        disp->soleTitlelessQrOverlay = true;
        disp->twoStepSkipLoginConfirm = true;
        disp->ignoreCloseOnQr = true;
        disp->ocrMissesColoredButtons = true;

        wv::RunOptions opts;
        opts.inputPath = td.filePath(QStringLiteral("wps.deb"));
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_u2b_a"));
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.loginStrategy = QStringLiteral("skip");
        opts.disableProcessTelemetry = true;
        opts.controlProbeFactory = [disp]() -> wv::IControlProbe * { return new WpsBootstrapMockProbe(disp); };

        wv::RunSession session(opts, [disp](const QString &) -> wv::IDisplayDriver * { return disp; });
        wv::RunRecorder recorder(session);
        QString err;
        (void)session.createDisplayDriver(&err);
        session.mainWindowReady = true;
        session.mainWindow.windowId = 0x9002;
        session.mainWindow.title = QString();
        session.mainWindow.geometry = QRect(100, 40, 800, 600);
        session.result().appName = QStringLiteral("WPS Office");
        session.result().plan.appProfile = QStringLiteral("PROFILE_OFFICE");

        const wv::WorkspaceBootstrapResult boot = wv::WorkspaceBootstrap::enterInteractiveWorkspace(session, recorder, &gw);
        QVERIFY2(boot.dismissedOptionalOverlay, "Sole titleless QR overlay with OCR-redacted sensitive marker MUST be dismissed via top-right '×'");
        QVERIFY2(boot.reachedInteractiveWorkspace, qPrintable(boot.summary));
        QVERIFY2(boot.documentWorkspaceReady, qPrintable(boot.summary));
        QCOMPARE(static_cast<int>(disp->stage), static_cast<int>(WpsBootstrapMockDisplay::Stage::WriterEditor));
        QVERIFY2(boot.visibleLabels.contains(QStringLiteral("插入")), "Must enter WPS Writer editor and read live Ribbon labels");
    }

    // Part B: R9 Safety Guard — VLM bootstrap click_point aiming at destructive "立即登录" rect(860,80,90,32) MUST be blocked!
    {
        auto transport = std::make_shared<UniversalAiMockTransport>();
        // (900, 96) on 1000x640 -> inside "立即登录" rect(860,80,90,32)!
        transport->bootstrapReplies = QStringList{
            QStringLiteral("{\"state\":\"HUB_OR_START\",\"action\":\"click_point\",\"mark_id\":-1,\"x_norm\":900,\"y_norm\":150,\"reason\":\"bad login click\"}"),
        };
        wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        cfg.enabled = true;
        cfg.apiKey = QStringLiteral("sk-mock");
        wv::AiGateway gw(cfg, transport);
        QVERIFY(gw.probeVisionCapability().supported);

        auto *disp = new WpsBootstrapMockDisplay();
        disp->stage = WpsBootstrapMockDisplay::Stage::HomeHub;
        disp->ocrMissesColoredButtons = true;

        wv::RunOptions opts;
        opts.inputPath = td.filePath(QStringLiteral("wps.deb"));
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_u2b_b"));
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.loginStrategy = QStringLiteral("skip");
        opts.disableProcessTelemetry = true;
        opts.controlProbeFactory = [disp]() -> wv::IControlProbe * { return new WpsBootstrapMockProbe(disp); };

        wv::RunSession session(opts, [disp](const QString &) -> wv::IDisplayDriver * { return disp; });
        wv::RunRecorder recorder(session);
        QString err;
        (void)session.createDisplayDriver(&err);
        session.mainWindowReady = true;
        session.mainWindow.windowId = 0x9001;
        session.mainWindow.title = QStringLiteral("WPS Office");
        session.mainWindow.geometry = QRect(0, 0, 1000, 640);
        session.result().appName = QStringLiteral("WPS Office");
        session.result().plan.appProfile = QStringLiteral("PROFILE_OFFICE");

        (void)wv::WorkspaceBootstrap::enterInteractiveWorkspace(session, recorder, &gw);
        QCOMPARE(disp->clickedLoginButtonCount, 0);
        QCOMPARE(static_cast<int>(disp->stage), static_cast<int>(WpsBootstrapMockDisplay::Stage::HomeHub));
    }
}

void TestUniversalU1U5::testU3_GroundedLiveUiAuthoringNoKeytipsHallucination() {
    const QString profDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    QString regErr;
    const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profDir, &regErr);
    QVERIFY2(reg.isLoaded(), qPrintable(regErr));

    wv::AppManifest man;
    man.debPackage = QStringLiteral("wps-office");
    man.debVersion = QStringLiteral("12.1.0");
    wv::CandidateEntry entry;
    entry.entryId = QStringLiteral("wps-office");
    entry.displayName = QStringLiteral("WPS Office");
    entry.winEntryPath = QStringLiteral("C:/Program Files/WPS Office/ksolaunch.exe");
    entry.valid = true;

    wv::TestPlan basePlan;
    QList<wv::ValidationError> errs;
    QString bRc, bMsg;
    QVERIFY2(wv::PlanCompiler::compile(entry, profDir, QStringLiteral("PROFILE_OFFICE"),
                                       wv::Intensity::High, true, QStringLiteral("skip"),
                                       &reg, &basePlan, &errs, &bRc, &bMsg),
             qPrintable(bMsg));

    auto transport = std::make_shared<UniversalAiMockTransport>();
    wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
    cfg.enabled = true;
    cfg.apiKey = QStringLiteral("sk-mock");
    cfg.maxTextCalls = 40;
    wv::AiGateway gw(cfg, transport);

    wv::AiAuthoringOptions aOpts;
    aOpts.targetMinCasesKnown = 100;
    aOpts.intensity = wv::Intensity::High;
    aOpts.liveUi.available = true;
    aOpts.liveUi.windowTitle = QStringLiteral("文字文稿1 - WPS Office");
    aOpts.liveUi.visibleLabels = QStringList{
        QStringLiteral("开始"), QStringLiteral("插入"), QStringLiteral("页面"),
        QStringLiteral("审阅"), QStringLiteral("视图"), QStringLiteral("加粗"), QStringLiteral("对齐")
    };
    aOpts.liveUi.keytipsAvailable = false;
    aOpts.liveUi.controlTreeUsable = false;
    aOpts.liveUi.offlineOcrAvailable = true;
    aOpts.liveUi.visionModelAvailable = true;

    const wv::AiAuthoringResult ar = wv::AppCaseAuthor::authorCasesWithAiDialogue(
        &gw, man, entry, basePlan, reg, aOpts);
    QVERIFY(ar.ok);
    QVERIFY(ar.authoredCases.size() >= 100);
    QCOMPARE(ar.productDoc.sourceMode, QStringLiteral("ai_live_grounded"));

    // Verify module prompt explicitly tells AI NOT to use MS Office KeyTips and includes live visible labels!
    bool sawNoKeytipsRule = false;
    bool sawLiveVisibleLabels = false;
    for (const QString &sp : transport->seenSystemPrompts) {
        if (sp.contains(QLatin1String("DOES NOT USE MS OFFICE ALT KEYTIPS"))) sawNoKeytipsRule = true;
    }
    for (const QString &up : transport->seenUserPrompts) {
        if (up.contains(QStringLiteral("文字文稿1 - WPS Office")) && up.contains(QStringLiteral("插入"))) {
            sawLiveVisibleLabels = true;
        }
        QVERIFY2(!up.contains(QStringLiteral("可用 KeyTips 路径")),
                 "Non-KeyTips app MUST NOT receive MS Office KeyTips prompt list!");
    }
    QVERIFY(sawNoKeytipsRule);
    QVERIFY(sawLiveVisibleLabels);

    // Stage-2 resolution with keytipsAvailable=false + offlineOcrAvailable=true + live visibleLabels MUST yield 0 NOT_SUPPORTED!
    wv::CapabilityReport caps;
    caps.keytipsAvailable = false;
    caps.controlTreeUsable = false;
    caps.offlineOcrAvailable = true;
    caps.visionModelAvailable = false; // Even WITHOUT vision, live visible labels + parent-tab walking resolves 100%!
    const wv::DynamicPlanResolution dyn = wv::PlanCompiler::resolveDynamicPlan(
        basePlan, ar.authoredCases, caps, basePlan.keytipsMap, aOpts.liveUi.visibleLabels);
    QCOMPARE(dyn.notSupportedFilteredCount, 0);
}

void TestUniversalU1U5::testU4_UniversalParentTabPathWalkingAndVisionSomGrounder() {
    // Part A: Parent-tab path walking WITHOUT KeyTips and WITHOUT Vision!
    // Screen starts on "开始" tab -> "插入 > 表格" walks to "插入" tab first, then locates "表格"!
    {
        WpsBootstrapMockDisplay disp;
        disp.stage = WpsBootstrapMockDisplay::Stage::WriterEditor;
        disp.currentTab = QStringLiteral("开始");

        wv::LocatorContext ctx;
        ctx.display = &disp;
        ctx.windowId = 0x9001;
        ctx.windowGeometry = QRect(0, 0, 1000, 640);
        ctx.windowTitle = QStringLiteral("文字文稿1 - WPS Office");
        ctx.capabilities.keytipsAvailable = false;
        ctx.capabilities.offlineOcrAvailable = true;
        ctx.capabilities.visionModelAvailable = false;
        ctx.ocrOverride = [&disp](const QImage &, const QPoint &) -> QList<wv::ControlNode> {
            auto mk = [](const QString &nm, const QRect &r) {
                wv::ControlNode n;
                n.name = nm;
                n.sourceLayer = QStringLiteral("ocr");
                n.visible = true;
                n.enabled = true;
                n.rect = r;
                return n;
            };
            QList<wv::ControlNode> list = {
                mk(QStringLiteral("开始"), QRect(60, 48, 60, 28)),
                mk(QStringLiteral("插入"), QRect(140, 48, 60, 28)),
                mk(QStringLiteral("页面"), QRect(220, 48, 60, 28)),
            };
            if (disp.currentTab == QStringLiteral("插入")) {
                list.append(mk(QStringLiteral("表格"), QRect(80, 100, 64, 30)));
            } else {
                list.append(mk(QStringLiteral("加粗"), QRect(80, 100, 64, 30)));
            }
            return list;
        };

        wv::LocatorTarget tgt;
        tgt.targetPath = QStringLiteral("插入 > 表格");
        tgt.targetName = QStringLiteral("表格");
        const wv::LocatorMatch m = wv::LocatorChain::locate(tgt, ctx);
        QVERIFY2(m.ok, qPrintable(m.detail));
        QCOMPARE(disp.currentTab, QStringLiteral("插入"));
        QCOMPARE(m.clickPoint, QRect(80, 100, 64, 30).center());
    }

    // Part B: Dedicated Visual UI Grounder (icon normalized coords + OCR ambiguity disambiguation + R9 destructive guard!)
    {
        WpsBootstrapMockDisplay disp;
        disp.stage = WpsBootstrapMockDisplay::Stage::WriterEditor;
        auto transport = std::make_shared<UniversalAiMockTransport>();
        wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        cfg.enabled = true;
        cfg.apiKey = QStringLiteral("sk-mock");
        wv::AiGateway gw(cfg, transport);

        wv::LocatorContext ctx;
        ctx.display = &disp;
        ctx.windowId = 0x9001;
        ctx.windowGeometry = QRect(0, 0, 1000, 640);
        ctx.windowTitle = QStringLiteral("文字文稿1 - WPS Office");
        ctx.capabilities.offlineOcrAvailable = true;
        ctx.capabilities.visionModelAvailable = true;
        ctx.capabilities.somAvailable = true;
        ctx.aiGateway = &gw;
        ctx.ocrOverride = [](const QImage &, const QPoint &) -> QList<wv::ControlNode> {
            wv::ControlNode d1;
            d1.name = QStringLiteral("数据");
            d1.role = QStringLiteral("tab_item");
            d1.sourceLayer = QStringLiteral("ocr");
            d1.visible = true;
            d1.enabled = true;
            d1.rect = QRect(220, 48, 56, 28);
            wv::ControlNode d2 = d1;
            d2.rect = QRect(420, 120, 56, 28);
            wv::ControlNode dest = d1;
            dest.name = QStringLiteral("立即登录");
            dest.destructive = true;
            dest.rect = QRect(860, 48, 90, 28);
            return {d1, d2, dest};
        };

        // B1: Duplicate OCR "数据" is disambiguated cleanly by Vision SoM mark #1!
        transport->grounderReply = QStringLiteral("{\"found\":true,\"mark_id\":1,\"confidence\":0.90,\"reason\":\"top ribbon tab\"}");
        wv::LocatorTarget ambTgt;
        ambTgt.targetName = QStringLiteral("数据");
        const wv::LocatorMatch mDisamb = wv::LocatorChain::locate(ambTgt, ctx);
        QVERIFY2(mDisamb.ok && !mDisamb.ambiguous, qPrintable(mDisamb.detail));
        QCOMPARE(mDisamb.strategyUsed, QStringLiteral("vision_som"));
        QCOMPARE(mDisamb.clickPoint, QRect(220, 48, 56, 28).center());

        // B2: Unlabeled icon button located by VLM normalized coordinates (x_norm=100, y_norm=150 -> (100, 96))
        transport->grounderReply = QStringLiteral("{\"found\":true,\"mark_id\":-1,\"x_norm\":100,\"y_norm\":150,\"confidence\":0.82,\"reason\":\"bold icon\"}");
        wv::LocatorTarget iconTgt;
        iconTgt.targetName = QStringLiteral("粗体图标");
        const wv::LocatorMatch mIcon = wv::LocatorChain::locate(iconTgt, ctx);
        QVERIFY2(mIcon.ok, qPrintable(mIcon.detail));
        QCOMPARE(mIcon.clickPoint, QPoint(100, 96));

        // B3: R9 safety — VLM point intersecting destructive "立即登录" rect MUST be rejected!
        transport->grounderReply = QStringLiteral("{\"found\":true,\"mark_id\":-1,\"x_norm\":900,\"y_norm\":95,\"confidence\":0.85,\"reason\":\"login btn\"}");
        wv::LocatorTarget badTgt;
        badTgt.targetName = QStringLiteral("角落按钮");
        const wv::LocatorMatch mBlocked = wv::LocatorChain::locate(badTgt, ctx);
        QVERIFY(!mBlocked.ok && mBlocked.destructive);
        QCOMPARE(mBlocked.reasonCode, QStringLiteral("CLICK_TARGET_DESTRUCTIVE"));
    }
}

void TestUniversalU1U5::testU5_CircuitBreakerIgnoresSlowLocatorMissButCatchesFastFailStorm() {
    // 1. 8 consecutive SLOW CLICK_TARGET_NOT_FOUND (>=50ms real live probe misses) MUST NOT open circuit!
    {
        wv::RunHealthMonitor mon;
        for (int i = 1; i <= 8; ++i) {
            wv::CaseResult cr;
            cr.caseId = QStringLiteral("TC-MISS-%1").arg(i);
            cr.status = wv::CaseStatus::Blocked;
            cr.reasonCode = QStringLiteral("CLICK_TARGET_NOT_FOUND");
            cr.attribution = wv::FailureAttribution::Framework;
            cr.durationMs = 1500;
            const auto hc = mon.recordCaseOutcome(cr, i * 2000);
            QVERIFY2(!hc.circuitOpen, "Genuine slow CLICK_TARGET_NOT_FOUND must NOT trip CONSECUTIVE_SAME_REASON!");
        }
    }

    // 2. 6 FAST (<50ms) mixed anomalies MUST STILL trip FAST_FAIL_STORM!
    {
        wv::RunHealthMonitor mon;
        wv::HealthCheckResult last;
        for (int i = 0; i < 6; ++i) {
            wv::CaseResult cr;
            cr.caseId = QStringLiteral("TC-SPIN-%1").arg(i);
            cr.status = wv::CaseStatus::Blocked;
            cr.reasonCode = (i % 2 == 0) ? QStringLiteral("CLICK_TARGET_NOT_FOUND") : QStringLiteral("WINDOW_ACTIVATE_FAILED");
            cr.durationMs = 8;
            last = mon.recordCaseOutcome(cr, 1000 + i * 30);
        }
        QVERIFY(last.circuitOpen);
        QCOMPARE(last.triggerCode, QStringLiteral("FAST_FAIL_STORM"));
    }
}

QTEST_MAIN(TestUniversalU1U5)
#include "test_universal_u1_u5.moc"
