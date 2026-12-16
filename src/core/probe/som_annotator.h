#pragma once

#include "probe/control_probe.h"

#include <QHash>
#include <QImage>

namespace wv {

struct SomAnnotationResult {
    QImage annotatedImage;
    QHash<int, ControlNode> markToControl; // 1-based Set-of-Mark ID -> safe interactive control
    int redactedSensitiveCount = 0;
    int totalMarkedControls = 0;
};

// Draws Set-of-Mark numbered bounding overlays on safe interactive controls AFTER
// redacting all sensitive control areas (password inputs, login fields, etc.).
class SomAnnotator {
public:
    static SomAnnotationResult annotate(const QImage &sourceFrame,
                                        const ControlTreeSnapshot &tree,
                                        const QPoint &frameOrigin = QPoint(0, 0),
                                        int maxMarks = 40);
};

} // namespace wv
