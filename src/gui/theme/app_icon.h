#pragma once

#include <QIcon>
#include <QImage>
#include <QPixmap>

namespace wv {

// Programmatically renders WineVerity's macOS-style squircle glass application icon
// using pure Qt5 QPainter (zero external runtime asset dependency, crisp at all DPIs).
class AppIcon {
public:
    static QImage renderImage(int sizePx);
    static QPixmap renderPixmap(int sizePx);
    static QIcon applicationIcon();
};

} // namespace wv
