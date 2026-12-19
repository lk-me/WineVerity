#include <QtTest/QtTest>

#include <thread>

#include "ai/ai_gateway.h"
#include "ai/app_case_author.h"
#include "arch/arch_probe.h"
#include "display/display_driver.h"
#include "engine/case_executor.h"
#include "engine/failure_attributor.h"
#include "engine/gui_lifecycle.h"
#include "engine/run_health_monitor.h"
#include "engine/state_keeper.h"
#include "engine/test_runner.h"
#include "plan/plan_compiler.h"
#include "probe/capability_probe.h"
#include "probe/control_probe.h"
#include "report/report_writer.h"
#include "report/result_aggregator.h"
#include "report/run_result_loader.h"
#include "sandbox/l1_sandbox.h"
#include "sandbox/prepared_package.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QProcess>
#include <QTemporaryDir>

#include <unistd.h>

namespace {

bool writeExecFile(const QString &path, const QByteArray &data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    if (f.write(data) != data.size()) return false;
    f.close();
    return f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                            | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                            | QFileDevice::ReadOther | QFileDevice::ExeOther);
}

bool writeTextFile(const QString &path, const QString &text) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray bytes = text.toUtf8();
    return f.write(bytes) == bytes.size() && f.flush();
}

QString buildMockDeb(QTemporaryDir &td,
                     const QString &pkgName,
                     const QString &launcherScript,
                     const QString &postinst = QString(),
                     bool includeBundledWine = false,
                     bool includeOrphanReparseStub = false) {
    const QString stage = td.filePath(QStringLiteral("stage-") + pkgName);
    const QString appRoot = QStringLiteral("/opt/exeharbor-apps/") + pkgName;
    const QString launcherRel = appRoot + QStringLiteral("/bin/") + pkgName;

    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(stage + QStringLiteral("/usr/bin"));
    QDir().mkpath(stage + appRoot + QStringLiteral("/template/c1-win10-x64/drive_c/Program Files (x86)/Microsoft Office/root/Office16"));

    writeTextFile(stage + QStringLiteral("/DEBIAN/control"),
                  QStringLiteral("Package: %1\nVersion: 1.0.0\nArchitecture: amd64\nMaintainer: Test <t@local>\nDescription: Mock\n").arg(pkgName));
    if (!postinst.isEmpty()) {
        writeExecFile(stage + QStringLiteral("/DEBIAN/postinst"), postinst.toUtf8());
    }
    writeTextFile(stage + QStringLiteral("/usr/share/applications/") + pkgName + QStringLiteral(".desktop"),
                  QStringLiteral("[Desktop Entry]\nType=Application\nName=%1\nExec=/usr/bin/%1 %F\nCategories=Office;Spreadsheet;\n").arg(pkgName));
    writeExecFile(stage + launcherRel, launcherScript.toUtf8());
    QFile::link(launcherRel, stage + QStringLiteral("/usr/bin/") + pkgName);

    writeTextFile(stage + appRoot + QStringLiteral("/install-manifest.txt"),
                  QStringLiteral("Package: %1\nVersion: 1.0.0\nBundled-Wine: wine-11.16\nPackage-Install-Root: %2\n").arg(pkgName, appRoot));

    if (includeBundledWine) {
        writeExecFile(stage + appRoot + QStringLiteral("/wine/bin/wine"),
                      QByteArray("#!/bin/sh\nif [ \"$1\" = \"--version\" ]; then echo 'wine-11.16'; exit 0; fi\nexit 0\n"));
    }
    if (includeOrphanReparseStub) {
        // 0-byte file ending with '?' lacking user.WINEREPARSE xattr (exact exeharbor-bundle packaging defect!)
        const QString stubPath = stage + appRoot
            + QStringLiteral("/template/c1-win10-x64/drive_c/Program Files (x86)/Microsoft Office/root/Office16/AppvIsvSubsystems32.dll?");
        QFile sf(stubPath);
        if (sf.open(QIODevice::WriteOnly | QIODevice::Truncate)) sf.close();
    }

    const QString debPath = td.filePath(pkgName + QStringLiteral(".deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("-b"), stage, debPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) {
        return {};
    }
    return debPath;
}

QString daemonLauncher(const QString &pkgName) {
    return QStringLiteral(
        "#!/bin/sh\n"
        "PKG=\"%1\"\n"
        "CKEY=\"c1-win10-x64\"\n"
        "APP_ROOT=\"/opt/exeharbor-apps/%1\"\n"
        "TEMPLATE=\"/opt/exeharbor-apps/%1/template/c1-win10-x64\"\n"
        "exec python3 -c 'import os, signal, time, sys\n"
        "stop = os.path.join(os.environ.get(\"WV_TASK_FILES_DIR\", \"/tmp\"), \"mock_exit\")\n"
        "signal.signal(signal.SIGTERM, lambda s, f: sys.exit(0))\n"
        "for _ in range(1200):\n"
        "    if os.path.exists(stop): sys.exit(0)\n"
        "    time.sleep(0.05)\n"
        "'\n").arg(pkgName);
}

QImage makeNonBlankImage(const QColor &bg, const QColor &accent) {
    QImage img(800, 600, QImage::Format_RGB32);
    img.fill(bg);
    QPainter p(&img);
    p.fillRect(QRect(0, 0, 800, 90), accent);
    p.fillRect(QRect(40, 140, 320, 120), Qt::white);
    p.fillRect(QRect(400, 140, 260, 80), QColor(240, 200, 40));
    return img;
}

class FollowupMockDisplay : public wv::IDisplayDriver {
public:
    bool running = false;
    bool closed = false;
    bool triggerWineDbgOnSave = false;
    bool wineDbgActive = false;
    bool showSavePromptOnClose = false;
    bool savePromptOpen = false;
    bool savePromptDismissedWithDontSave = false;
    bool mainWindowBlackWhenOccluded = false;
    QString mainTitle = QStringLiteral("工作簿1 - Excel");
    QStringList sentCombos;

    explicit FollowupMockDisplay(QString workDir) : m_workDir(std::move(workDir)) {}

    QString driverName() const override { return QStringLiteral("mock_followup"); }
    QStringList capabilities() const override {
        return {
            QStringLiteral("display_capture"), QStringLiteral("window_match"),
            QStringLiteral("window_control"), QStringLiteral("window_ping"),
            QStringLiteral("keyboard"), QStringLiteral("pointer"),
            QStringLiteral("visual_match"), QStringLiteral("clipboard"),
        };
    }
    QString displayName() const override { return QStringLiteral(":94"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { running = true; return true; }
    void stop() override { running = false; }
    bool isRunning() const override { return running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!running || closed) return {};
        QList<wv::WindowInfo> list;
        wv::WindowInfo mainW;
        mainW.windowId = 0x8100;
        mainW.pid = ::getpid();
        mainW.title = mainTitle;
        mainW.wmClass = QStringLiteral("excel.exe");
        mainW.geometry = QRect(0, 0, 1280, 800);
        mainW.supportsPing = true;
        mainW.supportsDelete = true;
        list.append(mainW);

        if (wineDbgActive) {
            wv::WindowInfo dbgW;
            dbgW.windowId = 0x8199;
            dbgW.pid = ::getpid();
            dbgW.title = QStringLiteral("程序错误");
            dbgW.wmClass = QStringLiteral("winedbg.exe");
            dbgW.geometry = QRect(320, 260, 500, 210);
            dbgW.supportsPing = true;
            list.append(dbgW);
        }
        if (savePromptOpen) {
            wv::WindowInfo svW;
            svW.windowId = 0x8188;
            svW.pid = ::getpid();
            svW.title = QStringLiteral("Microsoft Excel - 是否保存更改");
            svW.wmClass = QStringLiteral("excel.exe");
            svW.geometry = QRect(360, 280, 460, 180);
            svW.supportsPing = true;
            list.append(svW);
        }
        return list;
    }

    QImage captureWindow(quint64) override {
        if (mainWindowBlackWhenOccluded && (wineDbgActive || savePromptOpen)) {
            // Simulates X11 XGetImage on mainWindow turning overlaid dialog into a solid black box!
            QImage blk(800, 600, QImage::Format_RGB32);
            blk.fill(Qt::black);
            return blk;
        }
        return makeNonBlankImage(QColor(245, 248, 250), QColor(33, 115, 70));
    }

    QImage captureScreen() override {
        // Root fullscreen ALWAYS renders overlaid dialogs visibly (distinct bright crimson banner for test check!)
        QImage root = makeNonBlankImage(QColor(245, 248, 250), QColor(33, 115, 70));
        if (wineDbgActive) {
            QPainter p(&root);
            p.fillRect(QRect(200, 180, 420, 200), QColor(200, 30, 30));
        } else if (savePromptOpen) {
            QPainter p(&root);
            p.fillRect(QRect(220, 200, 380, 160), QColor(40, 90, 200));
        }
        return root;
    }

    bool pingWindow(quint64, int, int *ms) override { if (ms) *ms = 2; return running && !closed; }

    bool closeWindow(quint64) override {
        if (showSavePromptOnClose && !savePromptDismissedWithDontSave) {
            savePromptOpen = true;
            return true;
        }
        finishExit();
        return true;
    }

    bool activateWindow(quint64) override { return running && !closed; }
    quint64 activeWindow() override {
        if (!running || closed) return 0;
        if (wineDbgActive) return 0x8199;
        if (savePromptOpen) return 0x8188;
        return 0x8100;
    }

    bool sendKeySym(quint32 ks) override {
        return dispatchKey(ks);
    }
    bool sendText(const QString &, quint64, const std::atomic<bool> *) override {
        return true;
    }
    bool sendKeyDown(quint32 ks) override {
        m_held.append(ks);
        return dispatchKey(ks);
    }
    bool sendKeyUp(quint32 ks) override {
        m_held.removeAll(ks);
        return true;
    }
    bool sendClick(int, int, int) override { return true; }
    void releaseAllKeys() override { m_held.clear(); }

private:
    bool dispatchKey(quint32 ks) {
        const bool ctrlHeld = m_held.contains(0xffe3u) || m_held.contains(0xffe4u);
        const bool altHeld = m_held.contains(0xffe9u) || m_held.contains(0xffeau);
        if (triggerWineDbgOnSave && ((ctrlHeld && (ks == 's' || ks == 'S')) || ks == 0xffc9u /*F12*/)) {
            wineDbgActive = true;
            return true;
        }
        if (savePromptOpen && ((altHeld && (ks == 'n' || ks == 'N')) || ks == 'n' || ks == 'N' || ks == 0xff0du)) {
            savePromptOpen = false;
            savePromptDismissedWithDontSave = true;
            finishExit();
            return true;
        }
        if (ctrlHeld && (ks == 'n' || ks == 'N')) {
            mainTitle = QStringLiteral("工作簿2 - Excel");
        }
        return true;
    }
    void finishExit() {
        closed = true;
        const QString stopFile = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/mock_exit"));
        QFile f(stopFile);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write("exit\n");
    }
    QString m_workDir;
    QList<quint32> m_held;
};

class MockFailAiTransport : public wv::IAiTransport {
public:
    QString failDetail;
    int httpStatus = 401;
    explicit MockFailAiTransport(int status, QString detail)
        : failDetail(std::move(detail)), httpStatus(status) {}

    bool checkHealth(const wv::AiConfig &, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = failDetail;
        return false;
    }
    bool listModels(const wv::AiConfig &, QStringList *, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = failDetail;
        return false;
    }
    wv::AiRawResponse chatCompletion(const wv::AiConfig &, const QString &, const QString &, const QString &,
                                     const QByteArray &, const std::atomic<bool> *) override {
        wv::AiRawResponse r;
        r.ok = false;
        r.httpStatus = httpStatus;
        r.errorDetail = failDetail;
        r.errorCode = (httpStatus == 401) ? QStringLiteral("AI_HTTP_ERROR") : QStringLiteral("AI_TIMEOUT");
        return r;
    }
};

class MockRichAiTransport : public wv::IAiTransport {
public:
    bool checkHealth(const wv::AiConfig &, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = QStringLiteral("ok");
        return true;
    }
    bool listModels(const wv::AiConfig &, QStringList *modelsOut, QString *, const std::atomic<bool> *) override {
        if (modelsOut) *modelsOut = QStringList{QStringLiteral("deepseek-v4-pro")};
        return true;
    }
    wv::AiRawResponse chatCompletion(const wv::AiConfig &, const QString &, const QString &, const QString &,
                                     const QByteArray &, const std::atomic<bool> *) override {
        wv::AiRawResponse r;
        r.ok = true;
        r.httpStatus = 200;
        r.content = QStringLiteral(
            "{\"modules\":[{\"module_id\":\"home\",\"module_name\":\"开始\","
            "\"summary\":\"基础格式\",\"default_category\":\"CAT_INTERACTION\","
            "\"sub_features\":[\"单元格加粗\",\"条件格式规则\"],"
            "\"menu_paths\":[\"开始 > 字体\"],"
            "\"shortcuts\":[\"Ctrl+B\",\"Ctrl+F\"]}],"
            "\"cases\":[{\"case_id\":\"TC-AI-NOACT-01\",\"name\":\"空壳无动作检查\","
            "\"category_id\":\"CAT_INTERACTION\",\"severity\":\"P2\",\"required\":false,"
            "\"steps\":[{\"id\":\"s1\",\"action\":\"capture_frame\"},{\"id\":\"s2\",\"action\":\"assert_frame_not_blank\"}]}]}");
        return r;
    }
};

class FlakyControlProbe : public wv::IControlProbe {
public:
    int calls = 0;
    QString probeName() const override { return QStringLiteral("mock_flaky_probe"); }
    bool isAvailable() const override { return true; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        ++calls;
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        wv::WindowControlTree wn;
        wn.hwndHex = QStringLiteral("0x8100");
        wn.title = QStringLiteral("工作簿1 - Excel");
        const int cnt = (calls == 1) ? 2 : 20;
        for (int i = 0; i < cnt; ++i) {
            wv::ControlNode cn;
            cn.name = QStringLiteral("Button_%1").arg(i);
            cn.role = QStringLiteral("push_button");
            cn.visible = true;
            cn.enabled = true;
            cn.rect = QRect(10 + i * 30, 40, 26, 26);
            wn.controls.append(cn);
        }
        snap.windows.append(wn);
        return snap;
    }
};

} // namespace

class TestReview7Followup : public QObject {
    Q_OBJECT
private slots:
    // Item 1: Ban "no-action PASS" (semantic rule replacing 50ms threshold) & replay fec67e63
    void test1_BanNoActionPassAndReplayFec67e63() {
        // 1a. Functional case with dispatch=NOT_RUN (even duration=250ms & evidence present!) MUST NOT PASS
        wv::CaseResult noAct;
        noAct.caseId = QStringLiteral("TC-DOC-FILE-6244A6");
        noAct.category = wv::CategoryId::Interaction;
        noAct.source = wv::CaseSource::AiPlanned;
        noAct.status = wv::CaseStatus::Pass;
        noAct.dispatchStatus = wv::DispatchStatus::NotRun;
        noAct.verificationStatus = wv::VerificationStatus::Verified;
        noAct.durationMs = 250;
        noAct.assertionsPassed = 2;
        noAct.evidencePaths = QStringList{QStringLiteral("assets/shot.png")};
        noAct.detail = QStringLiteral("Observed 3 alive business process(es) (2 assertion(s) passed)");

        wv::RunResult rr;
        rr.runStatus = wv::RunStatus::Completed;
        rr.cleanupStatus = wv::CleanupStatus::Ok;
        rr.cases.append(noAct);
        const wv::AggregatedSummary sum = wv::ResultAggregator::aggregate(rr);
        QCOMPARE(sum.overallTotal.pass, 0);
        QCOMPARE(sum.overallTotal.dispatchedUnverified, 1);
        QCOMPARE(sum.effectiveVerificationCount, 0);

        // 1b. Replay real Excel HIGH fec67e63 report (if available in scratch; also construct exact mirror)
        const QString scratchFec = QStringLiteral(
            "/home/mecry/.gemini/antigravity-cli/brain/a9e0f768-f910-44ee-b6f3-ecfaf8969d28/scratch/fec67e63_result.json");
        if (QFileInfo(scratchFec).isFile()) {
            QFile f(scratchFec);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QJsonObject rootObj = QJsonDocument::fromJson(f.readAll()).object();
            wv::RunResult loaded;
            QString err;
            QVERIFY2(wv::RunResultLoader::loadFromJson(rootObj, &loaded, &err), qPrintable(err));
            QHash<QString, wv::CaseResult> byId;
            for (const auto &c : loaded.cases) byId.insert(c.caseId, c);
            QVERIFY(byId.contains(QStringLiteral("TC-DOC-FILE-6244A6")));
            QVERIFY(byId.contains(QStringLiteral("TC-DOC-HOME_CELL-D1EAD9")));
            QCOMPARE(wv::toString(byId[QStringLiteral("TC-DOC-FILE-6244A6")].status),
                     QStringLiteral("DISPATCHED_UNVERIFIED"));
            QCOMPARE(wv::toString(byId[QStringLiteral("TC-DOC-HOME_CELL-D1EAD9")].status),
                     QStringLiteral("DISPATCHED_UNVERIFIED"));
            qInfo("REPLAY fec67e63: planned=%d selected=%d pass=%d fail=%d blocked=%d unverified=%d not_supported=%d actual=%s effective=%s",
                  loaded.summary.plannedCount, loaded.summary.selectedCount,
                  loaded.summary.overallTotal.pass, loaded.summary.overallTotal.fail,
                  loaded.summary.overallTotal.blocked, loaded.summary.overallTotal.dispatchedUnverified,
                  loaded.summary.overallTotal.notSupported,
                  qPrintable(loaded.summary.overallTotal.actualExecutionRateText()),
                  qPrintable(loaded.summary.overallTotal.effectiveVerificationRateText()));
            QVERIFY2(loaded.summary.effectiveVerificationCount <= 6,
                     qPrintable(QStringLiteral("Expected <=6 verified PASS after removing no-action PASS, got %1")
                                    .arg(loaded.summary.effectiveVerificationCount)));
        }
    }

    // Item 2: F6 TC-OFF-004 must open sample doc & compare against visual baseline; missing baseline => BLOCKED
    void test2_F6RenderRequiresSampleAndVisualBaseline() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString deb = buildMockDeb(td, QStringLiteral("fu-off-f6"), daemonLauncher(QStringLiteral("fu-off-f6")));
        QVERIFY(!deb.isEmpty());

        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-f6"));
        opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
        opts.readyTimeoutMsOverride = 4000;
        opts.steadySampleMsOverride = 300;
        opts.gracefulExitTimeoutMsOverride = 4000;

        wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
            return new FollowupMockDisplay(wdir);
        });
        const wv::RunOutcome out = runner.run(opts);
        bool foundOff004 = false;
        for (const auto &c : out.result.cases) {
            if (c.caseId == QLatin1String("TC-OFF-004")) {
                foundOff004 = true;
                QCOMPARE(wv::toString(c.status), QStringLiteral("BLOCKED"));
                QVERIFY2(c.reasonCode == QLatin1String("REFERENCE_IMAGE_MISSING")
                             || c.reasonCode == QLatin1String("RENDER_SAMPLE_MISSING"),
                         qPrintable(c.reasonCode));
            }
        }
        QVERIFY(foundOff004);
    }

    // Item 3: winedbg crash dialog => APP_CRASH (NOT DOCUMENT_SAVE_FAILED) + fullscreen root evidence screenshot
    void test3_WineDbgCrashIsAppCrashAndRootScreenshots() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString deb = buildMockDeb(td, QStringLiteral("fu-crash"), daemonLauncher(QStringLiteral("fu-crash")));
        QVERIFY(!deb.isEmpty());

        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-crash"));
        opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
        opts.readyTimeoutMsOverride = 4000;
        opts.steadySampleMsOverride = 300;
        opts.gracefulExitTimeoutMsOverride = 4000;

        wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
            auto *d = new FollowupMockDisplay(wdir);
            d->triggerWineDbgOnSave = true;
            d->mainWindowBlackWhenOccluded = true;
            return d;
        });
        const wv::RunOutcome out = runner.run(opts);
        bool checkedOff001 = false;
        for (const auto &c : out.result.cases) {
            if (c.caseId == QLatin1String("TC-OFF-001")) {
                checkedOff001 = true;
                QCOMPARE(wv::toString(c.status), QStringLiteral("FAIL"));
                QCOMPARE(c.reasonCode, QStringLiteral("APP_CRASH"));
                QVERIFY(!c.evidencePaths.isEmpty());
                // Verify saved save-failure screenshot is fullscreen root (crimson dialog pixels visible, NOT all-black!)
                bool foundNonBlackShot = false;
                for (const QString &rel : c.evidencePaths) {
                    if (!rel.endsWith(QLatin1String(".png"))) continue;
                    const QImage img(out.reportDir + QLatin1Char('/') + rel);
                    if (!img.isNull()) {
                        const auto ba = wv::IDisplayDriver::analyzeBlankness(img);
                        if (ba.valid && !ba.isBlank) foundNonBlackShot = true;
                    }
                }
                QVERIFY2(foundNonBlackShot, "Step evidence screenshot was black (captureWindow instead of root captureScreen!)");
            }
        }
        QVERIFY(checkedOff001);
        QVERIFY(out.result.appCrashed);
    }

    // Item 4: Attribution fixes + SESSION_UNOBSERVABLE + Save-changes exit dialog handling
    void test4_AttributionSessionUnobservableAndSaveDialogExit() {
        // 4a. CLICK_TARGET_NOT_FOUND => FRAMEWORK/TEST_DESIGN (NOT APP)
        const auto clickAttr = wv::FailureAttributor::classifyFailure(
            QStringLiteral("CLICK_TARGET_NOT_FOUND"), QStringLiteral("Target button not located"));
        QVERIFY2(clickAttr.attribution == wv::FailureAttribution::Framework
                     || clickAttr.attribution == wv::FailureAttribution::TestDesign,
                 qPrintable(wv::toString(clickAttr.attribution)));
        QVERIFY(!clickAttr.countAsAppDefect);

        // 4b. Dependency-chain PRECONDITION_NOT_MET => NONE (NOT APP)
        const auto preAttr = wv::FailureAttributor::classifyFailure(
            QStringLiteral("PRECONDITION_NOT_MET"),
            QStringLiteral("Required runtime precondition 'NEW_DOC_OPENED' is not satisfied"));
        QCOMPARE(wv::toString(preAttr.attribution), QStringLiteral("NONE"));
        QVERIFY(!preAttr.countAsAppDefect);

        // 4c. Alive process + no winedbg + exitCode == -1 (even with benign Wine OLE warning) => SESSION_UNOBSERVABLE
        const auto sh = wv::StateKeeper::evaluateSessionHealth(
            true /*bizAlive*/, false /*mapped*/, false /*nonBlank*/,
            QStringLiteral("TC-DOC-01"), QStringLiteral("s1"), QStringLiteral("hotkey"), QJsonObject{},
            300, -1 /*exitCode*/,
            QStringLiteral("0220:err:ole:validate_size buffer overflow - Buffer = 00007F135CCB69E8, size = 8"), 0, 2);
        QCOMPARE(sh.reasonCode, QStringLiteral("SESSION_UNOBSERVABLE"));
        QVERIFY2(sh.attribution != wv::FailureAttribution::App, qPrintable(wv::toString(sh.attribution)));
        QVERIFY(!sh.recordAppCrashDefect);

        // 4c-2. DeepSeek exact 401 format => CONFIG attribution
        const auto auth401 = wv::FailureAttributor::classifyFailure(
            QStringLiteral("AI_UNAVAILABLE"),
            QStringLiteral("AI endpoint https://api.deepseek.com/v1 unavailable (http=401, err=[authentication_error] Authentication Fails)"));
        QCOMPARE(wv::toString(auth401.attribution), QStringLiteral("CONFIG"));

        // 4d. GRACEFUL_EXIT_TIMEOUT with "是否保存更改" dialog => StateKeeper selects Don't Save & exits cleanly!
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString deb = buildMockDeb(td, QStringLiteral("fu-exitdlg"), daemonLauncher(QStringLiteral("fu-exitdlg")));
        QVERIFY(!deb.isEmpty());

        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-exitdlg"));
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.readyTimeoutMsOverride = 4000;
        opts.steadySampleMsOverride = 300;
        opts.gracefulExitTimeoutMsOverride = 5000;

        wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
            auto *d = new FollowupMockDisplay(wdir);
            d->showSavePromptOnClose = true;
            return d;
        });
        const wv::RunOutcome out = runner.run(opts);
        bool base06Pass = false;
        for (const auto &c : out.result.cases) {
            if (c.caseId == QLatin1String("BASE-06")) {
                QCOMPARE(wv::toString(c.status), QStringLiteral("PASS"));
                base06Pass = true;
            }
        }
        QVERIFY(base06Pass);
    }

    // Item 5: Circuit breaker excludes DISPATCHED_UNVERIFIED & NOT_SUPPORTED (replay dc4d80c1!)
    void test5_CircuitBreakerExcludesUnverifiedAndReplayDc4d80c1() {
        wv::RunHealthMonitor mon;
        for (int i = 0; i < 12; ++i) {
            wv::CaseResult cr;
            cr.caseId = QStringLiteral("TC-DOC-UNVER-%1").arg(i);
            cr.status = wv::CaseStatus::DispatchedUnverified;
            cr.reasonCode = QStringLiteral("NO_BUSINESS_ASSERTION");
            cr.durationMs = 30;
            const auto hr = mon.recordCaseOutcome(cr, 1000 + i * 200);
            QVERIFY2(!hr.circuitOpen, qPrintable(hr.triggerReason));
        }
        QVERIFY(!mon.isCircuitOpen());

        const QString scratchDc = QStringLiteral(
            "/home/mecry/.gemini/antigravity-cli/brain/a9e0f768-f910-44ee-b6f3-ecfaf8969d28/scratch/dc4d80c1_result.json");
        if (QFileInfo(scratchDc).isFile()) {
            QFile f(scratchDc);
            QVERIFY(f.open(QIODevice::ReadOnly));
            wv::RunResult loaded;
            QVERIFY(wv::RunResultLoader::loadFromJson(QJsonDocument::fromJson(f.readAll()).object(), &loaded));
            wv::RunHealthMonitor replayMon;
            qint64 t = 1000;
            for (const auto &cr : loaded.cases) {
                if (cr.reasonCode == QLatin1String("RUN_ANOMALY_CIRCUIT_OPEN")) continue;
                const auto hr = replayMon.recordCaseOutcome(cr, t);
                QVERIFY2(!hr.circuitOpen,
                         qPrintable(QStringLiteral("dc4d80c1 replay tripped breaker on %1 (%2): %3")
                                        .arg(cr.caseId, cr.reasonCode, hr.triggerReason)));
                t += 500;
            }
            QVERIFY(!replayMon.isCircuitOpen());
        }
    }

    // Item 6: Case author attaches real business assertions to every executable case, or flags at planning time
    void test6_CaseAuthorAttachesBusinessAssertionsOrMarksPlanNotSupported() {
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(QStringLiteral(WV_SOURCE_DIR "/profiles"));
        QVERIFY(reg.isLoaded());

        wv::AppManifest man;
        man.debPackage = QStringLiteral("microsoft-office-2024");
        wv::CandidateEntry entry;
        entry.entryId = QStringLiteral("microsoft-office-2024-excel");
        entry.displayName = QStringLiteral("Microsoft Excel 2024");
        entry.targetExeRel = QStringLiteral("EXCEL.EXE");

        wv::TestPlan basePlan;
        basePlan.appProfile = QStringLiteral("PROFILE_OFFICE");
        basePlan.intensity = wv::Intensity::High;

        wv::AiConfig cfg;
        cfg.enabled = true;
        cfg.model = QStringLiteral("deepseek-v4-pro");
        wv::AiGateway gw(cfg, std::make_shared<MockRichAiTransport>());

        wv::AiAuthoringOptions aopts;
        aopts.targetMinCasesKnown = 20;
        aopts.intensity = wv::Intensity::High;
        const wv::AiAuthoringResult ar = wv::AppCaseAuthor::authorCasesWithAiDialogue(
            &gw, man, entry, basePlan, reg, aopts);
        QVERIFY(ar.ok);
        QVERIFY(!ar.authoredCases.isEmpty());

        wv::CapabilityReport caps;
        caps.controlTreeUsable = true;
        caps.keytipsAvailable = true;
        const wv::DynamicPlanResolution res = wv::PlanCompiler::resolveDynamicPlan(
            basePlan, ar.authoredCases, caps);

        // Every executable (non-planNotSupported) generated case MUST have BOTH an interactive step AND a business assertion!
        static const QSet<QString> kInteractive = {
            QStringLiteral("click"), QStringLiteral("hotkey"), QStringLiteral("type_text"),
            QStringLiteral("type_unique_token"), QStringLiteral("save_document_to_task_dir"),
            QStringLiteral("close_and_reopen_document"), QStringLiteral("export_secondary_format"),
            QStringLiteral("stress_hotkey_burst"), QStringLiteral("stress_approved_controls"),
            QStringLiteral("resize_window"),
        };
        static const QSet<QString> kHealthOnly = {
            QStringLiteral("assert_business_process_alive"),
            QStringLiteral("assert_window_responsive"),
            QStringLiteral("assert_frame_not_blank"),
        };
        for (const auto &c : res.executableCases) {
            bool hasAct = false;
            bool hasBizAssert = false;
            for (const auto &st : c.steps) {
                if (kInteractive.contains(st.action)) {
                    hasAct = true;
                    if (st.params.value(QLatin1String("require_observable_effect")).toBool(false)
                        || st.params.value(QLatin1String("expect_title_change")).toBool(false)
                        || !st.params.value(QLatin1String("expected_title_regex")).toString().isEmpty()) {
                        hasBizAssert = true;
                    }
                }
                const auto *def = reg.find(st.action);
                if (def && def->isAssertion && !kHealthOnly.contains(st.action)) {
                    hasBizAssert = true;
                }
            }
            QVERIFY2(hasAct && hasBizAssert,
                     qPrintable(QStringLiteral("Executable generated case %1 (%2) lacks interaction(%3) or business assertion(%4)")
                                    .arg(c.caseId, c.name).arg(hasAct).arg(hasBizAssert)));
        }
    }

    // Item 7: AI preflight 401/timeout => PREFLIGHT_BLOCKED (CONFIG/ENV) with 0 expanded BLOCKED cases!
    void test7_AiPreflight401AndTimeoutYieldPreflightBlockedNoExpansion() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString deb = buildMockDeb(td, QStringLiteral("fu-preflight"), daemonLauncher(QStringLiteral("fu-preflight")));
        QVERIFY(!deb.isEmpty());

        // 7a. HTTP 401 -> PREFLIGHT_BLOCKED + CONFIG + 0 expanded BLOCKED cases
        {
            wv::RunOptions opts;
            opts.inputPath = deb;
            opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
            opts.reportBaseDir = td.filePath(QStringLiteral("rep-401"));
            opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
            opts.intensity = wv::Intensity::High;
            opts.aiEnabled = true;
            opts.aiModel = QStringLiteral("deepseek-flash");
            opts.aiConfig.enabled = true;
            opts.aiConfig.model = QStringLiteral("deepseek-flash");
            opts.aiTransportFactory = []() {
                return std::make_shared<MockFailAiTransport>(401, QStringLiteral("HTTP 401 Unauthorized: Invalid API key"));
            };
            wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
                return new FollowupMockDisplay(wdir);
            });
            const wv::RunOutcome out = runner.run(opts);
            QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PREFLIGHT_BLOCKED"));
            QCOMPARE(out.result.cases.size(), 0);
            QVERIFY2(out.result.summary.verdictReason.contains(QLatin1String("CONFIG")),
                     qPrintable(out.result.summary.verdictReason));
        }

        // 7b. Network timeout -> PREFLIGHT_BLOCKED + ENV + 0 expanded BLOCKED cases
        {
            wv::RunOptions opts;
            opts.inputPath = deb;
            opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
            opts.reportBaseDir = td.filePath(QStringLiteral("rep-timeout"));
            opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
            opts.intensity = wv::Intensity::High;
            opts.aiEnabled = true;
            opts.aiModel = QStringLiteral("deepseek-flash");
            opts.aiConfig.enabled = true;
            opts.aiConfig.model = QStringLiteral("deepseek-flash");
            opts.aiTransportFactory = []() {
                return std::make_shared<MockFailAiTransport>(0, QStringLiteral("Connection timed out after 10000 ms"));
            };
            wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
                return new FollowupMockDisplay(wdir);
            });
            const wv::RunOutcome out = runner.run(opts);
            QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PREFLIGHT_BLOCKED"));
            QCOMPARE(out.result.cases.size(), 0);
            QVERIFY2(out.result.summary.verdictReason.contains(QLatin1String("ENV")),
                     qPrintable(out.result.summary.verdictReason));
        }
    }

    // Item 8: F11 effective_wine_path MUST be an absolute executable file path & version MUST NOT be empty
    void test8_F11EffectiveWinePathAbsoluteAndVersionNonEmpty() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString deb = buildMockDeb(
            td, QStringLiteral("fu-winepath"), daemonLauncher(QStringLiteral("fu-winepath")),
            QString(), true /*includeBundledWine*/);
        QVERIFY(!deb.isEmpty());

        wv::PreparedPackage pkg;
        QString err;
        QVERIFY2(wv::PreparedPackage::acquire(deb, &pkg, &err, td.filePath(QStringLiteral("cache"))), qPrintable(err));
        QVERIFY(!pkg.manifest.entries.isEmpty());

        // Create a same-named directory "wine-11.16" in CWD to reproduce the exact bug where
        // QFileInfo("wine-11.16").isExecutable() returned true on a directory!
        const QString oldCwd = QDir::currentPath();
        QVERIFY(QDir().mkpath(td.filePath(QStringLiteral("cwd/wine-11.16"))));
        QVERIFY(QDir::setCurrent(td.filePath(QStringLiteral("cwd"))));

        wv::HostEnvironment hostEnv;
        hostEnv.systemWinePath = QStringLiteral("/usr/bin/wine");
        hostEnv.systemWineVersion = QStringLiteral("wine-5.0.3");
        const wv::EffectiveWineInfo ew = wv::ArchProbe::resolveEffectiveWine(
            pkg.manifest.entries.first(), pkg.readOnlyRootfsDir, {}, hostEnv, false);

        QDir::setCurrent(oldCwd);

        QVERIFY2(ew.winePath.startsWith(QLatin1Char('/')),
                 qPrintable(QStringLiteral("F11 BUG: non-absolute effective_wine_path='%1'").arg(ew.winePath)));
        QVERIFY2(ew.winePath.endsWith(QLatin1String("/wine/bin/wine")),
                 qPrintable(ew.winePath));
        QVERIFY2(!ew.wineVersion.trimmed().isEmpty(), "F11 BUG: effective_wine_version is empty!");
        QVERIFY2(ew.wineVersion.contains(QLatin1String("11.16")), qPrintable(ew.wineVersion));
    }

    // Item 9: F9 ExeHarbor missing user.WINEREPARSE => PACKAGE attribution + orphaned reparse stub detection
    void test9_F9PackageAttributionAndOrphanedReparseAudit() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString deb = buildMockDeb(
            td, QStringLiteral("fu-bundle-pkg"), daemonLauncher(QStringLiteral("fu-bundle-pkg")),
            QStringLiteral("#!/bin/sh\nexit 0\n"), true, true /*includeOrphanReparseStub*/);
        QVERIFY(!deb.isEmpty());

        wv::PreparedPackage pkg;
        QString err;
        QVERIFY2(wv::PreparedPackage::acquire(deb, &pkg, &err, td.filePath(QStringLiteral("cache"))), qPrintable(err));
        QVERIFY2(pkg.xattrReport.health != QLatin1String("OK"),
                 qPrintable(QStringLiteral("F9 BUG: orphaned 0-byte *? stub reported health=%1").arg(pkg.xattrReport.health)));

        const auto attr = wv::FailureAttributor::classifyFailure(
            QStringLiteral("WINE_REPARSE_XATTR_MISSING"),
            QStringLiteral("022c:err:file:resolve_reparse_point failed to read: 没有可用的数据; AppVIsvSubsystems32.dll"));
        QCOMPARE(wv::toString(attr.attribution), QStringLiteral("PACKAGE"));
        QVERIFY(!attr.countAsAppDefect);
    }

    // Item 10: CapabilityProbe retries transient low-control snapshots so 2 -> 20 controls is stabilized!
    void test10_ControlProbeRetriesAndWaitsForDocumentState() {
        int probeCalls = 0;
        wv::RunOptions opts;
        opts.controlProbeFactory = [&probeCalls]() -> wv::IControlProbe * {
            auto *p = new FlakyControlProbe();
            // Share call counter via static/lambda wrapper
            Q_UNUSED(probeCalls);
            return p;
        };
        auto *flakyRaw = new FlakyControlProbe();
        opts.controlProbeFactory = [flakyRaw]() -> wv::IControlProbe * { return flakyRaw; };
        wv::RunSession session(opts, nullptr);
        session.mainWindowReady = true;
        session.mainWindow.windowId = 0x8100;
        session.mainWindow.title = QStringLiteral("工作簿1 - Excel");
        session.mainWindow.geometry = QRect(0, 0, 1280, 800);

        const wv::CapabilityReport cap = wv::CapabilityProbe::probeRuntime(session, nullptr, nullptr);
        QVERIFY2(flakyRaw->calls >= 2, qPrintable(QStringLiteral("Expected retry, got calls=%1").arg(flakyRaw->calls)));
        QVERIFY2(cap.controlTreeControlsCount >= 20,
                 qPrintable(QStringLiteral("Expected >=20 controls after retry, got %1").arg(cap.controlTreeControlsCount)));
        QVERIFY(cap.controlTreeUsable);
    }

    // Item 3+4 regression: waitForCompleteWineBacktrace waits for winedbg --auto to flush Backtrace:
    // instead of returning early on the 1-line "starting debugger..." stub, and minLogOffset prevents
    // post-relaunch cases (like TC-OFF-004 RENDER_SAMPLE_MISSING) from tripping on stale wine_stderr.log!
    void test11_BacktraceWaitFlushesCompleteStackAndRelaunchIgnoresStaleLog() {
        QTemporaryDir td;
        QVERIFY(td.isValid());
        const QString wineLog = td.filePath(QStringLiteral("wine_stderr.log"));
        const QString btLog = td.filePath(QStringLiteral("winedbg_backtrace.log"));

        {
            QFile wf(wineLog);
            QVERIFY(wf.open(QIODevice::WriteOnly | QIODevice::Truncate));
            wf.write("wine: Unhandled page fault on read access to 00000000 at address 705E35E9 (thread 021c), starting debugger...\n");
        }
        const QString stub = wv::StateKeeper::extractWineBacktraceFromLog(wineLog);
        QVERIFY(stub.contains(QLatin1String("starting debugger")));
        QVERIFY(!wv::StateKeeper::hasCompleteWineBacktrace(stub));

        // Simulate winedbg --auto writing full DWARF-4 stack trace 350ms later
        std::thread writer([btLog]() {
            QThread::msleep(350);
            QFile bf(btLog);
            if (bf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                bf.write("Unhandled exception: page fault on read access to 0x00000000 in wow64 32-bit code (0x705e35e9).\n"
                         "Backtrace:\n"
                         "=>0 0x705e35e9 FileDialog_constructor+0xe9 in comdlg32 (0x00e0f100)\n"
                         "  1 0x705d2b80 CDLGCF_CreateInstance+0x20 in comdlg32 (0x00e0f140)\n"
                         "Modules:\n"
                         "Module Address Debug info Name\n");
                bf.flush();
            }
        });
        const QString fullBt = wv::StateKeeper::waitForCompleteWineBacktrace(wineLog, stub, false, 4000, nullptr, 0);
        writer.join();

        QVERIFY2(wv::StateKeeper::hasCompleteWineBacktrace(fullBt), qPrintable(fullBt));
        QVERIFY(fullBt.contains(QLatin1String("FileDialog_constructor+0xe9")));
        QVERIFY(fullBt.contains(QLatin1String("Modules:")));

        // Now simulate tryControlledRelaunch(): rotate winedbg_backtrace.log and advance minLogOffset
        QVERIFY(QFile::rename(btLog, td.filePath(QStringLiteral("winedbg_backtrace_before_relaunch_1.log"))));
        const qint64 relaunchOffset = QFileInfo(wineLog).size();
        const QString staleCheck = wv::StateKeeper::extractWineBacktraceFromLog(wineLog, relaunchOffset);
        QVERIFY2(staleCheck.isEmpty(), qPrintable(QStringLiteral("Stale crash leaked after relaunch: %1").arg(staleCheck)));

        // A genuinely NEW crash appended after relaunchOffset MUST still be detected
        {
            QFile wf(wineLog);
            QVERIFY(wf.open(QIODevice::Append));
            wf.write("wine: Unhandled exception 0x80000100 in thread 0300, starting debugger...\n");
        }
        const QString freshCrash = wv::StateKeeper::extractWineBacktraceFromLog(wineLog, relaunchOffset);
        QVERIFY(freshCrash.contains(QLatin1String("0x80000100")));

        // A real winedbg crash backtrace mentioning "in appvisvsubsystems32" MUST be APP_CRASH (APP),
        // NEVER misclassified as WINE_REPARSE_XATTR_MISSING (PACKAGE)!
        const auto crashDec = wv::StateKeeper::evaluateSessionHealth(
            false, false, false,
            QStringLiteral("TC-OFF-001"), QStringLiteral("s3"), QStringLiteral("save_document_to_task_dir"), {},
            200, -1,
            QStringLiteral("Unhandled exception: page fault\nBacktrace:\n=>0 comdlg32\n  5 0x7488b257 in appvisvsubsystems32 (+0x3b257)"),
            2, 2, false);
        QCOMPARE(crashDec.reasonCode, QStringLiteral("APP_CRASH"));
        QCOMPARE(wv::toString(crashDec.attribution), QStringLiteral("APP"));
        QVERIFY(crashDec.recordAppCrashDefect);
    }

    // Step-1 Office HIGH improvement tests:
    // (a) Passive top-right "登录" titlebar pill in 1280x800 document workspace is destructive (never clicked)
    //     but does NOT poison PrivacyGuard; real login dialog / "密码" STILL blocks!
    // (b) 3-level Office doc path ("开始 > 字体 > 加粗") resolves via office.json keytips_map.
    void test12_TopBarLoginPillPrivacyAndOfficeKeyTipsPathCollapse() {
        // TSV format: level page block par line word left top width height conf text
        // Scaled 2x crop of 1280x235 Ribbon => crop size = 2560x470; "登录" at unscaled (1050, 46)
        const QByteArray docTsv =
            "level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n"
            "5\t1\t1\t1\t1\t1\t2100\t92\t96\t32\t95\t登录\n"
            "5\t1\t2\t1\t1\t1\t100\t120\t80\t28\t95\t开始\n";
        const QList<wv::ControlNode> docNodes = wv::ControlTreeSnapshot::parseTesseractTsv(
            docTsv, QPoint(0, 0), QSize(2560, 470), QStringLiteral("0x100"), 2.0, 0);
        QVERIFY(docNodes.size() >= 2);
        bool sawLoginPill = false;
        for (const auto &n : docNodes) {
            if (n.name == QStringLiteral("登录")) {
                sawLoginPill = true;
                QVERIFY(n.destructive);
                QVERIFY(!n.sensitive);
            }
        }
        QVERIFY(sawLoginPill);

        // Real password/login dialog (compact 420x300 window or "密码" label) MUST still be sensitive!
        const QList<wv::ControlNode> dlgNodes = wv::ControlTreeSnapshot::parseTesseractTsv(
            "level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n"
            "5\t1\t1\t1\t1\t1\t120\t180\t80\t28\t95\t密码\n",
            QPoint(0, 0), QSize(420, 300), QStringLiteral("0x101"), 2.0, 0);
        QVERIFY(!dlgNodes.isEmpty());
        QVERIFY(dlgNodes.first().sensitive);

        // Verify office.json has expanded KeyTips map including 3-level collapsed binding "开始 > 加粗"
        QFile offFile(QStringLiteral(WV_SOURCE_DIR "/profiles/office.json"));
        QVERIFY(offFile.open(QIODevice::ReadOnly));
        const QJsonObject offObj = QJsonDocument::fromJson(offFile.readAll()).object();
        const QJsonObject bindings = offObj.value(QLatin1String("keytips_map")).toObject()
                                         .value(QLatin1String("bindings")).toObject();
        QVERIFY(bindings.contains(QStringLiteral("开始 > 加粗")));
        QVERIFY(bindings.contains(QStringLiteral("文件 > 选项")));
        QVERIFY(bindings.contains(QStringLiteral("公式 > 插入函数")));
    }
};

QTEST_MAIN(TestReview7Followup)
#include "test_review7_followup.moc"
