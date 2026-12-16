#include "display/display_driver.h"

#include <QHash>

#include <algorithm>
#include <cmath>

namespace wv {

FrameBlankAnalysis IDisplayDriver::analyzeBlankness(const QImage &image) {
    FrameBlankAnalysis out;
    if (image.isNull() || image.width() <= 0 || image.height() <= 0) {
        return out;
    }
    const QImage rgb = image.convertToFormat(QImage::Format_RGB32);
    const int w = rgb.width();
    const int h = rgb.height();
    const int stepX = std::max(1, w / 160);
    const int stepY = std::max(1, h / 120);

    QHash<quint32, int> hist;
    int total = 0;
    int whiteCount = 0;
    int blackCount = 0;
    double sumLuma = 0.0;
    double sumLumaSq = 0.0;

    for (int y = 0; y < h; y += stepY) {
        const QRgb *line = reinterpret_cast<const QRgb *>(rgb.constScanLine(y));
        for (int x = 0; x < w; x += stepX) {
            const QRgb px = line[x];
            const int r = qRed(px);
            const int g = qGreen(px);
            const int b = qBlue(px);
            if (r >= 245 && g >= 245 && b >= 245) whiteCount += 1;
            if (r <= 10 && g <= 10 && b <= 10) blackCount += 1;
            const double luma = 0.299 * r + 0.587 * g + 0.114 * b;
            sumLuma += luma;
            sumLumaSq += luma * luma;
            const quint32 bucket = ((static_cast<quint32>(r) >> 4) << 8)
                                   | ((static_cast<quint32>(g) >> 4) << 4)
                                   | (static_cast<quint32>(b) >> 4);
            hist[bucket] += 1;
            total += 1;
        }
    }

    if (total <= 0) return out;

    int maxBucket = 0;
    for (auto it = hist.constBegin(); it != hist.constEnd(); ++it) {
        if (it.value() > maxBucket) maxBucket = it.value();
    }

    const double mean = sumLuma / static_cast<double>(total);
    const double var = std::max(0.0, (sumLumaSq / static_cast<double>(total)) - mean * mean);

    out.valid = true;
    out.dominantColorRatio = static_cast<double>(maxBucket) / static_cast<double>(total);
    out.lumaStdDev = std::sqrt(var);
    out.mostlyWhite = (static_cast<double>(whiteCount) / static_cast<double>(total)) >= 0.985;
    out.mostlyBlack = (static_cast<double>(blackCount) / static_cast<double>(total)) >= 0.985;
    out.isBlank = (out.dominantColorRatio >= 0.985 && out.lumaStdDev < 4.0) || out.mostlyWhite || out.mostlyBlack;
    return out;
}

} // namespace wv
