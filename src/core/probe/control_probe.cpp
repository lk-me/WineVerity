#include "probe/control_probe.h"

#include "engine/run_session.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>

namespace wv {

namespace {

bool matchesAnyKeyword(const QString &text, const QStringList &keywords) {
    const QString lower = text.toLower();
    for (const QString &kw : keywords) {
        if (lower.contains(kw)) return true;
    }
    return false;
}

bool classifySensitiveCpp(const ControlNode &c) {
    if (c.sensitive || c.role == QLatin1String("password_edit")) return true;
    static const QStringList kSensitive = {
        QStringLiteral("password"), QStringLiteral("passwd"), QStringLiteral("secret"),
        QStringLiteral("token"), QStringLiteral("captcha"), QStringLiteral("otp"),
        QStringLiteral("sign in"), QStringLiteral("log in"), QStringLiteral("login"),
        QStringLiteral("cvv"), QStringLiteral("credit card"),
        QStringLiteral("密码"), QStringLiteral("验证码"), QStringLiteral("登录"),
        QStringLiteral("支付"), QStringLiteral("银行卡")
    };
    return matchesAnyKeyword(c.name, kSensitive);
}

bool classifyDestructiveCpp(const ControlNode &c) {
    if (c.destructive) return true;
    static const QStringList kDestructive = {
        QStringLiteral("delete"), QStringLiteral("remove"), QStringLiteral("format"),
        QStringLiteral("erase"), QStringLiteral("wipe"), QStringLiteral("reset"),
        QStringLiteral("uninstall"), QStringLiteral("destroy"), QStringLiteral("logout"),
        QStringLiteral("sign out"), QStringLiteral("close"), QStringLiteral("exit"),
        QStringLiteral("send"), QStringLiteral("pay"), QStringLiteral("purchase"),
        QStringLiteral("transfer"), QStringLiteral("submit"),
        QStringLiteral("删除"), QStringLiteral("清空"), QStringLiteral("格式化"),
        QStringLiteral("卸载"), QStringLiteral("注销"), QStringLiteral("关闭"),
        QStringLiteral("退出"), QStringLiteral("发送"), QStringLiteral("付款"), QStringLiteral("购买")
    };
    return matchesAnyKeyword(c.name, kDestructive);
}

QRect parseRectArr(const QJsonArray &arr) {
    if (arr.size() != 4) return {};
    return QRect(arr[0].toInt(), arr[1].toInt(), arr[2].toInt(), arr[3].toInt());
}

} // namespace

bool ControlNode::isSafeInteractive() const {
    if (!visible || !enabled || sensitive || destructive) return false;
    if (!rect.isValid() || rect.width() < 8 || rect.height() < 8) return false;
    static const QStringList kInteractiveRoles = {
        QStringLiteral("push_button"),
        QStringLiteral("check_box"),
        QStringLiteral("radio_button"),
        QStringLiteral("combo_box"),
        QStringLiteral("tab_bar"),
        QStringLiteral("toolbar"),
        QStringLiteral("menu"),
        QStringLiteral("control"),
    };
    return kInteractiveRoles.contains(role);
}

QJsonObject ControlNode::toJson() const {
    return QJsonObject{
        {"control_id", controlId},
        {"hwnd", hwndHex},
        {"class_name", className},
        {"role", role},
        {"name", sensitive ? QStringLiteral("[REDACTED]") : name},
        {"rect", QJsonArray{rect.x(), rect.y(), rect.width(), rect.height()}},
        {"visible", visible},
        {"enabled", enabled},
        {"sensitive", sensitive},
        {"destructive", destructive},
    };
}

QJsonObject WindowControlTree::toJson() const {
    QJsonArray ctrls;
    for (const auto &c : controls) ctrls.append(c.toJson());
    return QJsonObject{
        {"hwnd", hwndHex},
        {"pid", pid},
        {"title", title},
        {"class_name", className},
        {"rect", QJsonArray{rect.x(), rect.y(), rect.width(), rect.height()}},
        {"controls", ctrls},
    };
}

QList<ControlNode> ControlTreeSnapshot::allSafeInteractiveControls() const {
    QList<ControlNode> out;
    for (const auto &w : windows) {
        for (const auto &c : w.controls) {
            if (c.isSafeInteractive()) out.append(c);
        }
    }
    return out;
}

QList<QRect> ControlTreeSnapshot::allSensitiveRects() const {
    QList<QRect> out;
    for (const auto &w : windows) {
        for (const auto &c : w.controls) {
            if (c.sensitive && c.rect.isValid()) out.append(c.rect);
        }
    }
    return out;
}

bool ControlTreeSnapshot::hasAnySensitiveControl() const {
    for (const auto &w : windows) {
        for (const auto &c : w.controls) {
            if (c.sensitive) return true;
        }
    }
    return false;
}

QJsonObject ControlTreeSnapshot::toJson() const {
    QJsonArray arr;
    for (const auto &w : windows) arr.append(w.toJson());
    return QJsonObject{
        {"valid", valid},
        {"probe", probeName},
        {"error", error},
        {"windows", arr},
    };
}

ControlTreeSnapshot ControlTreeSnapshot::parseJson(const QByteArray &rawJson, QString *errorOut) {
    if (errorOut) errorOut->clear();
    ControlTreeSnapshot snap;

    // Locate JSON object even if Wine emitted benign prefix lines on stdout
    const int objStart = rawJson.indexOf('{');
    const int objEnd = rawJson.lastIndexOf('}');
    if (objStart < 0 || objEnd <= objStart) {
        snap.error = QStringLiteral("Control probe output does not contain a JSON object");
        if (errorOut) *errorOut = snap.error;
        return snap;
    }

    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(rawJson.mid(objStart, objEnd - objStart + 1), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        snap.error = QStringLiteral("Invalid control probe JSON: %1").arg(pe.errorString());
        if (errorOut) *errorOut = snap.error;
        return snap;
    }

    const QJsonObject root = doc.object();
    snap.probeName = root.value(QLatin1String("probe")).toString(QStringLiteral("win32_hwnd"));
    const QJsonArray winArr = root.value(QLatin1String("windows")).toArray();
    for (const QJsonValue &wvVal : winArr) {
        if (!wvVal.isObject()) continue;
        const QJsonObject wo = wvVal.toObject();
        WindowControlTree wt;
        wt.hwndHex = wo.value(QLatin1String("hwnd")).toString();
        wt.pid = wo.value(QLatin1String("pid")).toVariant().toLongLong();
        wt.title = wo.value(QLatin1String("title")).toString();
        wt.className = wo.value(QLatin1String("class_name")).toString();
        wt.rect = parseRectArr(wo.value(QLatin1String("rect")).toArray());

        const QJsonArray cArr = wo.value(QLatin1String("controls")).toArray();
        for (const QJsonValue &cv : cArr) {
            if (!cv.isObject()) continue;
            const QJsonObject co = cv.toObject();
            ControlNode node;
            node.controlId = co.value(QLatin1String("control_id")).toString();
            node.hwndHex = co.value(QLatin1String("hwnd")).toString();
            node.className = co.value(QLatin1String("class_name")).toString();
            node.role = co.value(QLatin1String("role")).toString(QStringLiteral("control"));
            node.name = co.value(QLatin1String("name")).toString();
            node.rect = parseRectArr(co.value(QLatin1String("rect")).toArray());
            node.visible = co.value(QLatin1String("visible")).toBool(false);
            node.enabled = co.value(QLatin1String("enabled")).toBool(false);
            node.sensitive = co.value(QLatin1String("sensitive")).toBool(false);
            node.destructive = co.value(QLatin1String("destructive")).toBool(false);
            // Independent C++ defense-in-depth classification
            node.sensitive = classifySensitiveCpp(node);
            node.destructive = classifyDestructiveCpp(node);
            if (node.sensitive) {
                node.name = QStringLiteral("[REDACTED]");
            }
            wt.controls.append(node);
        }
        snap.windows.append(wt);
    }

    snap.valid = true;
    return snap;
}

Win32ControlProbe::Win32ControlProbe(QString probeExePath)
    : m_probeExePath(probeExePath.isEmpty() ? resolveDefaultProbeExe() : std::move(probeExePath)) {}

QString Win32ControlProbe::resolveDefaultProbeExe() {
    QStringList candidates;
    if (QCoreApplication::instance()) {
        const QString exeDir = QCoreApplication::applicationDirPath();
        candidates << (exeDir + QStringLiteral("/../share/wineverity/probes/wv-win32-probe-x86.exe"))
                   << (exeDir + QStringLiteral("/../../fixtures/wv-win32-probe-x86.exe"))
                   << (exeDir + QStringLiteral("/../../../fixtures/wv-win32-probe-x86.exe"));
    }
    candidates << (QDir::currentPath() + QStringLiteral("/build/fixtures/wv-win32-probe-x86.exe"));
#ifdef WV_DEFAULT_PROFILES_DIR
    candidates << (QDir(QStringLiteral(WV_DEFAULT_PROFILES_DIR)).filePath(QStringLiteral("../build/fixtures/wv-win32-probe-x86.exe")));
#endif
    for (const QString &p : candidates) {
        const QFileInfo fi(p);
        if (fi.isFile()) return fi.canonicalFilePath();
    }
    return {};
}

bool Win32ControlProbe::isAvailable() const {
    return !m_probeExePath.isEmpty() && QFileInfo(m_probeExePath).isFile();
}

ControlTreeSnapshot Win32ControlProbe::probe(const RunSession &session, int timeoutMs) {
    ControlTreeSnapshot snap;
    if (!isAvailable()) {
        snap.error = QStringLiteral("Win32 probe executable wv-win32-probe-x86.exe not found");
        return snap;
    }
    if (!session.sandboxPrepared || !session.display() || !session.displayStarted) {
        snap.error = QStringLiteral("Sandbox or display is not active for Win32 control probe");
        return snap;
    }

    // Stage the read-only probe executable inside the task's bind-mounted sandbox dir
    // because L1Sandbox intentionally hides host /home inside bwrap.
    const QString stagedProbe = session.sandbox().paths().taskFilesDir + QStringLiteral("/.wv-win32-probe.exe");
    if (!QFileInfo(stagedProbe).isFile()) {
        if (!QFile::copy(m_probeExePath, stagedProbe)) {
            snap.error = QStringLiteral("Failed to stage Win32 probe executable into sandbox: %1").arg(stagedProbe);
            return snap;
        }
    }

    const QString wineBin = session.launchCmd.effectiveWinePath.isEmpty()
        ? QStringLiteral("wine")
        : session.launchCmd.effectiveWinePath;
    LaunchCommand helperCmd;
    QString cmdErr;
    if (!session.sandbox().buildHelperCommand(session.result().manifest,
                                              session.selectedEntry,
                                              wineBin,
                                              {stagedProbe},
                                              session.display()->displayName(),
                                              session.display()->xauthFile(),
                                              &helperCmd,
                                              &cmdErr)) {
        snap.error = cmdErr;
        return snap;
    }

    QProcess p;
    p.setProgram(helperCmd.program);
    p.setArguments(helperCmd.arguments);
    p.setWorkingDirectory(helperCmd.workingDirectory);
    p.setProcessEnvironment(helperCmd.environment);
    p.start();
    if (!p.waitForStarted(3000) || !p.waitForFinished(timeoutMs)) {
        p.kill();
        p.waitForFinished(1000);
        snap.error = QStringLiteral("Win32 control probe timed out after %1 ms").arg(timeoutMs);
        return snap;
    }

    const QByteArray stdoutBytes = p.readAllStandardOutput();
    QString parseErr;
    snap = ControlTreeSnapshot::parseJson(stdoutBytes, &parseErr);
    if (!snap.valid && !parseErr.isEmpty()) {
        snap.error = parseErr;
    }
    return snap;
}

} // namespace wv
