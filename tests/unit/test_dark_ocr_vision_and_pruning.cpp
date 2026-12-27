#include <QtTest/QtTest>

#include "ai/ai_gateway.h"
#include "ai/app_case_author.h"
#include "display/display_driver.h"
#include "engine/case_executor.h"
#include "engine/deep_ui_crawler.h"
#include "engine/dynamic_replay_planner.h"
#include "engine/failure_attributor.h"
#include "engine/gui_lifecycle.h"
#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "engine/state_keeper.h"
#include "engine/step_executor.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "probe/control_probe.h"
#include "probe/locator_chain.h"

#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <memory>

namespace {

class VisionRetryMockTransport final : public wv::IAiTransport {
public:
    int mode = 0; // 0 = fail first with 1-digit slip then pass, 1 = always wrong, 2 = http 400 unsupported
    int visionCalls = 0;
    QByteArray lastPng;

    bool checkHealth(const wv::AiConfig &, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = QStringLiteral("ok");
        return true;
    }

    wv::AiRawResponse chatCompletion(const wv::AiConfig &,
                                     const QString &,
                                     const QString &,
                                     const QString &,
                                     const QByteArray &imagePng,
                                     const std::atomic<bool> *) override {
        wv::AiRawResponse r;
        if (!imagePng.isEmpty()) {
            ++visionCalls;
            lastPng = imagePng;
            if (mode == 2) {
                r.ok = false;
                r.httpStatus = 400;
                r.visionUnsupported = true;
                r.errorCode = QStringLiteral("AI_VISION_UNSUPPORTED");
                r.errorDetail = QStringLiteral("image_url not supported");
                return r;
            }
            const QImage img = QImage::fromData(imagePng, "PNG");
            const QString code = img.text(QStringLiteral("wv_probe_code"));
            r.ok = true;
            r.httpStatus = 200;
            if (mode == 0 && visionCalls == 1) {
                // Simulate single-digit OCR slip (e.g. 8088 -> 8998)
                QString slipped = code;
                slipped[1] = (slipped[1] == QLatin1Char('9')) ? QLatin1Char('8') : QLatin1Char('9');
                r.content = QStringLiteral("{\"digits\":\"%1\"}").arg(slipped);
            } else if (mode == 0) {
                r.content = QStringLiteral("{\"digits\":\"%1\"}").arg(code);
            } else {
                r.content = QStringLiteral("{\"digits\":\"0000\"}");
            }
            return r;
        }
        r.ok = true;
        r.httpStatus = 200;
        r.content = QStringLiteral("{\"summary\":\"ok\",\"probable_causes\":[],\"troubleshooting_steps\":[],\"cited_evidence\":[]}");
        return r;
    }
};

class PromptCaptureTransport final : public wv::IAiTransport {
public:
    QStringList userPrompts;
    QStringList sysPrompts;

    bool checkHealth(const wv::AiConfig &, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = QStringLiteral("ok");
        return true;
    }

    wv::AiRawResponse chatCompletion(const wv::AiConfig &,
                                     const QString &,
                                     const QString &sysPrompt,
                                     const QString &userPrompt,
                                     const QByteArray &,
                                     const std::atomic<bool> *) override {
        sysPrompts.append(sysPrompt);
        userPrompts.append(userPrompt);
        wv::AiRawResponse r;
        r.ok = true;
        r.httpStatus = 200;
        if (sysPrompt.contains(QLatin1String("IP-6 Fault Analyst"))) {
            r.content = QStringLiteral(
                "{\"summary\":\"bounded ok\",\"probable_causes\":[\"ocr\"],\"troubleshooting_steps\":[\"retry\"],\"cited_evidence\":[\"BASE-06\"]}");
        } else if (sysPrompt.contains(QLatin1String("Senior QA Architect"))) {
            r.content = QStringLiteral(
                "{\"product_doc_markdown\":\"Photoshop 中文文档\",\"modules\":["
                "{\"module_id\":\"MOD1\",\"module_name\":\"菜单交互\",\"category_id\":\"CAT_INTERACTION\","
                "\"summary\":\"菜单测试\",\"sub_features\":[\"文件菜单\"],\"menu_paths\":[\"文件 > 新建\"],\"shortcuts\":[\"Ctrl+N\"]}"
                "]}");
        } else {
            r.content = QStringLiteral(
                "{\"cases\":[{\"case_id\":\"TC-PS-01\",\"name\":\"点击文件菜单\",\"category_id\":\"CAT_INTERACTION\","
                "\"severity\":\"P1\",\"steps\":[{\"action\":\"click\",\"target_name\":\"文件\",\"target_path\":\"文件\",\"require_observable_effect\":true},"
                "{\"action\":\"hotkey\",\"keys\":[\"Escape\"]},{\"action\":\"assert_business_process_alive\"}]}]}");
        }
        return r;
    }
};

class CrawlResizePruneDisplay final : public wv::IDisplayDriver {
public:
    QRect geom{0, 0, 1280, 800};
    quint64 winId = 0x7777;
    QList<QSize> resizeHistory;
    int clickCount = 0;

    QString driverName() const override { return QStringLiteral("mock_crawl_resize"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("window_control"), QStringLiteral("window_ping"),
                QStringLiteral("pointer"), QStringLiteral("keyboard")};
    }
    bool start(int, int, QString *) override { return true; }
    void stop() override {}
    bool isRunning() const override { return true; }
    QString displayName() const override { return QStringLiteral(":99"); }
    QString xauthFile() const override { return {}; }
    QList<wv::WindowInfo> listWindows() override {
        wv::WindowInfo w;
        w.windowId = winId;
        w.pid = 4242;
        w.title = QStringLiteral("Adobe Photoshop CS6");
        w.wmClass = QStringLiteral("photoshop.exe");
        w.geometry = geom;
        w.supportsPing = true;
        return {w};
    }
    quint64 activeWindow() override { return winId; }
    bool activateWindow(quint64) override { return true; }
    bool closeWindow(quint64) override { return true; }
    bool resizeWindow(quint64, int w, int h) override {
        geom = QRect(0, 0, w, h);
        resizeHistory.append(QSize(w, h));
        return true;
    }
    bool pingWindow(quint64, int, int *elapsedMsOut = nullptr) override {
        if (elapsedMsOut) *elapsedMsOut = 1;
        return true;
    }
    QImage captureScreen() override { return captureWindow(winId); }
    QImage captureWindow(quint64) override {
        QImage img(std::max(100, geom.width()), std::max(100, geom.height()), QImage::Format_RGB32);
        img.fill(qRgb(58, 58, 58));
        // Vary a pixel patch per click so observable visual diff triggers on real clicks
        for (int y = 10; y < 80; ++y) {
            for (int x = 10; x < 120; ++x) {
                img.setPixel(x, y, qRgb((40 + clickCount * 37 + x) % 255, (90 + y) % 255, 180));
            }
        }
        return img;
    }
    bool sendClick(int, int, int = 1) override {
        ++clickCount;
        return true;
    }
    bool sendKeySym(quint32) override { return true; }
    bool sendKeyDown(quint32) override { return true; }
    bool sendKeyUp(quint32) override { return true; }
    void releaseAllKeys() override {}
};

class CrawlResizePruneProbe final : public wv::IControlProbe {
public:
    bool hideMissingTargetAfterInitialProbe = true;
    CrawlResizePruneDisplay *disp = nullptr;
    int probeCalls = 0;

    QString probeName() const override { return QStringLiteral("mock_probe"); }
    bool isAvailable() const override { return true; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        ++probeCalls;
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = QStringLiteral("win32_hwnd");
        wv::WindowControlTree wt;
        wt.hwndHex = QStringLiteral("0x7777");
        wt.title = QStringLiteral("Adobe Photoshop CS6");
        wt.rect = disp ? disp->geom : QRect(0, 0, 1280, 800);

        auto addBtn = [&](const QString &id, const QString &name, const QRect &r) {
            wv::ControlNode n;
            n.controlId = id;
            n.hwndHex = wt.hwndHex;
            n.sourceLayer = QStringLiteral("hwnd");
            n.role = QStringLiteral("push_button");
            n.name = name;
            n.rect = r;
            n.visible = true;
            n.enabled = true;
            n.depth = 1;
            wt.controls.append(n);
        };

        // Initial discovery sees BOTH "幽灵菜单" and "正常按钮".
        // During live sampling:
        // - "幽灵菜单" always vanishes (triggers 3-miss UPSTREAM_TARGET_UNLOCATABLE pruning);
        // - "正常按钮" stays visible at 1280x800, but disappears if window is shrunk (<1200w),
        //   forcing TC-UI-RSZ-* to block midway AFTER shrinking to 1024x700 so restore must kick in!
        if (probeCalls == 1 || !hideMissingTargetAfterInitialProbe) {
            addBtn(QStringLiteral("c1"), QStringLiteral("幽灵菜单"), QRect(20, 10, 70, 24));
        }
        if (!disp || disp->geom.width() >= 1200) {
            addBtn(QStringLiteral("c2"), QStringLiteral("正常按钮"), QRect(120, 10, 70, 24));
        }
        snap.windows.append(wt);
        return snap;
    }
};

} // namespace

class TestDarkOcrVisionAndPruning : public QObject {
    Q_OBJECT

private slots:
    void test1_VisionProbe256x96AndSingleRetryOnDigitSlip() {
        wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        cfg.enabled = true;
        cfg.apiKey = QStringLiteral("sk-test-123456");

        // A. Single transient 1-digit slip on attempt 1 -> retries once and succeeds!
        {
            auto tr = std::make_shared<VisionRetryMockTransport>();
            tr->mode = 0;
            wv::AiGateway gw(cfg, tr);
            const wv::VisionProbeResult vr = gw.probeVisionCapability();
            QVERIFY2(vr.supported, qPrintable(vr.detail));
            QCOMPARE(vr.status, QStringLiteral("PROBED_SUPPORTED"));
            QCOMPARE(tr->visionCalls, 2);

            const QImage img = QImage::fromData(tr->lastPng, "PNG");
            QCOMPARE(img.width(), 256);
            QCOMPARE(img.height(), 96);
            // Verify high-contrast dark digit ink exists inside the interior
            int darkPixels = 0;
            for (int y = 10; y < 86; ++y) {
                for (int x = 10; x < 246; ++x) {
                    if (qGray(img.pixel(x, y)) < 32) ++darkPixels;
                }
            }
            QVERIFY2(darkPixels >= 1500, "256x96 probe digits must be large and high-contrast");
        }

        // B. Wrong answers on BOTH attempts -> strictly PROBED_UNSUPPORTED!
        {
            auto tr = std::make_shared<VisionRetryMockTransport>();
            tr->mode = 1;
            wv::AiGateway gw(cfg, tr);
            const wv::VisionProbeResult vr = gw.probeVisionCapability();
            QVERIFY(!vr.supported);
            QCOMPARE(vr.status, QStringLiteral("PROBED_UNSUPPORTED"));
            QCOMPARE(tr->visionCalls, 2);
        }

        // C. HTTP 400 image unsupported -> immediately PROBED_UNSUPPORTED (1 call, no wasted retry)
        {
            auto tr = std::make_shared<VisionRetryMockTransport>();
            tr->mode = 2;
            wv::AiGateway gw(cfg, tr);
            const wv::VisionProbeResult vr = gw.probeVisionCapability();
            QVERIFY(!vr.supported);
            QCOMPARE(vr.status, QStringLiteral("PROBED_UNSUPPORTED"));
            QCOMPARE(tr->visionCalls, 1);
        }
    }

    void test2_DarkThemeOcrPreprocessAndMnemonicStripping() {
        // Dark-theme Photoshop style crop (bg=54, text=205) -> inverted & contrast-stretched to white bg + dark ink
        QImage dark(160, 48, QImage::Format_RGB32);
        dark.fill(qRgb(54, 54, 54));
        for (int y = 12; y < 34; ++y) {
            for (int x = 20; x < 60; ++x) {
                dark.setPixel(x, y, qRgb(205, 205, 205));
            }
        }
        bool invDark = false;
        const QImage prepDark = wv::ControlTreeSnapshot::preprocessImageForOcr(dark, &invDark);
        QVERIFY(invDark);
        QVERIFY2(qGray(prepDark.pixel(4, 4)) >= 220, "Dark theme background must invert to bright paper");
        QVERIFY2(qGray(prepDark.pixel(30, 20)) <= 40, "Dark theme light text must invert to crisp dark ink");

        // Light-theme Office crop (bg=245, text=25) -> untouched!
        QImage light(160, 48, QImage::Format_RGB32);
        light.fill(qRgb(245, 245, 245));
        for (int y = 12; y < 34; ++y) {
            for (int x = 20; x < 60; ++x) {
                light.setPixel(x, y, qRgb(25, 25, 25));
            }
        }
        bool invLight = true;
        const QImage prepLight = wv::ControlTreeSnapshot::preprocessImageForOcr(light, &invLight);
        QVERIFY(!invLight);
        QCOMPARE(prepLight.pixel(4, 4), light.pixel(4, 4));

        // Mnemonic stripping must cleanly handle complete, truncated, full-width, and space-separated Win32 accelerators
        QCOMPARE(wv::ControlTreeSnapshot::stripMenuMnemonic(QStringLiteral("文件(F)")), QStringLiteral("文件"));
        QCOMPARE(wv::ControlTreeSnapshot::stripMenuMnemonic(QStringLiteral("文件(F")), QStringLiteral("文件"));
        QCOMPARE(wv::ControlTreeSnapshot::stripMenuMnemonic(QStringLiteral("编辑（E）")), QStringLiteral("编辑"));
        QCOMPARE(wv::ControlTreeSnapshot::stripMenuMnemonic(QStringLiteral("选择 S")), QStringLiteral("选择"));
        QCOMPARE(wv::ControlTreeSnapshot::stripMenuMnemonic(QStringLiteral("窗口 W")), QStringLiteral("窗口"));
        QCOMPARE(wv::ControlTreeSnapshot::stripMenuMnemonic(QStringLiteral("帮助(HI)")), QStringLiteral("帮助"));
        QCOMPARE(wv::ControlTreeSnapshot::stripMenuMnemonic(QStringLiteral("3D(D)")), QStringLiteral("3D"));
        // Non-mnemonic labels MUST remain intact
        QCOMPARE(wv::ControlTreeSnapshot::stripMenuMnemonic(QStringLiteral("标题 1")), QStringLiteral("标题 1"));
        QCOMPARE(wv::ControlTreeSnapshot::stripMenuMnemonic(QStringLiteral("Save As")), QStringLiteral("Save As"));

        // TSV parsing of Photoshop CS6 top bar (y=6): "Ps" must NOT merge into "文件(F)", and "(F)/(E)/(W)" must be stripped cleanly
        const QByteArray psTopTsv =
            "level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n"
            "5\t1\t1\t1\t1\t1\t10\t6\t22\t16\t90\tPs\n"
            "5\t1\t1\t1\t1\t2\t40\t6\t42\t16\t92\t文件(F)\n"
            "5\t1\t1\t1\t1\t3\t105\t6\t42\t16\t91\t编辑(E)\n"
            "5\t1\t1\t1\t1\t4\t170\t6\t42\t16\t91\t窗口(W)\n";
        const QList<wv::ControlNode> nodes = wv::ControlTreeSnapshot::parseTesseractTsv(
            psTopTsv, QPoint(0, 0), QSize(1280, 235), QStringLiteral("0x100"), 1.0, 0);
        QStringList names;
        QMap<QString, QString> roles;
        for (const auto &n : nodes) {
            names.append(n.name);
            roles.insert(n.name, n.role);
        }
        QVERIFY2(names.contains(QStringLiteral("文件")), qPrintable(names.join(QStringLiteral(", "))));
        QVERIFY2(names.contains(QStringLiteral("编辑")), qPrintable(names.join(QStringLiteral(", "))));
        QVERIFY2(names.contains(QStringLiteral("窗口")), qPrintable(names.join(QStringLiteral(", "))));
        QCOMPARE(roles.value(QStringLiteral("文件")), QStringLiteral("tab_item"));
        QCOMPARE(roles.value(QStringLiteral("编辑")), QStringLiteral("tab_item"));
    }

    void test3_BilingualOfflineOcrAliasAndR9Safety() {
        wv::ControlTreeSnapshot tree;
        tree.valid = true;
        wv::WindowControlTree wt;
        wt.hwndHex = QStringLiteral("0x200");
        wt.rect = QRect(0, 0, 1280, 800);

        auto mkOcr = [](const QString &nm, const QRect &r, bool dest = false) {
            wv::ControlNode n;
            n.name = nm;
            n.sourceLayer = QStringLiteral("ocr");
            n.role = QStringLiteral("tab_item");
            n.visible = true;
            n.enabled = true;
            n.destructive = dest;
            n.rect = r;
            return n;
        };
        wt.controls = {
            mkOcr(QStringLiteral("文件(F)"), QRect(40, 4, 48, 22)),
            mkOcr(QStringLiteral("图层(L)"), QRect(220, 4, 48, 22)),
            mkOcr(QStringLiteral("窗口"), QRect(520, 4, 48, 22)),
        };
        tree.windows.append(wt);

        wv::LocatorContext ctx;
        ctx.controlTree = &tree;
        ctx.capabilities.offlineOcrAvailable = true;

        // English menu request "File" resolves uniquely to Chinese OCR "文件(F)"!
        wv::LocatorTarget t1;
        t1.targetName = QStringLiteral("File");
        const wv::LocatorMatch m1 = wv::LocatorChain::locateViaOfflineOcr(t1, ctx);
        QVERIFY2(m1.ok, qPrintable(m1.detail));
        QCOMPARE(m1.clickPoint, QRect(40, 4, 48, 22).center());

        // Chinese menu request "图层" resolves uniquely to "图层(L)"!
        wv::LocatorTarget t2;
        t2.targetName = QStringLiteral("图层");
        const wv::LocatorMatch m2 = wv::LocatorChain::locateViaOfflineOcr(t2, ctx);
        QVERIFY2(m2.ok, qPrintable(m2.detail));
        QCOMPARE(m2.clickPoint, QRect(220, 4, 48, 22).center());

        // R9: Duplicate alias matches MUST STILL be rejected as ambiguous!
        tree.windows[0].controls.append(mkOcr(QStringLiteral("文件"), QRect(400, 300, 48, 22)));
        const wv::LocatorMatch mAmb = wv::LocatorChain::locateViaOfflineOcr(t1, ctx);
        QVERIFY(!mAmb.ok && mAmb.ambiguous);
        QCOMPARE(mAmb.reasonCode, QStringLiteral("CLICK_TARGET_AMBIGUOUS"));
    }

    void test4_SplashFrameFilterAndAdobeSavePromptDetection() {
        QImage dummy(848, 716, QImage::Format_RGB32);
        dummy.fill(qRgb(58, 58, 58)); // Normal workspace gray frame (non-black border)
        QVERIFY(!wv::GuiLifecycle::isLoadingSplashFrame(dummy));
        QVERIFY(wv::GuiLifecycle::isLoadingSplashFrame(dummy, QStringLiteral("Adobe Photoshop CS6 Extended\n正在读取首选项…")));
        QVERIFY(wv::GuiLifecycle::isLoadingSplashFrame(dummy, QStringLiteral("Reading Preferences...")));
        QVERIFY(!wv::GuiLifecycle::isLoadingSplashFrame(dummy, QStringLiteral("文件 编辑 图像 图层 视图 窗口")));

        // Adobe Photoshop CS6 Chinese save-changes prompt uses "存储" instead of "保存"
        wv::WindowInfo psDlg;
        psDlg.windowId = 0x555;
        psDlg.title = QStringLiteral("Adobe Photoshop CS6 Extended");
        psDlg.wmClass = QStringLiteral("photoshop.exe");
        QVERIFY(wv::StateKeeper::isSaveChangesDialogWindow(
            psDlg, QStringLiteral("要在退出之前存储对 Adobe Photoshop 文档“6000”的更改吗？ 是(Y) 否(N) 取消")));
        // Also matches OCR-noisy "存情" phrasing from real Photoshop CS6 exit dialog
        QVERIFY(wv::StateKeeper::isSaveChangesDialogWindow(
            psDlg, QStringLiteral("要在退出之前存情对 Adobe Photoshop 文档“未标题-5”的更改吗?")));
        // Unexpected crash dialog MUST NOT match as save-changes prompt!
        wv::WindowInfo crashDlg;
        crashDlg.windowId = 0x556;
        crashDlg.title = QStringLiteral("程序错误");
        QVERIFY(!wv::StateKeeper::isSaveChangesDialogWindow(
            crashDlg, QStringLiteral("程序 Photoshop.exe 遇到严重的问题，需要关闭")));

        // Verify media_graphics.json declares ready_timeout_ms=90000 and stable_window_ms=3000
        QFile mgFile(QStringLiteral(WV_SOURCE_DIR "/profiles/media_graphics.json"));
        QVERIFY(mgFile.open(QIODevice::ReadOnly));
        const QJsonObject th = QJsonDocument::fromJson(mgFile.readAll()).object().value(QLatin1String("thresholds")).toObject();
        QCOMPARE(th.value(QLatin1String("ready_timeout_ms")).toInt(), 90000);
        QCOMPARE(th.value(QLatin1String("stable_window_ms")).toInt(), 3000);
    }

    void test5_UiLanguageDetectionAndChinesePromptAlignment() {
        wv::LiveUiContext zhCtx;
        zhCtx.available = true;
        zhCtx.windowTitle = QStringLiteral("Adobe Photoshop CS6");
        zhCtx.visibleLabels = QStringList{QStringLiteral("文件"), QStringLiteral("编辑"), QStringLiteral("图像"), QStringLiteral("图层"), QStringLiteral("3D")};
        QCOMPARE(wv::AppCaseAuthor::detectUiLanguage(zhCtx), QStringLiteral("zh-CN"));

        wv::LiveUiContext enCtx;
        enCtx.available = true;
        enCtx.windowTitle = QStringLiteral("Adobe Photoshop CS6");
        enCtx.visibleLabels = QStringList{QStringLiteral("File"), QStringLiteral("Edit"), QStringLiteral("Image"), QStringLiteral("Layer")};
        QCOMPARE(wv::AppCaseAuthor::detectUiLanguage(enCtx), QStringLiteral("en-US"));

        // Verify AppCaseAuthor injects explicit Chinese menu constraint into BOTH doc & module prompts
        auto tr = std::make_shared<PromptCaptureTransport>();
        wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        cfg.enabled = true;
        cfg.apiKey = QStringLiteral("sk-test");
        wv::AiGateway gw(cfg, tr);

        wv::AppManifest man;
        man.debPackage = QStringLiteral("adobe-photoshop-cs6");
        wv::CandidateEntry entry;
        entry.displayName = QStringLiteral("Adobe Photoshop CS6");
        wv::TestPlan basePlan;
        basePlan.appProfile = QStringLiteral("PROFILE_MEDIA_GRAPHICS");
        basePlan.intensity = wv::Intensity::High;

        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(QStringLiteral(WV_SOURCE_DIR "/profiles"));
        wv::AiAuthoringOptions aOpts;
        aOpts.liveUi = zhCtx;
        aOpts.liveUi.offlineOcrAvailable = true;
        aOpts.liveUi.visionModelAvailable = true;
        aOpts.targetMinCasesUnknown = 10;
        aOpts.casesPerModule = 2;
        const wv::AiAuthoringResult ar = wv::AppCaseAuthor::authorCasesWithAiDialogue(
            &gw, man, entry, basePlan, reg, aOpts);
        QVERIFY(ar.ok);
        QVERIFY(tr->userPrompts.size() >= 2);
        QVERIFY2(tr->userPrompts.first().contains(QStringLiteral("界面语言强约束：简体中文")),
                 "Doc retrieval prompt must enforce Chinese UI language");
        QVERIFY2(tr->userPrompts.at(1).contains(QStringLiteral("界面语言强约束：简体中文")),
                 "Module authoring prompt must enforce Chinese UI language");
    }

    void test6_DiagnosticsContextBudgetCapAndAttribution() {
        auto tr = std::make_shared<PromptCaptureTransport>();
        wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        cfg.enabled = true;
        cfg.apiKey = QStringLiteral("sk-test");
        wv::AiGateway gw(cfg, tr);

        // Simulate a 4,000-case bloated RunResult JSON (> 1.5 MB)
        QJsonArray hugeCases;
        for (int i = 0; i < 4000; ++i) {
            hugeCases.append(QJsonObject{
                {"case_id", QStringLiteral("TC-UI-XMOD-%1").arg(i)},
                {"name", QStringLiteral("超长跨模块动态组合用例验证名称_%1").arg(i)},
                {"status", QStringLiteral("BLOCKED")},
                {"reason_code", QStringLiteral("CLICK_TARGET_NOT_FOUND")},
                {"detail", QString(320, QLatin1Char('x'))},
            });
        }
        QJsonObject bloated{
            {"run_id", QStringLiteral("ps-huge-run")},
            {"app_name", QStringLiteral("Adobe Photoshop CS6")},
            {"summary", QJsonObject{{"actual_execution_rate_text", QStringLiteral("81/3619 (2.2%)")}}},
            {"cases", hugeCases},
            {"plan", QJsonObject{{"cases", hugeCases}}},
        };
        const QByteArray rawBytes = QJsonDocument(bloated).toJson(QJsonDocument::Compact);
        QVERIFY2(rawBytes.size() > 1500000, "Test fixture must exceed 1.5 MB to verify compaction");

        const wv::AiDiagnosticReport rep = gw.diagnoseFailures(bloated, QStringLiteral("wine err"));
        QVERIFY2(rep.ok, qPrintable(rep.summary));
        QCOMPARE(tr->userPrompts.size(), 1);
        QVERIFY2(tr->userPrompts.first().size() <= 38000,
                 qPrintable(QStringLiteral("Diagnostic prompt too large: %1 chars").arg(tr->userPrompts.first().size())));

        const wv::AttributionDecision attr = wv::FailureAttributor::classifyFailure(
            QStringLiteral("UPSTREAM_TARGET_UNLOCATABLE"), QStringLiteral("pruned after 3 misses"));
        QCOMPARE(wv::toString(attr.attribution), QStringLiteral("FRAMEWORK"));
        QVERIFY(!attr.countAsAppDefect);
    }

    void test7_DeepUiCrawlerResizeRestoreAndRootTargetPruning() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        CrawlResizePruneDisplay *dispPtr = nullptr;
        CrawlResizePruneProbe *probePtr = nullptr;
        wv::RunOptions opts;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.disableProcessTelemetry = true;
        opts.deepUiCrawl = true;
        opts.controlProbeFactory = [&]() -> wv::IControlProbe * {
            probePtr = new CrawlResizePruneProbe();
            return probePtr;
        };

        wv::RunSession session(opts, [&](const QString &) -> wv::IDisplayDriver * {
            dispPtr = new CrawlResizePruneDisplay();
            return dispPtr;
        });
        QString dispErr;
        QVERIFY2(session.createDisplayDriver(&dispErr), qPrintable(dispErr));
        QVERIFY(dispPtr != nullptr);
        QVERIFY(probePtr != nullptr);
        probePtr->disp = dispPtr;
        session.actionRegistry() = wv::ActionRegistry::loadForProfilesDir(opts.profilesDir);
        QVERIFY(session.actionRegistry().isLoaded());

        session.outcome().reportDir = tmp.path();
        QDir().mkpath(tmp.path() + QStringLiteral("/replay_bundle"));
        session.reportTreeReady = true;
        session.mainWindowReady = true;
        session.mainWindow.windowId = 0x7777;
        session.mainWindow.title = QStringLiteral("Adobe Photoshop CS6");
        session.mainWindow.geometry = QRect(0, 0, 1280, 800);
        session.satisfiedPreconditions.insert(QStringLiteral("APP_BUSINESS_READY"));
        session.runtimeCapabilities.controlTreeUsable = true;
        session.runtimeCapabilities.offlineOcrAvailable = false;
        session.runtimeCapabilities.visionModelAvailable = false;
        session.refreshAvailableCapabilities();
        session.availableCaps.insert(QStringLiteral("process_monitor"));

        wv::RunRecorder recorder(session);
        wv::CaseResult base02Pass;
        base02Pass.caseId = QStringLiteral("BASE-02");
        base02Pass.name = QStringLiteral("Launch & ready");
        base02Pass.status = wv::CaseStatus::Pass;
        base02Pass.dispatchStatus = wv::DispatchStatus::Dispatched;
        base02Pass.verificationStatus = wv::VerificationStatus::Verified;
        base02Pass.assertionsPassed = 1;
        base02Pass.businessAssertionVerified = true;
        recorder.recordCaseResult(base02Pass);
        const wv::StepExecutor stepExec = wv::StepExecutor::createDefault();
        const wv::CaseExecutor caseExec(stepExec);

        wv::DeepCrawlOptions crawlOpts;
        crawlOpts.maxCrawlDepth = 2;
        crawlOpts.maxExpandClicks = 0; // Skip BFS click expansion; focus on multi-variant execution (INV/RND/UND/REP/KEY/DAT/RSZ)
        crawlOpts.maxAuthoredCases = 50;
        crawlOpts.maxExecuteCases = 50;
        crawlOpts.includeMultiDimensionVariants = true;
        crawlOpts.postClickSettleMs = 0;
        crawlOpts.useAiComboAugment = false;

        const wv::DeepCrawlResult crawl = wv::DeepUiCrawler::crawlAndAuthor(
            session, recorder, caseExec, nullptr, crawlOpts);
        QVERIFY(crawl.ok);

        // 1. TC-UI-RSZ-* on "正常按钮" shrank window to 1024x700, then BLOCKED on step 2 click (because button
        //    vanished at <1200w), so step 4 resize(1280,800) NEVER ran — the crawler MUST still have restored 1280x800!
        QStringList dbg;
        for (const auto &cr : session.result().cases) {
            dbg.append(QStringLiteral("%1:%2:%3(%4)").arg(cr.caseId, wv::toString(cr.status), cr.reasonCode, cr.detail.left(60)));
        }
        QVERIFY2(dispPtr->resizeHistory.contains(QSize(1024, 700)),
                 qPrintable(QStringLiteral("Expected TC-UI-RSZ to shrink to 1024x700; cases=%1").arg(dbg.join(QStringLiteral(" | ")))));
        QCOMPARE(dispPtr->geom.size(), QSize(1280, 800));

        // 2. "幽灵菜单" failed CLICK_TARGET_NOT_FOUND 3 times -> remaining same-root cases MUST be
        //    honestly fast-blocked with UPSTREAM_TARGET_UNLOCATABLE (with rootCauseCase), ZERO fake PASS!
        //    Meanwhile, "正常按钮" cases MUST still execute and PASS!
        int missingNotFoundCount = 0;
        int prunedFastBlockCount = 0;
        int healthyPassCount = 0;
        for (const wv::CaseResult &cr : session.result().cases) {
            if (cr.name.contains(QStringLiteral("幽灵菜单"))) {
                QVERIFY2(cr.status == wv::CaseStatus::Blocked,
                         qPrintable(QStringLiteral("Missing target case must be BLOCKED, got %1").arg(wv::toString(cr.status))));
                if (cr.reasonCode == QLatin1String("CLICK_TARGET_NOT_FOUND")) {
                    ++missingNotFoundCount;
                } else if (cr.reasonCode == QLatin1String("UPSTREAM_TARGET_UNLOCATABLE")) {
                    ++prunedFastBlockCount;
                    QVERIFY(!cr.rootCauseCase.isEmpty());
                    QCOMPARE(wv::toString(cr.attribution), QStringLiteral("FRAMEWORK"));
                    QCOMPARE(wv::toString(cr.dispatchStatus), QStringLiteral("NOT_RUN"));
                }
            } else if (cr.name.contains(QStringLiteral("正常按钮")) && cr.status == wv::CaseStatus::Pass) {
                ++healthyPassCount;
            }
        }
        QCOMPARE(missingNotFoundCount, 3);
        QVERIFY2(prunedFastBlockCount >= 2,
                 qPrintable(QStringLiteral("Expected >=2 fast-blocked redundant cases, got %1").arg(prunedFastBlockCount)));
        QVERIFY2(healthyPassCount >= 3,
                 qPrintable(QStringLiteral("Expected healthy sibling target to keep passing, got %1").arg(healthyPassCount)));
    }

    void test8_Win32PopupMenuBilingualMatchAndScreenCaptureForPopups() {
        // 1. Win32 #32768 popup menu items ("打开(O)... (Ctrl+O)", "存储为 Web 所用格式... (Alt+Shift+Ctrl+S)", "存储选区(V)...")
        //    MUST resolve cleanly via ControlTreeStrategy for both Chinese and English AI targets!
        wv::ControlTreeSnapshot tree;
        tree.valid = true;
        wv::WindowControlTree popWin;
        popWin.hwndHex = QStringLiteral("0x32768");
        popWin.className = QStringLiteral("#32768");
        popWin.rect = QRect(38, 22, 236, 452);

        auto mkMenu = [](const QString &nm, const QRect &r, bool dest = false) {
            wv::ControlNode n;
            n.name = nm;
            n.sourceLayer = QStringLiteral("menu");
            n.className = QStringLiteral("#32768Menu");
            n.role = QStringLiteral("menu_item");
            n.visible = true;
            n.enabled = true;
            n.destructive = dest;
            n.rect = r;
            return n;
        };
        popWin.controls = {
            mkMenu(QStringLiteral("新建(N)... (Ctrl+N)"), QRect(40, 26, 230, 22)),
            mkMenu(QStringLiteral("打开(O)... (Ctrl+O)"), QRect(40, 48, 230, 22)),
            mkMenu(QStringLiteral("存储为 Web 所用格式... (Alt+Shift+Ctrl+S)"), QRect(40, 220, 230, 22)),
            mkMenu(QStringLiteral("文件简介(F)... (Alt+Shift+Ctrl+I)"), QRect(40, 360, 230, 22)),
            mkMenu(QStringLiteral("存储选区(V)..."), QRect(40, 400, 230, 22)),
            mkMenu(QStringLiteral("退出(X) (Ctrl+Q)"), QRect(40, 446, 230, 22), true),
        };
        tree.windows.append(popWin);

        wv::LocatorContext ctx;
        ctx.controlTree = &tree;

        wv::LocatorTarget tOpen;
        tOpen.targetName = QStringLiteral("Open...");
        const wv::LocatorMatch mOpen = wv::LocatorChain::locateViaControlTree(tOpen, ctx);
        QVERIFY2(mOpen.ok, qPrintable(mOpen.detail));
        QCOMPARE(mOpen.clickPoint, QRect(40, 48, 230, 22).center());

        wv::LocatorTarget tWeb;
        tWeb.targetName = QStringLiteral("Save for Web & Devices...");
        const wv::LocatorMatch mWeb = wv::LocatorChain::locateViaControlTree(tWeb, ctx);
        QVERIFY2(mWeb.ok, qPrintable(mWeb.detail));
        QCOMPARE(mWeb.clickPoint, QRect(40, 220, 230, 22).center());

        wv::LocatorTarget tSel;
        tSel.targetName = QStringLiteral("存储选区...");
        const wv::LocatorMatch mSel = wv::LocatorChain::locateViaControlTree(tSel, ctx);
        QVERIFY2(mSel.ok, qPrintable(mSel.detail));
        QCOMPARE(mSel.clickPoint, QRect(40, 400, 230, 22).center());

        // Destructive popup menu item ("退出(X)") MUST still be blocked!
        wv::LocatorTarget tExit;
        tExit.targetName = QStringLiteral("退出");
        const wv::LocatorMatch mExit = wv::LocatorChain::locateViaControlTree(tExit, ctx);
        QVERIFY(!mExit.ok && mExit.destructive);
        QCOMPARE(mExit.reasonCode, QStringLiteral("CLICK_TARGET_DESTRUCTIVE"));

        // Offscreen hidden Win32 child widget (e.g. Photoshop '创建视频时间轴' at y=10745) MUST be rejected!
        wv::ControlNode offscreen;
        offscreen.name = QStringLiteral("创建视频时间轴");
        offscreen.sourceLayer = QStringLiteral("hwnd");
        offscreen.role = QStringLiteral("push_button");
        offscreen.visible = true;
        offscreen.enabled = true;
        offscreen.rect = QRect(480, 10735, 110, 22);
        tree.windows[0].controls.append(offscreen);
        ctx.windowGeometry = QRect(0, 0, 1280, 800);
        wv::LocatorTarget tOff;
        tOff.targetName = QStringLiteral("创建视频时间轴");
        const wv::LocatorMatch mOff = wv::LocatorChain::locateViaControlTree(tOff, ctx);
        QVERIFY(!mOff.ok);
        QCOMPARE(mOff.reasonCode, QStringLiteral("CLICK_TARGET_NOT_FOUND"));

        // 2. U4 path walking MUST trigger even when AI puts '>' hierarchy inside target_name (empty target_path)!
        class MenuWalkDriver final : public wv::IDisplayDriver {
        public:
            bool menuOpened = false;
            QString driverName() const override { return QStringLiteral("menu_walk_mock"); }
            QStringList capabilities() const override {
                return {QStringLiteral("pointer"), QStringLiteral("keyboard"),
                        QStringLiteral("window_match"), QStringLiteral("display_capture")};
            }
            QString displayName() const override { return QStringLiteral(":99"); }
            QString xauthFile() const override { return {}; }
            bool start(int, int, QString *err) override { if (err) err->clear(); return true; }
            void stop() override {}
            bool isRunning() const override { return true; }
            QList<wv::WindowInfo> listWindows() override {
                wv::WindowInfo w;
                w.windowId = 0x100;
                w.title = QStringLiteral("Mock PS");
                w.geometry = QRect(0, 0, 1280, 800);
                return {w};
            }
            quint64 activeWindow() override { return 0x100; }
            bool activateWindow(quint64) override { return true; }
            bool resizeWindow(quint64, int, int) override { return true; }
            bool pingWindow(quint64, int, int *elapsed) override { if (elapsed) *elapsed = 1; return true; }
            bool closeWindow(quint64) override { return true; }
            bool sendKeySym(quint32) override { return true; }
            bool sendClick(int x, int y, int) override {
                if (QRect(36, 2, 54, 24).contains(x, y)) menuOpened = true;
                return true;
            }
            void releaseAllKeys() override {}
            QImage captureWindow(quint64) override { QImage img(1280, 800, QImage::Format_RGB32); img.fill(qRgb(58,58,58)); return img; }
            QImage captureScreen() override { return captureWindow(0x100); }
        };
        MenuWalkDriver walkDrv;
        wv::ControlTreeSnapshot initialTree;
        initialTree.valid = true;
        wv::WindowControlTree mainW;
        mainW.hwndHex = QStringLiteral("0x100");
        mainW.rect = QRect(0, 0, 1280, 800);
        wv::ControlNode fileBtn;
        fileBtn.name = QStringLiteral("文件(F)");
        fileBtn.role = QStringLiteral("menu_item");
        fileBtn.visible = true;
        fileBtn.enabled = true;
        fileBtn.rect = QRect(38, 4, 48, 20);
        mainW.controls.append(fileBtn);
        initialTree.windows.append(mainW);

        wv::LocatorContext walkCtx;
        walkCtx.display = &walkDrv;
        walkCtx.windowId = 0x100;
        walkCtx.windowGeometry = QRect(0, 0, 1280, 800);
        walkCtx.controlTree = &initialTree;
        walkCtx.liveProbeCallback = [&]() -> wv::ControlTreeSnapshot {
            if (!walkDrv.menuOpened) return initialTree;
            return tree; // reveals popWin with "新建(N)... (Ctrl+N)"!
        };
        wv::LocatorTarget tNamePath;
        tNamePath.targetName = QStringLiteral("文件 > 新建"); // targetPath intentionally empty!
        const wv::LocatorMatch mWalk = wv::LocatorChain::locate(tNamePath, walkCtx);
        QVERIFY2(mWalk.ok, qPrintable(mWalk.detail));
        QVERIFY(walkDrv.menuOpened);
        QCOMPARE(mWalk.clickPoint, QRect(40, 26, 230, 22).center());
    }

    void test9_SyntheticPathSanitizeTransientFailureAndOcrNoise() {
        // 1. Crawler-internal container segments never reach the locator
        QCOMPARE(wv::LocatorChain::sanitizeSyntheticPath(QStringLiteral("顶部选项卡 > 编辑")), QStringLiteral("编辑"));
        QCOMPARE(wv::LocatorChain::sanitizeSyntheticPath(QStringLiteral("顶部选项卡 > 编辑 > 弹出菜单 > 拷贝")),
                 QStringLiteral("编辑 > 拷贝"));
        QCOMPARE(wv::LocatorChain::sanitizeSyntheticPath(QStringLiteral("顶部选项卡 > 滤镜 > 弹出菜单 > 模糊 > 弹出菜单 > 高斯模糊")),
                 QStringLiteral("滤镜 > 模糊 > 高斯模糊"));
        QCOMPARE(wv::LocatorChain::sanitizeSyntheticPath(QStringLiteral("功能区 > 插入 > 表格")), QStringLiteral("插入 > 表格"));
        QCOMPARE(wv::LocatorChain::sanitizeSyntheticPath(QStringLiteral("顶部选项卡")), QString());
        // Real labels are preserved untouched
        QCOMPARE(wv::LocatorChain::sanitizeSyntheticPath(QStringLiteral("图层 > 图层样式 > 投影")),
                 QStringLiteral("图层 > 图层样式 > 投影"));

        // 2. Framework resource limits are distinguished from genuine "target absent" misses
        QVERIFY(wv::LocatorChain::isTransientLocatorResourceFailure(
            QStringLiteral("Step s1 (click) blocked: Vision call budget exhausted (80/80) (tried=[...])")));
        QVERIFY(wv::LocatorChain::isTransientLocatorResourceFailure(
            QStringLiteral("Step s2 (click) blocked: AI request timed out after 45000 ms")));
        QVERIFY(!wv::LocatorChain::isTransientLocatorResourceFailure(
            QStringLiteral("Step s1 (click) blocked: Offline OCR did not find exact label '像素' among 12 OCR item(s)")));
        QVERIFY(!wv::LocatorChain::isTransientLocatorResourceFailure(
            QStringLiteral("Vision SoM could not resolve target '编辑'")));

        // 3. OCR noise fragments (shortcut column / single glyph / digits) vs real menu items
        for (const QString &noise : {QStringLiteral("CtrhC"), QStringLiteral("Ctrl+O"), QStringLiteral("Shift+Ctrl+S"),
                                     QStringLiteral("Alt+F4"), QStringLiteral("F5"), QStringLiteral("出"),
                                     QStringLiteral("图"), QStringLiteral("32"), QStringLiteral("..."), QString()}) {
            QVERIFY2(wv::LocatorChain::isLikelyOcrNoiseLabel(noise), qPrintable(noise));
        }
        for (const QString &real : {QStringLiteral("拷贝"), QStringLiteral("3D"), QStringLiteral("文件"),
                                    QStringLiteral("高斯模糊"), QStringLiteral("Open..."), QStringLiteral("Save As"),
                                    QStringLiteral("图层样式"), QStringLiteral("合并拷贝")}) {
            QVERIFY2(!wv::LocatorChain::isLikelyOcrNoiseLabel(real), qPrintable(real));
        }
    }

    void test10_RecordedAnchorOcrVerifiedAndReplayPlannerQualityGate() {
        // 1. Label similarity: mnemonic residue / single OCR slip tolerated, different labels rejected
        QCOMPARE(wv::LocatorChain::labelSimilarity(QStringLiteral("编辑"), QStringLiteral("编辑(E)")), 1.0);
        QVERIFY(wv::LocatorChain::labelSimilarity(QStringLiteral("合并拷贝人"), QStringLiteral("合并拷贝(Y)")) >= 0.6);
        QVERIFY(wv::LocatorChain::labelSimilarity(QStringLiteral("视图"), QStringLiteral("帮助")) < 0.5);
        QVERIFY(wv::LocatorChain::labelSimilarity(QStringLiteral("高斯模糊"), QStringLiteral("动感模糊")) < 0.6);

        // 2. Recorded anchor: clicks the recorded rect ONLY when live OCR of that region matches
        class AnchorDriver final : public wv::IDisplayDriver {
        public:
            bool drawContent = false;
            bool popupOpen = false;
            QString driverName() const override { return QStringLiteral("anchor_mock"); }
            QStringList capabilities() const override { return {QStringLiteral("display_capture")}; }
            QString displayName() const override { return QStringLiteral(":98"); }
            QString xauthFile() const override { return {}; }
            bool start(int, int, QString *) override { return true; }
            void stop() override {}
            bool isRunning() const override { return true; }
            QList<wv::WindowInfo> listWindows() override { return {}; }
            bool activateWindow(quint64) override { return true; }
            bool pingWindow(quint64, int, int *) override { return true; }
            bool closeWindow(quint64) override { return true; }
            bool sendKeySym(quint32) override { return true; }
            bool sendClick(int, int, int) override { return true; }
            void releaseAllKeys() override {}
            QImage captureWindow(quint64) override { return captureScreen(); }
            QImage captureScreen() override {
                QImage i(1280, 800, QImage::Format_RGB32);
                i.fill(qRgb(60, 60, 60));
                if (drawContent) {
                    for (int y = 0; y < 120; ++y)
                        for (int x = 0; x < 700; ++x)
                            if ((x / 3 + y / 2) % 3 == 0) i.setPixel(x, y, qRgb(220, 220, 220));
                }
                return i;
            }
            bool supportsPopupObservation() const override { return true; }
            QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override {
                if (!popupOpen) return {};
                wv::PopupWindowInfo p;
                p.windowId = 0x55;
                p.geometry = QRect(60, 20, 260, 400);
                return {p};
            }
        };
        AnchorDriver drv;
        QString liveText = QStringLiteral("视图(V)");
        wv::LocatorContext ctx;
        ctx.display = &drv;
        ctx.windowId = 0x10;
        ctx.windowGeometry = QRect(0, 0, 1280, 800);
        ctx.ocrOverride = [&](const QImage &, const QPoint &origin) {
            wv::ControlNode n;
            n.name = liveText;
            n.rect = QRect(origin, QSize(40, 18));
            return QList<wv::ControlNode>{n};
        };
        wv::LocatorTarget t;
        t.targetName = QStringLiteral("视图");
        t.targetPath = QStringLiteral("顶部选项卡 > 视图");
        t.recordedRect = QRect(530, 4, 32, 18);
        const wv::LocatorMatch ok = wv::LocatorChain::locateViaRecordedAnchor(t, ctx);
        QVERIFY2(ok.ok && ok.verified, qPrintable(ok.detail));
        QCOMPARE(ok.clickPoint, QRect(530, 4, 32, 18).center());
        QCOMPARE(ok.strategyUsed, QStringLiteral("recorded_anchor_ocr"));

        // Different live text at the recorded rect (layout changed) -> NEVER click blindly
        liveText = QStringLiteral("帮助(H)");
        const wv::LocatorMatch miss = wv::LocatorChain::locateViaRecordedAnchor(t, ctx);
        QVERIFY(!miss.ok);
        QCOMPARE(miss.reasonCode, QStringLiteral("CLICK_TARGET_NOT_FOUND"));

        // Off-screen recorded rect (e.g. hidden '创建视频时间轴' at y=10745) is rejected
        wv::LocatorTarget off = t;
        off.recordedRect = QRect(480, 10735, 110, 22);
        QVERIFY(!wv::LocatorChain::locateViaRecordedAnchor(off, ctx).ok);

        // No OCR available and no override -> refuses to click the recorded coordinate unverified
        wv::LocatorContext noOcr = ctx;
        noOcr.ocrOverride = nullptr;
        noOcr.capabilities.offlineOcrAvailable = false;
        liveText = QStringLiteral("视图(V)");
        const wv::LocatorMatch unv = wv::LocatorChain::locateViaRecordedAnchor(t, noOcr);
        QVERIFY(!unv.ok);
        QCOMPARE(unv.reasonCode, QStringLiteral("OFFLINE_OCR_UNAVAILABLE"));

        // Session-losing target stays blocked even with matching recorded geometry (R9)
        wv::LocatorTarget quit;
        quit.targetName = QStringLiteral("退出");
        quit.recordedRect = QRect(40, 446, 230, 22);
        liveText = QStringLiteral("退出(X)");
        const wv::LocatorMatch dq = wv::LocatorChain::locateViaRecordedAnchor(quit, ctx);
        QVERIFY(!dq.ok && dq.destructive);

        // 2b. Recorded geometry fallback: needs visible content; child items need their parent popup open
        wv::LocatorTarget top;
        top.targetName = QStringLiteral("选择");
        top.targetPath = QStringLiteral("顶部选项卡 > 选择");
        top.recordedRect = QRect(323, 3, 41, 18);
        drv.drawContent = false;
        QVERIFY(!wv::LocatorChain::locateViaRecordedGeometry(top, ctx).ok); // blank background -> refuse
        drv.drawContent = true;
        const wv::LocatorMatch geoTop = wv::LocatorChain::locateViaRecordedGeometry(top, ctx);
        QVERIFY2(geoTop.ok && !geoTop.verified, qPrintable(geoTop.detail));
        QCOMPARE(geoTop.clickPoint, QRect(323, 3, 41, 18).center());
        QVERIFY(geoTop.confidence < 0.7);
        wv::LocatorTarget child;
        child.targetName = QStringLiteral("拷贝");
        child.targetPath = QStringLiteral("顶部选项卡 > 编辑 > 弹出菜单 > 拷贝");
        child.recordedRect = QRect(70, 60, 120, 20);
        drv.popupOpen = false;
        QVERIFY(!wv::LocatorChain::locateViaRecordedGeometry(child, ctx).ok); // parent menu closed -> refuse
        drv.popupOpen = true;
        QVERIFY(wv::LocatorChain::locateViaRecordedGeometry(child, ctx).ok);
        quit.targetPath = QStringLiteral("文件 > 退出");
        QVERIFY(wv::LocatorChain::locateViaRecordedGeometry(quit, ctx).destructive);

        // 3. Replay planner: backfill recorded geometry from discovered_ui_tree.json + honest quality gate
        QTemporaryDir td;
        QVERIFY(td.isValid());
        QDir().mkpath(td.filePath(QStringLiteral("replay_bundle")));
        {
            QJsonArray chain{
                QJsonObject{{"name", "编辑"}, {"full_path", "顶部选项卡 > 编辑"}, {"rect", QJsonArray{60, 4, 30, 18}}},
                QJsonObject{{"name", "拷贝"}, {"full_path", "顶部选项卡 > 编辑 > 弹出菜单 > 拷贝"}, {"rect", QJsonArray{70, 60, 120, 20}}},
            };
            QJsonObject el{{"name", "拷贝"}, {"full_path", "顶部选项卡 > 编辑 > 弹出菜单 > 拷贝"},
                           {"rect", QJsonArray{70, 60, 120, 20}}, {"navigation_chain", chain}};
            QJsonObject hidden{{"name", "创建视频时间轴"}, {"full_path", "顶部选项卡 > 文字 > 创建视频时间轴"},
                               {"rect", QJsonArray{480, 10735, 110, 22}}};
            QFile tf(td.filePath(QStringLiteral("replay_bundle/discovered_ui_tree.json")));
            QVERIFY(tf.open(QIODevice::WriteOnly));
            tf.write(QJsonDocument(QJsonObject{{"elements", QJsonArray{el, hidden}}}).toJson());
        }
        auto mkCase = [](const QString &id, const QList<QPair<QString, QString>> &clicks) {
            wv::TestCaseSpec tc;
            tc.caseId = id;
            tc.name = id;
            tc.severity = wv::Severity::P1;
            int sid = 1;
            for (const auto &c : clicks) {
                wv::StepSpec s;
                s.id = QStringLiteral("s%1").arg(sid++);
                s.action = QStringLiteral("click");
                s.params = QJsonObject{{"target_name", c.first}, {"target_path", c.second}};
                tc.steps.append(s);
            }
            return tc;
        };
        QList<wv::TestCaseSpec> cat{
            mkCase(QStringLiteral("TC-UI-OK-1"), {{QStringLiteral("编辑"), QStringLiteral("顶部选项卡 > 编辑")},
                                                  {QStringLiteral("拷贝"), QStringLiteral("顶部选项卡 > 编辑 > 弹出菜单 > 拷贝")}}),
            mkCase(QStringLiteral("TC-UI-NOISE"), {{QStringLiteral("CtrhC"), QStringLiteral("顶部选项卡 > 编辑 > 弹出菜单 > CtrhC")}}),
            mkCase(QStringLiteral("TC-UI-STATUS"), {{QStringLiteral("452.2k/0 字节"), QStringLiteral("452.2k/0 字节")}}),
            mkCase(QStringLiteral("TC-UI-HIDDEN"), {{QStringLiteral("创建视频时间轴"), QStringLiteral("顶部选项卡 > 文字 > 创建视频时间轴")}}),
        };
        const int filled = wv::DynamicReplayPlanner::backfillRecordedRects(
            cat, td.filePath(QStringLiteral("replay_bundle/discovered_ui_tree.json")));
        QCOMPARE(filled, 3); // 编辑, 拷贝, 创建视频时间轴
        QCOMPARE(cat[0].steps[1].params.value(QLatin1String("recorded_rect")).toArray(), (QJsonArray{70, 60, 120, 20}));
        wv::DynamicReplayPlanStats ps;
        ps.recordedRectsBackfilled = filled;
        const QList<wv::TestCaseSpec> chosen = wv::DynamicReplayPlanner::selectForReplay(cat, 3500, &ps);
        QCOMPARE(chosen.size(), 1);
        QCOMPARE(chosen.first().caseId, QStringLiteral("TC-UI-OK-1"));
        QCOMPARE(ps.catalogTotal, 4);
        QCOMPARE(ps.excludedOcrNoise, 1);
        QCOMPARE(ps.excludedStatusText, 1);
        QCOMPARE(ps.excludedOffscreen, 1);
        QCOMPARE(ps.recordedRectsBackfilled, 3);
        QCOMPARE(ps.stepsWithRecordedRect, 2);
        QVERIFY(wv::DynamicReplayPlanner::isNonActionableStatusText(QStringLiteral("66.67%")));
        QVERIFY(!wv::DynamicReplayPlanner::isNonActionableStatusText(QStringLiteral("8 位/通道")));
        QVERIFY(!wv::DynamicReplayPlanner::isNonActionableStatusText(QStringLiteral("3D")));
    }

    void test11_ExternalBrowserOcclusionClosedAndMainWindowRecovered() {
        // Reproduces real Photoshop CS6 Help -> Resource launching Mozilla Firefox fullscreen on top
        // of mainWindow under non-composited Xvfb: TestRunner must close the external Firefox window,
        // re-activate mainWindow, record EXTERNAL_HELPER_WINDOW_CLOSED, and continue executing later cases!
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString scriptPath = td.filePath(QStringLiteral("mock_ps.sh"));
        {
            QFile sf(scriptPath);
            QVERIFY(sf.open(QIODevice::WriteOnly));
            sf.write("#!/bin/sh\nsleep 30\n");
            sf.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
        }

        class BrowserOccludeDisplay final : public wv::IDisplayDriver {
        public:
            bool firefoxOpen = false;
            int firefoxClosedCount = 0;
            int clickSeq = 0;
            quint64 mainId = 0xe00006;
            quint64 ffId = 0xf00001;

            QString driverName() const override { return QStringLiteral("mock_browser_occlude"); }
            QStringList capabilities() const override {
                return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                        QStringLiteral("window_control"), QStringLiteral("window_ping"),
                        QStringLiteral("pointer"), QStringLiteral("keyboard")};
            }
            bool start(int, int, QString *) override { return true; }
            void stop() override {}
            bool isRunning() const override { return true; }
            QString displayName() const override { return QStringLiteral(":97"); }
            QString xauthFile() const override { return {}; }
            QList<wv::WindowInfo> listWindows() override {
                QList<wv::WindowInfo> out;
                wv::WindowInfo ps;
                ps.windowId = mainId;
                ps.pid = 0;
                ps.title = QStringLiteral("Adobe Photoshop CS6 Extended");
                ps.wmClass = QStringLiteral("photoshop.exe");
                ps.geometry = QRect(0, 0, 1280, 800);
                ps.supportsPing = true;
                out.append(ps);
                if (firefoxOpen) {
                    wv::WindowInfo ff;
                    ff.windowId = ffId;
                    ff.pid = 9999;
                    ff.title = QStringLiteral("Adobe Creative Cloud计划 — Mozilla Firefox");
                    ff.wmClass = QStringLiteral("Navigator.firefox-esr");
                    ff.geometry = QRect(0, 0, 1280, 800);
                    ff.supportsPing = true;
                    out.append(ff);
                }
                return out;
            }
            quint64 activeWindow() override { return firefoxOpen ? ffId : mainId; }
            bool activateWindow(quint64) override { return true; }
            bool closeWindow(quint64 wid) override {
                if (wid == ffId) {
                    firefoxOpen = false;
                    ++firefoxClosedCount;
                    return true;
                }
                return true;
            }
            bool pingWindow(quint64, int, int *ms) override { if (ms) *ms = 2; return true; }
            QImage captureScreen() override { return captureWindow(firefoxOpen ? ffId : mainId); }
            QImage captureWindow(quint64 wid) override {
                QImage img(1280, 800, QImage::Format_RGB32);
                if (wid == mainId && firefoxOpen) {
                    // Under non-composited Xvfb, occluded main window captures pure black!
                    img.fill(qRgb(0, 0, 0));
                    return img;
                }
                img.fill(qRgb(58, 58, 58));
                for (int y = 0; y < 80; ++y) {
                    for (int x = 0; x < 240; ++x) {
                        img.setPixel(x, y, qRgb((40 + clickSeq * 41 + x) % 255, (80 + y) % 255, 200));
                    }
                }
                return img;
            }
            bool sendClick(int, int, int = 1) override {
                ++clickSeq;
                if (clickSeq == 1) {
                    // Case 1 (Help -> Resource) spawns fullscreen Firefox!
                    firefoxOpen = true;
                }
                return true;
            }
            bool sendKeySym(quint32) override { return true; }
            void releaseAllKeys() override {}
        };

        BrowserOccludeDisplay *dispPtr = nullptr;
        wv::TestRunner runner([&](const QString &) -> wv::IDisplayDriver * {
            dispPtr = new BrowserOccludeDisplay();
            return dispPtr;
        });

        auto mkSimpleClickCase = [](const QString &cid, const QString &nm) {
            wv::TestCaseSpec tc;
            tc.caseId = cid;
            tc.name = nm;
            tc.category = wv::CategoryId::Interaction;
            tc.severity = wv::Severity::P1;
            tc.source = wv::CaseSource::AiRuntimeExpanded;
            tc.dependsOn = QStringList{QStringLiteral("BASE-02")};
            tc.platforms = QStringList{QStringLiteral("WINE")};
            tc.requiresCaps = QStringList{QStringLiteral("pointer"), QStringLiteral("display_capture")};
            wv::StepSpec s1;
            s1.id = QStringLiteral("s1");
            s1.action = QStringLiteral("click");
            s1.params = QJsonObject{{"id", "s1"}, {"action", "click"}, {"x", 100}, {"y", 15}, {"button", 1}};
            wv::StepSpec s2;
            s2.id = QStringLiteral("s2");
            s2.action = QStringLiteral("assert_frame_not_blank");
            s2.params = QJsonObject{{"id", "s2"}, {"action", "assert_frame_not_blank"}};
            tc.steps = {s1, s2};
            return tc;
        };

        wv::RunOptions opts;
        opts.inputPath = scriptPath;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep"));
        opts.explicitProfileId = QStringLiteral("PROFILE_MEDIA_GRAPHICS");
        opts.intensity = wv::Intensity::High;
        opts.aiEnabled = true;
        opts.aiConfig.enabled = true;
        opts.aiConfig.apiKey = QStringLiteral("sk-test");
        opts.aiConfig.allowVisionInput = false;
        opts.aiTransportFactory = []() { return std::make_shared<VisionRetryMockTransport>(); };
        opts.enableAiDocAuthoring = false;
        opts.deepUiCrawl = false;
        opts.executeGeneratedDynamicCases = false;
        opts.dynamicCatalogReplayMode = true;
        opts.dynamicReplayCases = {
            mkSimpleClickCase(QStringLiteral("TC-UI-HELP-1"), QStringLiteral("触发帮助打开外部浏览器")),
            mkSimpleClickCase(QStringLiteral("TC-UI-NEXT-2"), QStringLiteral("后续用例应自动关闭浏览器并继续通过")),
            mkSimpleClickCase(QStringLiteral("TC-UI-NEXT-3"), QStringLiteral("第三条用例同样通过")),
        };
        opts.stableWindowMsOverride = 100;
        opts.readyTimeoutMsOverride = 5000;
        opts.steadySampleMsOverride = 100;
        opts.gracefulExitTimeoutMsOverride = 1000;
        opts.disableProcessTelemetry = true;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY(dispPtr != nullptr);
        QStringList dbg;
        for (const auto &c : out.result.cases) {
            dbg.append(QStringLiteral("%1:%2:%3(%4)").arg(c.caseId, wv::toString(c.status), c.reasonCode, c.detail.left(80)));
        }
        QVERIFY2(dispPtr->firefoxClosedCount >= 1,
                 qPrintable(QStringLiteral("External Firefox window not closed! verdict=%1 (%2) cases=%3")
                                .arg(wv::toString(out.result.summary.verdict), out.result.summary.verdictReason,
                                     dbg.join(QStringLiteral(" | ")))));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QVERIFY2(byId.contains(QStringLiteral("TC-UI-NEXT-2")), "TC-UI-NEXT-2 missing");
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UI-NEXT-2")].status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UI-NEXT-3")].status), QStringLiteral("PASS"));
        QFile evf(out.reportDir + QStringLiteral("/events.jsonl"));
        QVERIFY(evf.open(QIODevice::ReadOnly));
        QVERIFY2(QString::fromUtf8(evf.readAll()).contains(QStringLiteral("EXTERNAL_HELPER_WINDOW_CLOSED")),
                 "Expected EXTERNAL_HELPER_WINDOW_CLOSED audit event");
    }

    void test14_ModalDialogDoesNotHijackMainWindow() {
        // Universal regression for WPS "输出为OFD" / "输出为PDF" / Office "打印" modal dialogs:
        // when a same-PID modal dialog (>= 500x360) occludes mainWindow under non-composited Xvfb,
        // TestRunner MUST dismiss the modal dialog first and NEVER rebind mainWindow onto it!
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString scriptPath = td.filePath(QStringLiteral("mock_wps.sh"));
        {
            QFile sf(scriptPath);
            QVERIFY(sf.open(QIODevice::WriteOnly));
            sf.write("#!/bin/sh\nsleep 30\n");
        }
        QVERIFY(QFile::setPermissions(scriptPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));

        class ModalOccludeDisplay : public wv::IDisplayDriver {
        public:
            bool running = false;
            bool modalOpen = false;
            int modalDismissCount = 0;
            int clickSeq = 0;
            int mainClicks = 0;
            QString driverName() const override { return QStringLiteral("mock_modal_occlude"); }
            QStringList capabilities() const override {
                return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                        QStringLiteral("pointer"), QStringLiteral("keyboard")};
            }
            QString displayName() const override { return QStringLiteral(":93"); }
            QString xauthFile() const override { return {}; }
            bool start(int, int, QString *) override { running = true; return true; }
            void stop() override { running = false; }
            bool isRunning() const override { return running; }
            QList<wv::WindowInfo> listWindows() override {
                wv::WindowInfo mainW;
                mainW.windowId = 0x1000004;
                mainW.pid = 2001;
                mainW.title = QStringLiteral("文字文稿1 - WPS Office");
                mainW.wmClass = QStringLiteral("wps.exe");
                mainW.geometry = QRect(0, 0, 971, 607);
                mainW.supportsDelete = true;
                QList<wv::WindowInfo> out{mainW};
                if (modalOpen) {
                    wv::WindowInfo dlg;
                    dlg.windowId = 0x120036e;
                    dlg.pid = 2001;
                    dlg.title = QStringLiteral("输出为OFD");
                    dlg.wmClass = QStringLiteral("wps.exe");
                    dlg.geometry = QRect(180, 100, 620, 420);
                    dlg.supportsDelete = true;
                    out.append(dlg);
                }
                return out;
            }
            quint64 activeWindow() override { return modalOpen ? 0x120036e : 0x1000004; }
            bool activateWindow(quint64) override { return true; }
            bool closeWindow(quint64 wid) override {
                if (wid == 0x120036e) { modalOpen = false; ++modalDismissCount; return true; }
                return true;
            }
            bool pingWindow(quint64, int, int *ms) override { if (ms) *ms = 1; return true; }
            QImage captureWindow(quint64 wid) override {
                // Under non-composited Xvfb, capturing occluded mainWindow returns blank black!
                if (wid == 0x1000004 && modalOpen) {
                    QImage blank(971, 607, QImage::Format_RGB32);
                    blank.fill(Qt::black);
                    return blank;
                }
                QImage img(wid == 0x120036e ? 620 : 971, wid == 0x120036e ? 420 : 607, QImage::Format_RGB32);
                img.fill(qRgb(245, 245, 245));
                for (int y = 0; y < 80; ++y) {
                    for (int x = 0; x < 300; ++x) {
                        img.setPixel(x, y, qRgb((40 + clickSeq * 37 + x) % 255, (70 + y) % 255, 190));
                    }
                }
                return img;
            }
            QImage captureScreen() override { return captureWindow(modalOpen ? 0x120036e : 0x1000004); }
            bool sendClick(int, int, int = 1) override {
                ++clickSeq;
                if (clickSeq == 1) {
                    modalOpen = true;
                } else if (!modalOpen) {
                    ++mainClicks;
                }
                return true;
            }
            bool sendKeySym(quint32 ks) override {
                if (ks == 0xff1b && modalOpen) { // Escape closes modal dialog
                    modalOpen = false;
                    ++modalDismissCount;
                }
                return true;
            }
            void releaseAllKeys() override {}
        };

        // Direct unit assertions on isLikelyModalOrUtilityDialog
        wv::WindowInfo primaryMain;
        primaryMain.windowId = 0x1000004;
        primaryMain.title = QStringLiteral("文字文稿1 - WPS Office");
        primaryMain.geometry = QRect(0, 0, 971, 607);

        wv::WindowInfo ofdDlg;
        ofdDlg.windowId = 0x120036e;
        ofdDlg.title = QStringLiteral("输出为OFD");
        ofdDlg.geometry = QRect(180, 100, 620, 420);
        QVERIFY(wv::GuiLifecycle::isLikelyModalOrUtilityDialog(ofdDlg, primaryMain));

        wv::WindowInfo sdiDoc;
        sdiDoc.windowId = 0x1200999;
        sdiDoc.title = QStringLiteral("文字文稿2 - WPS Office");
        sdiDoc.geometry = QRect(10, 10, 971, 607);
        QVERIFY(!wv::GuiLifecycle::isLikelyModalOrUtilityDialog(sdiDoc, primaryMain));

        wv::WindowInfo transientDlg;
        transientDlg.windowId = 0x1200aaa;
        transientDlg.title = QStringLiteral("自定义窗口");
        transientDlg.transientFor = primaryMain.windowId;
        transientDlg.geometry = QRect(0, 0, 900, 600);
        QVERIFY(wv::GuiLifecycle::isLikelyModalOrUtilityDialog(transientDlg, primaryMain));

        ModalOccludeDisplay *dispPtr = nullptr;
        wv::TestRunner runner([&](const QString &) -> wv::IDisplayDriver * {
            dispPtr = new ModalOccludeDisplay();
            return dispPtr;
        });

        auto mkClickCase = [](const QString &cid, const QString &nm) {
            wv::TestCaseSpec tc;
            tc.caseId = cid;
            tc.name = nm;
            tc.category = wv::CategoryId::Interaction;
            tc.severity = wv::Severity::P1;
            tc.source = wv::CaseSource::AiRuntimeExpanded;
            tc.dependsOn = QStringList{QStringLiteral("BASE-02")};
            tc.platforms = QStringList{QStringLiteral("WINE")};
            tc.requiresCaps = QStringList{QStringLiteral("pointer"), QStringLiteral("display_capture")};
            wv::StepSpec s1;
            s1.id = QStringLiteral("s1");
            s1.action = QStringLiteral("click");
            s1.params = QJsonObject{{"id", "s1"}, {"action", "click"}, {"x", 120}, {"y", 30}, {"button", 1}};
            wv::StepSpec s2;
            s2.id = QStringLiteral("s2");
            s2.action = QStringLiteral("assert_frame_not_blank");
            s2.params = QJsonObject{{"id", "s2"}, {"action", "assert_frame_not_blank"}};
            tc.steps = {s1, s2};
            return tc;
        };

        wv::RunOptions opts;
        opts.inputPath = scriptPath;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep"));
        opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
        opts.intensity = wv::Intensity::High;
        opts.aiEnabled = true;
        opts.aiConfig.enabled = true;
        opts.aiConfig.apiKey = QStringLiteral("sk-test");
        opts.aiConfig.allowVisionInput = false;
        opts.aiTransportFactory = []() { return std::make_shared<VisionRetryMockTransport>(); };
        opts.enableAiDocAuthoring = false;
        opts.deepUiCrawl = false;
        opts.executeGeneratedDynamicCases = false;
        opts.dynamicCatalogReplayMode = true;
        opts.dynamicReplayCases = {
            mkClickCase(QStringLiteral("TC-UI-OFD-1"), QStringLiteral("打开输出为OFD对话框")),
            mkClickCase(QStringLiteral("TC-UI-OFD-2"), QStringLiteral("对话框应被先关闭而非顶替主窗口")),
            mkClickCase(QStringLiteral("TC-UI-OFD-3"), QStringLiteral("继续在原主窗口通过")),
        };
        opts.stableWindowMsOverride = 100;
        opts.readyTimeoutMsOverride = 5000;
        opts.steadySampleMsOverride = 100;
        opts.gracefulExitTimeoutMsOverride = 1000;
        opts.disableProcessTelemetry = true;

        const wv::RunOutcome out = runner.run(opts);
        QVERIFY(dispPtr != nullptr);
        QVERIFY2(dispPtr->modalDismissCount >= 1, "Modal dialog '输出为OFD' was not dismissed before next case!");
        QVERIFY2(dispPtr->mainClicks >= 2, qPrintable(QStringLiteral("Expected >=2 clicks on mainWindow, got %1").arg(dispPtr->mainClicks)));
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UI-OFD-2")].status), QStringLiteral("PASS"));
        QCOMPARE(wv::toString(byId[QStringLiteral("TC-UI-OFD-3")].status), QStringLiteral("PASS"));
        QFile evf(out.reportDir + QStringLiteral("/events.jsonl"));
        QVERIFY(evf.open(QIODevice::ReadOnly));
        const QString evTxt = QString::fromUtf8(evf.readAll());
        QVERIFY2(evTxt.contains(QStringLiteral("STATE_RESET_MODAL_DISMISSED")), "Missing STATE_RESET_MODAL_DISMISSED");
        QVERIFY2(!evTxt.contains(QStringLiteral("输出为OFD' (0x120036e); rebound")),
                 "Modal dialog '输出为OFD' MUST NOT hijack session.mainWindow via WINDOW_REBOUND!");
    }

    void test15_PopupMenuFilterAndNonInteractiveContainerFilter() {
        const QRect mainGeom(0, 0, 971, 607);

        // Full-window WPS/Qt override-redirect overlay container (>=70% of mainWindow) MUST be rejected
        wv::PopupWindowInfo fullOverlay;
        fullOverlay.windowId = 0x3001;
        fullOverlay.geometry = QRect(0, 0, 971, 607);
        fullOverlay.windowType = QStringLiteral("unknown");
        QVERIFY(!wv::ControlTreeSnapshot::isLikelyPopupMenuWindow(fullOverlay, mainGeom));

        // Tooltip & notification popups MUST be rejected
        wv::PopupWindowInfo tip;
        tip.windowId = 0x3002;
        tip.geometry = QRect(200, 120, 160, 40);
        tip.windowType = QStringLiteral("tooltip");
        QVERIFY(!wv::ControlTreeSnapshot::isLikelyPopupMenuWindow(tip, mainGeom));

        // Genuine Win32 #32768 dropdown menu MUST be accepted
        wv::PopupWindowInfo realMenu;
        realMenu.windowId = 0x3003;
        realMenu.geometry = QRect(40, 28, 220, 320);
        realMenu.windowType = QStringLiteral("popup_menu");
        QVERIFY(wv::ControlTreeSnapshot::isLikelyPopupMenuWindow(realMenu, mainGeom));

        // Pure layout containers & document canvas HWNDs MUST NOT be catalogable UI buttons
        auto mkCtrl = [](const QString &nm, const QString &cls, const QString &role) {
            wv::ControlNode c;
            c.name = nm;
            c.className = cls;
            c.role = role;
            c.rect = QRect(10, 10, 200, 40);
            c.visible = true;
            c.enabled = true;
            return c;
        };
        QVERIFY(!mkCtrl(QStringLiteral("DocView"), QStringLiteral("DocView"), QStringLiteral("control")).isCatalogableUiNode());
        QVERIFY(!mkCtrl(QStringLiteral("MsoDockTop"), QStringLiteral("MsoCommandBarDock"), QStringLiteral("control")).isCatalogableUiNode());
        QVERIFY(!mkCtrl(QStringLiteral("MsoDockBottom"), QStringLiteral("MsoCommandBarDock"), QStringLiteral("control")).isCatalogableUiNode());
        QVERIFY(!mkCtrl(QStringLiteral("文字文稿6 * - WPS 文字"), QStringLiteral("OpusApp"), QStringLiteral("control")).isCatalogableUiNode());
        QVERIFY(mkCtrl(QStringLiteral("表格"), QStringLiteral("NetUIButton"), QStringLiteral("push_button")).isCatalogableUiNode());
        QVERIFY(mkCtrl(QStringLiteral("插入"), QStringLiteral("NetUIRibbonTab"), QStringLiteral("tab_item")).isCatalogableUiNode());
    }

    void test16_RecordedGeometrySupportsInWindowRibbonAndKeepsPopupGuard() {
        class RibbonGeoMockDisplay : public wv::IDisplayDriver {
        public:
            QImage screen;
            QList<wv::PopupWindowInfo> popups;
            QString driverName() const override { return QStringLiteral("ribbon_geo_mock"); }
            QStringList capabilities() const override { return {}; }
            QString displayName() const override { return {}; }
            QString xauthFile() const override { return {}; }
            bool start(int, int, QString *) override { return true; }
            void stop() override {}
            bool isRunning() const override { return true; }
            QList<wv::WindowInfo> listWindows() override { return {}; }
            QImage captureWindow(quint64) override { return screen; }
            QImage captureScreen() override { return screen; }
            bool pingWindow(quint64, int, int *) override { return true; }
            bool closeWindow(quint64) override { return true; }
            bool activateWindow(quint64) override { return true; }
            bool sendKeySym(quint32) override { return true; }
            bool sendClick(int, int, int = 1) override { return true; }
            void releaseAllKeys() override {}
            bool supportsPopupObservation() const override { return true; }
            QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override { return popups; }
        };

        RibbonGeoMockDisplay disp;
        disp.screen = QImage(1000, 700, QImage::Format_RGB32);
        disp.screen.fill(qRgb(240, 240, 240));
        // Paint crisp high-contrast button glyphs at (220, 150) [in-window Ribbon] and (80, 310) [dropdown menu]
        for (int y = 140; y < 176; ++y) {
            for (int x = 200; x < 260; ++x) {
                disp.screen.setPixel(x, y, ((x + y) % 2 == 0) ? qRgb(20, 20, 20) : qRgb(245, 245, 245));
            }
        }
        for (int y = 295; y < 325; ++y) {
            for (int x = 50; x < 180; ++x) {
                disp.screen.setPixel(x, y, ((x + y) % 2 == 0) ? qRgb(20, 20, 20) : qRgb(245, 245, 245));
            }
        }

        wv::LocatorContext ctx;
        ctx.display = &disp;
        ctx.windowId = 0x100;
        ctx.windowGeometry = QRect(0, 0, 971, 607);

        // 1) In-window Ribbon child button ("插入 > 表格", push_button at y=158 <= 245) MUST succeed WITHOUT popup!
        wv::LocatorTarget ribbonBtn;
        ribbonBtn.targetName = QStringLiteral("表格");
        ribbonBtn.targetRole = QStringLiteral("push_button");
        ribbonBtn.targetPath = QStringLiteral("插入 > 表格");
        ribbonBtn.recordedRect = QRect(200, 140, 60, 36);
        const wv::LocatorMatch mRibbon = wv::LocatorChain::locateViaRecordedGeometry(ribbonBtn, ctx);
        QVERIFY2(mRibbon.ok, qPrintable(mRibbon.detail));
        QCOMPARE(mRibbon.clickPoint, ribbonBtn.recordedRect.center());

        // 2) Classic popup menu child ("文件 > 新建", menu_item) MUST STILL be rejected when no popup is open!
        wv::LocatorTarget menuItem;
        menuItem.targetName = QStringLiteral("新建");
        menuItem.targetRole = QStringLiteral("menu_item");
        menuItem.targetPath = QStringLiteral("文件 > 新建");
        menuItem.recordedRect = QRect(50, 295, 130, 30);
        const wv::LocatorMatch mNoPopup = wv::LocatorChain::locateViaRecordedGeometry(menuItem, ctx);
        QVERIFY(!mNoPopup.ok);

        // 3) Full-window overlay container MUST NOT spoof a popup menu for menuItem!
        wv::PopupWindowInfo fakeOverlay;
        fakeOverlay.windowId = 0x7001;
        fakeOverlay.geometry = QRect(0, 0, 971, 607);
        disp.popups = {fakeOverlay};
        const wv::LocatorMatch mFakePopup = wv::LocatorChain::locateViaRecordedGeometry(menuItem, ctx);
        QVERIFY(!mFakePopup.ok);

        // 4) Genuine bounded dropdown popup covering menuItem MUST succeed!
        wv::PopupWindowInfo realPopup;
        realPopup.windowId = 0x7002;
        realPopup.geometry = QRect(40, 28, 220, 340);
        realPopup.windowType = QStringLiteral("popup_menu");
        disp.popups = {realPopup};
        const wv::LocatorMatch mRealPopup = wv::LocatorChain::locateViaRecordedGeometry(menuItem, ctx);
        QVERIFY2(mRealPopup.ok, qPrintable(mRealPopup.detail));
    }

    void test17_PersistentRibbonTabAuthoringPrependsSiblingSwitch() {
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(QStringLiteral(WV_SOURCE_DIR "/profiles"));

        // Persistent Ribbon UI: 3 top tabs + >= 3 in-window Ribbon children
        QList<wv::DiscoveredUiElement> ribbonEls;
        auto mkTab = [](const QString &nm, int x) {
            wv::DiscoveredUiElement e;
            e.name = nm;
            e.role = QStringLiteral("tab_item");
            e.depth = 1;
            e.fullPath = QStringLiteral("顶部选项卡 > ") + nm;
            e.rect = QRect(x, 40, 56, 24);
            wv::UiNavStep ns;
            ns.name = nm;
            ns.role = e.role;
            ns.fullPath = e.fullPath;
            ns.lastRect = e.rect;
            e.navigationChain = {ns};
            return e;
        };
        auto mkBtn = [&](const QString &tab, const QString &nm, int x) {
            wv::DiscoveredUiElement e;
            e.name = nm;
            e.role = QStringLiteral("push_button");
            e.depth = 2;
            e.parentPath = tab;
            e.fullPath = tab + QStringLiteral(" > ") + nm;
            e.rect = QRect(x, 120, 56, 30);
            wv::UiNavStep p;
            p.name = tab;
            p.role = QStringLiteral("tab_item");
            p.fullPath = QStringLiteral("顶部选项卡 > ") + tab;
            p.lastRect = QRect(60, 40, 56, 24);
            wv::UiNavStep c;
            c.name = nm;
            c.role = e.role;
            c.fullPath = e.fullPath;
            c.lastRect = e.rect;
            e.navigationChain = {p, c};
            return e;
        };
        ribbonEls = {
            mkTab(QStringLiteral("开始"), 60),
            mkTab(QStringLiteral("插入"), 130),
            mkTab(QStringLiteral("视图"), 200),
            mkBtn(QStringLiteral("开始"), QStringLiteral("字体"), 60),
            mkBtn(QStringLiteral("插入"), QStringLiteral("表格"), 130),
            mkBtn(QStringLiteral("视图"), QStringLiteral("标尺"), 200),
        };

        const QList<wv::TestCaseSpec> ribbonCases = wv::DeepUiCrawler::authorCasesFromElements(
            ribbonEls, QStringLiteral("WINE"), reg, {}, 50, false, nullptr);
        QVERIFY(!ribbonCases.isEmpty());
        // The INV case for tab "开始" MUST click a sibling tab first ("插入") then "开始" so it always switches!
        const wv::TestCaseSpec &homeTabCase = ribbonCases.first();
        QVERIFY2(homeTabCase.steps.size() >= 3, "Expected sibling-switch click + target tab click + assert");
        QCOMPARE(homeTabCase.steps[0].action, QStringLiteral("click"));
        QCOMPARE(homeTabCase.steps[0].params.value(QLatin1String("target_name")).toString(), QStringLiteral("插入"));
        QCOMPARE(homeTabCase.steps[1].action, QStringLiteral("click"));
        QCOMPARE(homeTabCase.steps[1].params.value(QLatin1String("target_name")).toString(), QStringLiteral("开始"));

        // Classic dropdown menu UI (Photoshop: menu_item children only): top menu INV MUST remain 1-click!
        QList<wv::DiscoveredUiElement> classicEls = {
            mkTab(QStringLiteral("文件"), 40),
            mkTab(QStringLiteral("编辑"), 100),
            mkTab(QStringLiteral("图像"), 160),
        };
        for (int i = 0; i < 3; ++i) {
            wv::DiscoveredUiElement mi = mkBtn(QStringLiteral("编辑"), QStringLiteral("菜单项%1").arg(i), 100);
            mi.role = QStringLiteral("menu_item");
            mi.parentPath = QStringLiteral("编辑 > 弹出菜单");
            classicEls.append(mi);
        }
        const QList<wv::TestCaseSpec> classicCases = wv::DeepUiCrawler::authorCasesFromElements(
            classicEls, QStringLiteral("WINE"), reg, {}, 50, false, nullptr);
        QVERIFY(classicCases.size() >= 2);
        const wv::TestCaseSpec &editMenuCase = classicCases[1];
        QCOMPARE(editMenuCase.steps[0].action, QStringLiteral("click"));
        QCOMPARE(editMenuCase.steps[0].params.value(QLatin1String("target_name")).toString(), QStringLiteral("编辑"));
        QCOMPARE(editMenuCase.steps[1].action, QStringLiteral("assert_frame_not_blank"));
    }

    void test18_RibbonTabRowClusteringSkipsTitleBarAndAsciiIconNoise() {
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(QStringLiteral(WV_SOURCE_DIR "/profiles"));
        auto mkTab = [](const QString &nm, int x, int y) {
            wv::DiscoveredUiElement e;
            e.name = nm;
            e.role = QStringLiteral("tab_item");
            e.depth = 1;
            e.fullPath = QStringLiteral("顶部选项卡 > ") + nm;
            e.rect = QRect(x, y, 40, 16);
            wv::UiNavStep ns;
            ns.name = nm;
            ns.role = e.role;
            ns.fullPath = e.fullPath;
            ns.lastRect = e.rect;
            e.navigationChain = {ns};
            return e;
        };
        auto mkBtn = [](const QString &tab, const QString &nm, int x) {
            wv::DiscoveredUiElement e;
            e.name = nm;
            e.role = QStringLiteral("push_button");
            e.depth = 2;
            e.parentPath = tab;
            e.fullPath = tab + QStringLiteral(" > ") + nm;
            e.rect = QRect(x, 180, 48, 28);
            wv::UiNavStep p;
            p.name = tab;
            p.role = QStringLiteral("tab_item");
            p.fullPath = QStringLiteral("顶部选项卡 > ") + tab;
            p.lastRect = QRect(616, 130, 40, 16);
            wv::UiNavStep c;
            c.name = nm;
            c.role = e.role;
            c.fullPath = e.fullPath;
            c.lastRect = e.rect;
            e.navigationChain = {p, c};
            return e;
        };
        // Exact WPS layout: document tab "文字" at y=94, icon garble "DAP" at y=130, real tabs 开始/插入/视图 at y=130
        QList<wv::DiscoveredUiElement> els = {
            mkTab(QStringLiteral("文字"), 568, 94),
            mkTab(QStringLiteral("DAP"), 431, 130),
            mkTab(QStringLiteral("开始"), 616, 130),
            mkTab(QStringLiteral("插入"), 654, 130),
            mkTab(QStringLiteral("视图"), 806, 130),
            mkBtn(QStringLiteral("开始"), QStringLiteral("字体"), 616),
            mkBtn(QStringLiteral("插入"), QStringLiteral("表格"), 654),
            mkBtn(QStringLiteral("视图"), QStringLiteral("标尺"), 806),
        };
        const QList<wv::TestCaseSpec> cases = wv::DeepUiCrawler::authorCasesFromElements(
            els, QStringLiteral("WINE"), reg, {}, 50, false, nullptr);
        // Find INV case for "开始": its sibling pre-click MUST be "插入" (same y=130 row, clean CJK), NOT "文字"(y=94) or "DAP"!
        bool checkedHome = false;
        for (const auto &tc : cases) {
            if (tc.name.contains(QStringLiteral("顶部选项卡 > 开始 (tab_item)"))) {
                QVERIFY(tc.steps.size() >= 3);
                QCOMPARE(tc.steps[0].params.value(QLatin1String("target_name")).toString(), QStringLiteral("插入"));
                QCOMPARE(tc.steps[1].params.value(QLatin1String("target_name")).toString(), QStringLiteral("开始"));
                checkedHome = true;
                break;
            }
        }
        QVERIFY2(checkedHome, "Missing INV case for '开始'");
    }

    void test19_EnglishFileDialogsAndSmallStartupHelperWindowGrace() {
        // 1) English file chooser / load / open modal dialogs MUST be recognized as modal dialogs (LazPaint/Qt/Win32)
        wv::WindowInfo lazMain;
        lazMain.windowId = 0xe00002;
        lazMain.title = QStringLiteral("640x480 - LazPaint 7.3 (64-bit)");
        lazMain.geometry = QRect(0, 0, 1278, 771);

        wv::WindowInfo loadDlg;
        loadDlg.windowId = 0xe0003d;
        loadDlg.title = QStringLiteral("Load selection");
        loadDlg.geometry = QRect(120, 80, 960, 600);
        QVERIFY(wv::GuiLifecycle::isLikelyModalOrUtilityDialog(loadDlg, lazMain));

        wv::WindowInfo openTex;
        openTex.windowId = 0xe0003a;
        openTex.title = QStringLiteral("Open texture");
        openTex.geometry = QRect(120, 80, 960, 600);
        QVERIFY(wv::GuiLifecycle::isLikelyModalOrUtilityDialog(openTex, lazMain));

        // 2) Tiny startup helper window (e.g. Notepad++ 139x63 "Configurator") appearing for 400 ms before
        //    the real 1024x700 main window MUST NOT hijack BASE-02 wait_business_ready!
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString scriptPath = td.filePath(QStringLiteral("mock_npp.sh"));
        {
            QFile sf(scriptPath);
            QVERIFY(sf.open(QIODevice::WriteOnly));
            sf.write("#!/bin/sh\nsleep 30\n");
        }
        QVERIFY(QFile::setPermissions(scriptPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));

        class TinyHelperThenMainDisplay : public wv::IDisplayDriver {
        public:
            bool running = false;
            QElapsedTimer t;
            QString driverName() const override { return QStringLiteral("tiny_helper_mock"); }
            QStringList capabilities() const override {
                return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                        QStringLiteral("window_control"), QStringLiteral("pointer"), QStringLiteral("keyboard")};
            }
            QString displayName() const override { return QStringLiteral(":94"); }
            QString xauthFile() const override { return {}; }
            bool start(int, int, QString *) override { running = true; t.start(); return true; }
            void stop() override { running = false; }
            bool isRunning() const override { return running; }
            QList<wv::WindowInfo> listWindows() override {
                QList<wv::WindowInfo> out;
                wv::WindowInfo helper;
                helper.windowId = 0x4001;
                helper.pid = 3001;
                helper.title = QStringLiteral("Configurator");
                helper.wmClass = QStringLiteral("notepad++.exe");
                helper.geometry = QRect(10, 10, 139, 63);
                out.append(helper);
                if (t.elapsed() >= 450) {
                    wv::WindowInfo mainW;
                    mainW.windowId = 0x4002;
                    mainW.pid = 3001;
                    mainW.title = QStringLiteral("new 1 - Notepad++");
                    mainW.wmClass = QStringLiteral("notepad++.exe");
                    mainW.geometry = QRect(60, 40, 1024, 700);
                    mainW.supportsDelete = true;
                    out.append(mainW);
                }
                return out;
            }
            quint64 activeWindow() override { return (t.elapsed() >= 450) ? 0x4002 : 0x4001; }
            bool activateWindow(quint64) override { return true; }
            bool closeWindow(quint64) override { running = false; return true; }
            bool pingWindow(quint64, int, int *ms) override { if (ms) *ms = 1; return true; }
            QImage captureWindow(quint64 wid) override {
                const QSize sz = (wid == 0x4002) ? QSize(1024, 700) : QSize(139, 63);
                QImage img(sz, QImage::Format_RGB32);
                img.fill(qRgb(245, 245, 245));
                for (int y = 0; y < sz.height() / 2; ++y) {
                    for (int x = 0; x < sz.width() / 2; ++x) {
                        img.setPixel(x, y, qRgb(30 + (x % 180), 80 + (y % 120), 190));
                    }
                }
                return img;
            }
            QImage captureScreen() override { return captureWindow(activeWindow()); }
            bool sendClick(int, int, int = 1) override { return true; }
            bool sendKeySym(quint32) override { return true; }
            void releaseAllKeys() override {}
        };

        wv::TestRunner runner([](const QString &) -> wv::IDisplayDriver * {
            return new TinyHelperThenMainDisplay();
        });
        wv::RunOptions opts;
        opts.inputPath = scriptPath;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep"));
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.intensity = wv::Intensity::Low;
        opts.stableWindowMsOverride = 100;
        opts.readyTimeoutMsOverride = 5000;
        opts.steadySampleMsOverride = 100;
        opts.gracefulExitTimeoutMsOverride = 1000;
        opts.disableProcessTelemetry = true;

        const wv::RunOutcome out = runner.run(opts);
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QVERIFY2(byId.contains(QStringLiteral("BASE-02")), "BASE-02 missing");
        QCOMPARE(wv::toString(byId[QStringLiteral("BASE-02")].status), QStringLiteral("PASS"));
        QVERIFY2(byId[QStringLiteral("BASE-02")].detail.contains(QStringLiteral("Notepad++")),
                 qPrintable(byId[QStringLiteral("BASE-02")].detail));
    }

    void test20_TopMenuBarSiblingPromotionAndContainerFilter() {
        // 1) Win32 SysTabControl32 ("Tab") and app frame containers must NOT pollute cataloged interactive controls
        wv::ControlNode sysTab;
        sysTab.name = QStringLiteral("Tab");
        sysTab.className = QStringLiteral("SysTabControl32");
        sysTab.role = QStringLiteral("tab_bar");
        sysTab.visible = true;
        sysTab.enabled = true;
        sysTab.rect = QRect(0, 60, 1280, 24);
        QVERIFY(!sysTab.isCatalogableUiNode());

        wv::ControlNode nppFrame;
        nppFrame.name = QStringLiteral("new 1 - Notepad++");
        nppFrame.className = QStringLiteral("Notepad++");
        nppFrame.role = QStringLiteral("control");
        nppFrame.visible = true;
        nppFrame.enabled = true;
        nppFrame.rect = QRect(0, 0, 1280, 800);
        QVERIFY(!nppFrame.isCatalogableUiNode());

        // Real named Ribbon tab on NetUIHWND MUST remain catalogable!
        wv::ControlNode realTab;
        realTab.name = QStringLiteral("开始");
        realTab.className = QStringLiteral("NetUIHWND");
        realTab.role = QStringLiteral("tab_item");
        realTab.visible = true;
        realTab.enabled = true;
        realTab.rect = QRect(80, 32, 48, 22);
        QVERIFY(realTab.isCatalogableUiNode());

        // 2) Top horizontal menu bar at y=4 (e.g. VLC Qt5 light strip): once >=2 items are tab_item
        //    ("工具"/"视图"/"帮助"), ALL sibling top-row menu labels ("媒体"/"播放"/"音频"/"视频"/"字幕")
        //    must also be promoted to expandable tab_item so the crawler expands every menu!
        QByteArray tsv =
            "level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n"
            "5\t1\t1\t1\t1\t1\t20\t8\t64\t28\t92\t媒体\n"
            "5\t1\t1\t1\t1\t2\t110\t8\t64\t28\t91\t播放\n"
            "5\t1\t1\t1\t1\t3\t200\t8\t64\t28\t90\t音频\n"
            "5\t1\t1\t1\t1\t4\t290\t8\t64\t28\t89\t视频\n"
            "5\t1\t1\t1\t1\t5\t380\t8\t64\t28\t91\t字幕\n"
            "5\t1\t1\t1\t1\t6\t470\t8\t64\t28\t93\t工具\n"
            "5\t1\t1\t1\t1\t7\t560\t8\t64\t28\t92\t视图\n"
            "5\t1\t1\t1\t1\t8\t650\t8\t64\t28\t94\t帮助\n";
        const QList<wv::ControlNode> parsed = wv::ControlTreeSnapshot::parseTesseractTsv(
            tsv, QPoint(0, 0), QSize(1280, 800), QStringLiteral("0x100"), 2.0, 0);
        QHash<QString, wv::ControlNode> byName;
        for (const auto &n : parsed) byName.insert(n.name, n);
        for (const QString &lbl : {QStringLiteral("媒体"), QStringLiteral("播放"), QStringLiteral("音频"),
                                   QStringLiteral("视频"), QStringLiteral("字幕"), QStringLiteral("工具"),
                                   QStringLiteral("视图"), QStringLiteral("帮助")}) {
            QVERIFY2(byName.contains(lbl), qPrintable(QStringLiteral("Missing menu: ") + lbl));
            QCOMPARE(byName[lbl].role, QStringLiteral("tab_item"));
            QVERIFY2(byName[lbl].expandable, qPrintable(QStringLiteral("Not expandable: ") + lbl));
        }

        // 3) Scintilla editor canvas filtered; Qt5 bounded override-redirect popup (wt="normal", small area)
        //    accepted while full-window normal overlay (>=70%) remains rejected!
        wv::ControlNode scintilla;
        scintilla.name = QStringLiteral("Notepad++");
        scintilla.className = QStringLiteral("Scintilla");
        scintilla.role = QStringLiteral("control");
        scintilla.visible = true;
        scintilla.enabled = true;
        scintilla.rect = QRect(6, 101, 1012, 567);
        QVERIFY(!scintilla.isCatalogableUiNode());

        const QRect mainGeom(0, 0, 1280, 800);
        wv::PopupWindowInfo qtMenu;
        qtMenu.windowId = 0x5001;
        qtMenu.geometry = QRect(60, 24, 210, 280);
        qtMenu.windowType = QStringLiteral("normal");
        QVERIFY(wv::ControlTreeSnapshot::isLikelyPopupMenuWindow(qtMenu, mainGeom));

        wv::PopupWindowInfo fullNormOverlay;
        fullNormOverlay.windowId = 0x5002;
        fullNormOverlay.geometry = QRect(0, 0, 1280, 780);
        fullNormOverlay.windowType = QStringLiteral("normal");
        QVERIFY(!wv::ControlTreeSnapshot::isLikelyPopupMenuWindow(fullNormOverlay, mainGeom));

        // 4) Isolated shortcut-column key names ("Enter", "DEL", "Fl12") filtered as OCR noise,
        //    while genuine Ribbon tab name "Home" is preserved!
        QVERIFY(wv::LocatorChain::isLikelyOcrNoiseLabel(QStringLiteral("Enter")));
        QVERIFY(wv::LocatorChain::isLikelyOcrNoiseLabel(QStringLiteral("DEL")));
        QVERIFY(wv::LocatorChain::isLikelyOcrNoiseLabel(QStringLiteral("Fl12")));
        QVERIFY(wv::LocatorChain::isLikelyOcrNoiseLabel(QStringLiteral("Shift L")));
        QVERIFY(!wv::LocatorChain::isLikelyOcrNoiseLabel(QStringLiteral("Home")));
    }

    void test21_PopupLowContrastGeometryAndDualSideR9AnchorGuard() {
        class GeoContrastDisplay : public wv::IDisplayDriver {
        public:
            QImage screen;
            QList<wv::PopupWindowInfo> popups;
            QString driverName() const override { return QStringLiteral("geo_contrast_mock"); }
            QStringList capabilities() const override { return {}; }
            QString displayName() const override { return {}; }
            QString xauthFile() const override { return {}; }
            bool start(int, int, QString *) override { return true; }
            void stop() override {}
            bool isRunning() const override { return true; }
            QList<wv::WindowInfo> listWindows() override { return {}; }
            QImage captureWindow(quint64) override { return screen; }
            QImage captureScreen() override { return screen; }
            bool pingWindow(quint64, int, int *) override { return true; }
            bool closeWindow(quint64) override { return true; }
            bool activateWindow(quint64) override { return true; }
            bool sendKeySym(quint32) override { return true; }
            bool sendClick(int, int, int = 1) override { return true; }
            void releaseAllKeys() override {}
            bool supportsPopupObservation() const override { return true; }
            QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override { return popups; }
        };

        GeoContrastDisplay disp;
        disp.screen = QImage(800, 600, QImage::Format_RGB32);
        disp.screen.fill(qRgb(240, 240, 240));
        // Paint low-contrast disabled gray menu text (~lumaStdDev 6.5) inside (60, 70, 90, 20)
        for (int y = 72; y < 88; ++y) {
            for (int x = 64; x < 140; ++x) {
                const int v = ((x + y) % 2 == 0) ? 226 : 240;
                disp.screen.setPixel(x, y, qRgb(v, v, v));
            }
        }
        // Leave (60, 120, 90, 20) pure flat background (lumaStdDev = 0.0)
        wv::PopupWindowInfo pop;
        pop.windowId = 0x7001;
        pop.geometry = QRect(40, 50, 200, 200);
        pop.windowType = QStringLiteral("popup_menu");
        disp.popups = {pop};

        wv::LocatorContext ctx;
        ctx.display = &disp;
        ctx.windowId = 0x100;
        ctx.windowGeometry = QRect(0, 0, 800, 600);
        ctx.capabilities.offlineOcrAvailable = true;

        // 1) Inside verified open popup: faint disabled gray menu text (lumaStdDev ~7) passes,
        //    while solid blank background (lumaStdDev 0) is STILL rejected!
        wv::LocatorTarget tGray;
        tGray.targetName = QStringLiteral("Redo");
        tGray.targetRole = QStringLiteral("menu_item");
        tGray.targetPath = QStringLiteral("Edit > Redo");
        tGray.recordedRect = QRect(60, 70, 90, 20);
        const wv::LocatorMatch mGray = wv::LocatorChain::locateViaRecordedGeometry(tGray, ctx);
        QVERIFY2(mGray.ok, qPrintable(mGray.detail));

        wv::LocatorTarget tBlank = tGray;
        tBlank.recordedRect = QRect(60, 120, 90, 20);
        const wv::LocatorMatch mBlank = wv::LocatorChain::locateViaRecordedGeometry(tBlank, ctx);
        QVERIFY(!mBlank.ok);
        QCOMPARE(mBlank.reasonCode, QStringLiteral("CLICK_TARGET_NOT_FOUND"));

        // Outside popup (top bar item without popup coverage), low contrast < 10.0 is STILL rejected!
        wv::LocatorTarget tTopLow;
        tTopLow.targetName = QStringLiteral("Edit");
        tTopLow.targetRole = QStringLiteral("tab_item");
        tTopLow.recordedRect = QRect(60, 70, 90, 20);
        const wv::LocatorMatch mTopLow = wv::LocatorChain::locateViaRecordedGeometry(tTopLow, ctx);
        QVERIFY(!mTopLow.ok);

        // 2) Dual-side R9 guard on locateViaRecordedAnchor: even if wanted target looks harmless,
        //    if live OCR at recordedRect reads a session-losing label ("退出"), it MUST block with R9!
        ctx.ocrOverride = [](const QImage &, const QPoint &) -> QList<wv::ControlNode> {
            wv::ControlNode n;
            n.name = QStringLiteral("退出");
            return {n};
        };
        wv::LocatorTarget tDrift;
        tDrift.targetName = QStringLiteral("退出(X)");
        tDrift.recordedRect = QRect(60, 70, 90, 20);
        const wv::LocatorMatch mDrift = wv::LocatorChain::locateViaRecordedAnchor(tDrift, ctx);
        QVERIFY(!mDrift.ok && mDrift.destructive);
        QCOMPARE(mDrift.reasonCode, QStringLiteral("CLICK_TARGET_DESTRUCTIVE"));
    }

    void test22_UniversalFrameworkMechanisms() {
        // 1) Dual-arch Win32 probe resolution finds both x64 and x86 probes cleanly
        const QString p64 = wv::Win32ControlProbe::resolveProbeExeForArch(true);
        const QString p86 = wv::Win32ControlProbe::resolveProbeExeForArch(false);
        QVERIFY2(!p64.isEmpty() && QFileInfo(p64).isFile(), "x64 probe missing");
        QVERIFY2(!p86.isEmpty() && QFileInfo(p86).isFile(), "x86 probe missing");
        QVERIFY2(p64.contains(QLatin1String("x64")), qPrintable(p64));
        QVERIFY2(p86.contains(QLatin1String("x86")), qPrintable(p86));

        // 2) Universal topology-based foreign window detector catches ANY non-.exe Linux app
        //    (e.g. arbitrary "custom-pdf-reader") without needing its name in a browser list!
        wv::WindowInfo wineMain;
        wineMain.windowId = 0x100;
        wineMain.pid = 5000;
        wineMain.wmClass = QStringLiteral("someapp.exe");
        wineMain.title = QStringLiteral("SomeApp");

        wv::WindowInfo foreignViewer;
        foreignViewer.windowId = 0x200;
        foreignViewer.pid = 6100;
        foreignViewer.wmClass = QStringLiteral("my-unlisted-help-viewer");
        foreignViewer.title = QStringLiteral("Documentation");
        QVERIFY(wv::GuiLifecycle::isForeignExternalWindow(foreignViewer, wineMain, {5000}, false));
        // Must NEVER close when testing a browser app itself or same-app child PID
        QVERIFY(!wv::GuiLifecycle::isForeignExternalWindow(foreignViewer, wineMain, {5000}, true));
        QVERIFY(!wv::GuiLifecycle::isForeignExternalWindow(foreignViewer, wineMain, {5000, 6100}, false));

        // 3) Window Chrome Invariant detects fullscreen takeover & top-bar disappearance with zero keywords!
        QImage baseTop(800, 64, QImage::Format_RGB32);
        baseTop.fill(qRgb(245, 245, 245));
        for (int y = 26; y < 44; ++y) {
            for (int x = 10; x < 400; ++x) {
                baseTop.setPixel(x, y, ((x + y) % 3 == 0) ? qRgb(20, 20, 20) : qRgb(245, 245, 245));
            }
        }
        QImage blankTop(800, 64, QImage::Format_RGB32);
        blankTop.fill(qRgb(255, 255, 255));
        QString reason;
        QVERIFY(wv::GuiLifecycle::isChromeInvariantViolated(
            QRect(60, 40, 1024, 700), QRect(0, 0, 1280, 800), QSize(1280, 800), baseTop, blankTop, &reason));
        QVERIFY2(reason.contains(QLatin1String("fullscreen")), qPrintable(reason));
        QVERIFY(wv::GuiLifecycle::isChromeInvariantViolated(
            QRect(0, 0, 1280, 800), QRect(0, 0, 1280, 800), QSize(1280, 800), baseTop, blankTop, &reason));
        QVERIFY2(reason.contains(QLatin1String("vanished")), qPrintable(reason));
        QVERIFY(!wv::GuiLifecycle::isChromeInvariantViolated(
            QRect(60, 40, 1024, 700), QRect(60, 40, 1024, 700), QSize(1280, 800), baseTop, baseTop, &reason));

        // 4) Runtime non-resizable window suppresses Pass-5 RSZ variants cleanly
        wv::ActionRegistry reg;
        QString regErr;
        QVERIFY2(reg.loadFromFile(QStringLiteral(WV_SOURCE_DIR "/profiles/action_registry.json"), &regErr),
                 qPrintable(regErr));
        wv::DiscoveredUiElement el;
        el.signature = QStringLiteral("w||menu_item|open");
        el.name = QStringLiteral("Open");
        el.role = QStringLiteral("menu_item");
        el.fullPath = QStringLiteral("File > Open");
        el.rect = QRect(40, 60, 100, 20);
        el.depth = 2;
        const QList<wv::TestCaseSpec> withRsz = wv::DeepUiCrawler::authorCasesFromElements(
            {el}, QStringLiteral("WINE"), reg, {}, 50, true, nullptr, true);
        const QList<wv::TestCaseSpec> noRsz = wv::DeepUiCrawler::authorCasesFromElements(
            {el}, QStringLiteral("WINE"), reg, {}, 50, true, nullptr, false);
        bool sawRszWith = false, sawRszWithout = false;
        for (const auto &c : withRsz) if (c.caseId.startsWith(QLatin1String("TC-UI-RSZ-"))) sawRszWith = true;
        for (const auto &c : noRsz) if (c.caseId.startsWith(QLatin1String("TC-UI-RSZ-"))) sawRszWithout = true;
        QVERIFY(sawRszWith);
        QVERIFY(!sawRszWithout);

        // 5) Adaptive row-energy top menu band detector finds menu bottom without hardcoded 58px
        const int bandBottom = wv::ControlTreeSnapshot::detectTopMenuBandBottom(baseTop);
        QVERIFY2(bandBottom >= 42 && bandBottom <= 60, qPrintable(QString::number(bandBottom)));
    }
};

QTEST_MAIN(TestDarkOcrVisionAndPruning)
#include "test_dark_ocr_vision_and_pruning.moc"
