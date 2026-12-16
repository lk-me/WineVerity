#pragma once

#include <QJsonObject>
#include <QList>
#include <QRect>
#include <QString>

namespace wv {

class RunSession;

struct ControlNode {
    QString controlId;
    QString hwndHex;
    QString className;
    QString role; // "push_button", "check_box", "radio_button", "text_edit", "password_edit", "tab_bar", ...
    QString name;
    QRect rect;
    bool visible = false;
    bool enabled = false;
    bool sensitive = false;
    bool destructive = false;

    bool isSafeInteractive() const;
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
};

class IControlProbe {
public:
    virtual ~IControlProbe() = default;
    virtual QString probeName() const = 0;
    virtual bool isAvailable() const = 0;
    virtual ControlTreeSnapshot probe(const RunSession &session, int timeoutMs = 8000) = 0;
};

// Launches compiled wv-win32-probe-x86.exe inside the exact same L1 sandbox & Wine prefix.
class Win32ControlProbe : public IControlProbe {
public:
    explicit Win32ControlProbe(QString probeExePath = QString());

    QString probeName() const override { return QStringLiteral("win32_hwnd_probe"); }
    bool isAvailable() const override;
    ControlTreeSnapshot probe(const RunSession &session, int timeoutMs = 8000) override;

    static QString resolveDefaultProbeExe();

private:
    QString m_probeExePath;
};

} // namespace wv
