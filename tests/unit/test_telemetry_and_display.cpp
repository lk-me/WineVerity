#include "display/xvfb_display_driver.h"
#include "monitor/telemetry_monitor.h"
#include "sandbox/l1_sandbox.h"

#include <QtTest/QtTest>
#include <QPainter>
#include <QTemporaryDir>

class TestTelemetryAndDisplay : public QObject {
    Q_OBJECT

private slots:
    void testMemoryTrendScenariosA10();
    void testFrameBlankAnalysisA04();
    void testXvfbLifecycleAndCapture();
    void testL1SandboxPreflightAndIdempotentCleanup();
};

void TestTelemetryAndDisplay::testMemoryTrendScenariosA10() {
    // 1. Insufficient samples (< minSamples after warmup)
    {
        QList<wv::TelemetrySample> few;
        for (int i = 0; i < 4; ++i) {
            wv::TelemetrySample s;
            s.elapsedMs = 6000 + i * 1000;
            s.hasPss = true;
            s.totalPssMiB = 50.0;
            few.append(s);
        }
        const auto ev = wv::TelemetryMonitor::evaluateMemoryTrend(few, 5000, 10, 32.0);
        QCOMPARE(ev.trend, QStringLiteral("insufficient_samples"));
        QVERIFY(!ev.hasSlope);
    }

    // 2. Stable memory after warmup (flat ~100 MiB)
    {
        QList<wv::TelemetrySample> flat;
        for (int i = 0; i < 15; ++i) {
            wv::TelemetrySample s;
            s.elapsedMs = 5000 + i * 2000;
            s.hasPss = true;
            s.totalPssMiB = 100.0 + ((i % 2 == 0) ? 0.2 : -0.2);
            flat.append(s);
        }
        const auto ev = wv::TelemetryMonitor::evaluateMemoryTrend(flat, 5000, 10, 32.0);
        QCOMPARE(ev.trend, QStringLiteral("stable"));
        QCOMPARE(ev.metricUsed, QStringLiteral("pss"));
        QVERIFY(ev.hasSlope);
        QVERIFY(ev.slopeMiBPerMin < 5.0);
    }

    // 3. Sustained memory growth (~60 MiB/min > 32 MiB/min threshold)
    {
        QList<wv::TelemetrySample> grow;
        for (int i = 0; i < 15; ++i) {
            wv::TelemetrySample s;
            s.elapsedMs = 5000 + i * 2000; // +2s per step -> +2 MiB per step = 60 MiB/min
            s.hasPss = true;
            s.totalPssMiB = 80.0 + static_cast<double>(i) * 2.0;
            grow.append(s);
        }
        const auto ev = wv::TelemetryMonitor::evaluateMemoryTrend(grow, 5000, 10, 32.0);
        QCOMPARE(ev.trend, QStringLiteral("suspected_growth"));
        QVERIFY(ev.slopeMiBPerMin > 55.0);
    }
}

void TestTelemetryAndDisplay::testFrameBlankAnalysisA04() {
    // Pure white window must be detected as blank (A04)
    QImage whiteImg(400, 240, QImage::Format_RGB32);
    whiteImg.fill(Qt::white);
    const auto w = wv::IDisplayDriver::analyzeBlankness(whiteImg);
    QVERIFY(w.valid);
    QVERIFY(w.isBlank);
    QVERIFY(w.mostlyWhite);

    // Pure black window must be detected as blank
    QImage blackImg(400, 240, QImage::Format_RGB32);
    blackImg.fill(Qt::black);
    const auto b = wv::IDisplayDriver::analyzeBlankness(blackImg);
    QVERIFY(b.valid);
    QVERIFY(b.isBlank);
    QVERIFY(b.mostlyBlack);

    // Non-blank UI with contrast content must pass
    QImage uiImg(400, 240, QImage::Format_RGB32);
    uiImg.fill(QColor(236, 242, 248));
    {
        QPainter p(&uiImg);
        p.fillRect(20, 20, 360, 50, QColor(42, 110, 187));
        p.fillRect(20, 90, 120, 36, QColor(200, 210, 220));
        p.fillRect(160, 90, 120, 36, QColor(80, 140, 80));
    }
    const auto u = wv::IDisplayDriver::analyzeBlankness(uiImg);
    QVERIFY(u.valid);
    QVERIFY(!u.isBlank);
}

void TestTelemetryAndDisplay::testXvfbLifecycleAndCapture() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    wv::XvfbDisplayDriver drv(td.path());
    QString err;
    QVERIFY2(drv.start(1024, 768, &err), qPrintable(err));
    QVERIFY(drv.isRunning());
    QVERIFY(drv.displayName().startsWith(':'));
    QVERIFY(drv.capabilities().contains(QStringLiteral("display_capture")));

    const QImage shot = drv.captureScreen();
    QVERIFY(!shot.isNull());
    QCOMPARE(shot.width(), 1024);
    QCOMPARE(shot.height(), 768);

    drv.stop();
    QVERIFY(!drv.isRunning());
    // Idempotent second stop
    drv.stop();
    QVERIFY(!drv.isRunning());
}

void TestTelemetryAndDisplay::testL1SandboxPreflightAndIdempotentCleanup() {
    QString reason, err;
    QVERIFY2(wv::L1Sandbox::preflightIsolation(&reason, &err), qPrintable(err));

    wv::L1Sandbox sb(QStringLiteral("unit-sb-test-001"));
    wv::AppManifest m;
    m.inputType = QStringLiteral("exe");
    wv::CandidateEntry e;
    e.entryId = QStringLiteral("dummy");
    QVERIFY2(sb.prepare(m, e, &reason, &err), qPrintable(err));
    QVERIFY(QDir(sb.paths().sandboxRoot).exists());

    QString detail;
    QCOMPARE(wv::toString(sb.cleanup(false, &detail)), QStringLiteral("OK"));
    QVERIFY(!QDir(sb.paths().sandboxRoot).exists());
    // Repeated cleanup must remain safe and idempotent (A06)
    QCOMPARE(wv::toString(sb.cleanup(false, &detail)), QStringLiteral("OK"));
}

QTEST_MAIN(TestTelemetryAndDisplay)
#include "test_telemetry_and_display.moc"
