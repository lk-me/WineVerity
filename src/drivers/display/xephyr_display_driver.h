#pragma once

#include "xvfb_display_driver.h"

namespace wv {

// Foreground visual testing driver backed by nested Xephyr X server.
// Supports embedding into a Qt parent window (-parent <winId>) or standalone nested window.
class XephyrDisplayDriver : public XvfbDisplayDriver {
public:
    explicit XephyrDisplayDriver(QString workDir, quint64 embedParentWinId = 0);

    QString driverName() const override { return QStringLiteral("visual_xephyr"); }
    bool start(int width, int height, QString *errorOut) override;

private:
    quint64 m_embedParentWinId = 0;
};

} // namespace wv
