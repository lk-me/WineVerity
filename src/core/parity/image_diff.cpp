#include "parity/image_diff.h"

#include <QPainter>

#include <algorithm>
#include <cmath>

namespace wv {

namespace {

inline double pixelLuma(QRgb px) {
    return 0.299 * qRed(px) + 0.587 * qGreen(px) + 0.114 * qBlue(px);
}

} // namespace

QJsonObject ImageDiffResult::toJson() const {
    return QJsonObject{
        {"comparable", comparable},
        {"non_comparable_reason", nonComparableReason},
        {"size_a", QStringLiteral("%1x%2").arg(widthA).arg(heightA)},
        {"size_b", QStringLiteral("%1x%2").arg(widthB).arg(heightB)},
        {"phash_a", QStringLiteral("0x%1").arg(pHashA, 16, 16, QLatin1Char('0'))},
        {"phash_b", QStringLiteral("0x%1").arg(pHashB, 16, 16, QLatin1Char('0'))},
        {"hamming_distance", hammingDistance},
        {"ssim", comparable ? QJsonValue(ssim) : QJsonValue(QJsonValue::Null)},
        {"pixel_diff_ratio", comparable ? QJsonValue(pixelDiffRatio) : QJsonValue(QJsonValue::Null)},
    };
}

quint64 ImageDiff::computePerceptualHash(const QImage &image) {
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return 0;
    }
    // 9x8 grayscale difference hash (64 horizontal gradient bits)
    const QImage small = image.scaled(9, 8, Qt::IgnoreAspectRatio, Qt::SmoothTransformation)
                              .convertToFormat(QImage::Format_RGB32);
    quint64 hash = 0;
    int bit = 0;
    for (int y = 0; y < 8; ++y) {
        const QRgb *row = reinterpret_cast<const QRgb *>(small.constScanLine(y));
        for (int x = 0; x < 8; ++x) {
            if (pixelLuma(row[x]) > pixelLuma(row[x + 1])) {
                hash |= (quint64(1) << bit);
            }
            ++bit;
        }
    }
    return hash;
}

int ImageDiff::hammingDistance(quint64 a, quint64 b) {
    quint64 x = a ^ b;
    int dist = 0;
    while (x != 0) {
        x &= (x - 1u);
        ++dist;
    }
    return dist;
}

ImageDiffResult ImageDiff::compare(const QImage &imgA,
                                   const QImage &imgB,
                                   const QRect &regionOfInterest,
                                   int channelTolerance) {
    ImageDiffResult res;
    if (imgA.isNull() || imgB.isNull()) {
        res.nonComparableReason = QStringLiteral("MISSING_IMAGE_FRAME");
        return res;
    }

    QImage a = imgA.convertToFormat(QImage::Format_RGB32);
    QImage b = imgB.convertToFormat(QImage::Format_RGB32);

    if (!regionOfInterest.isEmpty()) {
        const QRect clippedA = regionOfInterest.intersected(a.rect());
        const QRect clippedB = regionOfInterest.intersected(b.rect());
        if (clippedA.isEmpty() || clippedB.isEmpty()) {
            res.nonComparableReason = QStringLiteral("ROI_OUT_OF_BOUNDS");
            return res;
        }
        a = a.copy(clippedA);
        b = b.copy(clippedB);
    }

    res.widthA = a.width();
    res.heightA = a.height();
    res.widthB = b.width();
    res.heightB = b.height();
    res.pHashA = computePerceptualHash(a);
    res.pHashB = computePerceptualHash(b);
    res.hammingDistance = hammingDistance(res.pHashA, res.pHashB);

    if (a.size() != b.size()) {
        res.comparable = false;
        res.nonComparableReason = QStringLiteral("RESOLUTION_MISMATCH (%1x%2 vs %3x%4)")
                                      .arg(a.width()).arg(a.height())
                                      .arg(b.width()).arg(b.height());
        return res;
    }

    const int w = a.width();
    const int h = a.height();
    const qint64 totalPixels = static_cast<qint64>(w) * static_cast<qint64>(h);
    if (totalPixels <= 0) {
        res.nonComparableReason = QStringLiteral("EMPTY_IMAGE");
        return res;
    }

    // Build highlighted diff image (left=A, middle=B, right=diff overlay)
    QImage overlay(w, h, QImage::Format_RGB32);
    qint64 diffPixels = 0;

    double sumX = 0.0, sumY = 0.0;
    double sumXX = 0.0, sumYY = 0.0, sumXY = 0.0;

    for (int y = 0; y < h; ++y) {
        const QRgb *rowA = reinterpret_cast<const QRgb *>(a.constScanLine(y));
        const QRgb *rowB = reinterpret_cast<const QRgb *>(b.constScanLine(y));
        QRgb *rowD = reinterpret_cast<QRgb *>(overlay.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const QRgb pa = rowA[x];
            const QRgb pb = rowB[x];
            const int dr = std::abs(qRed(pa) - qRed(pb));
            const int dg = std::abs(qGreen(pa) - qGreen(pb));
            const int db = std::abs(qBlue(pa) - qBlue(pb));
            const int maxD = std::max({dr, dg, db});

            if (maxD > channelTolerance) {
                diffPixels += 1;
                // Highlight pixel mismatch in bright red/amber
                const int intensity = std::min(255, 110 + maxD);
                rowD[x] = qRgb(intensity, std::max(0, 80 - maxD / 3), 40);
            } else {
                const int gray = static_cast<int>(pixelLuma(pa) * 0.45);
                rowD[x] = qRgb(gray, gray, gray);
            }

            const double lx = pixelLuma(pa);
            const double ly = pixelLuma(pb);
            sumX += lx;
            sumY += ly;
            sumXX += lx * lx;
            sumYY += ly * ly;
            sumXY += lx * ly;
        }
    }

    const double n = static_cast<double>(totalPixels);
    const double muX = sumX / n;
    const double muY = sumY / n;
    const double varX = std::max(0.0, (sumXX / n) - muX * muX);
    const double varY = std::max(0.0, (sumYY / n) - muY * muY);
    const double covXY = (sumXY / n) - muX * muY;

    // Standard Wang et al. SSIM stabilization constants for L=255
    constexpr double c1 = (0.01 * 255.0) * (0.01 * 255.0);
    constexpr double c2 = (0.03 * 255.0) * (0.03 * 255.0);
    const double num = (2.0 * muX * muY + c1) * (2.0 * covXY + c2);
    const double den = (muX * muX + muY * muY + c1) * (varX + varY + c2);

    res.comparable = true;
    res.ssim = (den > 1e-12) ? std::clamp(num / den, 0.0, 1.0) : 1.0;
    res.pixelDiffRatio = static_cast<double>(diffPixels) / n;

    // Compose side-by-side visual comparison (A | B | Diff Heatmap)
    const int gap = 4;
    QImage strip(w * 3 + gap * 2, h, QImage::Format_RGB32);
    strip.fill(QColor(30, 34, 40));
    {
        QPainter p(&strip);
        p.drawImage(0, 0, a);
        p.drawImage(w + gap, 0, b);
        p.drawImage(w * 2 + gap * 2, 0, overlay);
    }
    res.diffHeatmap = strip;
    return res;
}

} // namespace wv
