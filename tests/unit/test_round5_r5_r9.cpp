#include "display/display_driver.h"
#include "engine/test_runner.h"
#include "parity/parity_comparator.h"
#include "regression/regression_pack.h"
#include "spec/requirements_spec.h"
#include "wine_trace/wine_call_index.h"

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

QImage makeFrame(const QColor &accent = QColor(42, 110, 187)) {
    QImage img(520, 340, QImage::Format_RGB32);
    img.fill(QColor(240, 244, 248));
    QPainter p(&img);
    p.fillRect(QRect(0, 0, 520, 36), accent);
    p.fillRect(QRect(30, 80, 140, 40), QColor(180, 210, 240));
    p.fillRect(QRect(260, 80, 140, 40), QColor(190, 230, 195));
    return img;
}

QString buildMockDeb(QTemporaryDir &td, const QString &pkgName, const QString &version = QStringLiteral("1.0.0")) {
    const QString stage = td.filePath(pkgName + QStringLiteral("_stage"));
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin"));

    QFile ctrl(stage + QStringLiteral("/DEBIAN/control"));
    if (!ctrl.open(QIODevice::WriteOnly)) return {};
    ctrl.write(QStringLiteral(
                   "Package: %1\nVersion: %2\nArchitecture: amd64\n"
                   "Maintainer: qa@local\nDescription: Round 5 R5-R9 fixture\n")
                   .arg(pkgName, version).toUtf8());
    ctrl.close();

    const QString binPath = stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin/") + pkgName;
    QFile bin(binPath);
    if (!bin.open(QIODevice::WriteOnly)) return {};
    bin.write(QStringLiteral(
                  "#!/bin/sh\n"
                  "PKG=\"%1\"\n"
                  "CKEY=\"r5b\"\n"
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
                   "[Desktop Entry]\nType=Application\nName=%1\nExec=%2\nCategories=Utility;\n")
                   .arg(pkgName, QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin/") + pkgName)
                   .toUtf8());
    desk.close();

    const QString debPath = td.filePath(pkgName + QStringLiteral("_") + version + QStringLiteral("_amd64.deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

class R5bMockDisplay : public wv::IDisplayDriver {
public:
    QList<QPoint> *clickedPoints = nullptr;

    explicit R5bMockDisplay(QString workDir, QList<QPoint> *pts = nullptr)
        : clickedPoints(pts), m_workDir(std::move(workDir)) {}

    QString driverName() const override { return QStringLiteral("mock_r5b"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("window_control"), QStringLiteral("window_ping"),
                QStringLiteral("keyboard"), QStringLiteral("pointer"), QStringLiteral("visual_match")};
    }
    QString displayName() const override { return QStringLiteral(":96"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { m_running = true; return true; }
    void stop() override { m_running = false; }
    bool isRunning() const override { return m_running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!m_running || m_closed) return {};
        wv::WindowInfo w;
        w.windowId = 0x9600;
        w.pid = ::getpid();
        w.title = (m_clickCount > 0)
            ? QStringLiteral("R5b Dual Button Tool [clicks=%1]").arg(m_clickCount)
            : QStringLiteral("R5b Dual Button Tool");
        w.wmClass = QStringLiteral("r5b.exe");
        w.geometry = QRect(40, 40, 520, 340);
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }

    QImage captureWindow(quint64) override { return makeFrame(); }
    QImage captureScreen() override { return makeFrame(); }
    QImage captureRegion(const QRect &rect) override {
        QImage out(std::max(1, rect.width()), std::max(1, rect.height()), QImage::Format_RGB32);
        out.fill(QColor(238, 242, 248));
        QPainter p(&out);
        p.drawImage(QPoint(40 - rect.x(), 40 - rect.y()), makeFrame());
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
        p.windowId = 0x9699;
        p.pid = ::getpid();
        p.transientFor = 0x9600;
        p.windowType = QStringLiteral("popup_menu");
        p.wmClass = QStringLiteral("r5b.exe");
        p.title = QStringLiteral("File");
        p.menuLabel = QStringLiteral("File");
        p.menuItems = QStringList{QStringLiteral("Status"), QStringLiteral("Exit")};
        p.geometry = QRect(48, 66, 150, 90);
        return {p};
    }

    bool activateWindow(quint64) override { return !m_closed; }
    quint64 activeWindow() override { return m_closed ? 0 : 0x9600; }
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
        m_clickCount += 1;
        if (clickedPoints) clickedPoints->append(QPoint(x, y));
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
    int m_clickCount = 0;
    QList<quint32> m_held;
};

class R5bDualButtonProbe : public wv::IControlProbe {
public:
    QRect btn1Rect = QRect(80, 120, 120, 36);
    QRect btn2Rect = QRect(220, 120, 120, 36);
    bool includeSecond = true;
    bool duplicateFirst = false;

    QString probeName() const override { return QStringLiteral("mock_r5b_probe"); }
    bool isAvailable() const override { return true; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = probeName();
        wv::WindowControlTree wt;
        wt.hwndHex = QStringLiteral("0x9600");
        wt.title = QStringLiteral("R5b Dual Button Tool");
        wt.rect = QRect(40, 40, 520, 340);

        wv::ControlNode b1;
        b1.controlId = QStringLiteral("w0_c0");
        b1.name = QStringLiteral("Ping Action");
        b1.role = QStringLiteral("push_button");
        b1.className = QStringLiteral("Button");
        b1.rect = btn1Rect;
        b1.visible = true;
        b1.enabled = true;
        wt.controls.append(b1);

        if (duplicateFirst) {
            wv::ControlNode b1dup = b1;
            b1dup.controlId = QStringLiteral("w0_c9");
            b1dup.rect = QRect(80, 200, 120, 36);
            wt.controls.append(b1dup);
        }

        if (includeSecond) {
            wv::ControlNode b2;
            b2.controlId = QStringLiteral("w0_c1");
            b2.name = QStringLiteral("Second Action");
            b2.role = QStringLiteral("push_button");
            b2.className = QStringLiteral("Button");
            b2.rect = btn2Rect;
            b2.visible = true;
            b2.enabled = true;
            wt.controls.append(b2);
        }

        snap.windows.append(wt);
        return snap;
    }
};

class R5bMockAi : public wv::IAiTransport {
public:
    QStringList ip2Replies;
    int idx = 0;
    bool checkHealth(const wv::AiConfig &, QString *d, const std::atomic<bool> *) override {
        if (d) *d = QStringLiteral("ok");
        return true;
    }
    wv::AiRawResponse chatCompletion(const wv::AiConfig &, const QString &,
                                     const QString &sys, const QString &,
                                     const QByteArray &pngBytes, const std::atomic<bool> *) override {
        wv::AiRawResponse r;
        r.ok = true;
        r.httpStatus = 200;
        if (sys.contains(QLatin1String("vision capability probe")) && !pngBytes.isEmpty()) {
            QImage probeImg;
            probeImg.loadFromData(pngBytes, "PNG");
            const QString code = probeImg.text(QStringLiteral("wv_probe_code"));
            r.content = QStringLiteral("{\"digits\":\"%1\"}").arg(code);
        } else if (sys.contains(QLatin1String("IP-1"))) {
            r.content = QStringLiteral("{\"suggested_profile_id\":\"PROFILE_UTILITY_TOOL\",\"suggested_login_gate\":\"NONE\",\"candidate_cases\":[]}");
        } else if (sys.contains(QLatin1String("IP-2"))) {
            r.content = (idx < ip2Replies.size()) ? ip2Replies[idx++] : QStringLiteral("{\"done\":true}");
        } else {
            r.content = QStringLiteral("{\"findings\":[]}");
        }
        return r;
    }
};

} // namespace

class TestRound5R5R9 : public QObject {
    Q_OBJECT

private slots:
    void testR5_OfflineGuardCrossAppMismatchAndDualButtonRelocation();
    void testR6_MixedModuleChangesNeverMaskUncoveredModules();
    void testR7_CallRetStackPairingStrictAttributionNoFallbackFill();
    void testR8_NoCrossProductAutoSpecAndVersionOrSourceDrift();
    void testR9_AiLowReplaySemanticRelocationAndSwappedOrderCompare();
};

void TestRound5R5R9::testR5_OfflineGuardCrossAppMismatchAndDualButtonRelocation() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString debA = buildMockDeb(td, QStringLiteral("wv-r5-dual"));
    const QString debOther = buildMockDeb(td, QStringLiteral("other-app"));
    QVERIFY(!debA.isEmpty() && !debOther.isEmpty());

    // 1. Original HIGH run with 2 safe buttons -> archive + approve
    QList<QPoint> origClicks;
    wv::RunOptions origOpts;
    origOpts.inputPath = debA;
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
    origOpts.aiTransportFactory = []() { return std::make_shared<R5bMockAi>(); };
    origOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R5bDualButtonProbe(); };

    wv::TestRunner origRunner([&origClicks](const QString &wdir) -> wv::IDisplayDriver * {
        return new R5bMockDisplay(wdir, &origClicks);
    });
    const wv::RunOutcome origOut = origRunner.run(origOpts);
    QCOMPARE(wv::toString(origOut.result.summary.verdict), QStringLiteral("PASS"));

    const QString repo = td.filePath(QStringLiteral("repo"));
    wv::RegressionArchiveInfo arch;
    QString err;
    QVERIFY2(wv::RegressionPack::archiveRun(origOut.reportDir, repo, {}, &arch, &err), qPrintable(err));
    QVERIFY2(wv::RegressionPack::approveBaseline(repo, arch.archivedRunDir, QStringLiteral("dual"), &err), qPrintable(err));

    // 2a. Zero-dispatch rejection when allow_offline_replay=false
    const QString disabledRecipe = td.filePath(QStringLiteral("disabled_recipe.json"));
    {
        QFile rf(arch.stressRecipePath);
        QVERIFY(rf.open(QIODevice::ReadOnly));
        QJsonObject obj = QJsonDocument::fromJson(rf.readAll()).object();
        obj.insert(QStringLiteral("allow_offline_replay"), false);
        QFile wf(disabledRecipe);
        QVERIFY(wf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        wf.write(QJsonDocument(obj).toJson());
    }
    QList<QPoint> zeroClicks;
    wv::RunOptions badOpts;
    badOpts.inputPath = debA;
    badOpts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    badOpts.reportBaseDir = td.filePath(QStringLiteral("rep-disabled"));
    badOpts.fixedStressReplay = true;
    badOpts.stressRecipePath = disabledRecipe;
    badOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R5bDualButtonProbe(); };
    wv::TestRunner zeroRunner([&zeroClicks](const QString &wdir) -> wv::IDisplayDriver * {
        return new R5bMockDisplay(wdir, &zeroClicks);
    });
    const wv::RunOutcome disOut = zeroRunner.run(badOpts);
    QCOMPARE(wv::toString(disOut.result.runStatus), QStringLiteral("BLOCKED"));
    QCOMPARE(zeroClicks.size(), 0);

    // 2b. Zero-dispatch rejection when recipe is run against wrong app (other-app)
    wv::RunOptions wrongAppOpts = badOpts;
    wrongAppOpts.inputPath = debOther;
    wrongAppOpts.reportBaseDir = td.filePath(QStringLiteral("rep-wrongapp"));
    wrongAppOpts.stressRecipePath = arch.stressRecipePath;
    const wv::RunOutcome wrongAppOut = zeroRunner.run(wrongAppOpts);
    QCOMPARE(wv::toString(wrongAppOut.result.runStatus), QStringLiteral("BLOCKED"));
    QCOMPARE(zeroClicks.size(), 0);

    // 2c. Dual-button moved positions: BOTH buttons MUST be relocated and receive balanced clicks!
    const QRect moved1(100, 210, 120, 36);
    const QRect moved2(340, 210, 120, 36);
    QList<QPoint> replayClicks;
    wv::RunOptions dualOpts;
    dualOpts.inputPath = debA;
    dualOpts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    dualOpts.reportBaseDir = td.filePath(QStringLiteral("rep-dual-moved"));
    dualOpts.fixedStressReplay = true;
    dualOpts.stressRecipePath = arch.stressRecipePath;
    dualOpts.steadySampleMsOverride = 300;
    dualOpts.controlProbeFactory = [=]() -> wv::IControlProbe * {
        auto *p = new R5bDualButtonProbe();
        p->btn1Rect = moved1;
        p->btn2Rect = moved2;
        return p;
    };
    wv::TestRunner dualRunner([&replayClicks](const QString &wdir) -> wv::IDisplayDriver * {
        return new R5bMockDisplay(wdir, &replayClicks);
    });
    const wv::RunOutcome dualOut = dualRunner.run(dualOpts);
    QCOMPARE(wv::toString(dualOut.result.summary.verdict), QStringLiteral("PASS"));
    int hit1 = 0, hit2 = 0;
    for (const QPoint &pt : replayClicks) {
        if (pt == moved1.center()) hit1++;
        else if (pt == moved2.center()) hit2++;
        else QFAIL(qPrintable(QStringLiteral("Unexpected stale click coordinate (%1,%2)").arg(pt.x()).arg(pt.y())));
    }
    QVERIFY2(hit1 >= 15 && hit2 >= 15,
             qPrintable(QStringLiteral("R5 BUG: Dual buttons not both exercised: hit1=%1 hit2=%2").arg(hit1).arg(hit2)));

    // 2d. Missing second button MUST BLOCK (never silently click only button 1!)
    wv::RunOptions missingBtnOpts = dualOpts;
    missingBtnOpts.reportBaseDir = td.filePath(QStringLiteral("rep-missing-btn2"));
    missingBtnOpts.controlProbeFactory = []() -> wv::IControlProbe * {
        auto *p = new R5bDualButtonProbe();
        p->includeSecond = false;
        return p;
    };
    const wv::RunOutcome missOut = zeroRunner.run(missingBtnOpts);
    QVERIFY(missOut.result.summary.verdict != wv::Verdict::Pass);
    QCOMPARE(zeroClicks.size(), 0);
}

void TestRound5R5R9::testR6_MixedModuleChangesNeverMaskUncoveredModules() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString repo = td.filePath(QStringLiteral("repo_r6"));

    const QString utilDir = repo + QStringLiteral("/util-app/main/1.0.0/run-u1");
    QDir().mkpath(utilDir + QStringLiteral("/replay_bundle"));
    {
        QFile cf(utilDir + QStringLiteral("/replay_bundle/wine_calls.jsonl"));
        QVERIFY(cf.open(QIODevice::WriteOnly));
        cf.write("{\"case_id\":\"TC-UTL-002\",\"step_id\":\"s2\",\"process_role\":\"business\","
                 "\"module\":\"user32\",\"api\":\"TrackPopupMenuEx\",\"normalized_outcome\":\"ok\","
                 "\"call_count\":4,\"observation_method\":\"wine_relay_bounded\",\"evidence_status\":\"observed\"}\n");
        QFile sf(utilDir + QStringLiteral("/replay_bundle/stress_recipe.json"));
        QVERIFY(sf.open(QIODevice::WriteOnly));
        sf.write("{\"recipe_id\":\"r-u1\",\"audit_status\":\"approved_fixed_recipe\"}");
        QFile ptr(repo + QStringLiteral("/util-app/main/1.0.0/approved_baseline.json"));
        QVERIFY(ptr.open(QIODevice::WriteOnly));
        ptr.write(QJsonDocument(QJsonObject{
            {"run_id", QStringLiteral("run-u1")},
            {"archived_run_dir", utilDir},
            {"approved_recipe_path", utilDir + QStringLiteral("/replay_bundle/stress_recipe.json")},
            {"approved_recipe_sha256", QStringLiteral("abc123")},
        }).toJson());
    }
    {
        QFile idx(repo + QStringLiteral("/regression_index.json"));
        QVERIFY(idx.open(QIODevice::WriteOnly));
        idx.write(QJsonDocument(QJsonObject{
            {"schema_version", QStringLiteral("0.2")},
            {"runs", QJsonArray{
                QJsonObject{
                    {"app_id", QStringLiteral("util-app")}, {"entry_id", QStringLiteral("main")},
                    {"app_build", QStringLiteral("1.0.0")}, {"run_id", QStringLiteral("run-u1")},
                    {"archived_run_dir", utilDir}, {"verdict", QStringLiteral("PASS")},
                    {"baseline_status", QStringLiteral("approved")},
                    {"has_stress_recipe", true}, {"has_wine_calls", true},
                },
            }},
        }).toJson());
    }

    // Mixed change: user32 (covered) + dwrite (uncovered) -> escalation MUST stay TRUE and report dwrite!
    wv::RegressionSelectionResult sel;
    QVERIFY(wv::WineCallIndex::selectRegressionForChangedFiles(
        repo, QStringList{QStringLiteral("dlls/user32/menu.c"), QStringLiteral("dlls/dwrite/font.c")}, &sel));
    QVERIFY2(sel.escalationRequired, "R6 BUG: Covered user32 masked uncovered dwrite module!");
    const QJsonObject j = sel.toJson();
    QVERIFY2(j.value(QLatin1String("uncovered_modules")).toArray().contains(QStringLiteral("dwrite")),
             "R6 BUG: uncovered_modules must explicitly list dwrite!");
}

void TestRound5R5R9::testR7_CallRetStackPairingStrictAttributionNoFallbackFill() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    const QString logPath = td.filePath(QStringLiteral("wine_r7.log"));
    {
        QFile f(logPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        // Two CreateFileW calls on same thread: 1st returns 00000038 (ok), 2nd returns ffffffff (error),
        // followed by GetTickCount with NO return and NO event windows!
        f.write("10.000:0024:Call kernel32.CreateFileW(L\"a.docx\") ret=00401000\n");
        f.write("10.001:0024:Ret  kernel32.CreateFileW() retval=00000038 ret=00401000\n");
        f.write("10.002:0024:Call kernel32.CreateFileW(L\"b.docx\") ret=00401020\n");
        f.write("10.003:0024:Ret  kernel32.CreateFileW() retval=ffffffff ret=00401020\n");
        f.write("10.004:0024:Call kernel32.GetTickCount() ret=00401040\n");
    }

    QList<wv::WineCallRecord> recs;
    QByteArray jsonl;
    QVERIFY(wv::WineCallIndex::parseWineRelayLog(
        logPath, QString(), true, QStringList{QStringLiteral("kernel32")}, &recs, &jsonl));

    bool sawCreateOk = false, sawCreateErr = false, sawTickUnknown = false;
    for (const auto &r : recs) {
        if (r.api == QLatin1String("CreateFileW") && r.normalizedOutcome == QLatin1String("ok")) sawCreateOk = true;
        if (r.api == QLatin1String("CreateFileW") && r.normalizedOutcome == QLatin1String("error")) sawCreateErr = true;
        if (r.api == QLatin1String("GetTickCount")
            && (r.normalizedOutcome == QLatin1String("unknown_no_ret") || r.normalizedOutcome == QLatin1String("observed_call"))) {
            sawTickUnknown = true;
        }
    }
    QVERIFY2(sawCreateOk, "R7 BUG: First CreateFileW (retval=00000038) not paired as ok!");
    QVERIFY2(sawCreateErr, "R7 BUG: Second CreateFileW (retval=ffffffff) mispaired instead of error!");
    QVERIFY(sawTickUnknown);

    // Only GetTickCount (no event windows -> candidate only, unrelated to file I/O!) MUST NOT link TC-EDIT/TC-PRINT or claim minimal_repro_extracted!
    QList<wv::WineCallRecord> tickOnly;
    wv::WineCallRecord tr;
    tr.module = QStringLiteral("kernel32");
    tr.api = QStringLiteral("GetTickCount");
    tr.evidenceStatus = QStringLiteral("candidate");
    tr.observationMethod = QStringLiteral("wine_relay_bounded");
    tr.callCount = 1;
    tickOnly.append(tr);

    wv::RunResult fakeRun;
    fakeRun.traceEnabled = true;
    wv::TestCaseSpec cEdit, cPrint;
    cEdit.caseId = QStringLiteral("TC-EDIT-001");
    cPrint.caseId = QStringLiteral("TC-PRINT-001");
    fakeRun.plan.cases = {cEdit, cPrint};

    const QJsonObject wt = wv::WineCallIndex::buildWineTestsDocument(fakeRun, tickOnly);
    for (const QJsonValue &tv : wt.value(QLatin1String("tests")).toArray()) {
        const QJsonObject to = tv.toObject();
        QVERIFY2(to.value(QLatin1String("linked_case_ids")).toArray().isEmpty(),
                 "R7 BUG: Unattributed candidate GetTickCount backfilled unrelated TC-EDIT/TC-PRINT cases!");
        QVERIFY2(!to.value(QLatin1String("minimal_repro_extracted")).toBool(),
                 "R7 BUG: Catalog test falsely claimed minimal_repro_extracted=true!");
    }
}

void TestRound5R5R9::testR8_NoCrossProductAutoSpecAndVersionOrSourceDrift() {
    const QString profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");

    // 1. Unrelated product "acme-calculator" using generic PROFILE_UTILITY_TOOL or APP_WPS_WRITER MUST NOT auto-bind utility_fixture or WPS specs!
    wv::AppManifest m;
    m.debPackage = QStringLiteral("acme-calculator");
    m.debVersion = QStringLiteral("1.0.0");
    wv::CandidateEntry e;
    e.entryId = QStringLiteral("acme-calculator");
    e.displayName = QStringLiteral("Acme Calculator");
    e.pe.productName = QStringLiteral("Acme Calculator");
    e.pe.productVersion = QStringLiteral("1.0.0");

    const QString discUtil = wv::RequirementsSpecManager::discoverForEntry(
        profilesDir, m, e, QStringLiteral("PROFILE_UTILITY_TOOL"));
    QVERIFY2(discUtil.isEmpty(),
             qPrintable(QStringLiteral("R8 BUG: acme-calculator auto-bound unrelated spec: %1").arg(discUtil)));

    const QString discWps = wv::RequirementsSpecManager::discoverForEntry(
        profilesDir, m, e, QStringLiteral("APP_WPS_WRITER"));
    QVERIFY2(discWps.isEmpty(),
             qPrintable(QStringLiteral("R8 BUG: acme-calculator auto-bound WPS spec via profile alone: %1").arg(discWps)));

    // 2. Top-level spec version mismatch (22.9.4 vs detected 1.0.0) MUST downgrade wildcard items to pending_review (0 confirmed_covered)!
    wv::ProductRequirementsSpec wpsSpec;
    QString err;
    QVERIFY2(wv::RequirementsSpecManager::loadFromFile(
                 profilesDir + QStringLiteral("/apps/wps/writer/requirements.json"), &wpsSpec, &err),
             qPrintable(err));
    wpsSpec.productVersion = QStringLiteral("22.9.4");

    wv::TestPlan plan;
    QList<wv::ValidationError> errs;
    QString brc, bmsg;
    QVERIFY(wv::PlanCompiler::compile(e, profilesDir, QStringLiteral("PROFILE_OFFICE"),
                                      wv::Intensity::Low, false, QStringLiteral("skip"),
                                      &plan, &errs, &brc, &bmsg));
    const wv::RequirementCoverageSummary cov =
        wv::RequirementsSpecManager::evaluatePlanCoverage(&wpsSpec, plan, m, e);
    QVERIFY(!cov.productVersionMatched);
    QVERIFY2(cov.confirmedCoveredIds.isEmpty(),
             qPrintable(QStringLiteral("R8 BUG: Version mismatch (22.9.4 vs 1.0.0) still counted %1 confirmed_covered!")
                            .arg(cov.confirmedCoveredIds.size())));
    QVERIFY(!cov.pendingReviewIds.isEmpty());
}

void TestRound5R5R9::testR9_AiLowReplaySemanticRelocationAndSwappedOrderCompare() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildMockDeb(td, QStringLiteral("wv-r5-r9"));
    QVERIFY(!deb.isEmpty());

    // 1. Run HIGH #1: propose [assert_window_responsive, click(Ping Action)] and export dynamic LOW profile
    const QString exportedProfile = td.filePath(QStringLiteral("prof_low/apps/r9/exported.json"));
    auto ai1 = std::make_shared<R5bMockAi>();
    ai1->ip2Replies = QStringList{
        QStringLiteral("{\"done\":false,\"case_name\":\"Verify responsiveness\",\"action\":\"assert_window_responsive\",\"severity\":\"P1\"}"),
        QStringLiteral("{\"done\":false,\"case_name\":\"Click Ping Action\",\"action\":\"click\",\"mark_id\":1,\"severity\":\"P2\"}"),
    };

    wv::RunOptions h1Opts;
    h1Opts.inputPath = deb;
    h1Opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    h1Opts.reportBaseDir = td.filePath(QStringLiteral("rep-h1"));
    h1Opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    h1Opts.intensity = wv::Intensity::High;
    h1Opts.aiEnabled = true;
    h1Opts.aiConfig.enabled = true;
    h1Opts.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
    h1Opts.aiConfig.model = QStringLiteral("mock-vlm");
    h1Opts.aiConfig.maxExploreDepth = 2;
    h1Opts.exportDynamicProfilePath = exportedProfile;
    h1Opts.steadySampleMsOverride = 300;
    h1Opts.aiTransportFactory = [ai1]() { return ai1; };
    h1Opts.controlProbeFactory = []() -> wv::IControlProbe * { return new R5bDualButtonProbe(); };

    wv::TestRunner runner1([](const QString &wdir) -> wv::IDisplayDriver * { return new R5bMockDisplay(wdir); });
    const wv::RunOutcome h1Out = runner1.run(h1Opts);
    // Item #1: Standalone ping-only TC-AI-RESP-* is DISPATCHED_UNVERIFIED while interactive TC-AI-CLK-* PASSes -> CONDITIONAL_PASS
    QCOMPARE(wv::toString(h1Out.result.summary.verdict), QStringLiteral("CONDITIONAL_PASS"));
    QCOMPARE(h1Out.result.summary.totalUniqueDefects, 0);

    // 2. Run HIGH #2 with SWAPPED proposal order: [click(Ping Action), assert_window_responsive]
    auto ai2 = std::make_shared<R5bMockAi>();
    ai2->ip2Replies = QStringList{
        QStringLiteral("{\"done\":false,\"case_name\":\"Click Ping Action\",\"action\":\"click\",\"mark_id\":1,\"severity\":\"P2\"}"),
        QStringLiteral("{\"done\":false,\"case_name\":\"Verify responsiveness\",\"action\":\"assert_window_responsive\",\"severity\":\"P1\"}"),
    };
    wv::RunOptions h2Opts = h1Opts;
    h2Opts.reportBaseDir = td.filePath(QStringLiteral("rep-h2"));
    h2Opts.exportDynamicProfilePath.clear();
    h2Opts.aiTransportFactory = [ai2]() { return ai2; };
    const wv::RunOutcome h2Out = runner1.run(h2Opts);
    QCOMPARE(wv::toString(h2Out.result.summary.verdict), QStringLiteral("CONDITIONAL_PASS"));
    QCOMPARE(h2Out.result.summary.totalUniqueDefects, 0);

    // Compare H1 vs H2: every dynamic case MUST match its OWN semantic action (never pair responsive vs click!)
    wv::ComparisonReport cmpSwapped;
    QString err;
    QVERIFY2(wv::ParityComparator::compareRuns(h1Out.reportDir, h2Out.reportDir, {}, &cmpSwapped, &err), qPrintable(err));
    int dynMatched = 0;
    int clkMatchPass = 0;
    for (const auto &c : cmpSwapped.cases) {
        if (c.caseId.startsWith(QLatin1String("TC-AI-"))) {
            dynMatched += 1;
            QVERIFY2(c.ruleComparable,
                     qPrintable(QStringLiteral("R9 BUG: Dynamic case %1 (%2) not rule_comparable: %3")
                                    .arg(c.caseId, c.name, c.ruleDiffs.join(QStringLiteral("; ")))));
            if (c.caseId.startsWith(QLatin1String("TC-AI-CLK-"))) {
                QCOMPARE(c.classification, QStringLiteral("MATCH_PASS"));
                clkMatchPass += 1;
            } else {
                QCOMPARE(c.statusA, QStringLiteral("DISPATCHED_UNVERIFIED"));
                QCOMPARE(c.statusB, QStringLiteral("DISPATCHED_UNVERIFIED"));
            }
        }
    }
    QCOMPARE(dynMatched, 2);
    QCOMPARE(clkMatchPass, 1);

    // 3. Offline LOW replay of exported dynamic profile with Ping Action MOVED from (139,137) to (399,137)!
    const QString profLowDir = td.filePath(QStringLiteral("prof_low"));
    for (const QFileInfo &fi : QDir(QStringLiteral(WV_SOURCE_DIR "/profiles")).entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
        QFile::copy(fi.absoluteFilePath(), profLowDir + QLatin1Char('/') + fi.fileName());
    }
    const QRect movedBtn1(340, 120, 120, 36); // center = (399, 137)
    QList<QPoint> lowClicks;
    wv::RunOptions lowOpts;
    lowOpts.inputPath = deb;
    lowOpts.profilesDir = profLowDir;
    lowOpts.reportBaseDir = td.filePath(QStringLiteral("rep-low-moved"));
    lowOpts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL_DYNAMIC_EXPORT");
    lowOpts.intensity = wv::Intensity::Low;
    lowOpts.aiEnabled = false;
    lowOpts.steadySampleMsOverride = 300;
    lowOpts.controlProbeFactory = [=]() -> wv::IControlProbe * {
        auto *p = new R5bDualButtonProbe();
        p->btn1Rect = movedBtn1;
        return p;
    };
    wv::TestRunner lowRunner([&lowClicks](const QString &wdir) -> wv::IDisplayDriver * {
        return new R5bMockDisplay(wdir, &lowClicks);
    });
    const wv::RunOutcome lowOut = lowRunner.run(lowOpts);
    QCOMPARE(wv::toString(lowOut.result.summary.verdict), QStringLiteral("PASS"));
    QVERIFY(!lowClicks.isEmpty());
    QCOMPARE(lowClicks.first(), movedBtn1.center()); // MUST click relocated (399, 137), NEVER stale (139, 137)!

    // 4. Offline LOW replay when Ping Action is MISSING -> MUST block/skip with 0 clicks (NEVER click stale coords!)
    QList<QPoint> missingClicks;
    wv::RunOptions missOpts = lowOpts;
    missOpts.reportBaseDir = td.filePath(QStringLiteral("rep-low-missing"));
    missOpts.controlProbeFactory = []() -> wv::IControlProbe * {
        auto *p = new R5bDualButtonProbe();
        p->includeSecond = true;
        // Rename button 1 so "Ping Action" no longer exists
        p->btn1Rect = QRect(); // invalid rect => filtered out by control relocation
        return p;
    };
    wv::TestRunner missRunner([&missingClicks](const QString &wdir) -> wv::IDisplayDriver * {
        return new R5bMockDisplay(wdir, &missingClicks);
    });
    const wv::RunOutcome missOut = missRunner.run(missOpts);
    QCOMPARE(missingClicks.size(), 0);
    bool sawNotFoundBlocked = false;
    for (const auto &c : missOut.result.cases) {
        if (c.caseId.startsWith(QLatin1String("TC-AI-CLK-"))
            && c.status == wv::CaseStatus::Blocked
            && c.reasonCode == QLatin1String("CLICK_TARGET_NOT_FOUND")) {
            sawNotFoundBlocked = true;
        }
    }
    QVERIFY2(sawNotFoundBlocked, "R9 BUG: Missing semantic click target did not block with CLICK_TARGET_NOT_FOUND!");
}

QTEST_MAIN(TestRound5R5R9)
#include "test_round5_r5_r9.moc"
