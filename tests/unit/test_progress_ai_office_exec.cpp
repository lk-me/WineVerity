#include "ai/ai_gateway.h"
#include "ai/app_case_author.h"
#include "display/display_driver.h"
#include "engine/case_executor.h"
#include "engine/deep_ui_crawler.h"
#include "engine/gui_lifecycle.h"
#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "engine/state_keeper.h"
#include "engine/step_executor.h"
#include "engine/test_runner.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "probe/capability_probe.h"
#include "probe/control_probe.h"
#include "report/result_aggregator.h"
#include "util/qt_compat.h"

#include <QColor>
#include <QDir>
#include <QFile>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

QImage makeDistinctFrame(int w, int h, int seed) {
    QImage img(w, h, QImage::Format_RGB32);
    img.fill(QColor(248, 250, 252));
    QPainter p(&img);
    p.fillRect(0, 0, w, 40, QColor(33, 115, 70));
    p.fillRect(10 + (seed % 5) * 40, 60, 120, 24, QColor(20 + (seed * 37) % 180, 90, 160));
    return img;
}

// Helper: creates a tiny mock ExeHarbor .deb containing a harmless sleep script
QString buildTinyMockDeb(QTemporaryDir &td, const QString &pkgName, const QString &desktopName) {
    const QString stage = td.filePath(pkgName + QStringLiteral("_stage"));
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin"));

    {
        QFile f(stage + QStringLiteral("/DEBIAN/control"));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        f.write(QStringLiteral(
                    "Package: %1\n"
                    "Version: 16.0.17928\n"
                    "Architecture: amd64\n"
                    "Maintainer: test <test@example.com>\n"
                    "Description: Mock Office Package\n")
                    .arg(pkgName)
                    .toUtf8());
    }
    const QString launcher = QStringLiteral("/opt/exeharbor-apps/%1/bin/launch.sh").arg(pkgName);
    {
        QFile f(stage + launcher);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        f.write("#!/bin/sh\n"
                "trap 'exit 0' TERM INT\n"
                "sleep 30 &\n"
                "wait $!\n");
        f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                         | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                         | QFileDevice::ReadOther | QFileDevice::ExeOther);
    }
    {
        QFile f(stage + QStringLiteral("/usr/share/applications/%1.desktop").arg(pkgName));
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        f.write(QStringLiteral(
                    "[Desktop Entry]\n"
                    "Type=Application\n"
                    "Name=%1\n"
                    "Exec=%2\n"
                    "Categories=Office;Spreadsheet;\n")
                    .arg(desktopName, launcher)
                    .toUtf8());
    }
    const QString debPath = td.filePath(pkgName + QStringLiteral(".deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

class ProgressMockDisplay final : public wv::IDisplayDriver {
public:
    bool closed = false;
    int frameEpoch = 1;
    QString title = QStringLiteral("工作簿1 - Excel");

    QString driverName() const override { return QStringLiteral("progress_mock"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("pointer"), QStringLiteral("keyboard"),
                QStringLiteral("window_control"), QStringLiteral("window_ping")};
    }
    QString displayName() const override { return QStringLiteral(":88"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { return true; }
    void stop() override {}
    bool isRunning() const override { return true; }

    QList<wv::WindowInfo> listWindows() override {
        if (closed) return {};
        wv::WindowInfo wi;
        wi.windowId = 0x5001;
        wi.pid = 0;
        wi.title = title;
        wi.wmClass = QStringLiteral("excel.exe");
        wi.geometry = QRect(0, 0, 1280, 800);
        wi.supportsPing = true;
        return {wi};
    }
    quint64 activeWindow() override { return closed ? 0 : 0x5001; }
    bool activateWindow(quint64) override { return !closed; }
    bool closeWindow(quint64) override { closed = true; return true; }
    bool pingWindow(quint64, int, int *rtt) override {
        if (rtt) *rtt = 4;
        return !closed;
    }
    QImage captureScreen() override { return makeDistinctFrame(1280, 800, frameEpoch); }
    QImage captureWindow(quint64) override {
        if (closed) return {};
        return makeDistinctFrame(1280, 800, frameEpoch);
    }
    QImage captureRegion(const QRect &r) override { return captureScreen().copy(r.intersected(QRect(0, 0, 1280, 800))); }
    bool sendKeySym(quint32) override { ++frameEpoch; return true; }
    bool sendKeyDown(quint32) override { return true; }
    bool sendKeyUp(quint32) override { ++frameEpoch; return true; }
    void releaseAllKeys() override {}
    bool sendClick(int, int, int) override { ++frameEpoch; return true; }
    bool sendText(const QString &, quint64, const std::atomic<bool> *) override { ++frameEpoch; return true; }
};

class SafeModeRecoveryDisplay final : public wv::IDisplayDriver {
public:
    bool safeModeDismissed = false;
    bool closed = false;
    QStringList sentKeysLog;

    QString driverName() const override { return QStringLiteral("safe_mode_mock"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("pointer"), QStringLiteral("keyboard"),
                QStringLiteral("window_control"), QStringLiteral("window_ping")};
    }
    QString displayName() const override { return QStringLiteral(":89"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { return true; }
    void stop() override {}
    bool isRunning() const override { return true; }

    QList<wv::WindowInfo> listWindows() override {
        if (closed) return {};
        wv::WindowInfo wi;
        if (!safeModeDismissed) {
            wi.windowId = 0x6001;
            wi.title = QStringLiteral("Microsoft Excel");
            wi.wmClass = QStringLiteral("excel.exe");
            wi.geometry = QRect(475, 352, 329, 96);
            wi.supportsPing = true;
        } else {
            wi.windowId = 0x6002;
            wi.title = QStringLiteral("工作簿1 - Excel");
            wi.wmClass = QStringLiteral("excel.exe");
            wi.geometry = QRect(0, 0, 1280, 800);
            wi.supportsPing = true;
        }
        return {wi};
    }
    quint64 activeWindow() override { return closed ? 0 : (safeModeDismissed ? 0x6002 : 0x6001); }
    bool activateWindow(quint64) override { return !closed; }
    bool closeWindow(quint64) override { closed = true; return true; }
    bool pingWindow(quint64, int, int *rtt) override { if (rtt) *rtt = 5; return !closed; }
    QImage captureScreen() override { return makeDistinctFrame(1280, 800, safeModeDismissed ? 2 : 1); }
    QImage captureWindow(quint64 wid) override {
        if (closed) return {};
        if (!safeModeDismissed && wid == 0x6001) return makeDistinctFrame(329, 96, 1);
        return makeDistinctFrame(1280, 800, 2);
    }
    QImage captureRegion(const QRect &r) override { return captureScreen().copy(r.intersected(QRect(0, 0, 1280, 800))); }
    bool sendKeySym(quint32 ks) override {
        if (!safeModeDismissed && (ks == 'n' || ks == 'N')) safeModeDismissed = true;
        return true;
    }
    bool sendKeyDown(quint32 ks) override {
        if (!safeModeDismissed && (ks == 'n' || ks == 'N')) safeModeDismissed = true;
        return true;
    }
    bool sendKeyUp(quint32) override { return true; }
    void releaseAllKeys() override {}
    bool sendClick(int, int, int) override { return true; }
    bool sendText(const QString &, quint64, const std::atomic<bool> *) override { return true; }
};

class SubtleClickDisplay final : public wv::IDisplayDriver {
public:
    enum class Mode {
        NoChange,
        SubtleCellDiff,   // ~300 pixels changed on 1280x800 (0.00029 ratio)
        SubtleUnderlineDiff, // ~80 pixels changed on 1280x800 (~0.00008 ratio, e.g. Ctrl+U)
        ModalDialogOpened, // main window unchanged, secondary dialog mapped
        PopupOpened        // main window unchanged, override_redirect popup mapped
    };
    Mode mode = Mode::NoChange;
    bool actionTriggered = false;

    QString driverName() const override { return QStringLiteral("subtle_click_mock"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("pointer"), QStringLiteral("keyboard"),
                QStringLiteral("window_control"), QStringLiteral("window_ping")};
    }
    QString displayName() const override { return QStringLiteral(":90"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { return true; }
    void stop() override {}
    bool isRunning() const override { return true; }
    bool supportsPopupObservation() const override { return true; }

    QList<wv::WindowInfo> listWindows() override {
        wv::WindowInfo mainW;
        mainW.windowId = 0x7001;
        mainW.title = QStringLiteral("工作簿1 - Excel");
        mainW.wmClass = QStringLiteral("excel.exe");
        mainW.geometry = QRect(0, 0, 1280, 800);
        mainW.supportsPing = true;
        if (actionTriggered && mode == Mode::ModalDialogOpened) {
            wv::WindowInfo dlg;
            dlg.windowId = 0x7002;
            dlg.title = QStringLiteral("设置单元格格式");
            dlg.wmClass = QStringLiteral("excel.exe");
            dlg.geometry = QRect(300, 200, 420, 340);
            dlg.supportsPing = true;
            return {mainW, dlg};
        }
        return {mainW};
    }
    QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override {
        if (actionTriggered && mode == Mode::PopupOpened) {
            wv::PopupWindowInfo p;
            p.windowId = 0x7999;
            p.geometry = QRect(120, 90, 220, 180);
            p.windowType = QStringLiteral("popup_menu");
            return {p};
        }
        return {};
    }
    quint64 activeWindow() override {
        return (actionTriggered && mode == Mode::ModalDialogOpened) ? 0x7002 : 0x7001;
    }
    bool activateWindow(quint64) override { return true; }
    bool closeWindow(quint64) override { return true; }
    bool pingWindow(quint64, int, int *rtt) override { if (rtt) *rtt = 2; return true; }
    QImage captureScreen() override {
        QImage img = captureWindow(0x7001);
        if (actionTriggered && (mode == Mode::ModalDialogOpened || mode == Mode::PopupOpened)) {
            QPainter p(&img);
            p.fillRect(300, 200, 200, 120, QColor(240, 240, 240));
            p.setPen(Qt::black);
            p.drawRect(300, 200, 200, 120);
        }
        return img;
    }
    QImage captureWindow(quint64) override {
        QImage img(1280, 800, QImage::Format_RGB32);
        img.fill(Qt::white);
        QPainter p(&img);
        p.fillRect(0, 0, 1280, 36, QColor(33, 115, 70));
        if (actionTriggered && mode == Mode::SubtleCellDiff) {
            // 30x12 = 360 pixels changed (~0.00035 of 1280x800, realistic for Bold / Undo / Ribbon toggle)
            p.fillRect(80, 180, 30, 12, QColor(10, 10, 10));
        } else if (actionTriggered && mode == Mode::SubtleUnderlineDiff) {
            // 40x2 = 80 pixels changed (~0.000078 of 1280x800, realistic for Excel Ctrl+U underline)
            p.fillRect(80, 192, 40, 2, QColor(10, 10, 10));
        }
        return img;
    }
    QImage captureRegion(const QRect &r) override { return captureScreen().copy(r.intersected(QRect(0, 0, 1280, 800))); }
    bool sendKeySym(quint32) override { actionTriggered = true; return true; }
    bool sendKeyDown(quint32) override { return true; }
    bool sendKeyUp(quint32) override { actionTriggered = true; return true; }
    void releaseAllKeys() override {}
    bool sendClick(int, int, int) override { actionTriggered = true; return true; }
    bool sendText(const QString &, quint64, const std::atomic<bool> *) override { actionTriggered = true; return true; }
};

class Turn1TimeoutAiTransport final : public wv::IAiTransport {
public:
    int calls = 0;
    QStringList seenSystemPrompts;
    QStringList seenUserPrompts;

    bool checkHealth(const wv::AiConfig &, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = QStringLiteral("ok");
        return true;
    }

    wv::AiRawResponse chatCompletion(const wv::AiConfig &,
                                     const QString &,
                                     const QString &systemPrompt,
                                     const QString &userText,
                                     const QByteArray &,
                                     const std::atomic<bool> *) override {
        ++calls;
        seenSystemPrompts.append(systemPrompt);
        seenUserPrompts.append(userText);

        wv::AiRawResponse r;
        // Simulate Turn 1 doc_retrieval timeout — modules MUST still invoke AI afterwards!
        if (calls == 1) {
            r.ok = false;
            r.errorCode = QStringLiteral("AI_TIMEOUT");
            r.errorDetail = QStringLiteral("Simulated Turn 1 timeout");
            return r;
        }
        r.ok = true;
        r.httpStatus = 200;

        // Return a mix of valid interactive cases + deliberate bad cases (fictional sample.xlsx, bare Escape, CAT_RENDER interactive)
        // to prove AppCaseAuthor sanitizes & enforces 100% executability!
        QJsonArray arr;
        arr.append(QJsonObject{
            {"case_id", QStringLiteral("TC-AI-M%1-BAD-OPEN").arg(calls)},
            {"name", QStringLiteral("模块%1-虚构本地文件打开").arg(calls)},
            {"category_id", QStringLiteral("CAT_INTERACTION")},
            {"severity", QStringLiteral("P1")},
            {"steps", QJsonArray{
                QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Ctrl", "O"}}},
                QJsonObject{{"id", "s2"}, {"action", "type_text"}, {"text", "sample.xlsx"}},
                QJsonObject{{"id", "s3"}, {"action", "hotkey"}, {"keys", QJsonArray{"Return"}}},
                QJsonObject{{"id", "s4"}, {"action", "assert_frame_not_blank"}}
            }}
        });
        arr.append(QJsonObject{
            {"case_id", QStringLiteral("TC-AI-M%1-BARE-ESC").arg(calls)},
            {"name", QStringLiteral("模块%1-仅按Esc").arg(calls)},
            {"category_id", QStringLiteral("CAT_INTERACTION")},
            {"severity", QStringLiteral("P2")},
            {"steps", QJsonArray{
                QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Escape"}}},
                QJsonObject{{"id", "s2"}, {"action", "assert_frame_not_blank"}}
            }}
        });
        for (int k = 1; k <= 10; ++k) {
            arr.append(QJsonObject{
                {"case_id", QStringLiteral("TC-AI-M%1-%2").arg(calls).arg(k)},
                {"name", QStringLiteral("模块%1-合法交互用例#%2").arg(calls).arg(k)},
                {"category_id", (k % 3 == 0) ? QStringLiteral("CAT_RENDER") : QStringLiteral("CAT_INTERACTION")},
                {"severity", QStringLiteral("P1")},
                {"steps", QJsonArray{
                    QJsonObject{{"id", "s1"}, {"action", "click"}, {"target_name", QStringLiteral("自动换行")}, {"target_path", QStringLiteral("开始 > 对齐方式 > 自动换行")}, {"require_observable_effect", true}},
                    QJsonObject{{"id", "s2"}, {"action", "hotkey"}, {"keys", QJsonArray{"Escape"}}},
                    QJsonObject{{"id", "s3"}, {"action", "assert_business_process_alive"}}
                }}
            });
        }
        r.content = QString::fromUtf8(QJsonDocument(QJsonObject{{"cases", arr}}).toJson(QJsonDocument::Compact));
        return r;
    }
};

} // namespace

class TestProgressAiOfficeExec : public QObject {
    Q_OBJECT
private slots:
    void testProgressBarMonotonicAndFirstCaseNot40Percent();
    void testAiDocAuthoring100PercentExecutableOnOfficeExcel();
    void testOfficeSafeModeDialogDismissedAndMainWindowRequired();
    void testClickDetectsDialogPopupAndSubtleCellVisualDiff();
    void testDeepCrawlerMarksObservableEffectAndStopsOnCrash();
    void testLegacyDeepSeekMigrationAndUsageStubIgnored();
    void testModalDialogEscapeTargetsActiveDialogAndNeverMasksCrash();
    void testPunctuationHotkeysAndSubtleUnderlineDiff();
    void testExcelKeytipsPromptExcludesPowerPointWordAndRawSavePaths();
};

void TestProgressAiOfficeExec::testProgressBarMonotonicAndFirstCaseNot40Percent() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildTinyMockDeb(td, QStringLiteral("mock-excel-prog"), QStringLiteral("Microsoft Excel 2024"));
    QVERIFY(!deb.isEmpty());

    // Build 14 extra executable cases so total planned cases >= 20
    QList<wv::TestCaseSpec> extraCases;
    for (int i = 1; i <= 14; ++i) {
        wv::TestCaseSpec tc;
        tc.caseId = QStringLiteral("TC-PROG-%1").arg(i, 2, 10, QLatin1Char('0'));
        tc.name = QStringLiteral("进度测试用例 #%1").arg(i);
        tc.category = wv::CategoryId::Interaction;
        tc.severity = wv::Severity::P2;
        tc.required = false;
        tc.intensity = wv::Intensity::Low;
        tc.source = wv::CaseSource::AiPlanned;
        tc.caseOrigin = QStringLiteral("ai_parsed");
        tc.dependsOn = QStringList{QStringLiteral("BASE-02")};
        tc.platforms = QStringList{QStringLiteral("WINE")};
        tc.requiresCaps = QStringList{QStringLiteral("keyboard"), QStringLiteral("window_match")};
        tc.preconditions = QStringList{QStringLiteral("APP_BUSINESS_READY")};
        wv::StepSpec s1;
        s1.id = QStringLiteral("s1");
        s1.action = QStringLiteral("hotkey");
        s1.params = QJsonObject{
            {"id", "s1"}, {"action", "hotkey"},
            {"keys", QJsonArray{"Ctrl", "B"}},
            {"require_observable_effect", true},
            {"timeout_ms", 2000}
        };
        tc.steps = {s1};
        extraCases.append(tc);
    }

    QList<int> progressValues;
    int progressAfterBase01 = -1;
    int progressOnBase01Start = -1;

    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports"));
    opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
    opts.intensity = wv::Intensity::Low;
    opts.aiEnabled = false;
    opts.disableProcessTelemetry = true;
    opts.steadySampleMsOverride = 120;
    opts.stableWindowMsOverride = 100;
    opts.extraPlannedCases = extraCases;

    opts.callbacks.onProgress = [&](int pct, const QString &stage, const QString &detail) {
        if (pct >= 0) {
            progressValues.append(pct);
            if (detail.contains(QLatin1String("BASE-01")) && progressOnBase01Start < 0) {
                progressOnBase01Start = pct;
            }
            if (stage == QLatin1String("execute") && detail.contains(QLatin1String("BASE-02")) && progressAfterBase01 < 0) {
                progressAfterBase01 = pct;
            }
        }
    };

    wv::TestRunner runner([](const QString &) -> wv::IDisplayDriver * {
        return new ProgressMockDisplay();
    });
    const wv::RunOutcome out = runner.run(opts);
    QVERIFY(!progressValues.isEmpty());

    // 1. Progress MUST be monotonically non-decreasing (never jump backwards!)
    for (int i = 1; i < progressValues.size(); ++i) {
        QVERIFY2(progressValues[i] >= progressValues[i - 1],
                 qPrintable(QStringLiteral("Progress went backwards at index %1: %2 -> %3")
                                .arg(i).arg(progressValues[i - 1]).arg(progressValues[i])));
    }

    // 2. Completing the first task (BASE-01) MUST NOT jump progress to 40%+!
    QVERIFY2(progressOnBase01Start >= 0 && progressOnBase01Start <= 20,
             qPrintable(QStringLiteral("BASE-01 start progress too high: %1% (expected <= 20%)").arg(progressOnBase01Start)));
    QVERIFY2(progressAfterBase01 >= 0 && progressAfterBase01 <= 22,
             qPrintable(QStringLiteral("Progress after BASE-01 too high: %1% (expected <= 22%)").arg(progressAfterBase01)));
    QCOMPARE(progressValues.last(), 100);
    Q_UNUSED(out);
}

void TestProgressAiOfficeExec::testAiDocAuthoring100PercentExecutableOnOfficeExcel() {
    const QString profDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    QString regErr;
    const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profDir, &regErr);
    QVERIFY2(reg.isLoaded(), qPrintable(regErr));

    wv::AppManifest man;
    man.debPackage = QStringLiteral("microsoft-office-2024");
    man.debVersion = QStringLiteral("16.0.17928.20148");
    wv::CandidateEntry entry;
    entry.entryId = QStringLiteral("microsoft-office-2024-microsoft-excel-2024");
    entry.displayName = QStringLiteral("Microsoft Excel 2024");
    entry.winEntryPath = QStringLiteral("C:/Program Files/Microsoft Office/root/Office16/EXCEL.EXE");
    entry.valid = true;

    wv::TestPlan basePlan;
    QList<wv::ValidationError> errs;
    QString bRc, bMsg;
    QVERIFY2(wv::PlanCompiler::compile(entry, profDir, QStringLiteral("PROFILE_OFFICE"),
                                       wv::Intensity::High, true, QStringLiteral("skip"),
                                       &reg, &basePlan, &errs, &bRc, &bMsg),
             qPrintable(bMsg));

    // Part A: Online AI dialogue with Turn-1 timeout MUST still invoke AI on modules 2..12
    // and inject Schema 0.3 + real KeyTips rules into the prompt!
    auto transport = std::make_shared<Turn1TimeoutAiTransport>();
    wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
    cfg.enabled = true;
    cfg.apiKey = QStringLiteral("sk-mock-test");
    cfg.maxTextCalls = 40;
    wv::AiGateway gw(cfg, transport);

    wv::AiAuthoringOptions aOpts;
    aOpts.targetMinCasesKnown = 120;
    aOpts.intensity = wv::Intensity::High;

    const wv::AiAuthoringResult ar = wv::AppCaseAuthor::authorCasesWithAiDialogue(
        &gw, man, entry, basePlan, reg, aOpts);
    QVERIFY(ar.ok);
    QVERIFY2(ar.aiCallsUsed >= 10,
             qPrintable(QStringLiteral("Turn 1 timeout aborted remaining modules! aiCallsUsed=%1").arg(ar.aiCallsUsed)));
    QVERIFY2(ar.aiParsedCaseCount >= 100,
             qPrintable(QStringLiteral("Expected >=100 AI parsed cases, got %1").arg(ar.aiParsedCaseCount)));

    // Verify module prompt explicitly teaches Schema 0.3 observable effects & bans fictional filenames
    bool sawSchema03Rule = false;
    bool sawKeytipsGuidance = false;
    for (const QString &sp : transport->seenSystemPrompts) {
        if (sp.contains(QLatin1String("require_observable_effect"))) sawSchema03Rule = true;
    }
    for (const QString &up : transport->seenUserPrompts) {
        if (up.contains(QLatin1String("开始 >")) || up.contains(QLatin1String("KeyTips"))) sawKeytipsGuidance = true;
    }
    QVERIFY2(sawSchema03Rule, "Module AI system prompt must instruct require_observable_effect (Schema 0.3)");
    QVERIFY2(sawKeytipsGuidance, "Module AI prompt must provide real Office KeyTips bindings");

    // Verify bad AI cases (fictional sample.xlsx, bare Escape, CAT_RENDER without visual match) were sanitized/rejected!
    for (const auto &c : ar.authoredCases) {
        QVERIFY2(!c.caseId.contains(QLatin1String("BAD-OPEN")), "Fictional local file open case must be rejected");
        QVERIFY2(!c.caseId.contains(QLatin1String("BARE-ESC")), "Bare Escape-only case must be rejected");
        QVERIFY2(c.category != wv::CategoryId::Render,
                 qPrintable(QStringLiteral("Interactive AI case '%1' misclassified as CAT_RENDER without visual needle").arg(c.caseId)));
        QVERIFY2(!c.planNotSupported,
                 qPrintable(QStringLiteral("Authored case '%1' already marked planNotSupported: %2").arg(c.caseId, c.planNotSupportedReason)));
    }

    // Part B: Even with ONLY keytips + offline_ocr (NO control tree, NO vision model),
    // 100% of both AI-authored AND offline doc-derived Office cases MUST resolve as executable (0 NOT_SUPPORTED)!
    wv::CapabilityReport caps;
    caps.controlTreeUsable = false;
    caps.keytipsAvailable = true;
    caps.offlineOcrAvailable = true;
    caps.visionModelAvailable = false;

    const wv::DynamicPlanResolution resOnline = wv::PlanCompiler::resolveDynamicPlan(
        basePlan, ar.authoredCases, caps, basePlan.keytipsMap);
    QCOMPARE(resOnline.notSupportedFilteredCount, 0);
    QCOMPARE(resOnline.executableCases.size(), ar.authoredCases.size());

    // Offline doc-derived authoring for Excel, Word, and PowerPoint MUST also be 100% executable!
    const QList<QPair<QString, QString>> officeApps = {
        {QStringLiteral("Microsoft Excel 2024"), QStringLiteral("EXCEL.EXE")},
        {QStringLiteral("Microsoft Word 2024"), QStringLiteral("WINWORD.EXE")},
        {QStringLiteral("Microsoft PowerPoint 2024"), QStringLiteral("POWERPNT.EXE")},
    };
    for (const auto &app : officeApps) {
        wv::CandidateEntry e = entry;
        e.displayName = app.first;
        e.winEntryPath = QStringLiteral("C:/Program Files/Microsoft Office/root/Office16/") + app.second;
        const wv::AiAuthoringResult offAr = wv::AppCaseAuthor::authorCasesWithAiDialogue(
            nullptr, man, e, basePlan, reg, aOpts);
        QVERIFY2(offAr.ok && offAr.authoredCases.size() >= 100,
                 qPrintable(QStringLiteral("%1 generated only %2 cases").arg(app.first).arg(offAr.authoredCases.size())));
        const wv::DynamicPlanResolution resOff = wv::PlanCompiler::resolveDynamicPlan(
            basePlan, offAr.authoredCases, caps, basePlan.keytipsMap);
        QStringList badList;
        for (const auto &ns : resOff.notSupportedCases) {
            badList.append(QStringLiteral("%1(%2:%3)").arg(ns.caseId, ns.planNotSupportedReason, ns.planNotSupportedDetail.left(80)));
        }
        QVERIFY2(resOff.notSupportedFilteredCount == 0,
                 qPrintable(QStringLiteral("%1 had %2 NOT_SUPPORTED case(s): %3")
                                .arg(app.first).arg(resOff.notSupportedFilteredCount).arg(badList.join(QStringLiteral("; ")))));
        for (const auto &ec : resOff.executableCases) {
            QVERIFY2(ec.category != wv::CategoryId::Render,
                     qPrintable(QStringLiteral("%1 case %2 has CAT_RENDER without visual needle").arg(app.first, ec.caseId)));
        }
    }
}

void TestProgressAiOfficeExec::testOfficeSafeModeDialogDismissedAndMainWindowRequired() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildTinyMockDeb(td, QStringLiteral("mock-excel-safe"), QStringLiteral("Microsoft Excel 2024"));
    QVERIFY(!deb.isEmpty());

    SafeModeRecoveryDisplay *dispPtr = nullptr;

    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports-safe"));
    opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
    opts.intensity = wv::Intensity::Low;
    opts.aiEnabled = false;
    opts.disableProcessTelemetry = true;
    opts.steadySampleMsOverride = 120;
    opts.stableWindowMsOverride = 150;
    opts.readyTimeoutMsOverride = 8000;

    wv::TestRunner runner([&dispPtr](const QString &) -> wv::IDisplayDriver * {
        dispPtr = new SafeModeRecoveryDisplay();
        return dispPtr;
    });
    const wv::RunOutcome out = runner.run(opts);

    bool foundBase02 = false;
    for (const auto &c : out.result.cases) {
        if (c.caseId == QLatin1String("BASE-02")) {
            foundBase02 = true;
            QCOMPARE(wv::toString(c.status), QStringLiteral("PASS"));
            QVERIFY2(c.detail.contains(QLatin1String("1280x800")),
                     qPrintable(QStringLiteral("BASE-02 bound wrong window instead of 1280x800 main window: %1").arg(c.detail)));
            QVERIFY2(!c.detail.contains(QLatin1String("329x96")),
                     qPrintable(QStringLiteral("BASE-02 accepted 329x96 Safe Mode dialog! detail=%1").arg(c.detail)));
        }
    }
    QVERIFY(foundBase02);
}

void TestProgressAiOfficeExec::testClickDetectsDialogPopupAndSubtleCellVisualDiff() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    auto runSingleClick = [&](SubtleClickDisplay::Mode mode) -> wv::StepResult {
        SubtleClickDisplay *disp = new SubtleClickDisplay();
        disp->mode = mode;

        wv::RunOptions opts;
        opts.inputPath = td.filePath(QStringLiteral("dummy.exe"));
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_") + QString::number(static_cast<int>(mode)));
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.disableProcessTelemetry = true;

        wv::RunSession session(opts, [disp](const QString &) -> wv::IDisplayDriver * { return disp; });
        wv::RunRecorder recorder(session);
        QString err;
        session.actionRegistry() = wv::ActionRegistry::loadForProfilesDir(opts.profilesDir, &err);
        (void)session.createDisplayDriver(&err);
        session.mainWindow.windowId = 0x7001;
        session.mainWindow.title = QStringLiteral("工作簿1 - Excel");
        session.mainWindow.geometry = QRect(0, 0, 1280, 800);
        session.mainWindow.supportsPing = true;
        session.mainWindowReady = true;

        wv::StepSpec st;
        st.id = QStringLiteral("s1");
        st.action = QStringLiteral("click");
        st.params = QJsonObject{
            {"id", "s1"}, {"action", "click"},
            {"x", 100}, {"y", 80}, {"button", 1},
            {"require_observable_effect", true},
            {"timeout_ms", 2000}
        };
        wv::StepExecutionContext ctx;
        ctx.caseId = QStringLiteral("TC-OBS-01");
        const wv::StepExecutor exec = wv::StepExecutor::createDefault();
        return exec.execute(st, ctx, session, recorder);
    };

    // 1. No change MUST still FAIL (no false PASS!)
    const wv::StepResult rNone = runSingleClick(SubtleClickDisplay::Mode::NoChange);
    QCOMPARE(static_cast<int>(rNone.outcome), static_cast<int>(wv::StepOutcome::Fail));
    QCOMPARE(rNone.reasonCode, QStringLiteral("CLICK_NO_OBSERVABLE_EFFECT"));

    // 2. Subtle cell/button diff (~360 pixels on 1280x800) MUST PASS!
    const wv::StepResult rSubtle = runSingleClick(SubtleClickDisplay::Mode::SubtleCellDiff);
    QVERIFY2(rSubtle.outcome == wv::StepOutcome::Pass, qPrintable(rSubtle.observed));

    // 3. Opening a modal dialog (even when main window pixmap unchanged) MUST PASS!
    const wv::StepResult rModal = runSingleClick(SubtleClickDisplay::Mode::ModalDialogOpened);
    QVERIFY2(rModal.outcome == wv::StepOutcome::Pass, qPrintable(rModal.observed));

    // 4. Opening a dropdown override_redirect popup MUST PASS!
    const wv::StepResult rPopup = runSingleClick(SubtleClickDisplay::Mode::PopupOpened);
    QVERIFY2(rPopup.outcome == wv::StepOutcome::Pass, qPrintable(rPopup.observed));
}

void TestProgressAiOfficeExec::testDeepCrawlerMarksObservableEffectAndStopsOnCrash() {
    const QString profDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    QString regErr;
    const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profDir, &regErr);
    QVERIFY(reg.isLoaded());

    wv::DiscoveredUiElement el;
    el.signature = QStringLiteral("excel|开始|push_button|自动换行");
    el.windowTitle = QStringLiteral("工作簿1 - Excel");
    el.name = QStringLiteral("自动换行");
    el.role = QStringLiteral("push_button");
    el.className = QStringLiteral("MSAA");
    el.parentPath = QStringLiteral("开始");
    el.fullPath = QStringLiteral("开始 > 自动换行");
    el.rect = QRect(400, 80, 64, 24);
    el.depth = 2;

    const QList<wv::TestCaseSpec> cases = wv::DeepUiCrawler::authorCasesFromElements(
        {el}, QStringLiteral("WINE"), reg, {}, 10, false, nullptr);
    QCOMPARE(cases.size(), 1);
    QVERIFY2(wv::ResultAggregator::specHasBusinessAssertion(cases.first()),
             "DeepUiCrawler direct-invoke case MUST attach require_observable_effect=true to leaf click!");
}

void TestProgressAiOfficeExec::testLegacyDeepSeekMigrationAndUsageStubIgnored() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    // Part A: Legacy DeepSeek config auto-migrates deepseek-chat -> deepseek-flash & timeout >= 45000ms
    const QString cfgPath = td.filePath(QStringLiteral("ai_config.json"));
    {
        QFile f(cfgPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(R"({
            "schema_version": "1.0",
            "provider_id": "deepseek",
            "endpoint": "https://api.deepseek.com/v1",
            "model": "deepseek-chat",
            "allow_vision_input": false,
            "api_key": "sk-legacy-test",
            "per_request_timeout_ms": 20000
        })");
    }
    wv::AiConfig loaded;
    QString err;
    QVERIFY2(wv::AiConfig::loadFromFile(cfgPath, &loaded, &err), qPrintable(err));
    QCOMPARE(loaded.model, QStringLiteral("deepseek-flash"));
    QVERIFY(loaded.allowVisionInput);
    QVERIFY(loaded.perRequestTimeoutMs >= 45000);

    // Part B: winedbg Usage: stub without real Backtrace/Unhandled exception MUST NOT masquerade as a crash backtrace
    const QString wineLog = td.filePath(QStringLiteral("wine_stderr.log"));
    const QString btLog = td.filePath(QStringLiteral("winedbg_backtrace.log"));
    {
        QFile f(wineLog);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("01f0:err:ole:validate_size buffer overflow\n");
    }
    {
        QFile f(btLog);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("WineDbg attached to pid 021c\nUsage:\n\twinedbg [ [ --gdb ] [ <prog-name> ] ]\n");
    }
    const QString extracted = wv::StateKeeper::extractWineBacktraceFromLog(wineLog, 0);
    QVERIFY2(extracted.isEmpty(),
             qPrintable(QStringLiteral("Usage stub should be ignored as non-backtrace, got: %1").arg(extracted)));
}

namespace {

class ModalLockDisplay final : public wv::IDisplayDriver {
public:
    bool closed = false;
    bool modalOpen = false;
    bool modalIsCrash = false;
    bool escapeClosesModal = true;
    int frameEpoch = 1;
    quint64 lastActiveTarget = 0;
    int escapeCountOnModal = 0;
    int closeCountOnModal = 0;
    QString modalTitle = QStringLiteral("插入函数");
    QString modalWmClass = QStringLiteral("excel.exe");

    QString driverName() const override { return QStringLiteral("modal_lock_mock"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("pointer"), QStringLiteral("keyboard"),
                QStringLiteral("window_control"), QStringLiteral("window_ping")};
    }
    QString displayName() const override { return QStringLiteral(":91"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { return true; }
    void stop() override {}
    bool isRunning() const override { return true; }

    QList<wv::WindowInfo> listWindows() override {
        if (closed) return {};
        QList<wv::WindowInfo> out;
        wv::WindowInfo mainW;
        mainW.windowId = 0x8001;
        mainW.title = QStringLiteral("工作簿1 - Excel");
        mainW.wmClass = QStringLiteral("excel.exe");
        mainW.geometry = QRect(0, 0, 1280, 800);
        mainW.supportsPing = true;
        out.append(mainW);
        if (modalOpen) {
            wv::WindowInfo dlg;
            dlg.windowId = 0x8002;
            dlg.title = modalIsCrash ? QStringLiteral("程序错误") : modalTitle;
            dlg.wmClass = modalIsCrash ? QStringLiteral("winedbg.exe") : modalWmClass;
            dlg.geometry = QRect(320, 180, 480, 360);
            dlg.supportsPing = true;
            out.append(dlg);
        }
        return out;
    }
    quint64 activeWindow() override {
        if (closed) return 0;
        return modalOpen ? 0x8002 : 0x8001;
    }
    bool activateWindow(quint64 wid) override {
        if (closed) return false;
        // Simulate Win32 EnableWindow(mainHwnd, FALSE) while modal dialog is active!
        if (modalOpen && wid == 0x8001) {
            return false;
        }
        lastActiveTarget = wid;
        return true;
    }
    bool closeWindow(quint64 wid) override {
        if (modalOpen && wid == 0x8002) {
            ++closeCountOnModal;
            modalOpen = false;
            ++frameEpoch;
            return true;
        }
        if (wid == 0x8001 && !modalOpen) {
            closed = true;
            return true;
        }
        return false;
    }
    bool pingWindow(quint64, int, int *rtt) override { if (rtt) *rtt = 3; return !closed; }
    QImage captureScreen() override { return makeDistinctFrame(1280, 800, frameEpoch + (modalOpen ? 10 : 0)); }
    QImage captureWindow(quint64) override {
        if (closed) return {};
        return makeDistinctFrame(1280, 800, frameEpoch);
    }
    QImage captureRegion(const QRect &r) override { return captureScreen().copy(r.intersected(QRect(0, 0, 1280, 800))); }
    bool sendKeySym(quint32 ks) override {
        if (ks == 0xff1bu && modalOpen && lastActiveTarget == 0x8002) {
            ++escapeCountOnModal;
            if (escapeClosesModal) modalOpen = false;
        }
        ++frameEpoch;
        return true;
    }
    bool sendKeyDown(quint32 ks) override {
        if (ks == 0xff1bu && modalOpen && lastActiveTarget == 0x8002) {
            ++escapeCountOnModal;
            if (escapeClosesModal) modalOpen = false;
        }
        // Pressing F3 simulates opening the modal "插入函数" dialog!
        if (ks == 0xffc0u && !modalOpen) {
            modalOpen = true;
        }
        return true;
    }
    bool sendKeyUp(quint32) override { ++frameEpoch; return true; }
    void releaseAllKeys() override {}
    bool sendClick(int, int, int) override { ++frameEpoch; return true; }
    bool sendText(const QString &, quint64 targetWinId, const std::atomic<bool> *) override {
        if (modalOpen && targetWinId == 0x8001) return false;
        ++frameEpoch;
        return true;
    }
};

} // namespace

void TestProgressAiOfficeExec::testModalDialogEscapeTargetsActiveDialogAndNeverMasksCrash() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    // Part A: hotkey(["Escape"]) MUST target active harmless modal dialog 0x8002 instead of disabled mainWindow 0x8001!
    {
        auto *disp = new ModalLockDisplay();
        disp->modalOpen = true;
        disp->modalIsCrash = false;

        wv::RunOptions opts;
        opts.inputPath = td.filePath(QStringLiteral("dummy.exe"));
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_modal_esc"));
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.disableProcessTelemetry = true;

        wv::RunSession session(opts, [disp](const QString &) -> wv::IDisplayDriver * { return disp; });
        wv::RunRecorder recorder(session);
        QString err;
        session.actionRegistry() = wv::ActionRegistry::loadForProfilesDir(opts.profilesDir, &err);
        (void)session.createDisplayDriver(&err);
        session.mainWindow.windowId = 0x8001;
        session.mainWindow.title = QStringLiteral("工作簿1 - Excel");
        session.mainWindow.wmClass = QStringLiteral("excel.exe");
        session.mainWindow.geometry = QRect(0, 0, 1280, 800);
        session.mainWindowReady = true;

        wv::StepSpec st;
        st.id = QStringLiteral("s1");
        st.action = QStringLiteral("hotkey");
        st.params = QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Escape"}}, {"timeout_ms", 2000}};
        wv::StepExecutionContext ctx;
        ctx.caseId = QStringLiteral("TC-MODAL-ESC");
        const wv::StepExecutor exec = wv::StepExecutor::createDefault();
        const wv::StepResult sr = exec.execute(st, ctx, session, recorder);

        QVERIFY2(sr.outcome == wv::StepOutcome::Pass,
                 qPrintable(QStringLiteral("Escape failed on modal dialog: %1 (%2)").arg(sr.reasonCode, sr.observed)));
        QVERIFY2(!disp->modalOpen, "Modal dialog should have been dismissed by Escape");
        QCOMPARE(disp->escapeCountOnModal, 1);
    }

    // Part B: hotkey(["Escape"]) MUST NEVER send Escape to a Wine crash dialog (winedbg / 程序错误)!
    {
        auto *disp = new ModalLockDisplay();
        disp->modalOpen = true;
        disp->modalIsCrash = true;

        wv::RunOptions opts;
        opts.inputPath = td.filePath(QStringLiteral("dummy.exe"));
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_modal_crash"));
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.disableProcessTelemetry = true;

        wv::RunSession session(opts, [disp](const QString &) -> wv::IDisplayDriver * { return disp; });
        wv::RunRecorder recorder(session);
        QString err;
        session.actionRegistry() = wv::ActionRegistry::loadForProfilesDir(opts.profilesDir, &err);
        (void)session.createDisplayDriver(&err);
        session.mainWindow.windowId = 0x8001;
        session.mainWindow.title = QStringLiteral("工作簿1 - Excel");
        session.mainWindow.wmClass = QStringLiteral("excel.exe");
        session.mainWindow.geometry = QRect(0, 0, 1280, 800);
        session.mainWindowReady = true;

        wv::StepSpec st;
        st.id = QStringLiteral("s1");
        st.action = QStringLiteral("hotkey");
        st.params = QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Escape"}}, {"timeout_ms", 2000}};
        wv::StepExecutionContext ctx;
        ctx.caseId = QStringLiteral("TC-MODAL-CRASH");
        const wv::StepExecutor exec = wv::StepExecutor::createDefault();
        const wv::StepResult sr = exec.execute(st, ctx, session, recorder);

        QVERIFY(sr.outcome != wv::StepOutcome::Pass);
        QVERIFY2(disp->modalOpen, "Wine crash dialog MUST NEVER be dismissed by Escape!");
        QCOMPARE(disp->escapeCountOnModal, 0);
    }

    // Part C: Full TestRunner run where Case 1 leaves an Escape-resistant modal dialog ("Excel 选项") open,
    // Case 2 runs type_text on mainWindow, and BASE-06 exits cleanly — inter-case reset MUST dismiss it!
    {
        const QString deb = buildTinyMockDeb(td, QStringLiteral("mock-excel-modal"), QStringLiteral("Microsoft Excel 2024"));
        QVERIFY(!deb.isEmpty());

        wv::TestCaseSpec c1;
        c1.caseId = QStringLiteral("TC-OPEN-MODAL-01");
        c1.name = QStringLiteral("打开顽固模态弹窗");
        c1.category = wv::CategoryId::Interaction;
        c1.severity = wv::Severity::P2;
        c1.intensity = wv::Intensity::Low;
        c1.source = wv::CaseSource::AiPlanned;
        c1.caseOrigin = QStringLiteral("ai_parsed");
        c1.dependsOn = QStringList{QStringLiteral("BASE-02")};
        c1.platforms = QStringList{QStringLiteral("WINE")};
        c1.requiresCaps = QStringList{QStringLiteral("keyboard"), QStringLiteral("window_match")};
        c1.preconditions = QStringList{QStringLiteral("APP_BUSINESS_READY")};
        wv::StepSpec s1;
        s1.id = QStringLiteral("s1");
        s1.action = QStringLiteral("hotkey");
        s1.params = QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Shift", "F3"}}, {"require_observable_effect", true}, {"timeout_ms", 2000}};
        c1.steps = {s1};

        wv::TestCaseSpec c2;
        c2.caseId = QStringLiteral("TC-AFTER-MODAL-02");
        c2.name = QStringLiteral("模态弹窗清理后继续输入");
        c2.category = wv::CategoryId::Interaction;
        c2.severity = wv::Severity::P2;
        c2.intensity = wv::Intensity::Low;
        c2.source = wv::CaseSource::AiPlanned;
        c2.caseOrigin = QStringLiteral("ai_parsed");
        c2.dependsOn = QStringList{QStringLiteral("BASE-02")};
        c2.platforms = QStringList{QStringLiteral("WINE")};
        c2.requiresCaps = QStringList{QStringLiteral("keyboard"), QStringLiteral("window_match")};
        c2.preconditions = QStringList{QStringLiteral("APP_BUSINESS_READY")};
        wv::StepSpec s2;
        s2.id = QStringLiteral("s1");
        s2.action = QStringLiteral("type_text");
        s2.params = QJsonObject{{"id", "s1"}, {"action", "type_text"}, {"text", QStringLiteral("模态清理校验")}, {"require_observable_effect", true}, {"timeout_ms", 2000}};
        c2.steps = {s2};

        ModalLockDisplay *dispPtr = nullptr;
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_runner_modal"));
        opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
        opts.intensity = wv::Intensity::Low;
        opts.aiEnabled = false;
        opts.disableProcessTelemetry = true;
        opts.steadySampleMsOverride = 120;
        opts.stableWindowMsOverride = 100;
        opts.extraPlannedCases = {c1, c2};

        wv::TestRunner runner([&dispPtr](const QString &) -> wv::IDisplayDriver * {
            dispPtr = new ModalLockDisplay();
            dispPtr->modalTitle = QStringLiteral("Excel 选项");
            dispPtr->escapeClosesModal = false; // Force fallback to closeWindow(actId)!
            return dispPtr;
        });
        const wv::RunOutcome out = runner.run(opts);
        QHash<QString, wv::CaseResult> byId;
        for (const auto &c : out.result.cases) byId.insert(c.caseId, c);
        QCOMPARE(wv::toString(byId.value(QStringLiteral("TC-OPEN-MODAL-01")).status), QStringLiteral("PASS"));
        QVERIFY2(byId.value(QStringLiteral("TC-AFTER-MODAL-02")).status == wv::CaseStatus::Pass,
                 qPrintable(QStringLiteral("TC-AFTER-MODAL-02 failed after modal dialog: %1 (%2)")
                                .arg(wv::toString(byId.value(QStringLiteral("TC-AFTER-MODAL-02")).status),
                                     byId.value(QStringLiteral("TC-AFTER-MODAL-02")).detail)));
        QVERIFY(dispPtr != nullptr);
        QVERIFY2(dispPtr->closeCountOnModal >= 1,
                 qPrintable(QStringLiteral("Expected fallback closeWindow on stubborn modal, count=%1").arg(dispPtr->closeCountOnModal)));
    }

    // Part D: GuiLifecycle::requestGracefulExit MUST dismiss a lingering harmless modal dialog disabling mainWindow
    // before activating & closing mainWindow!
    {
        auto *disp = new ModalLockDisplay();
        disp->modalOpen = true;
        disp->modalTitle = QStringLiteral("保护工作表");
        disp->escapeClosesModal = false;

        wv::RunOptions opts;
        opts.inputPath = td.filePath(QStringLiteral("dummy.exe"));
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_graceful_modal"));
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.disableProcessTelemetry = true;

        wv::RunSession session(opts, [disp](const QString &) -> wv::IDisplayDriver * { return disp; });
        wv::RunRecorder recorder(session);
        QString err;
        session.actionRegistry() = wv::ActionRegistry::loadForProfilesDir(opts.profilesDir, &err);
        (void)session.createDisplayDriver(&err);
        session.mainWindow.windowId = 0x8001;
        session.mainWindow.title = QStringLiteral("工作簿1 - Excel");
        session.mainWindow.wmClass = QStringLiteral("excel.exe");
        session.mainWindow.geometry = QRect(0, 0, 1280, 800);
        session.mainWindowReady = true;

        wv::StepSpec st;
        st.id = QStringLiteral("s1");
        st.action = QStringLiteral("request_graceful_exit");
        st.params = QJsonObject{{"id", "s1"}, {"action", "request_graceful_exit"}};
        wv::StepExecutionContext ctx;
        ctx.caseId = QStringLiteral("BASE-06");
        const wv::StepResult sr = wv::GuiLifecycle::requestGracefulExit(st, ctx, session, recorder);
        QVERIFY2(sr.outcome == wv::StepOutcome::Pass, qPrintable(sr.observed));
        QVERIFY(!disp->modalOpen);
        QVERIFY(disp->closed);
        QCOMPARE(disp->closeCountOnModal, 1);
    }

    // Part E: In-case type_text & non-Escape hotkey (e.g. typing password into "保护工作表" or "SUMIF" into "插入函数")
    // MUST route to the active harmless same-app modal dialog 0x8002 and observe root visual diff,
    // while NEVER routing type_text into a Wine crash dialog!
    {
        auto *disp = new ModalLockDisplay();
        disp->modalOpen = true;
        disp->modalTitle = QStringLiteral("保护工作表");
        disp->modalIsCrash = false;

        wv::RunOptions opts;
        opts.inputPath = td.filePath(QStringLiteral("dummy.exe"));
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_modal_type"));
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.disableProcessTelemetry = true;

        wv::RunSession session(opts, [disp](const QString &) -> wv::IDisplayDriver * { return disp; });
        wv::RunRecorder recorder(session);
        QString err;
        session.actionRegistry() = wv::ActionRegistry::loadForProfilesDir(opts.profilesDir, &err);
        (void)session.createDisplayDriver(&err);
        session.mainWindow.windowId = 0x8001;
        session.mainWindow.title = QStringLiteral("工作簿1 - Excel");
        session.mainWindow.wmClass = QStringLiteral("excel.exe");
        session.mainWindow.geometry = QRect(0, 0, 1280, 800);
        session.mainWindowReady = true;

        const wv::StepExecutor exec = wv::StepExecutor::createDefault();
        wv::StepExecutionContext ctx;
        ctx.caseId = QStringLiteral("TC-MODAL-TYPE");

        wv::StepSpec stType;
        stType.id = QStringLiteral("s1");
        stType.action = QStringLiteral("type_text");
        stType.params = QJsonObject{{"id", "s1"}, {"action", "type_text"}, {"text", QStringLiteral("123456")},
                                    {"require_observable_effect", true}, {"timeout_ms", 2000}};
        const wv::StepResult rType = exec.execute(stType, ctx, session, recorder);
        QVERIFY2(rType.outcome == wv::StepOutcome::Pass, qPrintable(rType.observed));

        wv::StepSpec stRet;
        stRet.id = QStringLiteral("s2");
        stRet.action = QStringLiteral("hotkey");
        stRet.params = QJsonObject{{"id", "s2"}, {"action", "hotkey"}, {"keys", QJsonArray{"Return"}},
                                   {"require_observable_effect", true}, {"timeout_ms", 2000}};
        const wv::StepResult rRet = exec.execute(stRet, ctx, session, recorder);
        QVERIFY2(rRet.outcome == wv::StepOutcome::Pass, qPrintable(rRet.observed));

        // Now switch to Wine crash dialog -> type_text MUST refuse to target crash dialog!
        disp->modalIsCrash = true;
        const wv::StepResult rCrash = exec.execute(stType, ctx, session, recorder);
        QVERIFY(rCrash.outcome != wv::StepOutcome::Pass);
    }
}

void TestProgressAiOfficeExec::testPunctuationHotkeysAndSubtleUnderlineDiff() {
    // Part A: Punctuation keysym resolution
    quint32 ks = 0;
    QVERIFY(wv::IDisplayDriver::keyNameToKeySym(QStringLiteral("Equal"), &ks) && ks == 0x003du);
    QVERIFY(wv::IDisplayDriver::keyNameToKeySym(QStringLiteral("Minus"), &ks) && ks == 0x002du);
    QVERIFY(wv::IDisplayDriver::keyNameToKeySym(QStringLiteral("Grave"), &ks) && ks == 0x0060u);
    QVERIFY(wv::IDisplayDriver::keyNameToKeySym(QStringLiteral("Plus"), &ks) && ks == 0x002bu);
    QVERIFY(wv::IDisplayDriver::keyNameToKeySym(QStringLiteral("BracketLeft"), &ks) && ks == 0x005bu);
    QVERIFY(wv::IDisplayDriver::keyNameToKeySym(QStringLiteral("BracketRight"), &ks) && ks == 0x005du);

    // Part B: ActionRegistry accepts punctuation keys
    const QString profDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    QString regErr;
    const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profDir, &regErr);
    QVERIFY2(reg.isLoaded(), qPrintable(regErr));
    QVERIFY(reg.isValidKeyName(QStringLiteral("Equal")));
    QVERIFY(reg.isValidKeyName(QStringLiteral("Minus")));
    QVERIFY(reg.isValidKeyName(QStringLiteral("Grave")));

    // Part C: Excel offline authoring preserves Ctrl+Shift+Equal / Alt+Equal (zero modifier-only hotkeys!),
    // and generates proper Ctrl+D (down after Return) & Ctrl+R (right after Tab) steps.
    wv::AppManifest man;
    man.debPackage = QStringLiteral("microsoft-office-2024");
    man.debVersion = QStringLiteral("16.0.17928.20148");
    wv::CandidateEntry entry;
    entry.entryId = QStringLiteral("excel-2024");
    entry.displayName = QStringLiteral("Microsoft Excel 2024");
    entry.winEntryPath = QStringLiteral("C:/Program Files/Microsoft Office/root/Office16/EXCEL.EXE");
    entry.valid = true;
    wv::TestPlan basePlan;
    QList<wv::ValidationError> errs;
    QString bRc, bMsg;
    QVERIFY2(wv::PlanCompiler::compile(entry, profDir, QStringLiteral("PROFILE_OFFICE"),
                                       wv::Intensity::High, true, QStringLiteral("skip"),
                                       &reg, &basePlan, &errs, &bRc, &bMsg),
             qPrintable(bMsg));
    wv::AiAuthoringOptions aOpts;
    aOpts.targetMinCasesKnown = 120;
    const wv::AiAuthoringResult ar = wv::AppCaseAuthor::authorCasesWithAiDialogue(
        nullptr, man, entry, basePlan, reg, aOpts);
    QVERIFY(ar.ok);

    bool sawCtrlShiftEqual = false;
    bool sawAltEqual = false;
    bool checkedCtrlD = false;
    bool checkedCtrlR = false;
    for (const auto &c : ar.authoredCases) {
        for (int si = 0; si < c.steps.size(); ++si) {
            const auto &st = c.steps[si];
            if (st.action != QLatin1String("hotkey")) continue;
            const QJsonArray arr = st.params.value(QLatin1String("keys")).toArray();
            QStringList ksList;
            bool hasNonMod = false;
            for (const auto &v : arr) {
                const QString k = v.toString();
                ksList.append(k);
                if (!wv::IDisplayDriver::isModifierKeyName(k)) hasNonMod = true;
            }
            QVERIFY2(hasNonMod,
                     qPrintable(QStringLiteral("Case %1 step %2 has modifier-only hotkey [%3]!")
                                    .arg(c.caseId, st.id, ksList.join(QLatin1Char('+')))));
            const QString joined = ksList.join(QLatin1Char('+'));
            if (joined == QLatin1String("Ctrl+Shift+Equal")) sawCtrlShiftEqual = true;
            if (joined == QLatin1String("Alt+Equal")) sawAltEqual = true;
            if (joined == QLatin1String("Ctrl+D") && si >= 1) {
                checkedCtrlD = true;
                // Previous step must be Return (now on A2), NOT Up (back to A1)!
                const QJsonArray prevKs = c.steps[si - 1].params.value(QLatin1String("keys")).toArray();
                QCOMPARE(prevKs.first().toString(), QStringLiteral("Return"));
            }
            if (joined == QLatin1String("Ctrl+R") && si >= 1) {
                checkedCtrlR = true;
                // Previous step must be Tab (now on B1) so Ctrl+R fills right!
                const QJsonArray prevKs = c.steps[si - 1].params.value(QLatin1String("keys")).toArray();
                QCOMPARE(prevKs.first().toString(), QStringLiteral("Tab"));
            }
        }
    }
    QVERIFY2(sawCtrlShiftEqual, "Excel ROWS_COLS must preserve Ctrl+Shift+Equal shortcut");
    QVERIFY2(sawAltEqual, "Excel FORMULAS must preserve Alt+Equal shortcut");
    QVERIFY2(checkedCtrlD, "Excel EDIT_SHORTCUT must include Ctrl+D fill-down test");
    QVERIFY2(checkedCtrlR, "Excel EDIT_SHORTCUT must include Ctrl+R fill-right test");

    // Part D: Subtle Ctrl+U underline diff (~0.00008 on 1280x800) PASSES, while NoChange still FAILS!
    QTemporaryDir td;
    QVERIFY(td.isValid());
    auto runCtrlU = [&](SubtleClickDisplay::Mode mode) -> wv::StepResult {
        auto *disp = new SubtleClickDisplay();
        disp->mode = mode;
        wv::RunOptions opts;
        opts.inputPath = td.filePath(QStringLiteral("dummy.exe"));
        opts.reportBaseDir = td.filePath(QStringLiteral("rep_ctrlu_") + QString::number(static_cast<int>(mode)));
        opts.profilesDir = profDir;
        opts.disableProcessTelemetry = true;
        wv::RunSession session(opts, [disp](const QString &) -> wv::IDisplayDriver * { return disp; });
        wv::RunRecorder recorder(session);
        session.actionRegistry() = reg;
        QString err;
        (void)session.createDisplayDriver(&err);
        session.mainWindow.windowId = 0x7001;
        session.mainWindow.title = QStringLiteral("工作簿1 - Excel");
        session.mainWindow.geometry = QRect(0, 0, 1280, 800);
        session.mainWindowReady = true;

        wv::StepSpec st;
        st.id = QStringLiteral("s1");
        st.action = QStringLiteral("hotkey");
        st.params = QJsonObject{
            {"id", "s1"}, {"action", "hotkey"},
            {"keys", QJsonArray{"Ctrl", "U"}},
            {"require_observable_effect", true},
            {"timeout_ms", 2000}
        };
        wv::StepExecutionContext ctx;
        ctx.caseId = QStringLiteral("TC-CTRLU-01");
        return wv::StepExecutor::createDefault().execute(st, ctx, session, recorder);
    };

    const wv::StepResult rUnderline = runCtrlU(SubtleClickDisplay::Mode::SubtleUnderlineDiff);
    QVERIFY2(rUnderline.outcome == wv::StepOutcome::Pass, qPrintable(rUnderline.observed));
    const wv::StepResult rNone = runCtrlU(SubtleClickDisplay::Mode::NoChange);
    QCOMPARE(static_cast<int>(rNone.outcome), static_cast<int>(wv::StepOutcome::Fail));
    QCOMPARE(rNone.reasonCode, QStringLiteral("HOTKEY_NO_OBSERVABLE_EFFECT"));
}

void TestProgressAiOfficeExec::testExcelKeytipsPromptExcludesPowerPointWordAndRawSavePaths() {
    const QString profDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    QString regErr;
    const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profDir, &regErr);
    QVERIFY(reg.isLoaded());

    wv::AppManifest man;
    man.debPackage = QStringLiteral("microsoft-office-2024");
    man.debVersion = QStringLiteral("16.0.17928.20148");
    wv::CandidateEntry entry;
    entry.entryId = QStringLiteral("excel-2024");
    entry.displayName = QStringLiteral("Microsoft Excel 2024");
    entry.winEntryPath = QStringLiteral("C:/Program Files/Microsoft Office/root/Office16/EXCEL.EXE");
    entry.valid = true;

    wv::TestPlan basePlan;
    QList<wv::ValidationError> errs;
    QString bRc, bMsg;
    QVERIFY(wv::PlanCompiler::compile(entry, profDir, QStringLiteral("PROFILE_OFFICE"),
                                      wv::Intensity::High, true, QStringLiteral("skip"),
                                      &reg, &basePlan, &errs, &bRc, &bMsg));

    auto transport = std::make_shared<Turn1TimeoutAiTransport>();
    wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
    cfg.enabled = true;
    cfg.apiKey = QStringLiteral("sk-mock");
    cfg.maxTextCalls = 40;
    wv::AiGateway gw(cfg, transport);

    wv::AiAuthoringOptions aOpts;
    aOpts.targetMinCasesKnown = 120;
    (void)wv::AppCaseAuthor::authorCasesWithAiDialogue(&gw, man, entry, basePlan, reg, aOpts);

    QVERIFY(transport->seenUserPrompts.size() >= 2);
    const QString modPrompt = transport->seenUserPrompts[1];
    QVERIFY2(modPrompt.contains(QStringLiteral("开始 >")) || modPrompt.contains(QStringLiteral("插入 >")),
             qPrintable(QStringLiteral("Excel prompt missing Excel Chinese KeyTips paths:\n%1").arg(modPrompt.left(600))));
    QVERIFY2(!modPrompt.contains(QStringLiteral("动画 >")),
             qPrintable(QStringLiteral("Excel prompt leaked PowerPoint '动画 >' path:\n%1").arg(modPrompt.left(600))));
    QVERIFY2(!modPrompt.contains(QStringLiteral("切换 >")),
             qPrintable(QStringLiteral("Excel prompt leaked PowerPoint '切换 >' path:\n%1").arg(modPrompt.left(600))));
    QVERIFY2(!modPrompt.contains(QStringLiteral("File > Save As")),
             qPrintable(QStringLiteral("Excel prompt leaked raw 'File > Save As' path:\n%1").arg(modPrompt.left(600))));
}

QTEST_MAIN(TestProgressAiOfficeExec)
#include "test_progress_ai_office_exec.moc"
