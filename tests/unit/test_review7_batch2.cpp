#include "display/display_driver.h"
#include "engine/test_runner.h"
#include "plan/plan_compiler.h"
#include "probe/control_probe.h"
#include "probe/locator_chain.h"
#include "report/report_writer.h"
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
#include <QtTest>

#include <sys/xattr.h>
#include <unistd.h>

namespace {

QImage makeBatch2Frame(const QColor &accent = QColor(40, 110, 185), const QString &overlay = QString()) {
    QImage img(800, 600, QImage::Format_RGB32);
    img.fill(QColor(244, 246, 250));
    QPainter p(&img);
    p.fillRect(QRect(0, 0, 800, 36), accent);
    p.fillRect(QRect(0, 36, 800, 96), QColor(232, 238, 246));
    p.fillRect(QRect(40, 160, 720, 380), Qt::white);
    p.setPen(QColor(30, 50, 80));
    p.drawRect(QRect(40, 160, 719, 379));
    if (!overlay.isEmpty()) {
        p.fillRect(QRect(120, 44, 180, 28), QColor(255, 224, 110));
        p.setPen(Qt::black);
        p.drawText(QRect(126, 46, 168, 24), Qt::AlignCenter, overlay);
    }
    return img;
}

QString buildMockExeHarborDeb(QTemporaryDir &td,
                              const QString &pkgName,
                              const QString &launcherBody,
                              const QString &postinstBody = QString(),
                              bool includeBundledWine = false,
                              const QString &bundledWineVersion = QStringLiteral("wine-11.16 (Bundled Test)")) {
    const QString stage = td.filePath(QStringLiteral("stage-") + pkgName);
    const QString appRoot = stage + QStringLiteral("/opt/exeharbor-apps/") + pkgName;
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(stage + QStringLiteral("/usr/share/applications"));
    QDir().mkpath(appRoot + QStringLiteral("/bin"));
    QDir().mkpath(appRoot + QStringLiteral("/template/drive_c/Program Files/App"));

    QFile ctrl(stage + QStringLiteral("/DEBIAN/control"));
    if (!ctrl.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    ctrl.write(QStringLiteral(
                   "Package: %1\nVersion: 2.0.0\nArchitecture: amd64\n"
                   "Maintainer: WineVerity QA <qa@wv.local>\n"
                   "Description: Batch2 mock ExeHarbor package\n")
                   .arg(pkgName).toUtf8());
    ctrl.close();

    if (!postinstBody.isEmpty()) {
        QFile pi(stage + QStringLiteral("/DEBIAN/postinst"));
        if (!pi.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        pi.write(postinstBody.toUtf8());
        pi.close();
        pi.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                          | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                          | QFileDevice::ReadOther | QFileDevice::ExeOther);

        // Create target 0-byte reparse placeholder file inside template
        QFile rp(appRoot + QStringLiteral("/template/drive_c/Program Files/App/AppVIsvSubsystems32.dll"));
        if (rp.open(QIODevice::WriteOnly | QIODevice::Truncate)) rp.close();
    }

    if (includeBundledWine) {
        QDir().mkpath(appRoot + QStringLiteral("/wine/bin"));
        const QString wineScript = appRoot + QStringLiteral("/wine/bin/wine");
        QFile wf(wineScript);
        if (!wf.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
        wf.write(QStringLiteral(
                     "#!/bin/sh\n"
                     "if [ \"$1\" = \"--version\" ]; then echo '%1'; exit 0; fi\n"
                     "exit 0\n").arg(bundledWineVersion).toUtf8());
        wf.close();
        wf.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                          | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                          | QFileDevice::ReadOther | QFileDevice::ExeOther);

        QFile mf(appRoot + QStringLiteral("/install-manifest.txt"));
        if (mf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            mf.write(QStringLiteral("Bundled-Wine: /opt/exeharbor-apps/%1/wine/bin/wine\n").arg(pkgName).toUtf8());
            mf.close();
        }
    }

    const QString launcherRel = QStringLiteral("/opt/exeharbor-apps/%1/bin/%1").arg(pkgName);
    QFile sh(stage + launcherRel);
    if (!sh.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    sh.write(launcherBody.toUtf8());
    sh.close();
    sh.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                      | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                      | QFileDevice::ReadOther | QFileDevice::ExeOther);

    QFile desk(stage + QStringLiteral("/usr/share/applications/%1.desktop").arg(pkgName));
    if (!desk.open(QIODevice::WriteOnly | QIODevice::Truncate)) return {};
    desk.write(QStringLiteral(
                   "[Desktop Entry]\nType=Application\nName=%1\nExec=%2\nCategories=Office;\n")
                   .arg(pkgName, launcherRel).toUtf8());
    desk.close();

    const QString debPath = td.filePath(pkgName + QStringLiteral("_2.0.0_amd64.deb"));
    QProcess p;
    p.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--build"), stage, debPath});
    if (!p.waitForStarted(3000) || !p.waitForFinished(15000) || p.exitCode() != 0) return {};
    return debPath;
}

QString standardDaemonLauncher(const QString &pkgName, bool withBundledWine = false) {
    return QStringLiteral(
               "#!/bin/sh\n"
               "PKG=\"%1\"\n"
               "CKEY=\"b2mock\"\n"
               "APP_ROOT=\"/opt/exeharbor-apps/%1\"\n"
               "TEMPLATE=\"/opt/exeharbor-apps/%1/template\"\n"
               "%2"
               "exec python3 -c 'import os, signal, time, sys\n"
               "stop = os.path.join(os.environ.get(\"WV_TASK_FILES_DIR\", \"/tmp\"), \"mock_exit\")\n"
               "signal.signal(signal.SIGTERM, lambda s, f: sys.exit(0))\n"
               "for _ in range(1200):\n"
               "    if os.path.exists(stop): sys.exit(0)\n"
               "    time.sleep(0.05)\n"
               "'\n")
        .arg(pkgName,
             withBundledWine
                 ? QStringLiteral("WINE_BIN=\"/opt/exeharbor-apps/%1/wine/bin/wine\"\n").arg(pkgName)
                 : QString());
}

class Batch2MockDisplay : public wv::IDisplayDriver {
public:
    bool running = false;
    bool closed = false;
    bool neverMapWindow = false;
    bool onlyTinySplash = false;
    bool keytipResponds = true;
    bool keytipOverlayActive = false;
    QString overlayText;
    QString title = QStringLiteral("Book1 - Excel");
    QStringList sentKeyCombos;

    explicit Batch2MockDisplay(QString workDir) : m_workDir(std::move(workDir)) {}

    QString driverName() const override { return QStringLiteral("mock_b2"); }
    QStringList capabilities() const override {
        return {
            QStringLiteral("display_capture"), QStringLiteral("window_match"),
            QStringLiteral("window_control"), QStringLiteral("window_ping"),
            QStringLiteral("keyboard"), QStringLiteral("pointer"),
            QStringLiteral("visual_match"),
        };
    }
    QString displayName() const override { return QStringLiteral(":97"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { running = true; return true; }
    void stop() override { running = false; }
    bool isRunning() const override { return running; }

    QList<wv::WindowInfo> listWindows() override {
        if (!running || closed || neverMapWindow) return {};
        wv::WindowInfo w;
        w.windowId = 0x7700;
        w.pid = ::getpid();
        w.title = onlyTinySplash ? QStringLiteral("Starting Excel...") : title;
        w.wmClass = QStringLiteral("excel.exe");
        w.geometry = onlyTinySplash ? QRect(200, 180, 400, 248) : QRect(20, 20, 800, 600);
        w.supportsPing = true;
        w.supportsDelete = true;
        return {w};
    }

    QImage captureWindow(quint64) override {
        if (onlyTinySplash) {
            QImage sp(400, 248, QImage::Format_RGB32);
            sp.fill(QColor(25, 115, 65));
            QPainter p(&sp);
            p.fillRect(QRect(20, 20, 360, 40), Qt::white);
            return sp;
        }
        return makeBatch2Frame(QColor(33, 115, 70), overlayText);
    }
    QImage captureScreen() override {
        if (neverMapWindow) {
            QImage bg(1280, 800, QImage::Format_RGB32);
            bg.fill(QColor(18, 22, 28));
            return bg;
        }
        return captureWindow(0x7700);
    }
    bool pingWindow(quint64, int, int *ms) override { if (ms) *ms = 3; return running && !closed; }
    bool closeWindow(quint64) override {
        closed = true;
        const QString stopFile = QDir::cleanPath(m_workDir + QStringLiteral("/../task_files/mock_exit"));
        QFile f(stopFile);
        if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write("exit\n");
        return true;
    }
    bool activateWindow(quint64) override { return running && !closed; }
    quint64 activeWindow() override { return (running && !closed && !neverMapWindow) ? 0x7700 : 0; }
    bool sendKeySym(quint32 ks) override {
        if (ks == 0xffe9u && keytipResponds) {
            keytipOverlayActive = true;
            overlayText = QStringLiteral("KEYTIP: N H A P R W");
        } else if (ks == 0xff1bu) {
            keytipOverlayActive = false;
            overlayText.clear();
        } else if (keytipOverlayActive && keytipResponds) {
            if (ks == 'n' || ks == 'N') {
                overlayText = QStringLiteral("RIBBON_INSERT_TAB [N]");
                title = QStringLiteral("Book1 - Excel [Insert]");
            } else if (ks == 't' || ks == 'T') {
                overlayText = QStringLiteral("DIALOG_CREATE_TABLE [T]");
                title = QStringLiteral("Book1 - Excel [Create Table]");
                keytipOverlayActive = false;
            }
        }
        return true;
    }
    bool sendKeyDown(quint32 ks) override {
        m_down.append(ks);
        return sendKeySym(ks);
    }
    bool sendKeyUp(quint32 ks) override { m_down.removeAll(ks); return true; }
    bool sendClick(int, int, int) override { return true; }
    void releaseAllKeys() override { m_down.clear(); }

private:
    QString m_workDir;
    QList<quint32> m_down;
};

class EmptyRibbonProbe : public wv::IControlProbe {
public:
    QString probeName() const override { return QStringLiteral("mock_empty_ribbon"); }
    bool isAvailable() const override { return true; }
    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = probeName();
        wv::WindowControlTree wt;
        wt.hwndHex = QStringLiteral("0x7700");
        wt.title = QStringLiteral("Book1 - Excel");
        wt.className = QStringLiteral("XLMAIN");
        wt.rect = QRect(20, 20, 800, 600);
        snap.windows.append(wt);
        return snap;
    }
};

} // namespace

class TestReview7Batch2 : public QObject {
    Q_OBJECT

private slots:
    void testA4_OfficeProfileKeyTipsMapAndLocatorRecording();
    void testF6_RenderReferenceMissingMustBeBlockedNeverSkip();
    void testF9_XattrRestoreAndEnvBlockedNoAppP0Defect();
    void testF10_OfficeReadyTimeoutAndTimeoutClassification();
    void testF11_EffectiveWineFingerprintFromBundledLauncher();
    void testF12AndF13_ThreeSourceTableAndTwoStageTelemetry();
};

void TestReview7Batch2::testA4_OfficeProfileKeyTipsMapAndLocatorRecording() {
    // 1. profiles/office.json MUST declare keytips_map with office_version and ui_languages metadata
    QFile pf(QStringLiteral(WV_SOURCE_DIR "/profiles/office.json"));
    QVERIFY(pf.open(QIODevice::ReadOnly));
    const QJsonObject prof = QJsonDocument::fromJson(pf.readAll()).object();
    const QJsonObject kt = prof.value(QLatin1String("keytips_map")).toObject();
    QVERIFY2(!kt.isEmpty(), "A4: profiles/office.json missing keytips_map!");
    QVERIFY2(!kt.value(QLatin1String("office_version")).toString().isEmpty(),
             "A4: keytips_map must specify office_version");
    QVERIFY2(!kt.value(QLatin1String("supported_languages")).toArray().isEmpty(),
             "A4: keytips_map must specify supported_languages");
    QVERIFY2(!kt.value(QLatin1String("bindings")).toObject().isEmpty(),
             "A4: keytips_map must contain bindings");

    // 2. Version & language compatibility checks
    QString mismatch;
    QVERIFY(wv::LocatorChain::isKeyTipsMapCompatible(kt, QStringLiteral("16.0.17928 Office 2024"), QStringLiteral("zh_CN"), &mismatch));
    QVERIFY(!wv::LocatorChain::isKeyTipsMapCompatible(kt, QStringLiteral("Office 2016"), QStringLiteral("zh_CN"), &mismatch));
    QVERIFY(mismatch.contains(QLatin1String("VERSION_MISMATCH")));
    QVERIFY(!wv::LocatorChain::isKeyTipsMapCompatible(kt, QStringLiteral("2024"), QStringLiteral("ja_JP"), &mismatch));
    QVERIFY(mismatch.contains(QLatin1String("LANGUAGE_MISMATCH")));

    // 3. Step-verified KeyTips positive & negative (NEVER hardcoded confidence 1.0!)
    QTemporaryDir td;
    QVERIFY(td.isValid());
    {
        Batch2MockDisplay disp(td.path());
        disp.running = true;
        disp.keytipResponds = true;

        wv::LocatorTarget tgt;
        tgt.targetPath = QStringLiteral("插入 > 表格");
        tgt.targetName = QStringLiteral("表格");
        tgt.officeVersionHint = QStringLiteral("2024");
        tgt.uiLanguageHint = QStringLiteral("zh_CN");

        wv::LocatorContext ctx;
        ctx.display = &disp;
        ctx.windowId = 0x7700;
        ctx.windowGeometry = QRect(20, 20, 800, 600);
        ctx.windowTitle = disp.title;
        ctx.keytipsMap = kt;
        ctx.capabilities.keytipsAvailable = true;

        const wv::LocatorMatch m = wv::LocatorChain::locate(tgt, ctx);
        QVERIFY2(m.ok && m.executedDirectly && m.verified, qPrintable(m.detail));
        QCOMPARE(m.strategyUsed, QStringLiteral("keytips_accelerator"));
        QVERIFY2(m.confidence > 0.50 && m.confidence < 1.0,
                 qPrintable(QStringLiteral("KeyTips confidence must be dynamic and < 1.0, got %1").arg(m.confidence)));
        QVERIFY(m.keytipStepLogs.size() == 3); // Alt + N + T
    }
    {
        // Negative: Alt produces zero visual/OCR change -> MUST NOT pass or emit next key!
        Batch2MockDisplay disp(td.path());
        disp.running = true;
        disp.keytipResponds = false;

        wv::LocatorTarget tgt;
        tgt.targetPath = QStringLiteral("插入 > 表格");
        tgt.targetName = QStringLiteral("表格");

        wv::LocatorContext ctx;
        ctx.display = &disp;
        ctx.windowId = 0x7700;
        ctx.windowGeometry = QRect(20, 20, 800, 600);
        ctx.windowTitle = disp.title;
        ctx.keytipsMap = kt;
        ctx.capabilities.keytipsAvailable = true;

        const wv::LocatorMatch m = wv::LocatorChain::locate(tgt, ctx);
        QVERIFY(!m.ok);
        QVERIFY(m.unverified);
        QCOMPARE(m.reasonCode, QStringLiteral("KEYTIPS_UNVERIFIED"));
        QCOMPARE(m.keytipStepLogs.size(), 1); // Stopped right after Alt verification failed!
    }

    // 4. Offline OCR locator: unique match succeeds, duplicate label blocks with CLICK_TARGET_AMBIGUOUS (R9)
    {
        Batch2MockDisplay disp(td.path());
        disp.running = true;
        wv::LocatorContext ctx;
        ctx.display = &disp;
        ctx.windowId = 0x7700;
        ctx.windowGeometry = QRect(20, 20, 800, 600);
        ctx.capabilities.offlineOcrAvailable = true;
        ctx.ocrOverride = [](const QImage &, const QPoint &) -> QList<wv::ControlNode> {
            wv::ControlNode n1;
            n1.name = QStringLiteral("数据透视表");
            n1.sourceLayer = QStringLiteral("ocr");
            n1.visible = true;
            n1.enabled = true;
            n1.rect = QRect(120, 80, 72, 24);
            wv::ControlNode d1 = n1;
            d1.name = QStringLiteral("复制");
            d1.rect = QRect(200, 80, 48, 24);
            wv::ControlNode d2 = d1;
            d2.rect = QRect(320, 80, 48, 24);
            return {n1, d1, d2};
        };

        wv::LocatorTarget uniq;
        uniq.targetName = QStringLiteral("数据透视表");
        const wv::LocatorMatch okM = wv::LocatorChain::locate(uniq, ctx);
        QVERIFY2(okM.ok && !okM.ambiguous, qPrintable(okM.detail));
        QCOMPARE(okM.strategyUsed, QStringLiteral("offline_ocr"));
        QCOMPARE(okM.clickPoint, QRect(120, 80, 72, 24).center());

        wv::LocatorTarget amb;
        amb.targetName = QStringLiteral("复制");
        const wv::LocatorMatch ambM = wv::LocatorChain::locate(amb, ctx);
        QVERIFY(!ambM.ok && ambM.ambiguous);
        QCOMPARE(ambM.reasonCode, QStringLiteral("CLICK_TARGET_AMBIGUOUS"));
    }

    // 5. End-to-end runner integration: empty Win32 ribbon uses KeyTips via LocatorChain and records locator_used/confidence
    {
        const QString deb = buildMockExeHarborDeb(td, QStringLiteral("microsoft-office-2024-mock"),
                                                  standardDaemonLauncher(QStringLiteral("microsoft-office-2024-mock")));
        QVERIFY(!deb.isEmpty());

        wv::TestCaseSpec ktCase;
        ktCase.caseId = QStringLiteral("TC-A4-KT-001");
        ktCase.name = QStringLiteral("Office Ribbon Insert Table via KeyTips");
        ktCase.category = wv::CategoryId::Interaction;
        ktCase.severity = wv::Severity::P1;
        ktCase.required = false;
        ktCase.intensity = wv::Intensity::Low;
        ktCase.source = wv::CaseSource::AiPlanned;
        ktCase.caseOrigin = QStringLiteral("ai_parsed");
        ktCase.dependsOn = QStringList{QStringLiteral("BASE-02")};
        ktCase.platforms = QStringList{QStringLiteral("WINE")};
        ktCase.requiresCaps = QStringList{QStringLiteral("pointer"), QStringLiteral("keyboard")};
        ktCase.preconditions = QStringList{QStringLiteral("APP_BUSINESS_READY")};
        wv::StepSpec s1;
        s1.id = QStringLiteral("s1");
        s1.action = QStringLiteral("click");
        s1.params = QJsonObject{
            {"id", "s1"}, {"action", "click"},
            {"target_name", QStringLiteral("表格")},
            {"target_path", QStringLiteral("插入 > 表格")},
            {"preferred_locator", QStringLiteral("keytips_accelerator")},
        };
        wv::StepSpec s2;
        s2.id = QStringLiteral("s2");
        s2.action = QStringLiteral("assert_window_responsive");
        s2.params = QJsonObject{{"id", "s2"}, {"action", "assert_window_responsive"}};
        ktCase.steps = {s1, s2};

        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-a4-e2e"));
        opts.explicitProfileId = QStringLiteral("PROFILE_OFFICE");
        opts.intensity = wv::Intensity::Low;
        opts.aiEnabled = false;
        opts.steadySampleMsOverride = 300;
        opts.stableWindowMsOverride = 0;
        opts.extraPlannedCases = {ktCase};
        opts.controlProbeFactory = []() -> wv::IControlProbe * { return new EmptyRibbonProbe(); };

        wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
            auto *d = new Batch2MockDisplay(wdir);
            d->keytipResponds = true;
            return d;
        });
        const wv::RunOutcome out = runner.run(opts);
        bool sawCase = false;
        for (const auto &c : out.result.cases) {
            if (c.caseId == QLatin1String("TC-A4-KT-001")) {
                sawCase = true;
                QCOMPARE(wv::toString(c.status), QStringLiteral("PASS"));
                QCOMPARE(c.locatorUsed, QStringLiteral("keytips_accelerator"));
                QVERIFY(c.locatorConfidence > 0.5 && c.locatorConfidence < 1.0);
            }
        }
        QVERIFY2(sawCase, "Missing TC-A4-KT-001 in end-to-end run");
    }
}

void TestReview7Batch2::testF6_RenderReferenceMissingMustBeBlockedNeverSkip() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildMockExeHarborDeb(td, QStringLiteral("b2-f6"), standardDaemonLauncher(QStringLiteral("b2-f6")));
    QVERIFY(!deb.isEmpty());

    // Optional CAT_RENDER case with missing reference_image MUST be BLOCKED (never SKIP!)
    wv::TestCaseSpec renderCase;
    renderCase.caseId = QStringLiteral("TC-F6-MISS");
    renderCase.name = QStringLiteral("Missing reference visual match");
    renderCase.category = wv::CategoryId::Render;
    renderCase.severity = wv::Severity::P3;
    renderCase.required = false;
    renderCase.intensity = wv::Intensity::Low;
    renderCase.source = wv::CaseSource::AiPlanned;
    renderCase.caseOrigin = QStringLiteral("ai_parsed");
    renderCase.dependsOn = QStringList{QStringLiteral("BASE-02")};
    renderCase.platforms = QStringList{QStringLiteral("WINE")};
    renderCase.requiresCaps = QStringList{QStringLiteral("display_capture"), QStringLiteral("visual_match")};
    renderCase.preconditions = QStringList{QStringLiteral("APP_BUSINESS_READY")};
    wv::StepSpec st;
    st.id = QStringLiteral("s1");
    st.action = QStringLiteral("assert_visual_match");
    st.params = QJsonObject{
        {"id", "s1"},
        {"action", "assert_visual_match"},
        {"reference_image", td.filePath(QStringLiteral("does_not_exist.png"))},
    };
    renderCase.steps.append(st);

    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-f6"));
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.intensity = wv::Intensity::Low;
    opts.aiEnabled = false;
    opts.steadySampleMsOverride = 300;
    opts.extraPlannedCases = {renderCase};

    wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
        return new Batch2MockDisplay(wdir);
    });
    const wv::RunOutcome out = runner.run(opts);
    bool found = false;
    for (const auto &c : out.result.cases) {
        if (c.caseId == QLatin1String("TC-F6-MISS")) {
            found = true;
            QCOMPARE(wv::toString(c.status), QStringLiteral("BLOCKED"));
            QCOMPARE(c.reasonCode, QStringLiteral("REFERENCE_IMAGE_MISSING"));
        }
    }
    QVERIFY(found);
}

void TestReview7Batch2::testF9_XattrRestoreAndEnvBlockedNoAppP0Defect() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    // Part A: PreparedPackage MUST restore user.WINEREPARSE xattrs declared in DEBIAN/postinst
    const QString postinst = QStringLiteral(
        "#!/bin/sh\n"
        "setfattr -n user.WINEREPARSE -v 0x0c00008024000000 \"/opt/exeharbor-apps/b2-xattr/template/drive_c/Program Files/App/AppVIsvSubsystems32.dll\"\n"
        "setfattr -n user.WINEREPARSE -v 0xdeadbeef \"/opt/exeharbor-apps/b2-xattr/../../etc/passwd\"\n");
    const QString deb = buildMockExeHarborDeb(
        td, QStringLiteral("b2-xattr"),
        standardDaemonLauncher(QStringLiteral("b2-xattr")),
        postinst);
    QVERIFY(!deb.isEmpty());

    wv::PreparedPackage pkg;
    QString err;
    QVERIFY2(wv::PreparedPackage::acquire(deb, &pkg, &err, td.filePath(QStringLiteral("cache"))), qPrintable(err));
    const QString targetFile = pkg.readOnlyRootfsDir
        + QStringLiteral("/opt/exeharbor-apps/b2-xattr/template/drive_c/Program Files/App/AppVIsvSubsystems32.dll");
    QVERIFY(QFileInfo(targetFile).isFile());
    char buf[64]{};
    const ssize_t xlen = ::lgetxattr(QFile::encodeName(targetFile).constData(), "user.WINEREPARSE", buf, sizeof(buf));
    QVERIFY2(xlen == 8, qPrintable(QStringLiteral("F9: Expected 8-byte restored user.WINEREPARSE xattr, got len=%1").arg(xlen)));
    const QByteArray expectedBytes = QByteArray::fromHex("0c00008024000000");
    QCOMPARE(QByteArray(buf, static_cast<int>(xlen)), expectedBytes);

    // Part B: WINE_REPARSE_XATTR_MISSING during launch MUST yield ENV_BLOCKED with 0 APP P0 defects!
    const QString failLauncher = QStringLiteral(
        "#!/bin/sh\n"
        "PKG=\"b2-reparse-fail\"\n"
        "CKEY=\"b2rp\"\n"
        "APP_ROOT=\"/opt/exeharbor-apps/b2-reparse-fail\"\n"
        "TEMPLATE=\"/opt/exeharbor-apps/b2-reparse-fail/template\"\n"
        "echo '0024:err:file:resolve_reparse_point Failed to read user.WINEREPARSE on AppVIsvSubsystems32.dll' >&2\n"
        "echo '0024:err:module:import_dll Library AppVIsvSubsystems32.dll not found (status c0000135)' >&2\n"
        "exit 53\n");
    const QString failDeb = buildMockExeHarborDeb(td, QStringLiteral("b2-reparse-fail"), failLauncher);
    QVERIFY(!failDeb.isEmpty());

    wv::RunOptions opts;
    opts.inputPath = failDeb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-f9-env"));
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.intensity = wv::Intensity::Low;
    opts.aiEnabled = false;
    opts.readyTimeoutMsOverride = 3000;
    opts.steadySampleMsOverride = 300;

    wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
        auto *d = new Batch2MockDisplay(wdir);
        d->neverMapWindow = true;
        return d;
    });
    const wv::RunOutcome out = runner.run(opts);
    QCOMPARE(wv::toString(out.result.summary.verdict), QStringLiteral("ENV_BLOCKED"));
    QCOMPARE(out.result.summary.totalUniqueDefects, 0);
    QCOMPARE(out.result.summary.defectsByAttribution.value(wv::FailureAttribution::App, 0), 0);
    bool sawBase02EnvBlocked = false;
    for (const auto &c : out.result.cases) {
        if (c.caseId == QLatin1String("BASE-02")) {
            QCOMPARE(wv::toString(c.status), QStringLiteral("ENV_BLOCKED"));
            QCOMPARE(c.reasonCode, QStringLiteral("WINE_REPARSE_XATTR_MISSING"));
            sawBase02EnvBlocked = true;
        }
    }
    QVERIFY(sawBase02EnvBlocked);
}

void TestReview7Batch2::testF10_OfficeReadyTimeoutAndTimeoutClassification() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildMockExeHarborDeb(td, QStringLiteral("b2-f10"), standardDaemonLauncher(QStringLiteral("b2-f10")));
    QVERIFY(!deb.isEmpty());

    // 1. No window mapped at all -> READY_TIMEOUT_NO_WINDOW + screenshot evidence
    {
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-f10-nowin"));
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.readyTimeoutMsOverride = 1200;
        opts.steadySampleMsOverride = 300;

        wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
            auto *d = new Batch2MockDisplay(wdir);
            d->neverMapWindow = true;
            return d;
        });
        const wv::RunOutcome out = runner.run(opts);
        bool checked = false;
        for (const auto &c : out.result.cases) {
            if (c.caseId == QLatin1String("BASE-02")) {
                checked = true;
                QCOMPARE(c.reasonCode, QStringLiteral("READY_TIMEOUT_NO_WINDOW"));
                QVERIFY2(!c.evidencePaths.isEmpty(), "F10: timeout must capture screenshot evidence");
            }
        }
        QVERIFY(checked);
        // Report must record effective ready_timeout_ms!
        QFile md(out.reportDir + QStringLiteral("/report.md"));
        QVERIFY(md.open(QIODevice::ReadOnly));
        const QString mdText = QString::fromUtf8(md.readAll());
        QVERIFY2(mdText.contains(QStringLiteral("1200 ms")), "F10: report.md must record effective ready timeout value");
    }

    // 2. Splash window mapped but never transitions to business window -> READY_TIMEOUT_UNSTABLE_WINDOW
    {
        wv::RunOptions opts;
        opts.inputPath = deb;
        opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
        opts.reportBaseDir = td.filePath(QStringLiteral("rep-f10-unstable"));
        opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
        opts.readyTimeoutMsOverride = 1200;
        opts.steadySampleMsOverride = 300;

        wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
            auto *d = new Batch2MockDisplay(wdir);
            d->onlyTinySplash = true;
            return d;
        });
        const wv::RunOutcome out = runner.run(opts);
        bool checked = false;
        for (const auto &c : out.result.cases) {
            if (c.caseId == QLatin1String("BASE-02")) {
                checked = true;
                QCOMPARE(c.reasonCode, QStringLiteral("READY_TIMEOUT_UNSTABLE_WINDOW"));
                QVERIFY(!c.evidencePaths.isEmpty());
            }
        }
        QVERIFY(checked);
    }
}

void TestReview7Batch2::testF11_EffectiveWineFingerprintFromBundledLauncher() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildMockExeHarborDeb(
        td, QStringLiteral("b2-wine11"),
        standardDaemonLauncher(QStringLiteral("b2-wine11"), true),
        QString(), true, QStringLiteral("wine-11.16 (Bundled Test)"));
    QVERIFY(!deb.isEmpty());

    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-f11"));
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.steadySampleMsOverride = 300;

    wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
        return new Batch2MockDisplay(wdir);
    });
    const wv::RunOutcome out = runner.run(opts);
    QFile rf(out.reportDir + QStringLiteral("/result.json"));
    QVERIFY(rf.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(rf.readAll()).object();
    const QJsonObject hostEnv = root.value(QLatin1String("host_env")).toObject();
    QCOMPARE(hostEnv.value(QLatin1String("effective_wine_version")).toString(),
             QStringLiteral("wine-11.16 (Bundled Test)"));
    QVERIFY(hostEnv.value(QLatin1String("effective_wine_path")).toString()
                .contains(QStringLiteral("/opt/exeharbor-apps/b2-wine11/wine/bin/wine")));
    QCOMPARE(out.result.capabilityReport.value(QLatin1String("effective_wine_version")).toString(),
             QStringLiteral("wine-11.16 (Bundled Test)"));

    QFile md(out.reportDir + QStringLiteral("/report.md"));
    QVERIFY(md.open(QIODevice::ReadOnly));
    const QString mdText = QString::fromUtf8(md.readAll());
    QVERIFY2(mdText.contains(QStringLiteral("wine-11.16 (Bundled Test)")),
             "F11: report.md must display effective runtime Wine version as primary fingerprint");
    QVERIFY2(mdText.contains(QStringLiteral("系统默认 Wine")),
             "F11: report.md must label host system Wine as reference");
}

void TestReview7Batch2::testF12AndF13_ThreeSourceTableAndTwoStageTelemetry() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString deb = buildMockExeHarborDeb(
        td, QStringLiteral("b2-f13"),
        standardDaemonLauncher(QStringLiteral("b2-f13")));
    QVERIFY(!deb.isEmpty());

    wv::RunOptions opts;
    opts.inputPath = deb;
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR "/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("rep-f13"));
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.steadySampleMsOverride = 400;

    wv::TestRunner runner([](const QString &wdir) -> wv::IDisplayDriver * {
        return new Batch2MockDisplay(wdir);
    });
    const wv::RunOutcome out = runner.run(opts);

    // F13: result.json MUST contain separate steady_baseline and active_operation telemetry sections!
    QFile rf(out.reportDir + QStringLiteral("/result.json"));
    QVERIFY(rf.open(QIODevice::ReadOnly));
    const QJsonObject root = QJsonDocument::fromJson(rf.readAll()).object();
    const QJsonObject tel = root.value(QLatin1String("telemetry")).toObject();
    QVERIFY2(tel.contains(QLatin1String("steady_baseline")), "F13: missing telemetry.steady_baseline");
    QVERIFY2(tel.contains(QLatin1String("active_operation")), "F13: missing telemetry.active_operation");
    const QJsonObject activeOp = tel.value(QLatin1String("active_operation")).toObject();
    QVERIFY2(activeOp.value(QLatin1String("samples_collected")).toInt(0) >= 2,
             "F13: active_operation must collect telemetry samples spanning business cases");

    QFile md(out.reportDir + QStringLiteral("/report.md"));
    QVERIFY(md.open(QIODevice::ReadOnly));
    const QString mdText = QString::fromUtf8(md.readAll());
    QVERIFY2(mdText.contains(QStringLiteral("操作期")), "F13: report.md must summarize active_operation phase");
}

QTEST_MAIN(TestReview7Batch2)
#include "test_review7_batch2.moc"
