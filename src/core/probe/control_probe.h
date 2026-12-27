#pragma once

#include "display/display_driver.h"

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QRect>
#include <QString>

namespace wv {

class RunSession;

struct ControlNode {
    QString controlId;
    QString hwndHex;
    QString sourceLayer; // "hwnd", "menu", "msaa"
    QString className;
    QString role; // "push_button", "dropdown_button", "split_button", "tab_item", "menu_item", "check_box", ...
    QString name;
    QString parentPath; // Hierarchical ribbon/menu path e.g. "插入 > 表格"
    QString shortcutHint; // Optional parsed shortcut e.g. "Ctrl+S"
    int depth = 0;
    quint32 menuId = 0;
    QRect rect;
    bool visible = false;
    bool enabled = false;
    bool expandable = false;
    bool sensitive = false;
    bool destructive = false;

    QString fullUiPath() const;
    bool isNonInteractiveContainerOrCanvas() const;
    bool isSafeInteractive() const;
    bool isCatalogableUiNode() const;
    QJsonObject toJson() const;
};

struct WindowControlTree {
    QString hwndHex;
    qint64 pid = -1;
    QString title;
    QString className;
    QRect rect;
    QList<ControlNode> controls;

    QJsonObject toJson() const;
};

struct ControlTreeSnapshot {
    bool valid = false;
    QString probeName;
    QString error;
    QList<WindowControlTree> windows;

    QList<ControlNode> allSafeInteractiveControls() const;
    QList<QRect> allSensitiveRects() const;
    bool hasAnySensitiveControl() const;
    QJsonObject toJson() const;

    static ControlTreeSnapshot parseJson(const QByteArray &rawJson, QString *errorOut = nullptr);
    static QImage preprocessImageForOcr(const QImage &src, bool *invertedOut = nullptr);
    // Adaptive row-energy segmentation: locates the bottom Y of the top horizontal menu bar strip
    // without hardcoding fixed pixel heights across different DPIs / window chrome / GUI toolkits.
    static int detectTopMenuBandBottom(const QImage &frame);
    static QString stripMenuMnemonic(const QString &raw);
    static bool isLikelyPopupMenuWindow(const PopupWindowInfo &pw, const QRect &mainWinGeom);
    static QList<ControlNode> parseTesseractTsv(const QByteArray &tsvBytes,
                                                const QPoint &windowOrigin,
                                                const QSize &windowSize,
                                                const QString &hwndHex = QString(),
                                                double scaleFactor = 1.0,
                                                int regionTopUnscaled = 0);
};

class IControlProbe {
public:
    virtual ~IControlProbe() = default;
    virtual QString probeName() const = 0;
    virtual bool isAvailable() const = 0;
    virtual ControlTreeSnapshot probe(const RunSession &session, int timeoutMs = 8000) = 0;
};

// Launches compiled wv-win32-probe-x64.exe / wv-win32-probe-x86.exe (matched to target Wine arch)
// inside the exact same L1 sandbox & Wine prefix.
class Win32ControlProbe : public IControlProbe {
public:
    explicit Win32ControlProbe(QString probeExePath = QString());

    QString probeName() const override { return QStringLiteral("win32_hwnd_probe"); }
    bool isAvailable() const override;
    ControlTreeSnapshot probe(const RunSession &session, int timeoutMs = 8000) override;

    static QString resolveDefaultProbeExe();
    static QString resolveProbeExeForArch(bool prefer64Bit);

private:
    QString m_probeExePath;
    QString m_probeExePathX64;
    bool m_explicitProbeOverride = false;
    quint64 m_ocrFastPathWindowId = 0;
    int m_lowYieldWin32Count = 0;
};

} // namespace wv
