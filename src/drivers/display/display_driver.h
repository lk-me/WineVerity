#pragma once

#include <QImage>
#include <QList>
#include <QRect>
#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace wv {

struct WindowInfo {
    quint64 windowId = 0;
    qint64 pid = -1;
    QString title;
    QString wmClass;
    QRect geometry;
    bool supportsPing = false;
    bool supportsDelete = false;
};

struct FrameBlankAnalysis {
    bool valid = false;
    bool isBlank = true;
    bool mostlyWhite = false;
    bool mostlyBlack = false;
    double dominantColorRatio = 1.0;
    double lumaStdDev = 0.0;
};

class IDisplayDriver {
public:
    virtual ~IDisplayDriver() = default;

    virtual QString driverName() const = 0;
    virtual QStringList capabilities() const = 0;
    virtual QString displayName() const = 0;
    virtual QString xauthFile() const = 0;

    virtual bool start(int width, int height, QString *errorOut) = 0;
    virtual void stop() = 0;
    virtual bool isRunning() const = 0;

    virtual QList<WindowInfo> listWindows() = 0;
    virtual QImage captureWindow(quint64 windowId) = 0;
    virtual QImage captureScreen() = 0;

    virtual bool pingWindow(quint64 windowId, int timeoutMs, int *elapsedMsOut = nullptr) = 0;
    virtual bool closeWindow(quint64 windowId) = 0;
    virtual bool activateWindow(quint64 windowId) = 0;

    virtual bool sendKeySym(quint32 keysym) = 0;
    virtual bool sendClick(int x, int y, int button = 1) = 0;
    virtual void releaseAllKeys() = 0;

    static FrameBlankAnalysis analyzeBlankness(const QImage &image);
};

} // namespace wv
