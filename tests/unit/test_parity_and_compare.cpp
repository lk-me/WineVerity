#include "analyzer/package_analyzer.h"
#include "display/display_driver.h"
#include "engine/test_runner.h"
#include "parity/image_diff.h"
#include "parity/parity_comparator.h"
#include "report/report_writer.h"

#include <QtTest/QtTest>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QPainter>
#include <QProcess>
#include <QTemporaryDir>

namespace {

// Visual-only mock driver for B02 capability boundary validation
class MockVisualOnlyDriver : public wv::IDisplayDriver {
public:
    MockVisualOnlyDriver() {
        m_frame = QImage(400, 260, QImage::Format_RGB32);
        m_frame.fill(QColor(235, 240, 246));
        QPainter p(&m_frame);
        p.fillRect(24, 24, 352, 44, QColor(42, 110, 187));
        p.fillRect(24, 90, 140, 36, QColor(90, 160, 100));
        p.fillRect(184, 90, 140, 36, QColor(180, 110, 70));
    }

    QString driverName() const override { return QStringLiteral("mock_visual_only"); }
    QStringList capabilities() const override {
        return QStringList{
            QStringLiteral("display_capture"),
            QStringLiteral("window_match"),
            QStringLiteral("visual_match"),
            QStringLiteral("pointer"),
            QStringLiteral("keyboard"),
        };
    }
    QString displayName() const override { return QStringLiteral(":999"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { m_running = true; return true; }
    void stop() override { m_running = false; }
    bool isRunning() const override { return m_running; }
    QList<wv::WindowInfo> listWindows() override {
        wv::WindowInfo w;
        w.windowId = 0x12345;
        w.title = QStringLiteral("Mock Visual Fixture");
        w.geometry = QRect(40, 40, 400, 260);
        return {w};
    }
    QImage captureWindow(quint64) override { return m_frame; }
    QImage captureScreen() override { return m_frame; }
    bool pingWindow(quint64, int, int *) override { return false; }
    bool closeWindow(quint64) override { return true; }
    bool activateWindow(quint64) override { return true; }
    bool sendKeySym(quint32) override { return true; }
    bool sendClick(int, int, int) override { return true; }
    void releaseAllKeys() override {}

private:
    bool m_running = false;
    QImage m_frame;
};

QImage drawChartSample(int legendOffsetX) {
    QImage img(320, 200, QImage::Format_RGB32);
    img.fill(Qt::white);
    QPainter p(&img);
    p.setPen(QPen(Qt::black, 2));
    p.drawLine(30, 170, 290, 170);
    p.drawLine(30, 20, 30, 170);
    p.fillRect(50, 90, 36, 80, QColor(42, 110, 187));
    p.fillRect(110, 60, 36, 110, QColor(70, 165, 110));
    // Legend box slightly shifted in B05
    p.fillRect(200 + legendOffsetX, 30, 70, 28, QColor(220, 90, 60));
    return img;
}

} // namespace

class TestParityAndCompare : public QObject {
    Q_OBJECT

private slots:
    void testImageDiffAndLegendShiftB05();
    void testParityCompareDivergenceAndNonComparableB03();
    void testVisualOnlyDriverCapabilityBoundaryB02();
    void testDeepinSparkDebAnalysis();
};

void TestParityAndCompare::testImageDiffAndLegendShiftB05() {
    const QImage base = drawChartSample(0);
    const QImage same = drawChartSample(0);
    const QImage shifted = drawChartSample(8);
    const QImage small(160, 100, QImage::Format_RGB32);

    const auto dSame = wv::ImageDiff::compare(base, same);
    QVERIFY(dSame.comparable);
    QCOMPARE(dSame.hammingDistance, 0);
    QVERIFY(dSame.ssim > 0.9999);
    QCOMPARE(dSame.pixelDiffRatio, 0.0);

    // B05: slight chart legend offset produces measurable diff & 3-panel diff heatmap
    const auto dShift = wv::ImageDiff::compare(base, shifted);
    QVERIFY(dShift.comparable);
    QVERIFY(dShift.pixelDiffRatio > 0.005);
    QVERIFY(dShift.ssim < 0.999);
    QCOMPARE(dShift.diffHeatmap.width(), base.width() * 3 + 8);
    QCOMPARE(dShift.diffHeatmap.height(), base.height());

    // Resolution mismatch must be explicitly marked non-comparable
    const auto dRes = wv::ImageDiff::compare(base, small);
    QVERIFY(!dRes.comparable);
    QVERIFY(dRes.nonComparableReason.contains(QStringLiteral("RESOLUTION_MISMATCH")));
}

void TestParityAndCompare::testParityCompareDivergenceAndNonComparableB03() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    auto createMockReport = [&](const QString &name,
                                const QString &payloadSha,
                                wv::CaseStatus tc2Status,
                                int legendOffset) -> QString {
        const QString dir = td.filePath(name);
        wv::RunResult r;
        r.runId = name;
        r.entryId = QStringLiteral("demo-app");
        r.appName = QStringLiteral("Demo App");
        r.appVersion = QStringLiteral("1.0");
        r.startedAtIso = QStringLiteral("2026-12-16T10:00:00Z");
        r.finishedAtIso = QStringLiteral("2026-12-16T10:00:05Z");
        r.manifest.inputSha256 = payloadSha;
        r.manifest.inputType = QStringLiteral("deb");
        r.plan.appProfile = QStringLiteral("PROFILE_UTILITY_TOOL");
        r.plan.templateVersion = QStringLiteral("0.2");
        r.telemetry.firstReadyMs = 1500;
        r.runStatus = wv::RunStatus::Completed;
        r.cleanupStatus = wv::CleanupStatus::Ok;

        QString err;
        const bool treeOk = wv::ReportWriter::ensureReportTree(dir, &err);
        if (!treeOk) return {};
        const QString shotRel = QStringLiteral("assets/screenshots/render.png");
        drawChartSample(legendOffset).save(dir + QLatin1Char('/') + shotRel, "PNG");

        wv::CaseResult c1, c2;
        c1.caseId = QStringLiteral("BASE-02");
        c1.name = QStringLiteral("Ready");
        c1.severity = wv::Severity::P0;
        c1.status = wv::CaseStatus::Pass;
        c1.evidencePaths = QStringList{shotRel};

        c2.caseId = QStringLiteral("TC-UTL-002");
        c2.name = QStringLiteral("Shortcuts");
        c2.severity = wv::Severity::P1;
        c2.status = tc2Status;
        if (tc2Status == wv::CaseStatus::Fail) c2.reasonCode = QStringLiteral("SHORTCUT_NO_EFFECT");

        r.cases = {c1, c2};
        r.summary = wv::ResultAggregator::aggregate(r);
        if (!wv::ReportWriter::publish(dir, r, &err)) return {};
        return dir;
    };

    const QString runA = createMockReport(QStringLiteral("wine-run-a"), QStringLiteral("aaaa1111"), wv::CaseStatus::Fail, 0);
    const QString runB = createMockReport(QStringLiteral("wine-run-b"), QStringLiteral("aaaa1111"), wv::CaseStatus::Pass, 8);
    const QString runDiffData = createMockReport(QStringLiteral("wine-run-c"), QStringLiteral("bbbb2222"), wv::CaseStatus::Pass, 0);

    // 1. Comparable pair locates first divergence and generates independent comparison_report.md
    {
        const QString outDir = td.filePath(QStringLiteral("cmp-ab"));
        wv::ComparisonReport rep;
        QString err;
        QVERIFY2(wv::ParityComparator::compareRuns(runA, runB, outDir, &rep, &err), qPrintable(err));
        QVERIFY(rep.functionalComparable);
        QVERIFY(rep.visualComparable);
        QCOMPARE(rep.firstDivergenceCaseId, QStringLiteral("TC-UTL-002"));
        QVERIFY(QFileInfo(outDir + QStringLiteral("/comparison_report.md")).isFile());
        QVERIFY(QFileInfo(outDir + QStringLiteral("/comparison_result.json")).isFile());
        QVERIFY(QFileInfo(outDir + QStringLiteral("/diff_images/BASE-02_diff.png")).isFile());
        // Single-side failure must NOT automatically claim Wine bug
        QVERIFY(rep.attributionNote.contains(QStringLiteral("verify"), Qt::CaseInsensitive));
    }

    // 2. Replaced test data (different SHA-256) marks functional & visual dimensions non-comparable (B03)
    {
        const QString outDir = td.filePath(QStringLiteral("cmp-ac"));
        wv::ComparisonReport rep;
        QString err;
        QVERIFY2(wv::ParityComparator::compareRuns(runA, runDiffData, outDir, &rep, &err), qPrintable(err));
        QVERIFY(!rep.functionalComparable);
        QVERIFY(rep.functionalNonComparableReason.contains(QStringLiteral("PAYLOAD_HASH_MISMATCH")));
        QVERIFY(!rep.visualComparable);
        QVERIFY(rep.firstDivergenceCaseId.isEmpty());
    }
}

void TestParityAndCompare::testVisualOnlyDriverCapabilityBoundaryB02() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    // Create a minimal harmless shell entry script so L1 sandbox can launch it
    const QString script = td.filePath(QStringLiteral("dummy.sh"));
    {
        QFile f(script);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("#!/bin/sh\nsleep 2\n");
    }
    QFile::setPermissions(script, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);

    wv::TestRunner runner([](const QString &) -> wv::IDisplayDriver * {
        return new MockVisualOnlyDriver();
    });

    wv::RunOptions opts;
    opts.inputPath = script;
    opts.explicitProfileId = QStringLiteral("PROFILE_UTILITY_TOOL");
    opts.profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
    opts.reportBaseDir = td.filePath(QStringLiteral("reports"));
    opts.disableProcessTelemetry = true; // Simulate visual/input-only driver

    const wv::RunOutcome out = runner.run(opts);
    QVERIFY(out.published);

    QHash<QString, wv::CaseResult> byId;
    for (const auto &c : out.result.cases) byId.insert(c.caseId, c);

    // Pure visual cases must run and PASS
    QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-001")].status), QStringLiteral("PASS"));
    QCOMPARE(wv::toString(byId[QStringLiteral("TC-UTL-003")].status), QStringLiteral("PASS"));

    // Process-dependent required cases must be BLOCKED (CAPABILITY_MISSING)
    QCOMPARE(wv::toString(byId[QStringLiteral("BASE-03")].status), QStringLiteral("BLOCKED"));
    QCOMPARE(byId[QStringLiteral("BASE-03")].reasonCode, QStringLiteral("CAPABILITY_MISSING"));
    QCOMPARE(wv::toString(byId[QStringLiteral("BASE-04")].status), QStringLiteral("BLOCKED"));
    QCOMPARE(wv::toString(byId[QStringLiteral("BASE-06")].status), QStringLiteral("BLOCKED"));

    // Telemetry JSON must keep null for uncollected metrics (never fake 0!)
    const QJsonObject tel = out.result.telemetry.toJson();
    QVERIFY(tel.value(QLatin1String("peak_pss_mib")).isNull());
    QVERIFY(tel.value(QLatin1String("peak_rss_mib")).isNull());
    QVERIFY(tel.value(QLatin1String("peak_cpu_percent")).isNull());
}

void TestParityAndCompare::testDeepinSparkDebAnalysis() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString stage = td.filePath(QStringLiteral("stage"));
    const QString appRoot = stage + QStringLiteral("/opt/apps/com.spark.sample");
    QDir().mkpath(stage + QStringLiteral("/DEBIAN"));
    QDir().mkpath(appRoot + QStringLiteral("/entries/applications"));
    QDir().mkpath(appRoot + QStringLiteral("/files"));

    auto writeText = [](const QString &p, const QByteArray &data, bool exec = false) -> bool {
        QFile f(p);
        if (!f.open(QIODevice::WriteOnly)) return false;
        f.write(data);
        if (exec) {
            f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner
                             | QFileDevice::ReadGroup | QFileDevice::ExeGroup
                             | QFileDevice::ReadOther | QFileDevice::ExeOther);
        }
        return true;
    };

    QVERIFY(writeText(stage + QStringLiteral("/DEBIAN/control"),
              "Package: com.spark.sample\nVersion: 2.3.4\nArchitecture: amd64\n"
              "Maintainer: Spark QA <qa@spark.local>\nDepends: spark-dwine-helper\n"
              "Description: Spark wine sample package\n"));
    QVERIFY(writeText(appRoot + QStringLiteral("/info.json"),
              R"({"appid":"com.spark.sample","name":"Spark Sample Tool","version":"2.3.4"})"));
    QVERIFY(writeText(appRoot + QStringLiteral("/files/run.sh"),
              "#!/bin/bash\n"
              "BOTTLENAME=\"com.spark.sample\"\n"
              "APPDIR=\"/opt/apps/com.spark.sample/files\"\n"
              "WINE_CMD=\"deepin-wine6-stable\"\n"
              "EXEC_PATH=\"c:/Program Files/SparkSample/Sample.exe\"\n"
              "# files.7z extracted on first boot\n",
              true));
    QVERIFY(writeText(appRoot + QStringLiteral("/entries/applications/com.spark.sample.desktop"),
              "[Desktop Entry]\nType=Application\nName=Spark Sample Tool\n"
              "Exec=/opt/apps/com.spark.sample/files/run.sh %U\nCategories=Utility;\n"));

    const QString debPath = td.filePath(QStringLiteral("spark-sample.deb"));
    QProcess dpkg;
    dpkg.start(QStringLiteral("dpkg-deb"), {QStringLiteral("--root-owner-group"), QStringLiteral("--build"), stage, debPath});
    QVERIFY(dpkg.waitForFinished(30000));
    QCOMPARE(dpkg.exitCode(), 0);

    wv::AppManifest m;
    QString err;
    QVERIFY2(wv::PackageAnalyzer::analyze(debPath, &m, &err), qPrintable(err));
    QCOMPARE(m.debPackage, QStringLiteral("com.spark.sample"));
    QCOMPARE(m.entries.size(), 1);
    const auto &e = m.entries.first();
    QVERIFY(e.valid);
    QCOMPARE(e.layoutType, QStringLiteral("deepin_spark"));
    QCOMPARE(e.packageName, QStringLiteral("com.spark.sample"));
    QCOMPARE(e.appRoot, QStringLiteral("/opt/apps/com.spark.sample"));
    QCOMPARE(e.wineBinExpr, QStringLiteral("deepin-wine6-stable"));
    QCOMPARE(e.winEntryPath, QStringLiteral("c:/Program Files/SparkSample/Sample.exe"));
}

QTEST_MAIN(TestParityAndCompare)
#include "test_parity_and_compare.moc"
