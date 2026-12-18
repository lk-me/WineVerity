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
    AppleTheme::applyCardElevation(this, AppleTheme::instance().appearance(), 20, 4);
    connect(&AppleTheme::instance(), &AppleTheme::appearanceChanged,
            this, &AppleCard::onAppearanceChanged);
}

void AppleCard::onAppearanceChanged(AppleAppearance mode) {
    AppleTheme::applyCardElevation(this, mode, 20, 4);
    update();
}

void AppleCard::paintEvent(QPaintEvent *event) {
    QFrame::paintEvent(event);
    // Paint subtle macOS top specular glass highlight along the upper inner edge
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
}

// ==================== AppleGlassHeader ====================

AppleGlassHeader::AppleGlassHeader(QWidget *parent)
    : QWidget(parent) {
    setFixedHeight(64);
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

    // Translucent frosted macOS toolbar surface gradient
    QLinearGradient bg(0, 0, 0, height());
    if (dark) {
        bg.setColorAt(0.0, QColor(46, 46, 50, 248));
        bg.setColorAt(1.0, QColor(34, 34, 38, 245));
    } else {
        bg.setColorAt(0.0, QColor(255, 255, 255, 248));
        bg.setColorAt(1.0, QColor(244, 244, 248, 245));
    }
    p.fillRect(rect(), bg);

    // Subtle top specular highlight & bottom macOS hairline divider
    p.setPen(dark ? QColor(255, 255, 255, 22) : QColor(255, 255, 255, 230));
    p.drawLine(0, 0, width(), 0);
    p.setPen(dark ? QColor(61, 61, 65) : QColor(218, 218, 224));
    p.drawLine(0, height() - 1, width(), height() - 1);

    // Authentic macOS traffic-light live indicator pills on far-left
    const qreal cy = height() * 0.5;
    const qreal r = 5.5;
    const QColor dots[3] = {
        QColor(255, 95, 87),   // Coral Red
        QColor(254, 188, 46),  // Amber Yellow
        QColor(40, 200, 64),   // Apple Green
    };
    const QColor rims[3] = {
        QColor(224, 68, 62),
        QColor(222, 159, 34),
        QColor(26, 170, 46),
    };
    for (int i = 0; i < 3; ++i) {
        const QPointF center(22.0 + i * 20.0, cy);
        if (i == 2 && m_running) {
            const qreal glow = 0.5 + 0.5 * std::sin(m_pulsePhase);
            QRadialGradient rg(center, r * (1.8 + 0.7 * glow));
            rg.setColorAt(0.0, QColor(40, 200, 64, static_cast<int>(130 * glow)));
            rg.setColorAt(1.0, QColor(40, 200, 64, 0));
            p.setPen(Qt::NoPen);
            p.setBrush(rg);
            p.drawEllipse(center, r * 2.4, r * 2.4);
        }
        QRadialGradient dg(center - QPointF(1.5, 1.8), r * 1.4);
        dg.setColorAt(0.0, dots[i].lighter(120));
        dg.setColorAt(1.0, dots[i]);
        p.setBrush(dg);
        p.setPen(QPen(rims[i], 0.8));
        p.drawEllipse(center, r, r);
    }
}

// ==================== AppleAnimatedStack ====================

AppleAnimatedStack::AppleAnimatedStack(QWidget *parent)
    : QStackedWidget(parent) {}

void AppleAnimatedStack::switchToIndex(int index, bool animate) {
    if (index < 0 || index >= count() || index == currentIndex()) {
        return;
    }
    setCurrentIndex(index);
    QWidget *w = currentWidget();
    if (!animate || !w || !isVisible()) {
        return;
    }
    auto *eff = qobject_cast<QGraphicsOpacityEffect *>(w->graphicsEffect());
    if (!eff) {
        eff = new QGraphicsOpacityEffect(w);
        w->setGraphicsEffect(eff);
    }
    eff->setOpacity(0.18);
    auto *anim = new QPropertyAnimation(eff, "opacity", w);
    anim->setDuration(170);
    anim->setStartValue(0.18);
    anim->setEndValue(1.0);
    anim->setEasingCurve(QEasingCurve::OutCubic);
    connect(anim, &QPropertyAnimation::finished, w, [w]() {
        // Remove effect after fade-in finishes so child card drop shadows compose cleanly
        if (qobject_cast<QGraphicsOpacityEffect *>(w->graphicsEffect())) {
            w->setGraphicsEffect(nullptr);
        }
    });
    anim->start(QAbstractAnimation::DeleteWhenStopped);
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
