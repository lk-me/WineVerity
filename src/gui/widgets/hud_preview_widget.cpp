#include "widgets/hud_preview_widget.h"

#include "i18n/i18n.h"

#include <QDateTime>
#include <QPainter>
#include <QSplitter>
#include <QVBoxLayout>

namespace wv {

HudCanvasWidget::HudCanvasWidget(QWidget *parent)
    : QWidget(parent) {
    setMinimumSize(420, 280);
    setAttribute(Qt::WA_OpaquePaintEvent, true);
}

void HudCanvasWidget::updateFrame(const QImage &frame, const HudEvent &hud) {
    m_frame = frame;
    m_hud = hud;
    update();
}

void HudCanvasWidget::clearFrame() {
    m_frame = QImage();
    m_hud = HudEvent{};
    update();
}

void HudCanvasWidget::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    p.fillRect(rect(), QColor(22, 26, 33));

    if (m_frame.isNull()) {
        p.setPen(QColor(150, 162, 178));
        p.drawText(rect(), Qt::AlignCenter,
                   trBi("等待测试启动或截取应用画面...\n（前台可视化模式支持 Xephyr 嵌套视口与透明 HUD 叠加）",
                        "Waiting for test run or captured frames...\n(Foreground visual mode supports Xephyr viewport & HUD overlay)"));
        return;
    }

    const QSize scaled = m_frame.size().scaled(size() - QSize(16, 48), Qt::KeepAspectRatio);
    const QRect targetRect((width() - scaled.width()) / 2,
                           (height() - scaled.height() - 28) / 2,
                           scaled.width(),
                           scaled.height());
    p.drawImage(targetRect, m_frame);

    // Draw translucent HUD highlight box (non-intrusive overlay)
    p.setPen(QPen(QColor(239, 68, 68, 220), 2));
    p.drawRect(targetRect.adjusted(1, 1, -1, -1));

    // HUD caption bar at bottom
    const QRect hudBar(8, height() - 32, width() - 16, 26);
    p.fillRect(hudBar, QColor(15, 23, 42, 220));
    p.setPen(QColor(241, 245, 249));
    const QString cap = m_hud.caseId.isEmpty()
        ? trBi("HUD 实时观测中", "HUD Live Monitoring")
        : QStringLiteral("[HUD · %1] %2").arg(m_hud.caseId, m_hud.caption);
    p.drawText(hudBar.adjusted(8, 0, -8, 0), Qt::AlignVCenter | Qt::AlignLeft, cap);
}

// ==================== HudPreviewWidget ====================

HudPreviewWidget::HudPreviewWidget(QWidget *parent)
    : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(6, 6, 6, 6);

    m_telemetryBar = new QLabel(this);
    m_telemetryBar->setStyleSheet(
        QStringLiteral("QLabel { background: #f1f5f9; border: 1px solid #cbd5e1; border-radius: 4px; padding: 6px 10px; font-weight: 600; color: #0f172a; }"));
    root->addWidget(m_telemetryBar);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    m_canvas = new HudCanvasWidget(splitter);
    splitter->addWidget(m_canvas);

    auto *logContainer = new QWidget(splitter);
    auto *logLayout = new QVBoxLayout(logContainer);
    logLayout->setContentsMargins(0, 4, 0, 0);
    m_logTitle = new QLabel(logContainer);
    m_logView = new QPlainTextEdit(logContainer);
    m_logView->setReadOnly(true);
    m_logView->setMaximumBlockCount(1000);
    logLayout->addWidget(m_logTitle);
    logLayout->addWidget(m_logView);
    splitter->addWidget(logContainer);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 1);

    root->addWidget(splitter, 1);

    connect(&I18n::instance(), &I18n::languageChanged, this, &HudPreviewWidget::retranslateUi);
    retranslateUi();
}

void HudPreviewWidget::updateFrame(const QImage &frame, const HudEvent &hud) {
    m_canvas->updateFrame(frame, hud);
}

void HudPreviewWidget::appendLog(const QString &stage, const QString &message) {
    const QString ts = QDateTime::currentDateTime().toString(QStringLiteral("HH:mm:ss"));
    m_logView->appendPlainText(QStringLiteral("[%1] [%2] %3").arg(ts, stage, message));
}

void HudPreviewWidget::updateTelemetry(const TelemetrySummary &telemetry) {
    m_lastTelemetry = telemetry;
    m_hasTelemetry = true;
    retranslateUi();
}

void HudPreviewWidget::clearAll() {
    m_canvas->clearFrame();
    m_logView->clear();
    m_hasTelemetry = false;
    retranslateUi();
}

void HudPreviewWidget::retranslateUi() {
    m_logTitle->setText(trBi("实时执行事件流 (events.jsonl)", "Live Execution Events (events.jsonl)"));
    if (!m_hasTelemetry) {
        m_telemetryBar->setText(trBi("L0 遥测基线：等待执行采样...", "L0 Telemetry Baseline: awaiting samples..."));
    } else {
        const QString ready = m_lastTelemetry.firstReadyMs >= 0
            ? QStringLiteral("%1 ms").arg(m_lastTelemetry.firstReadyMs)
            : trBi("未采到", "N/A");
        const QString pss = m_lastTelemetry.hasPss
            ? QStringLiteral("%1 MiB").arg(m_lastTelemetry.peakPssMiB, 0, 'f', 1)
            : trBi("未采到", "N/A");
        const QString rss = m_lastTelemetry.hasRss
            ? QStringLiteral("%1 MiB").arg(m_lastTelemetry.peakRssMiB, 0, 'f', 1)
            : trBi("未采到", "N/A");
        m_telemetryBar->setText(
            trBi("首次就绪: %1 | 峰值 PSS: %2 | 峰值 RSS: %3 | 回收前残留: %4 | 僵尸进程: %5",
                 "First Ready: %1 | Peak PSS: %2 | Peak RSS: %3 | Residual Procs: %4 | Zombies: %5")
                .arg(ready, pss, rss)
                .arg(m_lastTelemetry.residualBusinessProcsBeforeCleanup)
                .arg(m_lastTelemetry.zombieProcsBeforeCleanup));
    }
    m_canvas->update();
}

} // namespace wv
