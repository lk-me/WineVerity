#include "widgets/apple_widgets.h"

#include <QEasingCurve>
#include <QGraphicsOpacityEffect>
#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QPropertyAnimation>
#include <QRadialGradient>
#include <QStyle>

#include <cmath>

namespace wv {

// ==================== AppleCard ====================

AppleCard::AppleCard(QWidget *parent)
    : QFrame(parent) {
    setObjectName(QStringLiteral("AppleCard"));
    setFrameShape(QFrame::NoFrame);
    // NOTE: Intentionally avoid QGraphicsDropShadowEffect on container cards wrapping QTreeView /
    // QPlainTextEdit / QTextBrowser. On Linux X11 + VMware/QXL/VirtualBox, VM suspend/wake or
    // XRandR layout transitions invalidate Qt5's offscreen QGraphicsEffect pixmap cache and can
    // blank out child scroll views. Instead, paint crisp hairline + bottom elevation directly.
    connect(&AppleTheme::instance(), &AppleTheme::appearanceChanged,
            this, &AppleCard::onAppearanceChanged);
}

void AppleCard::onAppearanceChanged(AppleAppearance) {
    update();
}

void AppleCard::paintEvent(QPaintEvent *event) {
    QFrame::paintEvent(event);
    // Paint subtle macOS top specular highlight & crisp bottom elevation rim without offscreen effect cache
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const bool dark = AppleTheme::instance().isDark();
    QLinearGradient spec(0, 1, width(), 1);
    spec.setColorAt(0.0, QColor(255, 255, 255, 0));
    spec.setColorAt(0.2, QColor(255, 255, 255, dark ? 32 : 170));
    spec.setColorAt(0.8, QColor(255, 255, 255, dark ? 32 : 170));
    spec.setColorAt(1.0, QColor(255, 255, 255, 0));
    p.setPen(QPen(QBrush(spec), 1.0));
    p.drawLine(QPointF(16.0, 1.5), QPointF(std::max(16.0, width() - 16.0), 1.5));

    QLinearGradient bottomRim(0, height() - 1, width(), height() - 1);
    bottomRim.setColorAt(0.0, QColor(0, 0, 0, 0));
    bottomRim.setColorAt(0.15, QColor(0, 0, 0, dark ? 70 : 18));
    bottomRim.setColorAt(0.85, QColor(0, 0, 0, dark ? 70 : 18));
    bottomRim.setColorAt(1.0, QColor(0, 0, 0, 0));
    p.setPen(QPen(QBrush(bottomRim), 1.0));
    p.drawLine(QPointF(14.0, height() - 0.5), QPointF(std::max(14.0, width() - 14.0), height() - 0.5));
}

// ==================== AppleGlassHeader ====================

AppleGlassHeader::AppleGlassHeader(QWidget *parent)
    : QWidget(parent) {
    setFixedHeight(54);
    m_pulseTimer.setInterval(60);
    connect(&m_pulseTimer, &QTimer::timeout, this, [this]() {
        m_pulsePhase += 0.22;
        if (m_pulsePhase > 6.2831853) m_pulsePhase -= 6.2831853;
        update();
    });
    connect(&AppleTheme::instance(), &AppleTheme::appearanceChanged,
            this, [this](AppleAppearance) { update(); });
}

void AppleGlassHeader::setRunningPulse(bool running) {
    m_running = running;
    if (running) {
        if (!m_pulseTimer.isActive()) m_pulseTimer.start();
    } else {
        m_pulseTimer.stop();
        m_pulsePhase = 0.0;
    }
    update();
}

void AppleGlassHeader::paintEvent(QPaintEvent *) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);
    const bool dark = AppleTheme::instance().isDark();

    // Translucent frosted toolbar surface gradient (U7: no fake macOS traffic-light circles)
    QLinearGradient bg(0, 0, 0, height());
    if (dark) {
        bg.setColorAt(0.0, QColor(46, 46, 50, 248));
        bg.setColorAt(1.0, QColor(34, 34, 38, 245));
    } else {
        bg.setColorAt(0.0, QColor(255, 255, 255, 248));
        bg.setColorAt(1.0, QColor(244, 244, 248, 245));
    }
    p.fillRect(rect(), bg);

    // Subtle top specular highlight & bottom hairline divider
    p.setPen(dark ? QColor(255, 255, 255, 22) : QColor(255, 255, 255, 230));
    p.drawLine(0, 0, width(), 0);
    p.setPen(dark ? QColor(61, 61, 65) : QColor(218, 218, 224));
    p.drawLine(0, height() - 1, width(), height() - 1);

    // Subtle animated activity accent hairline at bottom while running
    if (m_running) {
        const qreal glow = 0.5 + 0.5 * std::sin(m_pulsePhase);
        QColor accent = dark ? QColor(10, 132, 255, static_cast<int>(130 + 110 * glow))
                             : QColor(0, 122, 255, static_cast<int>(120 + 115 * glow));
        p.setPen(Qt::NoPen);
        p.setBrush(accent);
        p.drawRect(QRectF(0.0, height() - 2.5, width(), 2.5));
    }
}

// ==================== AppleAnimatedStack ====================

AppleAnimatedStack::AppleAnimatedStack(QWidget *parent)
    : QStackedWidget(parent) {}

void AppleAnimatedStack::switchToIndex(int index, bool animate) {
    Q_UNUSED(animate);
    if (index < 0 || index >= count() || index == currentIndex()) {
        return;
    }
    setCurrentIndex(index);
    if (QWidget *w = currentWidget()) {
        // Ensure no stale QGraphicsOpacityEffect can ever leave child scroll views blank on VM wake
        if (w->graphicsEffect()) {
            w->setGraphicsEffect(nullptr);
        }
        w->update();
    }
}

// ==================== AppleNavButton ====================

AppleNavButton::AppleNavButton(QWidget *parent)
    : QPushButton(parent) {
    setProperty("appleNav", true);
    setProperty("active", false);
    setCursor(Qt::PointingHandCursor);
}

void AppleNavButton::setActive(bool active) {
    if (property("active").toBool() == active) return;
    setProperty("active", active);
    style()->unpolish(this);
    style()->polish(this);
    update();
}

} // namespace wv
