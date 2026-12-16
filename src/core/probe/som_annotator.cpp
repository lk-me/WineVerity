#include "probe/som_annotator.h"

#include <QColor>
#include <QPainter>
#include <QPen>

#include <algorithm>
#include <array>

namespace wv {

namespace {

std::array<unsigned char, 7> glyph5x7(QChar ch) {
    switch (ch.toUpper().unicode()) {
    case '0': return {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E};
    case '1': return {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E};
    case '2': return {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F};
    case '3': return {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E};
    case '4': return {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02};
    case '5': return {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E};
    case '6': return {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E};
    case '7': return {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08};
    case '8': return {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E};
    case '9': return {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C};
    case '[': return {0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E};
    case ']': return {0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E};
    case 'R': return {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11};
    case 'E': return {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F};
    case 'D': return {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C};
    case 'A': return {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
    case 'C': return {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E};
    case 'T': return {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04};
    default:  return {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    }
}

// Pure-pixel bitmap label renderer (zero QFont/QGuiApplication dependency for headless CLI safety)
void drawPixelLabelCentered(QImage &img, const QRect &box, const QString &text, QRgb color) {
    if (text.isEmpty() || !box.isValid()) return;
    const QRect clip = box.intersected(img.rect());
    if (clip.isEmpty()) return;

    const int charStep = 6; // 5px glyph + 1px spacing
    const int textW = text.size() * charStep - 1;
    const int textH = 7;
    const int startX = box.x() + (box.width() - textW) / 2;
    const int startY = box.y() + (box.height() - textH) / 2;

    for (int ci = 0; ci < text.size(); ++ci) {
        const auto rows = glyph5x7(text.at(ci));
        const int gx = startX + ci * charStep;
        for (int r = 0; r < 7; ++r) {
            const int py = startY + r;
            if (py < clip.top() || py > clip.bottom()) continue;
            const unsigned char bits = rows[static_cast<size_t>(r)];
            for (int c = 0; c < 5; ++c) {
                if ((bits & (1u << (4 - c))) == 0) continue;
                const int px = gx + c;
                if (px >= clip.left() && px <= clip.right()) {
                    img.setPixel(px, py, color);
                }
            }
        }
    }
}

} // namespace

SomAnnotationResult SomAnnotator::annotate(const QImage &sourceFrame,
                                           const ControlTreeSnapshot &tree,
                                           const QPoint &frameOrigin,
                                           int maxMarks) {
    SomAnnotationResult out;
    if (sourceFrame.isNull()) return out;

    QImage img = sourceFrame.convertToFormat(QImage::Format_RGB32);
    const QRect imgRect = img.rect();

    // 1. ALWAYS redact sensitive regions FIRST so no password/OTP pixels survive in SoM image
    for (const QRect &sr : tree.allSensitiveRects()) {
        const QRect local = sr.translated(-frameOrigin).intersected(imgRect);
        if (!local.isEmpty()) {
            {
                QPainter p(&img);
                p.fillRect(local, QColor(18, 18, 22));
                p.setPen(QColor(220, 80, 80));
                p.drawRect(local.adjusted(0, 0, -1, -1));
            }
            drawPixelLabelCentered(img, local, QStringLiteral("[REDACTED]"), qRgb(255, 255, 255));
            out.redactedSensitiveCount += 1;
        }
    }

    // 2. Number only safe interactive controls (non-sensitive, non-destructive, visible, enabled)
    int nextMark = 1;
    for (const ControlNode &ctrl : tree.allSafeInteractiveControls()) {
        if (nextMark > maxMarks) break;
        const QRect local = ctrl.rect.translated(-frameOrigin).intersected(imgRect);
        if (local.width() < 8 || local.height() < 8) continue;

        const QString label = QStringLiteral("[%1]").arg(nextMark);
        const int badgeW = std::max(24, label.size() * 6 + 6);
        const QRect badge(local.x(), std::max(0, local.y() - 16), badgeW, 15);
        {
            QPainter p(&img);
            p.setPen(QPen(QColor(220, 38, 38), 2));
            p.setBrush(Qt::NoBrush);
            p.drawRect(local.adjusted(1, 1, -1, -1));
            p.fillRect(badge, QColor(220, 38, 38));
        }
        drawPixelLabelCentered(img, badge, label, qRgb(255, 255, 255));

        out.markToControl.insert(nextMark, ctrl);
        nextMark += 1;
    }
    out.totalMarkedControls = out.markToControl.size();
    out.annotatedImage = img;
    return out;
}

} // namespace wv
