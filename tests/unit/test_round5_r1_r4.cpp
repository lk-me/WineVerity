#include "display/display_driver.h"
#include "engine/test_runner.h"
#include "parity/parity_comparator.h"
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

QImage makeR5Frame(const QColor &accent = QColor(36, 98, 176), bool hasEditorText = false) {
    QImage img(520, 340, QImage::Format_RGB32);
    img.fill(QColor(240, 244, 248));
    QPainter p(&img);
    p.fillRect(QRect(0, 0, 520, 36), accent);
    p.fillRect(QRect(24, 60, 160, 44), QColor(198, 218, 238));
    if (hasEditorText) {
        p.fillRect(QRect(40, 140, 420, 80), QColor(24, 52, 118));
    }
    return img;
}

bool createStoredDocx(const QString &path, const QString &text) {
    QTemporaryDir td;
    if (!td.isValid()) return false;
    QDir().mkpath(td.filePath(QStringLiteral("word")));
    QFile xml(td.filePath(QStringLiteral("word/document.xml")));
    if (!xml.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    xml.write(QStringLiteral(
                  "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                  "<w:document xmlns:w=\"http://schemas.openxmlformats.org/wordprocessingml/2006/main\">"
                  "<w:body><w:p><w:r><w:t>%1</w:t></w:r></w:p></w:body></w:document>")
                  .arg(text).toUtf8());
    xml.close();
    QProcess z;
    z.setWorkingDirectory(td.path());
    z.start(QStringLiteral("python3"), {
        QStringLiteral("-c"),
        QStringLiteral("import zipfile, sys; z=zipfile.ZipFile(sys.argv[1],'w'); z.write('word/document.xml'); z.close()"),
        path
    });
    return z.waitForStarted(3000) && z.waitForFinished(5000) && z.exitCode() == 0;
}

QString buildR5MockDeb(QTemporaryDir &td, const QString &pkgName, const QString &category = QStringLiteral("Utility")) {
    const QString stage = td.filePath(pkgName + QStringLiteral("_stage"));
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin"));

    QFile ctrl(stage + QStringLiteral("/DEBIAN/control"));
    if (!ctrl.open(QIODevice::WriteOnly)) return {};
    ctrl.write(QStringLiteral(
                   "Package: %1\nVersion: 1.0.0\nArchitecture: amd64\n"
                   "Maintainer: qa@local\nDescription: Round 5 R1-R4 fixture\n")
                   .arg(pkgName).toUtf8());
    ctrl.close();

    const QString binPath = stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin/") + pkgName;
    QFile bin(binPath);
    if (!bin.open(QIODevice::WriteOnly)) return {};
    bin.write(QStringLiteral(
                  "#!/bin/sh\n"
                  "PKG=\"%1\"\n"
                  "CKEY=\"r5mock\"\n"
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
                   "[Desktop Entry]\nType=Application\nName=%1\nExec=%2\nCategories=%3;\n")
                   .arg(pkgName, QStringLiteral("/opt/exeharbor-apps/") + pkgName + QStringLiteral("/bin/") + pkgName, category)
                   .toUtf8());
    desk.close();

    const QString debPath = td.filePath(pkgName + QStringLiteral("_1.0.0_amd64.deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

class R5MockDisplay : public wv::IDisplayDriver {
public:
    bool wrongMenu = false;
    bool hangAfterStress = false;
    bool officeMode = false;
    bool brokenClose = false;
    bool brokenReopen = false;
    bool wrongReopenFile = false;
    int *clickCounter = nullptr;
    int *hotkeyComboCounter = nullptr;

    explicit R5MockDisplay(QString workDir) : m_workDir(std::move(workDir)) {}

    QString driverName() const override { return QStringLiteral("mock_r5"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("window_control"), QStringLiteral("window_ping"),
                QStringLiteral("keyboard"), QStringLiteral("pointer"), QStringLiteral("visual_match")};
    }
    QString displayName() const override { return QStringLiteral(":95"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { m_running = true; return true; }
    void stop() override { m_running = false; }
    bool isRunning() const override { return m_running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!m_running || m_closed) return {};
        wv::WindowInfo w;
        w.windowId = 0x9500;
        w.pid = ::getpid();
        w.title = m_title;
        w.wmClass = QStringLiteral("r5fixture.exe");
        w.geometry = QRect(40, 40, 520, 340);
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }

    QImage captureWindow(quint64) override {
        return makeR5Frame(m_docOpen ? QColor(24, 128, 70) : QColor(36, 98, 176),
                           officeMode && !m_editorText.isEmpty());
    }
    QImage captureScreen() override { return captureWindow(0x9500); }
    QImage captureRegion(const QRect &rect) override {
        QImage out(std::max(1, rect.width()), std::max(1, rect.height()), QImage::Format_RGB32);
        out.fill(QColor(238, 242, 248));
        QPainter p(&out);
        p.drawImage(QPoint(40 - rect.x(), 40 - rect.y()), captureWindow(0x9500));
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
        p.windowId = 0x9599;
        p.pid = ::getpid();
        p.transientFor = 0x9500;
        p.windowType = QStringLiteral("popup_menu");
        p.wmClass = QStringLiteral("r5fixture.exe");
        p.title = wrongMenu ? QStringLiteral("Profile") : QStringLiteral("File");
        p.menuLabel = wrongMenu ? QStringLiteral("Profile") : QStringLiteral("File");
        p.menuItems = wrongMenu
            ? QStringList{QStringLiteral("Renew membership"), QStringLiteral("Settings")}
            : QStringList{QStringLiteral("Status"), QStringLiteral("Exit")};
        p.geometry = QRect(48, 66, 150, 90);
        return {p};
    }

    bool activateWindow(quint64) override { return !m_closed; }
    quint64 activeWindow() override { return m_closed ? 0 : 0x9500; }
    bool closeWindow(quint64) override {
        m_closed = true;
        const QString stopFile = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/mock_exit"));
        QFile f(stopFile);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write("exit");
        return true;
    }
    bool pingWindow(quint64, int, int *rttMsOut) override {
        if (hangAfterStress && m_stressTriggered) {
            return false;
        }
        if (rttMsOut) *rttMsOut = 3;
        return !m_closed;
    }
    bool sendClick(int, int, int) override {
        m_stressTriggered = true;
        if (clickCounter) *clickCounter += 1;
        return true;
    }
    bool sendKeySym(quint32 ks) override {
        if (ks == 0xff1b) m_menuOpen = false;
        return true;
    }
    bool sendKeyDown(quint32 ks) override {
        m_held.append(ks);
        const bool ctrlHeld = m_held.contains(0xffe3);
        const bool altHeld = m_held.contains(0xffe9);
        if (altHeld && (ks == 'f' || ks == 'F')) {
            m_menuOpen = true;
        } else if (ks == 0xff1b) {
            m_menuOpen = false;
        } else if (officeMode && ctrlHeld) {
            const QString docsDir = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/docs"));
            if (ks == 'n' || ks == 'N') {
                m_editorText.clear();
                m_docOpen = true;
                m_title = QStringLiteral("WineVerity Office [untitled]");
            } else if (ks == 's' || ks == 'S') {
                QDir().mkpath(docsDir);
                m_savedText = m_editorText;
                createStoredDocx(docsDir + QStringLiteral("/wv_roundtrip.docx"), m_savedText);
                m_title = QStringLiteral("WineVerity Office - wv_roundtrip.docx [saved]");
            } else if (ks == 'w' || ks == 'W') {
                if (!brokenClose) {
                    m_editorText.clear();
                    m_docOpen = false;
                    m_title = QStringLiteral("WineVerity Office [closed]");
                }
            } else if (ks == 'o' || ks == 'O') {
                if (!brokenReopen) {
                    if (wrongReopenFile) {
                        m_editorText = QStringLiteral("Different document content without expected token");
                        m_docOpen = true;
                        m_title = QStringLiteral("WineVerity Office - unrelated_other.docx [reopened]");
                    } else {
                        m_editorText = m_savedText;
                        m_docOpen = true;
                        m_title = QStringLiteral("WineVerity Office - wv_roundtrip.docx [reopened]");
                    }
                }
            } else if (ks == 'c' || ks == 'C') {
                if (!m_editorText.isEmpty()) {
                    m_clipboard = m_editorText;
                }
            } else if (ks == 'e' || ks == 'E') {
                QDir().mkpath(docsDir);
                QFile pf(docsDir + QStringLiteral("/wv_export.pdf"));
                if (pf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    pf.write("%PDF-1.4\n" + QByteArray(160, '0') + "\n%%EOF\n");
                }
            } else if (ks == 'b' || ks == 'B' || ks == 'i' || ks == 'I' || ks == 'u' || ks == 'U') {
                m_stressTriggered = true;
                if (hotkeyComboCounter) *hotkeyComboCounter += 1;
            }
        }
        return true;
    }
    bool sendKeyUp(quint32 ks) override { m_held.removeAll(ks); return true; }
    void releaseAllKeys() override { m_held.clear(); }
    bool sendText(const QString &text, quint64, const std::atomic<bool> *) override {
        if (officeMode) m_editorText += text;
        return true;
    }
    bool supportsClipboard() const override { return true; }
    bool setClipboardText(const QString &text) override { m_clipboard = text; return true; }
    QString getClipboardText() override { return m_clipboard; }

private:
    QString m_workDir;
    QString m_title = QStringLiteral("WineVerity R5 Fixture");
    bool m_running = false;
    bool m_closed = false;
    bool m_menuOpen = false;
    bool m_docOpen = false;
    bool m_stressTriggered = false;
    QString m_editorText;
    QString m_savedText;
    QString m_clipboard;
    QList<quint32> m_held;
};

class R5MockProbe : public wv::IControlProbe {
public:
    QString probeName() const override { return QStringLiteral("mock_r5_probe"); }
    bool isAvailable() const override { return true; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = probeName();
        wv::WindowControlTree wt;
        wt.hwndHex = QStringLiteral("0x9500");
        wt.title = QStringLiteral("WineVerity R5 Fixture");
        wt.rect = QRect(40, 40, 520, 340);

        wv::ControlNode btn;
        btn.controlId = QStringLiteral("w0_c0");
        btn.name = QStringLiteral("Ping Action");
        btn.role = QStringLiteral("push_button");
        btn.className = QStringLiteral("Button");
        btn.rect = QRect(80, 120, 120, 36);
        btn.visible = true;
        btn.enabled = true;
        wt.controls.append(btn);
        snap.windows.append(wt);
        return snap;
    }
};

class R5MockAi : public wv::IAiTransport {
public:
    QString profileId = QStringLiteral("PROFILE_UTILITY_TOOL");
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
            r.content = QStringLiteral("{\"suggested_profile_id\":\"%1\",\"suggested_login_gate\":\"NONE\",\"candidate_cases\":[]}")
                            .arg(profileId);
        } else {
            r.content = QStringLiteral("{\"done\":true}");
        }
        return r;
    }
};

QHash<QString, wv::CaseResult> indexCases(const wv::RunResult &r) {
    QHash<QString, wv::CaseResult> m;
    for (const auto &c : r.cases) m.insert(c.caseId, c);
    return m;
}

} // namespace

class TestRound5R1R4 : public QObject {
    Q_OBJECT

private slots:
    void testR1_RejectFailAndCorruptStressBaselineApproval();
    void testR2_FixedStressComparableAndCatchesDivergence();
    void testR3_StressRateAndCountStrictlyBounded();
    void testR4_StaleBufferCloseAndWrongReopenCaught();
};

void TestRound5R1R4::testR1_RejectFailAndCorruptStressBaselineApproval() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR5MockDeb(td, QStringLiteral("wv-r5-r1"));
    QVERIFY(!deb.isEmpty());
    const QString repo = td.filePath(QStringLiteral("repo"));

    auto makeOpts = [&](const QString &sub) {
        wv::RunOptions o;
        o.inputPath = deb;
        o.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        o.reportBaseDir = td.filePath(sub);
        o.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        o.intensity = wv::Intensity::High;
        o.aiEnabled = true;
        o.aiConfig.enabled = true;
        o.aiConfig.endpoint = QStringLiteral("http://mock.local/v1");
        o.aiConfig.model = QStringLiteral("mock-vlm");
        o.aiConfig.maxExploreDepth = 1;
        o.steadySampleMsOverride = 300;
        o.aiTransportFactory = []() { return std::make_shared<R5MockAi>(); };
        o.controlProbeFactory = []() -> wv::IControlProbe * { return new R5MockProbe(); };
        return o;
    };

    // 1. Passing run -> archived & approved
    wv::TestRunner okRunner([](const QString &wdir) -> wv::IDisplayDriver * { return new R5MockDisplay(wdir); });
    const wv::RunOutcome passOut = okRunner.run(makeOpts(QStringLiteral("rep-pass")));
    QCOMPARE(wv::toString(passOut.result.summary.verdict), QStringLiteral("PASS"));

    wv::RegressionArchiveInfo archPass;
    QString err;
    QVERIFY2(wv::RegressionPack::archiveRun(passOut.reportDir, repo, {}, &archPass, &err), qPrintable(err));
    QVERIFY2(wv::RegressionPack::approveBaseline(repo, archPass.archivedRunDir, QStringLiteral("good"), &err), qPrintable(err));

    const QString ptrPath = repo + QStringLiteral("/wv-r5-r1/") + archPass.entryId
        + QStringLiteral("/1.0.0/approved_baseline.json");
    QFile pf(ptrPath);
    QVERIFY(pf.open(QIODevice::ReadOnly));
    const QByteArray originalPtrBytes = pf.readAll();
    pf.close();

    // 2. Failing run (wrong menu -> COMPLETED / FAIL) -> MUST archive, MUST NOT approve, pointer unchanged!
    wv::TestRunner failMenuRunner([](const QString &wdir) -> wv::IDisplayDriver * {
        auto *d = new R5MockDisplay(wdir);
        d->wrongMenu = true;
        return d;
    });
    const wv::RunOutcome failOut = failMenuRunner.run(makeOpts(QStringLiteral("rep-fail")));
    QCOMPARE(wv::toString(failOut.result.runStatus), QStringLiteral("COMPLETED"));
    QCOMPARE(wv::toString(failOut.result.summary.verdict), QStringLiteral("FAIL"));

    wv::RegressionArchiveInfo archFail;
    QVERIFY2(wv::RegressionPack::archiveRun(failOut.reportDir, repo, {}, &archFail, &err), qPrintable(err));
    QVERIFY2(!wv::RegressionPack::approveBaseline(repo, archFail.archivedRunDir, QStringLiteral("bad"), &err),
             "R1 BUG: COMPLETED/FAIL run was allowed to overwrite approved baseline!");

    // 3. Corrupted stress_result.json on a passing archived copy -> MUST NOT approve!
    const wv::RunOutcome passOut2 = okRunner.run(makeOpts(QStringLiteral("rep-corrupt")));
    wv::RegressionArchiveInfo archCorrupt;
    QVERIFY(wv::RegressionPack::archiveRun(passOut2.reportDir, repo, {}, &archCorrupt, &err));
    {
        QFile sf(archCorrupt.archivedRunDir + QStringLiteral("/replay_bundle/stress_result.json"));
        QVERIFY(sf.open(QIODevice::WriteOnly | QIODevice::Truncate));
        sf.write("{corrupted_json");
    }
    QVERIFY2(!wv::RegressionPack::approveBaseline(repo, archCorrupt.archivedRunDir, QStringLiteral("corrupt"), &err),
             "R1 BUG: Corrupted stress_result.json was allowed to approve baseline!");

    // Verify approved pointer stayed byte-identical to original passing run!
    QFile pfAfter(ptrPath);
    QVERIFY(pfAfter.open(QIODevice::ReadOnly));
    QCOMPARE(pfAfter.readAll(), originalPtrBytes);
}

void TestRound5R1R4::testR2_FixedStressComparableAndCatchesDivergence() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR5MockDeb(td, QStringLiteral("wv-r5-r2"));
    QVERIFY(!deb.isEmpty());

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
    origOpts.aiTransportFactory = []() { return std::make_shared<R5MockAi>(); };
    origOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R5MockProbe(); };

    wv::TestRunner okRunner([](const QString &wdir) -> wv::IDisplayDriver * { return new R5MockDisplay(wdir); });
    const wv::RunOutcome origOut = okRunner.run(origOpts);
    QCOMPARE(wv::toString(origOut.result.summary.verdict), QStringLiteral("PASS"));

    const QString repo = td.filePath(QStringLiteral("repo-r2"));
    wv::RegressionArchiveInfo archOrig;
    QString err;
    QVERIFY2(wv::RegressionPack::archiveRun(origOut.reportDir, repo, {}, &archOrig, &err), qPrintable(err));
    QVERIFY2(wv::RegressionPack::approveBaseline(repo, archOrig.archivedRunDir, QStringLiteral("r2 baseline"), &err), qPrintable(err));

    const QString recipePath = archOrig.stressRecipePath;
    QVERIFY(QFileInfo(recipePath).isFile());

    // Replay 1: healthy fixed stress replay (baseline for recipe)
    wv::RunOptions repOpts;
    repOpts.inputPath = deb;
    repOpts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    repOpts.reportBaseDir = td.filePath(QStringLiteral("rep-replay-ok"));
    repOpts.fixedStressReplay = true;
    repOpts.stressRecipePath = recipePath;
    repOpts.aiEnabled = false;
    repOpts.steadySampleMsOverride = 300;
    repOpts.controlProbeFactory = []() -> wv::IControlProbe * { return new R5MockProbe(); };
    const wv::RunOutcome repOk = okRunner.run(repOpts);
    QCOMPARE(wv::toString(repOk.result.summary.verdict), QStringLiteral("PASS"));

    // Replay 2: inject window hang after stress -> MUST FAIL and compare MUST report DIVERGED_B_FAIL!
    wv::RunOptions repFailOpts = repOpts;
    repFailOpts.reportBaseDir = td.filePath(QStringLiteral("rep-replay-fail"));
    wv::TestRunner hangRunner([](const QString &wdir) -> wv::IDisplayDriver * {
        auto *d = new R5MockDisplay(wdir);
        d->hangAfterStress = true;
        return d;
    });
    const wv::RunOutcome repFail = hangRunner.run(repFailOpts);
    QCOMPARE(wv::toString(repFail.result.summary.verdict), QStringLiteral("FAIL"));

    // Compare original HIGH run vs healthy FixedStressReplay using selected target case TC-UTL-004!
    wv::ComparisonReport cmpOrigVsOk;
    QVERIFY2(wv::ParityComparator::compareRuns(archOrig.archivedRunDir, repOk.reportDir, {}, &cmpOrigVsOk, &err,
                                               false, QStringList{QStringLiteral("TC-UTL-004")}),
             qPrintable(err));
    QVERIFY2(cmpOrigVsOk.regressionGatePassed, qPrintable(cmpOrigVsOk.regressionGateReason));
    bool foundPass = false;
    for (const auto &c : cmpOrigVsOk.cases) {
        if (c.caseId == QLatin1String("TC-UTL-004")) {
            foundPass = true;
            QVERIFY2(c.ruleComparable,
                     qPrintable(QStringLiteral("R2 BUG: TC-UTL-004 NON_COMPARABLE: %1").arg(c.ruleDiffs.join(QStringLiteral("; ")))));
            QCOMPARE(c.classification, QStringLiteral("MATCH_PASS"));
        }
    }
    QVERIFY(foundPass);

    // Compare original HIGH run vs hung replay: TC-UTL-004 MUST be rule_comparable & DIVERGED_B_FAIL & block release gate!
    wv::ComparisonReport cmpOrigVsFail;
    QVERIFY2(wv::ParityComparator::compareRuns(archOrig.archivedRunDir, repFail.reportDir, {}, &cmpOrigVsFail, &err,
                                               false, QStringList{QStringLiteral("TC-UTL-004")}),
             qPrintable(err));
    QVERIFY(!cmpOrigVsFail.regressionGatePassed);
    bool foundDiv = false;
    for (const auto &c : cmpOrigVsFail.cases) {
        if (c.caseId == QLatin1String("TC-UTL-004")) {
            foundDiv = true;
            QVERIFY2(c.ruleComparable,
                     qPrintable(QStringLiteral("R2 BUG: TC-UTL-004 FAIL masked as NON_COMPARABLE: %1")
                                    .arg(c.ruleDiffs.join(QStringLiteral("; ")))));
            QCOMPARE(c.classification, QStringLiteral("DIVERGED_B_FAIL"));
        }
    }
    QVERIFY(foundDiv);
    QCOMPARE(cmpOrigVsFail.firstDivergenceCaseId, QStringLiteral("TC-UTL-004"));
}

void TestRound5R1R4::testR3_StressRateAndCountStrictlyBounded() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR5MockDeb(td, QStringLiteral("wv-r5-r3"));
    QVERIFY(!deb.isEmpty());

    // Build a 1 Hz x 1000 ms stress_recipe.json (planned=1, min=1) -> MUST dispatch EXACTLY 1 click (never 30!)
    const QString recipePath = td.filePath(QStringLiteral("recipe_1hz.json"));
    {
        const QByteArray rawJson = R"({
          "schema_version": "0.2",
          "artifact_type": "stress_recipe",
          "recipe_id": "RECIPE-1HZ-TEST",
          "app_id": "wv-r5-r3",
          "entry_id": "wv-r5-r3",
          "app_build": "1.0.0",
          "app_profile": "PROFILE_UTILITY_TOOL",
          "source_run_id": "src-1",
          "audit_status": "approved_fixed_recipe",
          "allow_offline_replay": true,
          "ai_generation_forbidden": true,
          "seed": "12345",
          "setup_preconditions": ["APP_BUSINESS_READY"],
          "cleanup_policy": {"graceful_exit": true, "release_all_keys": true, "remove_sandbox": true, "stop_on_focus_loss": true},
          "steps": [{
            "case_id": "TC-UTL-004",
            "case_name": "1Hz bounded stress",
            "step_id": "s1",
            "action": "stress_approved_controls",
            "severity": "P0",
            "required": false,
            "preconditions": ["APP_BUSINESS_READY"],
            "semantic_targets": [{"name": "Ping Action", "role": "push_button", "class_name": "Button"}],
            "combos": [],
            "rate_hz": 1,
            "duration_ms": 1000,
            "planned_count": 1,
            "min_required_count": 1,
            "min_load_ratio": 0.5,
            "cooldown_observe_ms": 500,
            "stop_on_focus_loss": true,
            "post_stress_assertions": [
              {"id": "s2", "action": "assert_business_process_alive", "timeout_ms": 3000},
              {"id": "s3", "action": "assert_window_responsive", "timeout_ms": 5000}
            ]
          }]
        })";
        wv::StressRecipe rec;
        QString perr;
        QVERIFY2(wv::StressRecipe::fromJson(QJsonDocument::fromJson(rawJson).object(), &rec, &perr), qPrintable(perr));
        rec.recipeSha256 = rec.computeCanonicalSha256();
        QFile f(recipePath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(rec.toJson(true)).toJson(QJsonDocument::Indented));
    }

    int clicksObserved = 0;
    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-1hz"));
    opts.fixedStressReplay = true;
    opts.stressRecipePath = recipePath;
    opts.aiEnabled = false;
    opts.steadySampleMsOverride = 300;
    opts.controlProbeFactory = []() -> wv::IControlProbe * { return new R5MockProbe(); };

    wv::TestRunner runner([&clicksObserved](const QString &wdir) -> wv::IDisplayDriver * {
        auto *d = new R5MockDisplay(wdir);
        d->clickCounter = &clicksObserved;
        return d;
    });
    const wv::RunOutcome out = runner.run(opts);
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("PASS"));
    QVERIFY(!out.result.stressStepResults.isEmpty());
    const int dispatched = out.result.stressStepResults[0].toObject().value(QLatin1String("dispatched_count")).toInt();
    QVERIFY2(dispatched == 1 && clicksObserved == 1,
             qPrintable(QStringLiteral("R3 BUG: 1 Hz x 1000 ms dispatched %1 clicks (driver saw %2), expected exactly 1!")
                            .arg(dispatched).arg(clicksObserved)));
}

void TestRound5R1R4::testR4_StaleBufferCloseAndWrongReopenCaught() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildR5MockDeb(td, QStringLiteral("wv-r5-r4"), QStringLiteral("Office"));
    QVERIFY(!deb.isEmpty());

    auto runOfficeVariant = [&](const QString &tag, bool brokenClose, bool brokenReopen, bool wrongFile) {
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-") + tag);
        opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
        opts.intensity = wv::Intensity::Low;
        opts.aiEnabled = false;
        opts.steadySampleMsOverride = 300;
        wv::TestRunner runner([=](const QString &wdir) -> wv::IDisplayDriver * {
            auto *d = new R5MockDisplay(wdir);
            d->officeMode = true;
            d->brokenClose = brokenClose;
            d->brokenReopen = brokenReopen;
            d->wrongReopenFile = wrongFile;
            return d;
        });
        return runner.run(opts);
    };

    // Case 1: Both Ctrl+W AND Ctrl+O broken (stale buffer keeps old token!) -> MUST FAIL!
    const wv::RunOutcome staleOut = runOfficeVariant(QStringLiteral("stale"), true, true, false);
    const auto staleCm = indexCases(staleOut.result);
    QVERIFY2(staleCm[QStringLiteral("TC-OFF-001")].status == wv::CaseStatus::Fail,
             qPrintable(QStringLiteral("R4 BUG: Stale buffer falsely passed! status=%1 detail=%2")
                            .arg(wv::toString(staleCm[QStringLiteral("TC-OFF-001")].status),
                                 staleCm[QStringLiteral("TC-OFF-001")].detail)));

    // Case 2: Only Ctrl+W broken (document never closed) -> MUST FAIL!
    const wv::RunOutcome noCloseOut = runOfficeVariant(QStringLiteral("noclose"), true, false, false);
    const auto noCloseCm = indexCases(noCloseOut.result);
    QCOMPARE(wv::toString(noCloseCm[QStringLiteral("TC-OFF-001")].status), QStringLiteral("FAIL"));

    // Case 3: Wrong file opened on Ctrl+O -> MUST FAIL!
    const wv::RunOutcome wrongFileOut = runOfficeVariant(QStringLiteral("wrongfile"), false, false, true);
    const auto wrongFileCm = indexCases(wrongFileOut.result);
    QCOMPARE(wv::toString(wrongFileCm[QStringLiteral("TC-OFF-001")].status), QStringLiteral("FAIL"));

    // Case 4: Healthy close + reopen + UI readback -> PASS!
    const wv::RunOutcome okOut = runOfficeVariant(QStringLiteral("ok"), false, false, false);
    const auto okCm = indexCases(okOut.result);
    QCOMPARE(wv::toString(okCm[QStringLiteral("TC-OFF-001")].status), QStringLiteral("PASS"));
}

QTEST_MAIN(TestRound5R1R4)
#include "test_round5_r1_r4.moc"
