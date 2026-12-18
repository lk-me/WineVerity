#include "widgets/hud_preview_widget.h"

#include "i18n/i18n.h"
#include "theme/apple_theme.h"
#include "widgets/apple_widgets.h"

#include <QDateTime>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QSplitter>
#include <QVBoxLayout>

namespace wv {

HudCanvasWidget::HudCanvasWidget(QWidget *parent)
    : QWidget(parent) {
    setMinimumSize(360, 170);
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
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    // Apple Studio dark rounded monitor canvas
    QPainterPath clipPath;
    clipPath.addRoundedRect(rect().adjusted(1, 1, -1, -1), 12.0, 12.0);
    p.save();
    p.setClipPath(clipPath);
    QLinearGradient bg(0, 0, 0, height());
    bg.setColorAt(0.0, QColor(24, 24, 28));
    bg.setColorAt(1.0, QColor(15, 15, 18));
    p.fillRect(rect(), bg);

    if (m_frame.isNull()) {
        p.setPen(QColor(152, 152, 162));
        p.drawText(rect(), Qt::AlignCenter,
                   trBi("等待测试启动或截取应用画面...\n（前台可视化模式支持 Xephyr 嵌套视口与透明 HUD 叠加）",
                        "Waiting for test run or captured frames...\n(Foreground visual mode supports Xephyr viewport & HUD overlay)"));
        p.restore();
        p.setPen(QPen(QColor(255, 255, 255, 28), 1.0));
        p.drawPath(clipPath);
        return;
    }

    const QSize scaled = m_frame.size().scaled(size() - QSize(24, 56), Qt::KeepAspectRatio);
    const QRect targetRect((width() - scaled.width()) / 2,
                           (height() - scaled.height() - 34) / 2,
                           scaled.width(),
                           scaled.height());
    p.drawImage(targetRect, m_frame);

    // Translucent Apple blue highlight frame
    p.setPen(QPen(QColor(10, 132, 255, 210), 2.0));
    p.drawRoundedRect(targetRect.adjusted(1, 1, -1, -1), 6.0, 6.0);

    // Frosted translucent macOS HUD pill bar at bottom
    const QRectF hudBar(14.0, height() - 38.0, width() - 28.0, 28.0);
    QPainterPath pill;
    pill.addRoundedRect(hudBar, 9.0, 9.0);
    p.fillPath(pill, QColor(28, 28, 32, 224));
    p.setPen(QPen(QColor(255, 255, 255, 42), 1.0));
    p.drawPath(pill);
    p.setPen(QColor(245, 245, 247));
    const QString cap = m_hud.caseId.isEmpty()
        ? trBi("HUD 实时观测中", "HUD Live Monitoring")
        : QStringLiteral("● HUD · %1  %2").arg(m_hud.caseId, m_hud.caption);
    p.drawText(hudBar.adjusted(12.0, 0.0, -12.0, 0.0), Qt::AlignVCenter | Qt::AlignLeft, cap);

    p.restore();
    p.setPen(QPen(QColor(255, 255, 255, 32), 1.0));
    p.drawPath(clipPath);
}

// ==================== HudPreviewWidget ====================

HudPreviewWidget::HudPreviewWidget(QWidget *parent)
    : QWidget(parent) {
    auto *root = new QVBoxLayout(this);
    root->setContentsMargins(2, 2, 2, 2);
    root->setSpacing(10);

    m_telemetryBar = new QLabel(this);
    m_telemetryBar->setObjectName(QStringLiteral("AppleSummaryBanner"));
    root->addWidget(m_telemetryBar);

    auto *splitter = new QSplitter(Qt::Vertical, this);
    auto *canvasCard = new AppleCard(splitter);
    auto *canvasLay = new QVBoxLayout(canvasCard);
    canvasLay->setContentsMargins(10, 10, 10, 10);
    m_canvas = new HudCanvasWidget(canvasCard);
    canvasLay->addWidget(m_canvas);
    splitter->addWidget(canvasCard);

    auto *logCard = new AppleCard(splitter);
    auto *logLayout = new QVBoxLayout(logCard);
    logLayout->setContentsMargins(14, 10, 14, 12);
    logLayout->setSpacing(6);
    m_logTitle = new QLabel(logCard);
    m_logTitle->setObjectName(QStringLiteral("AppleSectionTitle"));
    m_logView = new QPlainTextEdit(logCard);
    m_logView->setReadOnly(true);
    m_logView->setMinimumHeight(130);
    m_logView->setFont(AppleTheme::preferredMonoFont(10));
    m_logView->setMaximumBlockCount(1000);
    logLayout->addWidget(m_logTitle);
    logLayout->addWidget(m_logView);
    splitter->addWidget(logCard);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    splitter->setChildrenCollapsible(false);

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
