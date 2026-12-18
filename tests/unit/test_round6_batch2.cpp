#include "ai/ai_gateway.h"
#include "analyzer/package_analyzer.h"
#include "display/display_driver.h"
#include "engine/test_runner.h"
#include "probe/control_probe.h"
#include "regression/regression_pack.h"
#include "spec/requirements_spec.h"
#include "wine_trace/wine_call_index.h"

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
#include <QTemporaryDir>
#include <QThread>
#include <QtTest>

#include <unistd.h>

namespace {

QImage makeFrame(const QColor &accent = QColor(42, 110, 187)) {
    QImage img(520, 340, QImage::Format_RGB32);
    img.fill(QColor(238, 242, 248));
    QPainter p(&img);
    p.fillRect(QRect(20, 20, 480, 40), accent);
    p.fillRect(QRect(40, 100, 120, 36), QColor(34, 139, 34));
    return img;
}

QString buildMockDeb(QTemporaryDir &td, const QString &pkgName,
                     const QString &version = QStringLiteral("1.0.0")) {
    const QString stage = td.filePath(QStringLiteral("stage-") + pkgName + QLatin1Char('-') + version);
    const QString appRoot = stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName;
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(appRoot + QStringLiteral("/bin"));

    QFile ctrl(stage + QStringLiteral("/DEBIAN/control"));
    if (!ctrl.open(QIODevice::WriteOnly)) return {};
    ctrl.write(QStringLiteral(
                   "Package: %1\nVersion: %2\nArchitecture: amd64\n"
                   "Maintainer: QA <qa@wv.local>\nDescription: Round 6 batch 2 fixture\n")
                   .arg(pkgName, version).toUtf8());
    ctrl.close();

    const QString binPath = appRoot + QStringLiteral("/bin/") + pkgName;
    QFile bin(binPath);
    if (!bin.open(QIODevice::WriteOnly)) return {};
    bin.write(QStringLiteral(
                  "#!/bin/sh\n"
                  "PKG=\"%1\"\n"
                  "CKEY=\"r6b2\"\n"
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

    const QString debPath = td.filePath(pkgName + QLatin1Char('_') + version + QStringLiteral("_amd64.deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

class R6b2MockDisplay : public wv::IDisplayDriver {
public:
    QString baseTitle = QStringLiteral("R6b2 App");
    QString currentTitle = QStringLiteral("R6b2 App");
    bool windowSupportsPing = true;
    bool clickUpdatesTitle = false;
    int firstClickDelayMs = 0;
    int firstHotkeyDelayMs = 0;
    QVector<qint64> *clickStartTimesMs = nullptr;
    QVector<qint64> *hotkeyStartTimesMs = nullptr;

    explicit R6b2MockDisplay(QString workDir) : m_workDir(std::move(workDir)) {}

    QString driverName() const override { return QStringLiteral("mock_r6b2"); }
    QStringList capabilities() const override {
        QStringList caps{QStringLiteral("display_capture"), QStringLiteral("window_match"),
                         QStringLiteral("window_control"), QStringLiteral("keyboard"),
                         QStringLiteral("pointer"), QStringLiteral("visual_match")};
        if (windowSupportsPing) caps.append(QStringLiteral("window_ping"));
        return caps;
    }
    QString displayName() const override { return QStringLiteral(":98"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { m_running = true; return true; }
    void stop() override { m_running = false; }
    bool isRunning() const override { return m_running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!m_running || m_closed) return {};
        wv::WindowInfo w;
        w.windowId = 0x9800;
        w.pid = ::getpid();
        w.title = currentTitle;
        w.wmClass = QStringLiteral("r6b2.exe");
        w.geometry = QRect(40, 40, 520, 340);
        w.supportsPing = windowSupportsPing;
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
        p.windowId = 0x9899;
        p.pid = ::getpid();
        p.transientFor = 0x9800;
        p.windowType = QStringLiteral("popup_menu");
        p.wmClass = QStringLiteral("r6b2.exe");
        p.title = QStringLiteral("File");
        p.menuLabel = QStringLiteral("File");
        p.menuItems = QStringList{QStringLiteral("Status"), QStringLiteral("Exit")};
        p.geometry = QRect(48, 66, 150, 90);
        return {p};
    }

    bool activateWindow(quint64) override { return !m_closed; }
    quint64 activeWindow() override { return m_closed ? 0 : 0x9800; }
    bool closeWindow(quint64) override {
        m_closed = true;
        const QString stopFile = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/mock_exit"));
        QFile f(stopFile);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write("exit");
        return true;
    }
    bool pingWindow(quint64, int, int *rttMsOut) override {
        if (!windowSupportsPing) return false;
        if (rttMsOut) *rttMsOut = 3;
        return !m_closed;
    }
    bool sendClick(int, int, int) override {
        if (!m_clickClock.isValid()) m_clickClock.start();
        if (clickStartTimesMs) clickStartTimesMs->append(m_clickClock.elapsed());
        m_clickCount += 1;
        if (m_clickCount == 1 && firstClickDelayMs > 0) {
            QThread::msleep(static_cast<unsigned long>(firstClickDelayMs));
        }
        if (clickUpdatesTitle) {
            currentTitle = QStringLiteral("%1 [clicks=%2]").arg(baseTitle).arg(m_clickCount);
        }
        return true;
    }
    bool sendKeySym(quint32 ks) override {
        if (ks == 0xff1b) m_menuOpen = false;
        return true;
    }
    bool sendKeyDown(quint32 ks) override {
        m_held.append(ks);
        const bool alt = m_held.contains(0xffe9);
        const bool ctrl = m_held.contains(0xffe3);
        if (alt && (ks == 'f' || ks == 'F')) {
            m_menuOpen = true;
        } else if (ks == 0xff1b) {
            m_menuOpen = false;
        } else if (ctrl && (ks == 'b' || ks == 'B' || ks == 'i' || ks == 'I' || ks == 'u' || ks == 'U')) {
            if (!m_hkClock.isValid()) m_hkClock.start();
            if (hotkeyStartTimesMs) hotkeyStartTimesMs->append(m_hkClock.elapsed());
            m_hkCount += 1;
            if (m_hkCount == 1 && firstHotkeyDelayMs > 0) {
                QThread::msleep(static_cast<unsigned long>(firstHotkeyDelayMs));
            }
        }
        return true;
    }
    bool sendKeyUp(quint32 ks) override { m_held.removeAll(ks); return true; }
    void releaseAllKeys() override { m_held.clear(); }
    bool sendText(const QString &, quint64, const std::atomic<bool> *) override { return true; }

private:
    QString m_workDir;
    bool m_running = false;
    bool m_closed = false;
    bool m_menuOpen = false;
    int m_clickCount = 0;
    int m_hkCount = 0;
    QElapsedTimer m_clickClock;
    QElapsedTimer m_hkClock;
    QList<quint32> m_held;
};

class R6b2SingleBtnProbe : public wv::IControlProbe {
public:
    QRect btnRect{80, 120, 120, 36};
    QString probeName() const override { return QStringLiteral("mock_r6b2_probe"); }
    bool isAvailable() const override { return true; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = probeName();
        wv::WindowControlTree wt;
        wt.hwndHex = QStringLiteral("0x9800");
        wt.title = QStringLiteral("R6b2 App");
        wt.rect = QRect(40, 40, 520, 340);

        wv::ControlNode b1;
        b1.controlId = QStringLiteral("c1");
        b1.role = QStringLiteral("push_button");
        b1.name = QStringLiteral("Ping Action");
        b1.className = QStringLiteral("Button");
        b1.rect = btnRect;
        b1.visible = true;
        b1.enabled = true;
        wt.controls.append(b1);

        snap.windows.append(wt);
        return snap;
    }
};

class R6b2MockAi : public wv::IAiTransport {
public:
    QStringList ip2Replies;
    int idx = 0;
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
        } else if (sys.contains(QLatin1String("IP-2"))) {
            r.content = (idx < ip2Replies.size()) ? ip2Replies[idx++] : QStringLiteral("{\"done\":true}");
        } else {
            r.content = QStringLiteral("{\"findings\":[]}");
        }
        return r;
    }
};

QString writeSignedRecipe(const QString &path, const QJsonObject &baseObj) {
    wv::StressRecipe rec;
    QString err;
    if (!wv::StressRecipe::fromJson(baseObj, &rec, &err)) return {};
    rec.recipeSha256 = rec.computeCanonicalSha256();
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    f.write(QJsonDocument(rec.toJson(true)).toJson(QJsonDocument::Indented));
    return rec.recipeSha256;
}

} // namespace

class TestRound6Batch2 : public QObject {
    Q_OBJECT
private slots:
    void testR3_SlowDriverNoBurstAndSingleDispatchRate();
    void testR6_CorruptEmptyRecipeEscalatesAndGitRenameIncludesOldModule();
    void testR7_PerApiAttributionNoCrossCaseBleedAndUnalignedClockCandidate();
    void testR8_SyncPrecondVersionNewReqAndExplicitSpecIdentity();
    void testR9_NoOpClickFailsEffectAssertionAndSkippedPingUnknown();
};

void TestRound6Batch2::testR3_SlowDriverNoBurstAndSingleDispatchRate() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildMockDeb(td, QStringLiteral("wv-r6-r3"));
    QVERIFY(!deb.isEmpty());

    // 3a. 10 Hz control clicks with slow first dispatch (190 ms) -> MUST NOT fire back-to-back burst (<80ms gap)!
    const QString recClick = td.filePath(QStringLiteral("rec_click_10hz.json"));
    const QJsonObject clickObj = QJsonDocument::fromJson(R"({
      "schema_version": "0.2", "artifact_type": "stress_recipe",
      "recipe_id": "RECIPE-R3-SLOW-CLK", "app_id": "wv-r6-r3", "entry_id": "wv-r6-r3",
      "app_build": "1.0.0", "app_profile": "PROFILE_UTILITY_TOOL", "source_run_id": "src-r3",
      "audit_status": "approved_fixed_recipe", "allow_offline_replay": true, "ai_generation_forbidden": true,
      "seed": "42", "setup_preconditions": ["APP_BUSINESS_READY"], "cleanup_policy": {},
      "steps": [{
        "case_id": "TC-UTL-004", "case_name": "10Hz slow click", "step_id": "s1",
        "action": "stress_approved_controls", "severity": "P0", "required": false,
        "preconditions": ["APP_BUSINESS_READY"],
        "semantic_targets": [{"name": "Ping Action", "role": "push_button", "class_name": "Button"}],
        "combos": [], "rate_hz": 10, "duration_ms": 1000, "planned_count": 10, "min_required_count": 5,
        "min_load_ratio": 0.5, "cooldown_observe_ms": 500, "stop_on_focus_loss": true,
        "post_stress_assertions": [
          {"id": "s2", "action": "assert_business_process_alive", "timeout_ms": 3000},
          {"id": "s3", "action": "assert_window_responsive", "timeout_ms": 5000}
        ]
      }]
    })").object();
    QVERIFY(!writeSignedRecipe(recClick, clickObj).isEmpty());

    QVector<qint64> clickStarts;
    {
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-r3-slow-click"));
        opts.fixedStressReplay = true;
        opts.stressRecipePath = recClick;
        opts.steadySampleMsOverride = 300;
        opts.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b2SingleBtnProbe(); };
        wv::TestRunner runner([&clickStarts](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new R6b2MockDisplay(wd);
            d->firstClickDelayMs = 190;
            d->clickStartTimesMs = &clickStarts;
            return d;
        });
        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QVERIFY(clickStarts.size() >= 5);
        for (int i = 1; i < clickStarts.size(); ++i) {
            const qint64 gap = clickStarts[i] - clickStarts[i - 1];
            QVERIFY2(gap >= 80,
                     qPrintable(QStringLiteral("R3 BUG: Back-to-back click burst after 190ms delay! gap[%1]=%2 ms")
                                    .arg(i).arg(gap)));
        }
        const QJsonObject st = out.result.stressStepResults[0].toObject();
        QVERIFY2(st.value(QLatin1String("skipped_late_slots")).toInt() >= 1,
                 "R3 BUG: Expected at least 1 expired slot skipped after 190ms delay");
        QVERIFY2(st.value(QLatin1String("min_interval_ms")).toInt() >= 80,
                 qPrintable(QStringLiteral("R3 BUG: min_interval_ms=%1 < 80")
                                .arg(st.value(QLatin1String("min_interval_ms")).toInt())));
    }

    // 3b. 10 Hz hotkey burst with slow first dispatch (190 ms) -> MUST NOT fire back-to-back burst!
    const QString recHk = td.filePath(QStringLiteral("rec_hk_10hz.json"));
    const QJsonObject hkObj = QJsonDocument::fromJson(R"({
      "schema_version": "0.2", "artifact_type": "stress_recipe",
      "recipe_id": "RECIPE-R3-SLOW-HK", "app_id": "wv-r6-r3", "entry_id": "wv-r6-r3",
      "app_build": "1.0.0", "app_profile": "PROFILE_UTILITY_TOOL", "source_run_id": "src-r3-hk",
      "audit_status": "approved_fixed_recipe", "allow_offline_replay": true, "ai_generation_forbidden": true,
      "seed": "43", "setup_preconditions": ["APP_BUSINESS_READY"], "cleanup_policy": {},
      "steps": [{
        "case_id": "TC-OFF-005", "case_name": "10Hz slow hotkey", "step_id": "s1",
        "action": "stress_hotkey_burst", "severity": "P0", "required": false,
        "preconditions": ["APP_BUSINESS_READY"],
        "semantic_targets": [], "combos": [["Ctrl", "B"], ["Ctrl", "I"]],
        "rate_hz": 10, "duration_ms": 1000, "planned_count": 10, "min_required_count": 5,
        "min_load_ratio": 0.5, "cooldown_observe_ms": 500, "stop_on_focus_loss": true,
        "post_stress_assertions": [
          {"id": "s2", "action": "assert_business_process_alive", "timeout_ms": 3000},
          {"id": "s3", "action": "assert_window_responsive", "timeout_ms": 5000}
        ]
      }]
    })").object();
    QVERIFY(!writeSignedRecipe(recHk, hkObj).isEmpty());

    QVector<qint64> hkStarts;
    {
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-r3-slow-hk"));
        opts.fixedStressReplay = true;
        opts.stressRecipePath = recHk;
        opts.steadySampleMsOverride = 300;
        wv::TestRunner runner([&hkStarts](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new R6b2MockDisplay(wd);
            d->firstHotkeyDelayMs = 190;
            d->hotkeyStartTimesMs = &hkStarts;
            return d;
        });
        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        QVERIFY(hkStarts.size() >= 5);
        for (int i = 1; i < hkStarts.size(); ++i) {
            const qint64 gap = hkStarts[i] - hkStarts[i - 1];
            QVERIFY2(gap >= 80,
                     qPrintable(QStringLiteral("R3 BUG: Back-to-back hotkey burst after 190ms delay! gap[%1]=%2 ms")
                                    .arg(i).arg(gap)));
        }
    }

    // 3c. Single dispatch (1 Hz x 1000 ms) taking 62 ms -> actual_rate_hz MUST NOT report 16.13 Hz!
    const QString rec1Hz = td.filePath(QStringLiteral("rec_1hz.json"));
    const QJsonObject oneObj = QJsonDocument::fromJson(R"({
      "schema_version": "0.2", "artifact_type": "stress_recipe",
      "recipe_id": "RECIPE-R3-1HZ", "app_id": "wv-r6-r3", "entry_id": "wv-r6-r3",
      "app_build": "1.0.0", "app_profile": "PROFILE_UTILITY_TOOL", "source_run_id": "src-r3-1",
      "audit_status": "approved_fixed_recipe", "allow_offline_replay": true, "ai_generation_forbidden": true,
      "seed": "44", "setup_preconditions": ["APP_BUSINESS_READY"], "cleanup_policy": {},
      "steps": [{
        "case_id": "TC-UTL-004", "case_name": "1Hz single", "step_id": "s1",
        "action": "stress_approved_controls", "severity": "P0", "required": false,
        "preconditions": ["APP_BUSINESS_READY"],
        "semantic_targets": [{"name": "Ping Action", "role": "push_button", "class_name": "Button"}],
        "combos": [], "rate_hz": 1, "duration_ms": 1000, "planned_count": 1, "min_required_count": 1,
        "min_load_ratio": 0.5, "cooldown_observe_ms": 500, "stop_on_focus_loss": true,
        "post_stress_assertions": [
          {"id": "s2", "action": "assert_business_process_alive", "timeout_ms": 3000},
          {"id": "s3", "action": "assert_window_responsive", "timeout_ms": 5000}
        ]
      }]
    })").object();
    QVERIFY(!writeSignedRecipe(rec1Hz, oneObj).isEmpty());
    {
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-r3-1hz"));
        opts.fixedStressReplay = true;
        opts.stressRecipePath = rec1Hz;
        opts.steadySampleMsOverride = 300;
        opts.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b2SingleBtnProbe(); };
        wv::TestRunner runner([](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new R6b2MockDisplay(wd);
            d->firstClickDelayMs = 62;
            return d;
        });
        const wv::RunOutcome out = runner.run(opts);
        QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
        const QJsonObject st = out.result.stressStepResults[0].toObject();
        QCOMPARE(st.value(QLatin1String("dispatched_count")).toInt(), 1);
        const double rate = st.value(QLatin1String("actual_rate_hz")).toDouble();
        QVERIFY2(rate <= 1.25,
                 qPrintable(QStringLiteral("R3 BUG: Single 1Hz dispatch reported distorted rate=%1 Hz!").arg(rate)));
        QVERIFY2(!st.value(QLatin1String("has_adjacent_interval")).toBool(true),
                 "R3 BUG: Single dispatch must report has_adjacent_interval=false");
        QVERIFY(st.value(QLatin1String("observation_window_ms")).toInt() >= 1000);
    }
}

void TestRound6Batch2::testR6_CorruptEmptyRecipeEscalatesAndGitRenameIncludesOldModule() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString repo = td.filePath(QStringLiteral("repo"));
    const QString runDir = repo + QStringLiteral("/util-app/main/1.0.0/run-1");
    QDir().mkpath(runDir + QStringLiteral("/replay_bundle"));

    // Confirmed user32 diagnostic record
    {
        QFile cf(runDir + QStringLiteral("/replay_bundle/wine_calls.jsonl"));
        QVERIFY(cf.open(QIODevice::WriteOnly));
        cf.write("{\"case_id\":\"TC-UTL-002\",\"step_id\":\"s1\",\"process_role\":\"business\","
                 "\"module\":\"user32\",\"api\":\"TrackPopupMenuEx\",\"normalized_outcome\":\"ok\","
                 "\"call_count\":2,\"observation_method\":\"wine_relay_bounded\",\"evidence_status\":\"observed\"}\n");
    }
    const QString recPath = runDir + QStringLiteral("/replay_bundle/stress_recipe.json");
    {
        QFile ptr(repo + QStringLiteral("/util-app/main/1.0.0/approved_baseline.json"));
        QVERIFY(ptr.open(QIODevice::WriteOnly));
        ptr.write(QJsonDocument(QJsonObject{
            {"schema_version", QStringLiteral("0.2")},
            {"app_id", QStringLiteral("util-app")},
            {"entry_id", QStringLiteral("main")},
            {"app_build", QStringLiteral("1.0.0")},
            {"run_id", QStringLiteral("run-1")},
            {"archived_run_dir", runDir},
            {"verdict", QStringLiteral("PASS")},
            {"approved_recipe_path", recPath},
        }).toJson());
    }
    {
        QFile idx(repo + QStringLiteral("/regression_index.json"));
        QVERIFY(idx.open(QIODevice::WriteOnly));
        idx.write(QJsonDocument(QJsonObject{
            {"schema_version", QStringLiteral("0.2")},
            {"runs", QJsonArray{QJsonObject{
                {"app_id", QStringLiteral("util-app")}, {"entry_id", QStringLiteral("main")},
                {"app_build", QStringLiteral("1.0.0")}, {"run_id", QStringLiteral("run-1")},
                {"archived_run_dir", runDir}, {"verdict", QStringLiteral("PASS")},
            }}},
        }).toJson());
    }

    // 6a-1. Truncated/corrupt stress_recipe.json -> MUST escalate and select 0 baselines!
    {
        QFile sf(recPath);
        QVERIFY(sf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        sf.write("{\"schema_version\":\"0.2\",\"steps\":[");
        sf.close();

        wv::RegressionSelectionResult sel;
        QVERIFY(wv::WineCallIndex::selectRegressionForChangedFiles(
            repo, QStringList{QStringLiteral("dlls/user32/menu.c")}, &sel));
        QVERIFY2(sel.escalationRequired, "R6 BUG: Truncated stress_recipe.json did not trigger escalation!");
        QCOMPARE(sel.selectedApprovedBaselines.size(), 0);
        QCOMPARE(sel.stressRecipesToReplay.size(), 0);
    }

    // 6a-2. Empty steps[] in stress_recipe.json -> MUST escalate and select 0 baselines!
    {
        QFile sf(recPath);
        QVERIFY(sf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        sf.write("{\"schema_version\":\"0.2\",\"recipe_id\":\"r1\",\"app_id\":\"util-app\",\"entry_id\":\"main\","
                 "\"app_build\":\"1.0.0\",\"audit_status\":\"approved_fixed_recipe\","
                 "\"allow_offline_replay\":true,\"ai_generation_forbidden\":true,\"steps\":[]}");
        sf.close();

        wv::RegressionSelectionResult sel;
        QVERIFY(wv::WineCallIndex::selectRegressionForChangedFiles(
            repo, QStringList{QStringLiteral("dlls/user32/menu.c")}, &sel));
        QVERIFY2(sel.escalationRequired, "R6 BUG: Empty-steps stress_recipe.json did not trigger escalation!");
        QCOMPARE(sel.selectedApprovedBaselines.size(), 0);
    }

    // 6b. Cross-module git rename dlls/dwrite/fixture.c -> dlls/user32/fixture.c MUST report BOTH paths!
    const QString gitDir = td.filePath(QStringLiteral("wine_git"));
    QDir().mkpath(gitDir + QStringLiteral("/dlls/dwrite"));
    QDir().mkpath(gitDir + QStringLiteral("/dlls/user32"));
    auto git = [&](const QStringList &args) {
        QProcess p;
        p.setWorkingDirectory(gitDir);
        p.start(QStringLiteral("git"), args);
        QVERIFY(p.waitForStarted(3000) && p.waitForFinished(10000));
        QVERIFY2(p.exitCode() == 0, qPrintable(QString::fromUtf8(p.readAllStandardError())));
    };
    git({QStringLiteral("init")});
    git({QStringLiteral("config"), QStringLiteral("user.email"), QStringLiteral("qa@wv.local")});
    git({QStringLiteral("config"), QStringLiteral("user.name"), QStringLiteral("QA")});
    {
        QFile f(gitDir + QStringLiteral("/dlls/dwrite/fixture.c"));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("int dwrite_font_helper(void) { return 42; }\n");
    }
    git({QStringLiteral("add"), QStringLiteral("dlls/dwrite/fixture.c")});
    git({QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("init")});
    git({QStringLiteral("mv"), QStringLiteral("dlls/dwrite/fixture.c"), QStringLiteral("dlls/user32/fixture.c")});
    git({QStringLiteral("commit"), QStringLiteral("-m"), QStringLiteral("move across module")});

    QStringList changed;
    QString gerr;
    QVERIFY2(wv::WineCallIndex::collectChangedFilesFromGit(gitDir, QStringLiteral("HEAD~1..HEAD"), &changed, &gerr),
             qPrintable(gerr));
    QVERIFY2(changed.contains(QStringLiteral("dlls/dwrite/fixture.c")),
             qPrintable(QStringLiteral("R6 BUG: Git rename dropped old path dlls/dwrite/fixture.c! got=[%1]")
                            .arg(changed.join(QStringLiteral(", ")))));
    QVERIFY(changed.contains(QStringLiteral("dlls/user32/fixture.c")));
}

void TestRound6Batch2::testR7_PerApiAttributionNoCrossCaseBleedAndUnalignedClockCandidate() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    // 7a. Same module (kernel32): TC-DOC calls CreateFileW, TC-CLOCK calls ONLY GetTickCount
    const QString evPath = td.filePath(QStringLiteral("events.jsonl"));
    {
        QFile ef(evPath);
        QVERIFY(ef.open(QIODevice::WriteOnly));
        ef.write("{\"ts\":\"2026-12-17T01:00:00.000Z\",\"case_id\":\"TC-DOC\",\"step_id\":\"s1\",\"mono_ms\":2079000100,\"start_mono_ms\":2079000000,\"end_mono_ms\":2079000500}\n");
        ef.write("{\"ts\":\"2026-12-17T01:00:01.000Z\",\"case_id\":\"TC-CLOCK\",\"step_id\":\"s1\",\"mono_ms\":2079001100,\"start_mono_ms\":2079001000,\"end_mono_ms\":2079001500}\n");
    }
    const QString logPath = td.filePath(QStringLiteral("relay_mixed.log"));
    {
        QFile lf(logPath);
        QVERIFY(lf.open(QIODevice::WriteOnly));
        lf.write("2079000.020:0024:Call kernel32.CreateFileW(L\"C:\\\\doc.docx\") ret=00401000\n");
        lf.write("2079000.025:0024:Ret  kernel32.CreateFileW() retval=00000038 ret=00401000\n");
        lf.write("2079000.040:0024:Call kernel32.CreateFileW(L\"C:\\\\missing.docx\") ret=00401010\n");
        lf.write("2079000.045:0024:Ret  kernel32.CreateFileW() retval=ffffffff ret=00401010\n");
        lf.write("2079001.050:0098:Call kernel32.GetTickCount() ret=00402000\n");
        lf.write("2079001.055:0098:Ret  kernel32.GetTickCount() retval=00001234 ret=00402000\n");
    }

    QList<wv::WineCallRecord> recs;
    QByteArray jsonl;
    wv::RelayParseStats stats;
    QVERIFY(wv::WineCallIndex::parseWineRelayLog(
        logPath, evPath, true, QStringList{QStringLiteral("kernel32")}, &recs, &jsonl, nullptr, &stats));
    QVERIFY(stats.monotonicClockAligned);

    wv::RunResult run;
    run.traceEnabled = true;
    run.appName = QStringLiteral("doc-app");
    run.entryId = QStringLiteral("main");
    wv::TestCaseSpec cDoc;
    cDoc.caseId = QStringLiteral("TC-DOC");
    cDoc.requirementIds = QStringList{QStringLiteral("REQ-DOC")};
    wv::TestCaseSpec cClk;
    cClk.caseId = QStringLiteral("TC-CLOCK");
    cClk.requirementIds = QStringList{QStringLiteral("REQ-CLOCK")};
    run.plan.cases = {cDoc, cClk};

    const QJsonObject wt = wv::WineCallIndex::buildWineTestsDocument(run, recs, {}, {}, &stats);
    const QJsonArray tests = wt.value(QLatin1String("tests")).toArray();
    QCOMPARE(tests.size(), 1);
    const QJsonObject t0 = tests[0].toObject();
    QStringList linkedCases, linkedReqs;
    for (const QJsonValue &v : t0.value(QLatin1String("linked_case_ids")).toArray()) linkedCases.append(v.toString());
    for (const QJsonValue &v : t0.value(QLatin1String("linked_requirement_ids")).toArray()) linkedReqs.append(v.toString());
    QVERIFY(linkedCases.contains(QStringLiteral("TC-DOC")));
    QVERIFY2(!linkedCases.contains(QStringLiteral("TC-CLOCK")),
             qPrintable(QStringLiteral("R7 BUG: Unrelated GetTickCount case TC-CLOCK bled into file test! cases=[%1]")
                            .arg(linkedCases.join(QStringLiteral(", ")))));
    QVERIFY(linkedReqs.contains(QStringLiteral("REQ-DOC")));
    QVERIFY2(!linkedReqs.contains(QStringLiteral("REQ-CLOCK")),
             "R7 BUG: Unrelated REQ-CLOCK bled into file test!");

    // 7b. Clock mismatch (monotonic_clock_aligned == false) MUST keep all calls as "candidate", NEVER "observed"!
    const QString unalignedLog = td.filePath(QStringLiteral("relay_unaligned.log"));
    {
        QFile lf(unalignedLog);
        QVERIFY(lf.open(QIODevice::WriteOnly));
        lf.write("0.020:0024:Call kernel32.CreateFileW(L\"C:\\\\doc.docx\") ret=00401000\n");
        lf.write("0.025:0024:Ret  kernel32.CreateFileW() retval=00000038 ret=00401000\n");
        lf.write("1.020:0024:Call kernel32.ReadFile(00000038) ret=00401020\n");
        lf.write("1.025:0024:Ret  kernel32.ReadFile() retval=00000001 ret=00401020\n");
    }
    QList<wv::WineCallRecord> unRecs;
    QByteArray unJsonl;
    wv::RelayParseStats unStats;
    QVERIFY(wv::WineCallIndex::parseWineRelayLog(
        unalignedLog, evPath, true, QStringList{QStringLiteral("kernel32")}, &unRecs, &unJsonl, nullptr, &unStats));
    QVERIFY(!unStats.monotonicClockAligned);
    QVERIFY(!unRecs.isEmpty());
    for (const auto &r : unRecs) {
        QVERIFY2(r.evidenceStatus == QLatin1String("candidate"),
                 qPrintable(QStringLiteral("R7 BUG: Unaligned clock call %1 was marked '%2' instead of 'candidate'!")
                                .arg(r.api, r.evidenceStatus)));
    }
}

void TestRound6Batch2::testR8_SyncPrecondVersionNewReqAndExplicitSpecIdentity() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    const QString doc1 = td.filePath(QStringLiteral("doc_v1.md"));
    {
        QFile f(doc1);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("# Office Fixture Guide\n版本: 1.0.0\n\n"
                "### [P0] 新建保存关闭重开回读中文文档\n"
                "- 适用版本: 1.0.0\n"
                "- 前置: APP_BUSINESS_READY\n"
                "- 操作: Ctrl+N 新建、Ctrl+S 保存、Ctrl+W 关闭、Ctrl+O 重开\n"
                "- 预期: 磁盘与编辑器均包含唯一标记\n\n"
                "### [P2] 导出 PDF 文档\n"
                "- 适用版本: 1.0.0\n"
                "- 操作: Ctrl+E 导出 PDF\n"
                "- 预期: 导出有效 %PDF- 文件\n");
    }
    wv::ProductRequirementsSpec baseSpec;
    QString err;
    QVERIFY2(wv::RequirementsSpecManager::extractFromProductDoc(
                 doc1, QStringLiteral("wv-pilot-office"), QStringLiteral("wv-pilot-office"),
                 QStringLiteral("Office Fixture"), QStringLiteral("PROFILE_OFFICE"),
                 QStringLiteral("standard"), QStringLiteral("zh-CN"), QStringLiteral("i386"),
                 &baseSpec, &err), qPrintable(err));
    for (auto &r : baseSpec.requirements) r.reviewStatus = wv::ReviewStatus::Confirmed;

    // 8a-1. Change ONLY precondition -> MUST affect requirement 0!
    const QString docPre = td.filePath(QStringLiteral("doc_pre.md"));
    {
        QFile f(docPre);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("# Office Fixture Guide\n版本: 1.0.0\n\n"
                "### [P0] 新建保存关闭重开回读中文文档\n"
                "- 适用版本: 1.0.0\n"
                "- 前置: OFFLINE_OR_LOGGED_IN\n"
                "- 操作: Ctrl+N 新建、Ctrl+S 保存、Ctrl+W 关闭、Ctrl+O 重开\n"
                "- 预期: 磁盘与编辑器均包含唯一标记\n\n"
                "### [P2] 导出 PDF 文档\n"
                "- 适用版本: 1.0.0\n"
                "- 操作: Ctrl+E 导出 PDF\n"
                "- 预期: 导出有效 %PDF- 文件\n");
    }
    {
        wv::ProductRequirementsSpec upd;
        QStringList aff;
        QVERIFY2(wv::RequirementsSpecManager::detectDocOrVersionChanges(baseSpec, docPre, {}, &upd, &aff, &err), qPrintable(err));
        QCOMPARE(aff.size(), 1);
        QCOMPARE(wv::toString(upd.requirements[0].reviewStatus), QStringLiteral("pending_review"));
        QCOMPARE(wv::toString(upd.requirements[1].reviewStatus), QStringLiteral("confirmed"));
    }

    // 8a-2. Change ONLY applicable_versions -> MUST affect requirement 0!
    const QString docVer = td.filePath(QStringLiteral("doc_ver.md"));
    {
        QFile f(docVer);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("# Office Fixture Guide\n版本: 1.0.0\n\n"
                "### [P0] 新建保存关闭重开回读中文文档\n"
                "- 适用版本: 2.0.*\n"
                "- 前置: APP_BUSINESS_READY\n"
                "- 操作: Ctrl+N 新建、Ctrl+S 保存、Ctrl+W 关闭、Ctrl+O 重开\n"
                "- 预期: 磁盘与编辑器均包含唯一标记\n\n"
                "### [P2] 导出 PDF 文档\n"
                "- 适用版本: 1.0.0\n"
                "- 操作: Ctrl+E 导出 PDF\n"
                "- 预期: 导出有效 %PDF- 文件\n");
    }
    {
        wv::ProductRequirementsSpec upd;
        QStringList aff;
        QVERIFY2(wv::RequirementsSpecManager::detectDocOrVersionChanges(baseSpec, docVer, {}, &upd, &aff, &err), qPrintable(err));
        QCOMPARE(aff.size(), 1);
        QCOMPARE(wv::toString(upd.requirements[0].reviewStatus), QStringLiteral("pending_review"));
    }

    // 8a-3. Add brand-new P0 section -> MUST append new requirement as pending_review & report affected_count == 1!
    const QString docNew = td.filePath(QStringLiteral("doc_new.md"));
    {
        QFile f(docNew);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("# Office Fixture Guide\n版本: 1.0.0\n\n"
                "### [P0] 新建保存关闭重开回读中文文档\n"
                "- 适用版本: 1.0.0\n"
                "- 前置: APP_BUSINESS_READY\n"
                "- 操作: Ctrl+N 新建、Ctrl+S 保存、Ctrl+W 关闭、Ctrl+O 重开\n"
                "- 预期: 磁盘与编辑器均包含唯一标记\n\n"
                "### [P2] 导出 PDF 文档\n"
                "- 适用版本: 1.0.0\n"
                "- 操作: Ctrl+E 导出 PDF\n"
                "- 预期: 导出有效 %PDF- 文件\n\n"
                "### [P0] 插入图片并保存\n"
                "- 适用版本: 1.0.0\n"
                "- 操作: 插入 PNG 图片并保存\n"
                "- 预期: 重新打开后图片仍完整显示\n");
    }
    {
        wv::ProductRequirementsSpec upd;
        QStringList aff;
        QVERIFY2(wv::RequirementsSpecManager::detectDocOrVersionChanges(baseSpec, docNew, {}, &upd, &aff, &err), qPrintable(err));
        QCOMPARE(aff.size(), 1);
        QCOMPARE(upd.requirements.size(), 3);
        QCOMPARE(wv::toString(upd.requirements[2].reviewStatus), QStringLiteral("pending_review"));
    }

    // 8b. Explicitly passing utility_fixture spec against unrelated acme-calculator -> MUST yield 0 confirmed_covered!
    const QString debAcme = buildMockDeb(td, QStringLiteral("acme-calculator"));
    wv::AppManifest acmeMan;
    QVERIFY2(wv::PackageAnalyzer::analyze(debAcme, &acmeMan, &err), qPrintable(err));
    wv::TestPlan acmePlan;
    QList<wv::ValidationError> verrs;
    QString brc, bmsg;
    QVERIFY2(wv::PlanCompiler::compile(
                 acmeMan.entries.first(), QStringLiteral(WV_SOURCE_DIR "/profiles"),
                 QStringLiteral("PROFILE_UTILITY_TOOL"), wv::Intensity::Low, false, QStringLiteral("skip"),
                 &acmePlan, &verrs, &brc, &bmsg), qPrintable(bmsg));
    wv::ProductRequirementsSpec utilSpec;
    QVERIFY2(wv::RequirementsSpecManager::loadFromFile(
                 QStringLiteral(WV_SOURCE_DIR "/profiles/apps/utility_fixture/main/requirements.json"),
                 &utilSpec, &err), qPrintable(err));
    const wv::RequirementCoverageSummary cov = wv::RequirementsSpecManager::evaluatePlanCoverage(
        &utilSpec, acmePlan, acmeMan, acmeMan.entries.first());
    QVERIFY2(cov.confirmedCoveredIds.isEmpty(),
             qPrintable(QStringLiteral("R8 BUG: Explicit wrong-product spec gave confirmed_covered=[%1] on acme-calculator!")
                            .arg(cov.confirmedCoveredIds.join(QStringLiteral(", ")))));
}

void TestRound6Batch2::testR9_NoOpClickFailsEffectAssertionAndSkippedPingUnknown() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildMockDeb(td, QStringLiteral("wv-r6-r9"));
    QVERIFY(!deb.isEmpty());

    // 9a. HIGH run where Ping Action increments window title -> exports LOW dynamic profile with observable effect check
    const QString profLow = td.filePath(QStringLiteral("prof_low"));
    QDir().mkpath(profLow);
    for (const QFileInfo &fi : QDir(QStringLiteral(WV_SOURCE_DIR "/profiles")).entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
        QFile::copy(fi.absoluteFilePath(), profLow + QLatin1Char('/') + fi.fileName());
    }
    const QString expPath = profLow + QStringLiteral("/apps/r6/exported.json");

    auto ai = std::make_shared<R6b2MockAi>();
    ai->ip2Replies = QStringList{
        QStringLiteral("{\"done\":false,\"case_name\":\"Click Ping Action\",\"action\":\"click\",\"mark_id\":1,\"severity\":\"P2\"}"),
    };
    wv::RunOptions hOpts;
    hOpts.inputPath = deb;
    hOpts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    hOpts.reportBaseDir = td.filePath(QStringLiteral("rep-r9-high"));
    hOpts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    hOpts.intensity = wv::Intensity::High;
    hOpts.aiEnabled = true;
    hOpts.aiConfig.enabled = true;
    hOpts.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
    hOpts.aiConfig.model = QStringLiteral("mock-vlm");
    hOpts.aiConfig.maxExploreDepth = 1;
    hOpts.exportDynamicProfilePath = expPath;
    hOpts.steadySampleMsOverride = 300;
    hOpts.aiTransportFactory = [ai]() { return ai; };
    hOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b2SingleBtnProbe(); };

    wv::TestRunner okRunner([](const QString &wd) -> wv::IDisplayDriver * {
        auto *d = new R6b2MockDisplay(wd);
        d->clickUpdatesTitle = true; // Real business effect during HIGH!
        return d;
    });
    const wv::RunOutcome hOut = okRunner.run(hOpts);
    QCOMPARE(wv::toString(hOut.result.summary.verdict), QStringLiteral("PASS"));
    QVERIFY(QFileInfo(expPath).isFile());

    // Replay exported LOW profile on a NO-OP button (handler does nothing!) -> TC-AI-CLK-* MUST FAIL!
    {
        wv::RunOptions lOpts;
        lOpts.inputPath = deb;
        lOpts.profilesDir = profLow;
        lOpts.reportBaseDir = td.filePath(QStringLiteral("rep-r9-noop"));
        lOpts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL_DYNAMIC_EXPORT");
        lOpts.intensity = wv::Intensity::Low;
        lOpts.aiEnabled = false;
        lOpts.steadySampleMsOverride = 300;
        lOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b2SingleBtnProbe(); };
        wv::TestRunner noopRunner([](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new R6b2MockDisplay(wd);
            d->clickUpdatesTitle = false; // NO-OP click handler!
            return d;
        });
        const wv::RunOutcome lOut = noopRunner.run(lOpts);
        QString clkStatus, clkReason;
        for (const auto &c : lOut.result.cases) {
            if (c.caseId.startsWith(QLatin1String("TC-AI-CLK-"))) {
                clkStatus = wv::toString(c.status);
                clkReason = c.reasonCode;
            }
        }
        QVERIFY2(clkStatus == QLatin1String("FAIL"),
                 qPrintable(QStringLiteral("R9 BUG: No-op click handler did NOT fail! status=%1 reason=%2")
                                .arg(clkStatus, clkReason)));
        QCOMPARE(wv::toString(lOut.result.summary.verdict), QStringLiteral("FAIL"));
    }

    // 9b. Mock display WITHOUT window_ping -> MUST NOT emit post_click_responsive=true when ping was skipped!
    {
        wv::RunOptions lOpts;
        lOpts.inputPath = deb;
        lOpts.profilesDir = profLow;
        lOpts.reportBaseDir = td.filePath(QStringLiteral("rep-r9-noping"));
        lOpts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL_DYNAMIC_EXPORT");
        lOpts.intensity = wv::Intensity::Low;
        lOpts.aiEnabled = false;
        lOpts.steadySampleMsOverride = 300;
        lOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R6b2SingleBtnProbe(); };
        wv::TestRunner noPingRunner([](const QString &wd) -> wv::IDisplayDriver * {
            auto *d = new R6b2MockDisplay(wd);
            d->windowSupportsPing = false;
            d->clickUpdatesTitle = true;
            return d;
        });
        const wv::RunOutcome lOut = noPingRunner.run(lOpts);
        QFile evf(lOut.reportDir + QStringLiteral("/events.jsonl"));
        QVERIFY(evf.open(QIODevice::ReadOnly));
        bool sawClickEvent = false;
        for (const QByteArray &ln : evf.readAll().split('\n')) {
            if (ln.trimmed().isEmpty()) continue;
            const QJsonObject ev = QJsonDocument::fromJson(ln).object();
            if (ev.value(QLatin1String("case_id")).toString().startsWith(QLatin1String("TC-AI-CLK-"))
                && ev.value(QLatin1String("action")).toString() == QLatin1String("click")) {
                sawClickEvent = true;
                QCOMPARE(ev.value(QLatin1String("post_click_ping_ms")).toInt(), -1);
                QVERIFY2(!ev.value(QLatin1String("post_click_responsive")).isBool()
                         || !ev.value(QLatin1String("post_click_responsive")).toBool(),
                         "R9 BUG: Skipped ping reported post_click_responsive=true!");
                QCOMPARE(ev.value(QLatin1String("post_click_ping_status")).toString(),
                         QStringLiteral("unknown_skipped"));
            }
        }
        QVERIFY(sawClickEvent);
    }
}

QTEST_MAIN(TestRound6Batch2)
#include "test_round6_batch2.moc"
