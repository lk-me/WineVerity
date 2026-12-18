#include "display/display_driver.h"
#include "engine/test_runner.h"
#include "parity/parity_comparator.h"
#include "plan/plan_compiler.h"
#include "regression/regression_pack.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPainter>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include <unistd.h>

namespace {

QImage makePanelFrame() {
    QImage img(520, 340, QImage::Format_RGB32);
    img.fill(QColor(240, 244, 248));
    QPainter p(&img);
    p.fillRect(QRect(0, 0, 520, 36), QColor(36, 98, 176));
    p.fillRect(QRect(24, 60, 180, 48), QColor(200, 218, 238));
    p.fillRect(QRect(260, 180, 210, 96), QColor(218, 235, 220));
    return img;
}

QString buildP3Deb(QTemporaryDir &td, const QString &pkgName) {
    const QString stage = td.filePath(pkgName + QStringLiteral("_stage"));
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin"));

    QFile ctrl(stage + QStringLiteral("/DEBIAN/control"));
    if (!ctrl.open(QIODevice::WriteOnly)) return {};
    ctrl.write(QStringLiteral(
                   "Package: %1\nVersion: 2.3.4\nArchitecture: amd64\n"
                   "Maintainer: test@local\nDescription: Phase 3 Regression Fixture\n")
                   .arg(pkgName).toUtf8());
    ctrl.close();

    const QString binPath = stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin/") + pkgName;
    QFile bin(binPath);
    if (!bin.open(QIODevice::WriteOnly)) return {};
    bin.write(QStringLiteral(
                  "#!/bin/sh\n"
                  "PKG=\"%1\"\n"
                  "CKEY=\"p3mock\"\n"
                  "APP_ROOT=\"/opt/exeharbor-apps/%1\"\n"
                  "TEMPLATE=\"/opt/exeharbor-apps/%1/template\"\n"
                  "exec python3 -c 'import os, signal, time, sys\n"
                  "stop = os.path.join(os.environ.get(\"WV_TASK_FILES_DIR\", \"/tmp\"), \"mock_exit\")\n"
                  "signal.signal(signal.SIGTERM, lambda s, f: sys.exit(0))\n"
                  "for _ in range(1200):\n"
                  "    if os.path.exists(stop): sys.exit(0)\n"
                  "    time.sleep(0.05)\n"
                  "'\n").arg(pkgName).toUtf8());
    bin.close();
    QFile::setPermissions(binPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                                       | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                                       | QFileDevice::ReadOther | QFileDevice::ExeOther);

    QFile desk(stage + QStringLiteral("/usr/share/applications/") + pkgName + QStringLiteral(".desktop"));
    if (!desk.open(QIODevice::WriteOnly)) return {};
    desk.write(QStringLiteral(
                   "[Desktop Entry]\nType=Application\nName=P3 Utility\nExec=%1\nCategories=Utility;\n")
                   .arg(QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin/") + pkgName)
                   .toUtf8());
    desk.close();

    const QString debPath = td.filePath(pkgName + QStringLiteral("_2.3.4_amd64.deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

class P3MockDisplay : public wv::IDisplayDriver {
public:
    QList<QPoint> *clickedPointsSink = nullptr;

    explicit P3MockDisplay(QString workDir, QList<QPoint> *sink = nullptr)
        : clickedPointsSink(sink), m_workDir(std::move(workDir)) {}

    QString driverName() const override { return QStringLiteral("mock_p3"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("window_control"), QStringLiteral("window_ping"),
                QStringLiteral("keyboard"), QStringLiteral("pointer"), QStringLiteral("visual_match")};
    }
    QString displayName() const override { return QStringLiteral(":93"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { m_running = true; return true; }
    void stop() override { m_running = false; }
    bool isRunning() const override { return m_running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!m_running || m_closed) return {};
        wv::WindowInfo w;
        w.windowId = 0x9300;
        w.pid = ::getpid();
        w.title = QStringLiteral("P3 Utility Fixture");
        w.wmClass = QStringLiteral("p3fixture.exe");
        w.geometry = QRect(40, 40, 520, 340);
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }

    QImage captureWindow(quint64) override { return makePanelFrame(); }
    QImage captureScreen() override { return makePanelFrame(); }
    QImage captureRegion(const QRect &rect) override {
        QImage out(std::max(1, rect.width()), std::max(1, rect.height()), QImage::Format_RGB32);
        out.fill(QColor(238, 242, 248));
        QPainter p(&out);
        p.drawImage(QPoint(40 - rect.x(), 40 - rect.y()), makePanelFrame());
        if (m_menuOpen) {
            const QRect pop = QRect(48 - rect.x(), 66 - rect.y(), 150, 90);
            p.fillRect(pop, QColor(32, 92, 170));
            p.fillRect(pop.adjusted(6, 6, -6, -45), QColor(248, 248, 250));
        }
        return out;
    }

    bool supportsPopupObservation() const override { return true; }
    QList<wv::PopupWindowInfo> listOverrideRedirectPopups() override {
        if (!m_menuOpen) return {};
        wv::PopupWindowInfo p;
        p.windowId = 0x9399;
        p.pid = ::getpid();
        p.transientFor = 0x9300;
        p.windowType = QStringLiteral("popup_menu");
        p.wmClass = QStringLiteral("p3fixture.exe");
        p.title = QStringLiteral("File");
        p.menuLabel = QStringLiteral("File");
        p.menuItems = QStringList{QStringLiteral("Status"), QStringLiteral("Exit")};
        p.geometry = QRect(48, 66, 150, 90);
        return {p};
    }

    bool activateWindow(quint64) override { return !m_closed; }
    quint64 activeWindow() override { return m_closed ? 0 : 0x9300; }
    bool closeWindow(quint64) override {
        m_closed = true;
        const QString stopFile = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/mock_exit"));
        QFile f(stopFile);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write("exit");
        return true;
    }
    bool pingWindow(quint64, int, int *rttMsOut) override {
        if (rttMsOut) *rttMsOut = 3;
        return !m_closed;
    }
    bool sendClick(int x, int y, int) override {
        if (clickedPointsSink) clickedPointsSink->append(QPoint(x, y));
        return true;
    }
    bool sendKeySym(quint32 ks) override {
        if (ks == 0xff1b) m_menuOpen = false;
        return true;
    }
    bool sendKeyDown(quint32 ks) override {
        m_held.append(ks);
        if (m_held.contains(0xffe9) && (ks == 'f' || ks == 'F')) m_menuOpen = true;
        if (ks == 0xff1b) m_menuOpen = false;
        return true;
    }
    bool sendKeyUp(quint32 ks) override { m_held.removeAll(ks); return true; }
    void releaseAllKeys() override { m_held.clear(); }

private:
    QString m_workDir;
    bool m_running = false;
    bool m_closed = false;
    bool m_menuOpen = false;
    QList<quint32> m_held;
};

class P3MockProbe : public wv::IControlProbe {
public:
    QRect buttonRect = QRect(80, 120, 120, 36);
    QString probeName() const override { return QStringLiteral("mock_p3_probe"); }
    bool isAvailable() const override { return true; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = probeName();
        wv::WindowControlTree wt;
        wt.hwndHex = QStringLiteral("0x9300");
        wt.title = QStringLiteral("P3 Utility Fixture");
        wt.rect = QRect(40, 40, 520, 340);

        wv::ControlNode btn;
        btn.controlId = QStringLiteral("w0_c0");
        btn.name = QStringLiteral("Ping Action");
        btn.role = QStringLiteral("push_button");
        btn.className = QStringLiteral("Button");
        btn.rect = buttonRect;
        btn.visible = true;
        btn.enabled = true;
        wt.controls.append(btn);
        snap.windows.append(wt);
        return snap;
    }
};

class P3MockAi : public wv::IAiTransport {
public:
    bool checkHealth(const wv::AiConfig &, QString *d, const std::atomic<bool> *) override {
        if (d) *d = QStringLiteral("ok");
        return true;
    }
    wv::AiRawResponse chatCompletion(const wv::AiConfig &, const QString &,
                                     const QString &sys, const QString &,
                                     const QByteArray &, const std::atomic<bool> *) override {
        wv::AiRawResponse r;
        r.ok = true;
        r.httpStatus = 200;
        if (sys.contains(QLatin1String("IP-1"))) {
            r.content = QStringLiteral("{\"suggested_profile_id\":\"PROFILE_UTILITY_TOOL\",\"suggested_login_gate\":\"NONE\",\"candidate_cases\":[]}");
        } else {
            r.content = QStringLiteral("{\"done\":true}");
        }
        return r;
    }
};

} // namespace

class TestPhase3RegressionPack : public QObject {
    Q_OBJECT

private slots:
    void testArchiveProtectApprovedBaselineAndRejectInvalidPromotion();
    void testOfflineFixedStressReplayRelocatesSemanticTargetAndCompares();
};

void TestPhase3RegressionPack::testArchiveProtectApprovedBaselineAndRejectInvalidPromotion() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildP3Deb(td, QStringLiteral("wv-p3-util"));
    QVERIFY(!deb.isEmpty());

    // 1. Run HIGH mode to generate regression_manifest.json + stress_recipe.json + stress_result.json
    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports"));
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.intensity = wv::Intensity::High;
    opts.aiEnabled = true;
    opts.aiConfig.enabled = true;
    opts.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
    opts.aiConfig.model = QStringLiteral("mock-vlm");
    opts.aiConfig.maxExploreDepth = 1;
    opts.steadySampleMsOverride = 300;
    opts.aiTransportFactory = []() { return std::make_shared<P3MockAi>(); };
    opts.controlProbeFactory = []() -> wv::IControlProbe * { return new P3MockProbe(); };

    wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
        return new P3MockDisplay(wdir);
    });
    const wv::RunOutcome out1 = runner.run(opts);
    QVERIFY(out1.published);
    QCOMPARE(wv::toString(out1.result.summary.verdict), QStringLiteral("PASS"));

    const QString manifestFile = out1.reportDir + QStringLiteral("/replay_bundle/regression_manifest.json");
    const QString recipeFile = out1.reportDir + QStringLiteral("/replay_bundle/stress_recipe.json");
    const QString stressResFile = out1.reportDir + QStringLiteral("/replay_bundle/stress_result.json");
    QVERIFY(QFileInfo(manifestFile).isFile());
    QVERIFY(QFileInfo(recipeFile).isFile());
    QVERIFY(QFileInfo(stressResFile).isFile());

    // Verify stress_recipe.json stores semantic targets (name/role/class_name), NOT absolute x/y
    {
        QFile rf(recipeFile);
        QVERIFY(rf.open(QIODevice::ReadOnly));
        const QJsonObject ro = QJsonDocument::fromJson(rf.readAll()).object();
        QCOMPARE(ro.value(QLatin1String("audit_status")).toString(), QStringLiteral("candidate_stress_recipe"));
        QCOMPARE(ro.value(QLatin1String("ai_generation_forbidden")).toBool(), true);
        const QJsonArray steps = ro.value(QLatin1String("steps")).toArray();
        QCOMPARE(steps.size(), 1);
        const QJsonArray targets = steps[0].toObject().value(QLatin1String("semantic_targets")).toArray();
        QVERIFY(!targets.isEmpty());
        QCOMPARE(targets[0].toObject().value(QLatin1String("name")).toString(), QStringLiteral("Ping Action"));
        QVERIFY(!targets[0].toObject().contains(QLatin1String("x")));
    }

    // 2. Archive into per-app versioned repo and explicitly approve baseline
    const QString repoRoot = td.filePath(QStringLiteral("regression_repo"));
    wv::RegressionArchiveInfo arch1;
    QString err;
    QVERIFY2(wv::RegressionPack::archiveRun(out1.reportDir, repoRoot, {}, &arch1, &err), qPrintable(err));
    QVERIFY(arch1.archivedRunDir.contains(QStringLiteral("/wv-p3-util/")));
    QVERIFY(arch1.archivedRunDir.contains(QStringLiteral("/2.3.4/")));
    QCOMPARE(arch1.baselineStatus, QStringLiteral("candidate"));
    QVERIFY(!arch1.preservedExistingApprovedBaseline);

    QVERIFY2(wv::RegressionPack::approveBaseline(repoRoot, arch1.archivedRunDir, QStringLiteral("Verified baseline"), &err),
             qPrintable(err));

    // 3. Archive a second (diagnostic trace) run -> MUST preserve existing approved baseline, AND approveBaseline MUST reject trace run!
    wv::RunOptions traceOpts = opts;
    traceOpts.traceWineApi = true;
    traceOpts.traceModules = QStringList{QStringLiteral("user32")};
    traceOpts.intentionalChanges = QStringList{QStringLiteral("diagnostic_relay_trace")};
    const wv::RunOutcome out2 = runner.run(traceOpts);
    QVERIFY(out2.published);

    wv::RegressionArchiveInfo arch2;
    QVERIFY2(wv::RegressionPack::archiveRun(out2.reportDir, repoRoot, traceOpts.intentionalChanges, &arch2, &err),
             qPrintable(err));
    QVERIFY(arch2.preservedExistingApprovedBaseline);
    QCOMPARE(arch2.existingApprovedRunId, arch1.runId);
    QCOMPARE(arch2.baselineStatus, QStringLiteral("candidate"));

    // Trace run MUST NOT be promoted to normal approved performance baseline!
    QVERIFY(!wv::RegressionPack::approveBaseline(repoRoot, arch2.archivedRunDir, QStringLiteral("should fail"), &err));
    QVERIFY(err.contains(QLatin1String("trace_enabled")));

    // Compare normal vs diagnostic trace -> performanceComparable MUST be false!
    wv::ComparisonReport cmp;
    QVERIFY2(wv::ParityComparator::compareRuns(out1.reportDir, out2.reportDir, {}, &cmp, &err), qPrintable(err));
    QVERIFY(!cmp.performanceComparable);
    QVERIFY(cmp.performanceNonComparableReason.contains(QLatin1String("DIAGNOSTIC_TRACE_TIMING_EXCLUDED")));
}

void TestPhase3RegressionPack::testOfflineFixedStressReplayRelocatesSemanticTargetAndCompares() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildP3Deb(td, QStringLiteral("wv-p3-replay"));
    QVERIFY(!deb.isEmpty());

    // Step 1: Produce an audited stress_recipe.json with button at (80, 120, 120, 36) -> center (140, 138)
    wv::RunOptions origOpts;
    origOpts.inputPath = deb;
    origOpts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    origOpts.reportBaseDir = td.filePath(QStringLiteral("rep-orig"));
    origOpts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    origOpts.intensity = wv::Intensity::High;
    origOpts.aiEnabled = true;
    origOpts.aiConfig.enabled = true;
    origOpts.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
    origOpts.aiConfig.model = QStringLiteral("mock-vlm");
    origOpts.aiConfig.maxExploreDepth = 1;
    origOpts.steadySampleMsOverride = 300;
    origOpts.aiTransportFactory = []() { return std::make_shared<P3MockAi>(); };
    origOpts.controlProbeFactory = []() -> wv::IControlProbe * {
        auto *p = new P3MockProbe();
        p->buttonRect = QRect(80, 120, 120, 36);
        return p;
    };

    wv::TestRunner origRunner([](const QString &wdir) -> wv::IDisplayDriver * {
        return new P3MockDisplay(wdir);
    });
    const wv::RunOutcome origOut = origRunner.run(origOpts);
    QVERIFY(origOut.published);
    const QString repo = td.filePath(QStringLiteral("repo-replay"));
    wv::RegressionArchiveInfo archOrig;
    QString archErr;
    QVERIFY2(wv::RegressionPack::archiveRun(origOut.reportDir, repo, {}, &archOrig, &archErr), qPrintable(archErr));
    QVERIFY2(wv::RegressionPack::approveBaseline(repo, archOrig.archivedRunDir, QStringLiteral("approve for replay"), &archErr), qPrintable(archErr));
    const QString recipePath = archOrig.stressRecipePath;
    QVERIFY(QFileInfo(recipePath).isFile());

    // Step 2: Offline FixedStressReplay with AI OFF and button MOVED to (300, 222, 120, 36) -> center (360, 240)!
    QList<QPoint> replayedClicks;
    wv::RunOptions replayOpts;
    replayOpts.inputPath = deb;
    replayOpts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    replayOpts.reportBaseDir = td.filePath(QStringLiteral("rep-replay"));
    replayOpts.fixedStressReplay = true;
    replayOpts.stressRecipePath = recipePath;
    replayOpts.aiEnabled = false; // Completely offline!
    replayOpts.steadySampleMsOverride = 300;
    replayOpts.controlProbeFactory = []() -> wv::IControlProbe * {
        auto *p = new P3MockProbe();
        p->buttonRect = QRect(300, 222, 120, 36); // Relocated control!
        return p;
    };

    wv::TestRunner replayRunner2([&replayedClicks](const QString &wdir) -> wv::IDisplayDriver * {
        return new P3MockDisplay(wdir, &replayedClicks);
    });
    const wv::RunOutcome repOut = replayRunner2.run(replayOpts);
    QVERIFY(repOut.published);
    QCOMPARE(repOut.result.executionMode, QStringLiteral("fixed_stress_replay"));
    QCOMPARE(wv::toString(repOut.result.summary.verdict), QStringLiteral("PASS"));
    QVERIFY(repOut.result.aiExploration.isEmpty()); // ZERO new AI actions generated!
    QVERIFY(!repOut.result.stressStepResults.isEmpty());
    QVERIFY(repOut.result.stressStepResults[0].toObject().value(QLatin1String("dispatched_count")).toInt() >= 15);
    QVERIFY(!replayedClicks.isEmpty());
    const QPoint expectedNewCenter = QRect(300, 222, 120, 36).center();
    for (const QPoint &pt : replayedClicks) {
        QCOMPARE(pt, expectedNewCenter); // Relocated by semantic descriptor, NOT old (80, 120, 120, 36).center()!
    }

    // Verify LOW/HIGH standard contract remained completely intact: HIGH without AI is STILL blocked!
    wv::CandidateEntry dummyEntry;
    dummyEntry.entryId = QStringLiteral("main");
    wv::TestPlan dummyPlan;
    QList<wv::ValidationError> dummyErrs;
    QString brc, bmsg;
    QVERIFY(!wv::PlanCompiler::compile(
        dummyEntry, QStringLiteral(WV_SOURCE_DIR "/profiles"), QStringLiteral("PROFILE_UTILITY_TOOL"),
        wv::Intensity::High, false, QStringLiteral("skip"), &dummyPlan, &dummyErrs, &brc, &bmsg));
    QCOMPARE(brc, QStringLiteral("AI_MODEL_REQUIRED_FOR_HIGH"));

    // Compare original HIGH run vs offline FixedStressReplay run (TC-UTL-004 comparable & MATCH_PASS!)
    wv::ComparisonReport cmp;
    QString cmpErr;
    QVERIFY2(wv::ParityComparator::compareRuns(archOrig.archivedRunDir, repOut.reportDir,
                                               td.filePath(QStringLiteral("cmp")), &cmp, &cmpErr,
                                               false, QStringList{QStringLiteral("TC-UTL-004")}),
             qPrintable(cmpErr));
    QVERIFY2(cmp.regressionGatePassed, qPrintable(cmp.regressionGateReason));
    QVERIFY(cmp.firstDivergenceCaseId.isEmpty());
}

QTEST_MAIN(TestPhase3RegressionPack)
#include "test_phase3_regression_pack.moc"
