#pragma once

#include <QImage>
#include <QJsonObject>
#include <QRect>
#include <QString>
#include <QtGlobal>

namespace wv {

struct ImageDiffResult {
    bool comparable = false;
    QString nonComparableReason;
    int widthA = 0;
    int heightA = 0;
    int widthB = 0;
    int heightB = 0;
    quint64 pHashA = 0;
    quint64 pHashB = 0;
    int hammingDistance = -1; // 0..64
    double ssim = 0.0;        // 0.0..1.0
    double pixelDiffRatio = 1.0;
    QImage diffHeatmap;       // side-by-side / highlighted pixel diff map

    QJsonObject toJson() const;
};

class ImageDiff {
public:
    // Computes 64-bit perceptual difference hash (dHash/pHash) with pure Qt QImage (zero OpenCV dependency).
    static quint64 computePerceptualHash(const QImage &image);
    static int hammingDistance(quint64 a, quint64 b);

    // Computes global luminance SSIM, pixel diff ratio, perceptual hash distance, and highlighted diff heatmap.
    // If optional regionOfInterest is non-empty, compares only that sub-region.
    static ImageDiffResult compare(const QImage &imgA,
                                   const QImage &imgB,
                                   const QRect &regionOfInterest = QRect(),
                                   int channelTolerance = 12);
};

} // namespace wv
