#include "theme/app_icon.h"

#include <QLinearGradient>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>

#include <algorithm>
#include <cmath>

namespace wv {

namespace {

// Continuous macOS Big Sur / Sequoia squircle path (n ≈ 4.6 superellipse approximation via cubic Beziers)
QPainterPath makeSquirclePath(const QRectF &r) {
    const qreal x = r.x();
    const qreal y = r.y();
    const qreal w = r.width();
    const qreal h = r.height();
    const qreal k = 0.225; // Apple icon corner radius ratio
    const qreal c = 0.042; // Smooth superellipse handle pull

    QPainterPath p;
    p.moveTo(x + w * k, y);
    p.lineTo(x + w * (1.0 - k), y);
    p.cubicTo(x + w * (1.0 - c), y, x + w, y + h * c, x + w, y + h * k);
    p.lineTo(x + w, y + h * (1.0 - k));
    p.cubicTo(x + w, y + h * (1.0 - c), x + w * (1.0 - c), y + h, x + w * (1.0 - k), y + h);
    p.lineTo(x + w * k, y + h);
    p.cubicTo(x + w * c, y + h, x, y + h * (1.0 - c), x, y + h * (1.0 - k));
    p.lineTo(x, y + h * k);
    p.cubicTo(x, y + h * c, x + w * c, y, x + w * k, y);
    p.closeSubpath();
    return p;
}

void paintIconOnCanvas(QPainter &p, qreal S) {
    p.setRenderHint(QPainter::Antialiasing, true);
    p.setRenderHint(QPainter::SmoothPixmapTransform, true);

    // Outer subtle drop shadow inside canvas padding (macOS Big Sur 10% breathing margin)
    const qreal pad = S * 0.065;
    const QRectF bodyRect(pad, pad * 0.85, S - pad * 2.0, S - pad * 2.0);
    const QPainterPath bodyPath = makeSquirclePath(bodyRect);

    // Soft ambient base shadow
    for (int i = 3; i >= 1; --i) {
        const qreal offY = S * 0.012 * i;
        const qreal spread = S * 0.005 * i;
        QPainterPath sh = makeSquirclePath(bodyRect.adjusted(-spread, offY - spread * 0.5, spread, offY + spread));
        p.fillPath(sh, QColor(12, 24, 56, 18 * (4 - i)));
    }

    // 1. Rich Apple Sapphire-to-Indigo Glass Base Gradient
    p.save();
    p.setClipPath(bodyPath);
    QLinearGradient bgGrad(bodyRect.topLeft(), bodyRect.bottomRight());
    bgGrad.setColorAt(0.00, QColor(36, 168, 255));  // Luminous sky-sapphire
    bgGrad.setColorAt(0.46, QColor(10, 122, 255));  // Apple System Blue
    bgGrad.setColorAt(1.00, QColor(94, 92, 230));   // Apple System Indigo
    p.fillPath(bodyPath, bgGrad);

    // Subtle emerald/cyan aurora glow at bottom-left
    QRadialGradient aurora(QPointF(bodyRect.left() + bodyRect.width() * 0.24,
                                   bodyRect.bottom() - bodyRect.height() * 0.14),
                           bodyRect.width() * 0.62);
    aurora.setColorAt(0.0, QColor(48, 209, 88, 95));
    aurora.setColorAt(0.55, QColor(50, 173, 230, 35));
    aurora.setColorAt(1.0, QColor(50, 173, 230, 0));
    p.fillRect(bodyRect, aurora);

    // Upper curved glass reflection highlight
    QPainterPath sheen;
    sheen.moveTo(bodyRect.left() - S * 0.05, bodyRect.top() - S * 0.05);
    sheen.lineTo(bodyRect.right() + S * 0.05, bodyRect.top() - S * 0.05);
    sheen.lineTo(bodyRect.right() + S * 0.05, bodyRect.top() + bodyRect.height() * 0.44);
    sheen.quadTo(bodyRect.center().x(), bodyRect.top() + bodyRect.height() * 0.58,
                 bodyRect.left() - S * 0.05, bodyRect.top() + bodyRect.height() * 0.36);
    sheen.closeSubpath();
    QLinearGradient sheenGrad(bodyRect.topLeft(), QPointF(bodyRect.left(), bodyRect.top() + bodyRect.height() * 0.55));
    sheenGrad.setColorAt(0.0, QColor(255, 255, 255, 72));
    sheenGrad.setColorAt(1.0, QColor(255, 255, 255, 4));
    p.fillPath(sheen, sheenGrad);

    // 2. Frosted Glass Verification Shield Emblem (centered)
    const qreal cx = bodyRect.center().x();
    const qreal cy = bodyRect.center().y();
    const qreal sw = bodyRect.width() * 0.56;
    const qreal sh = bodyRect.height() * 0.62;

    QPainterPath shield;
    shield.moveTo(cx, cy - sh * 0.50);
    shield.cubicTo(cx + sw * 0.22, cy - sh * 0.48, cx + sw * 0.42, cy - sh * 0.42, cx + sw * 0.50, cy - sh * 0.36);
    shield.lineTo(cx + sw * 0.50, cy - sh * 0.04);
    shield.cubicTo(cx + sw * 0.50, cy + sh * 0.26, cx + sw * 0.24, cy + sh * 0.43, cx, cy + sh * 0.52);
    shield.cubicTo(cx - sw * 0.24, cy + sh * 0.43, cx - sw * 0.50, cy + sh * 0.26, cx - sw * 0.50, cy - sh * 0.04);
    shield.lineTo(cx - sw * 0.50, cy - sh * 0.36);
    shield.cubicTo(cx - sw * 0.42, cy - sh * 0.42, cx - sw * 0.22, cy - sh * 0.48, cx, cy - sh * 0.50);
    shield.closeSubpath();

    // Soft shield shadow
    p.save();
    p.translate(0, S * 0.024);
    p.fillPath(shield, QColor(8, 22, 68, 65));
    p.restore();

    // Frosted translucent white shield fill
    QLinearGradient shieldFill(QPointF(cx, cy - sh * 0.5), QPointF(cx, cy + sh * 0.52));
    shieldFill.setColorAt(0.0, QColor(255, 255, 255, 76));
    shieldFill.setColorAt(1.0, QColor(255, 255, 255, 32));
    p.fillPath(shield, shieldFill);

    QPen shieldRim(QColor(255, 255, 255, 195), std::max<qreal>(1.2, S * 0.018));
    shieldRim.setJoinStyle(Qt::RoundJoin);
    p.setPen(shieldRim);
    p.drawPath(shield);

    // 3. Crisp Luminous Verification Checkmark inside Shield
    QPainterPath check;
    check.moveTo(cx - sw * 0.23, cy + sh * 0.01);
    check.lineTo(cx - sw * 0.05, cy + sh * 0.19);
    check.lineTo(cx + sw * 0.26, cy - sh * 0.16);

    // Subtle checkmark drop glow
    p.save();
    p.translate(0, S * 0.016);
    QPen checkShadow(QColor(6, 28, 86, 80), std::max<qreal>(2.0, S * 0.072),
                     Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(checkShadow);
    p.drawPath(check);
    p.restore();

    QPen checkPen(QColor(255, 255, 255, 250), std::max<qreal>(2.0, S * 0.068),
                  Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(checkPen);
    p.drawPath(check);

    // 4. Apple Green Live Verification Dot Accent (bottom-right of shield)
    const qreal dotR = S * 0.062;
    const QPointF dotCenter(cx + sw * 0.36, cy + sh * 0.30);
    p.setPen(QPen(QColor(255, 255, 255, 235), std::max<qreal>(1.0, S * 0.018)));
    QRadialGradient dotGrad(dotCenter - QPointF(dotR * 0.25, dotR * 0.25), dotR * 1.4);
    dotGrad.setColorAt(0.0, QColor(92, 238, 128));
    dotGrad.setColorAt(1.0, QColor(40, 199, 85));
    p.setBrush(dotGrad);
    p.drawEllipse(dotCenter, dotR, dotR);
    p.setBrush(Qt::NoBrush);

    p.restore();

    // Inner specular hairline border around squircle
    p.setPen(QPen(QColor(255, 255, 255, 95), std::max<qreal>(1.0, S * 0.012)));
    p.drawPath(makeSquirclePath(bodyRect.adjusted(S * 0.006, S * 0.006, -S * 0.006, -S * 0.006)));
}

} // namespace

QImage AppIcon::renderImage(int sizePx) {
    const int clamped = std::clamp(sizePx, 16, 1024);
    const int superScale = (clamped <= 256) ? 2 : 1;
    const int workSize = clamped * superScale;

    QImage hi(workSize, workSize, QImage::Format_ARGB32_Premultiplied);
    hi.fill(Qt::transparent);
    {
        QPainter p(&hi);
        paintIconOnCanvas(p, static_cast<qreal>(workSize));
    }
    if (superScale > 1) {
        return hi.scaled(clamped, clamped, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    }
    return hi;
}

QPixmap AppIcon::renderPixmap(int sizePx) {
    return QPixmap::fromImage(renderImage(sizePx));
}

QIcon AppIcon::applicationIcon() {
    QIcon icon;
    for (int sz : {16, 24, 32, 48, 64, 128, 256}) {
        icon.addPixmap(renderPixmap(sz));
    }
    return icon;
}

} // namespace wv
