#include "xephyr_display_driver.h"

#include <QFileInfo>
#include <QStandardPaths>

#include <unistd.h>

namespace wv {

XephyrDisplayDriver::XephyrDisplayDriver(QString workDir, quint64 embedParentWinId)
    : XvfbDisplayDriver(std::move(workDir))
    , m_embedParentWinId(embedParentWinId) {}

bool XephyrDisplayDriver::start(int width, int height, QString *errorOut) {
    if (errorOut) errorOut->clear();
#if defined(WINEVERITY_HAS_XCB) && !WINEVERITY_HAS_XCB
    Q_UNUSED(width);
    Q_UNUSED(height);
    if (errorOut) {
        *errorOut = QStringLiteral("Xephyr XCB display backend disabled at build time (WINEVERITY_ENABLE_XCB=OFF)");
    }
    return false;
#else
    stop();

    m_width = width;
    m_height = height;

    const QString xephyrBin = QStandardPaths::findExecutable(QStringLiteral("Xephyr"));
    if (xephyrBin.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("Xephyr not found in PATH");
        return false;
    }
    if (qEnvironmentVariableIsEmpty("DISPLAY")) {
        if (errorOut) *errorOut = QStringLiteral("Host DISPLAY is unset; Xephyr visual mode requires an X11/XWayland desktop session");
        return false;
    }

    int pipeFds[2] = {-1, -1};
    if (!prepareXauthAndPipe(pipeFds, errorOut)) {
        return false;
    }

    QStringList args{
        QStringLiteral("-displayfd"), QString::number(pipeFds[1]),
        QStringLiteral("-screen"), QStringLiteral("%1x%2").arg(m_width).arg(m_height),
        QStringLiteral("-title"), QStringLiteral("WineVerity Visual Test Viewport"),
        QStringLiteral("-nolisten"), QStringLiteral("tcp"),
        QStringLiteral("-resizeable"),
    };
    if (m_embedParentWinId != 0) {
        args << QStringLiteral("-parent") << QString::number(m_embedParentWinId);
    }
    if (QFileInfo::exists(m_xauthPath)) {
        args << QStringLiteral("-auth") << m_xauthPath;
    }

    m_xvfb.setProgram(xephyrBin);
    m_xvfb.setArguments(args);
    m_xvfb.start();
    ::close(pipeFds[1]);

    if (!m_xvfb.waitForStarted(5000)) {
        ::close(pipeFds[0]);
        if (errorOut) *errorOut = QStringLiteral("Failed to start Xephyr");
        return false;
    }

    return finishServerStartup(pipeFds[0], errorOut);
#endif
}

} // namespace wv
