#include "engine/failure_attributor.h"

#include <QJsonArray>
#include <QSet>

namespace wv {

namespace {

bool containsAnyCi(const QString &haystack, const QStringList &needles) {
    for (const QString &n : needles) {
        if (haystack.contains(n, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

} // namespace

bool FailureAttributor::isSessionDestructiveLabel(const QString &label) {
    const QString t = label.trimmed();
    if (t.isEmpty()) return false;

    // Review-7 #6: Data editing operations (delete row/column/comment/format) are NEVER session-destructive!
    static const QStringList kDataEditAllowList = {
        QStringLiteral("删除行"), QStringLiteral("删除列"), QStringLiteral("删除单元格"),
        QStringLiteral("删除批注"), QStringLiteral("删除工作表"), QStringLiteral("删除幻灯片"),
        QStringLiteral("删除表"), QStringLiteral("删除内容"), QStringLiteral("清除格式"),
        QStringLiteral("清除内容"), QStringLiteral("delete row"), QStringLiteral("delete column"),
        QStringLiteral("delete cell"), QStringLiteral("delete comment"), QStringLiteral("delete sheet"),
        QStringLiteral("clear format"), QStringLiteral("clear contents"),
    };
    if (containsAnyCi(t, kDataEditAllowList)) {
        return false;
    }

    // Strictly session-ending UI actions ONLY: close window/app, exit, logout, switch account
    static const QStringList kSessionEndingLabels = {
        QStringLiteral("关闭窗口"), QStringLiteral("关闭应用"), QStringLiteral("关闭程序"),
        QStringLiteral("退出程序"), QStringLiteral("退出应用"), QStringLiteral("退出登录"),
        QStringLiteral("注销"), QStringLiteral("切换账户"), QStringLiteral("切换账号"),
        QStringLiteral("close window"), QStringLiteral("close app"), QStringLiteral("exit app"),
        QStringLiteral("quit app"), QStringLiteral("sign out"), QStringLiteral("log out"),
        QStringLiteral("logout"), QStringLiteral("switch account"),
    };
    if (containsAnyCi(t, kSessionEndingLabels)) {
        return true;
    }

    // Exact standalone labels like "退出" / "关闭" / "Exit" / "Quit" / "Close"
    static const QStringList kExactSessionWords = {
        QStringLiteral("退出"), QStringLiteral("关闭"), QStringLiteral("注销"),
        QStringLiteral("exit"), QStringLiteral("quit"), QStringLiteral("close"),
    };
    for (const QString &w : kExactSessionWords) {
        if (t.compare(w, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

bool FailureAttributor::isSessionDestructiveAction(const QString &action, const QJsonObject &params) {
    const QString act = action.trimmed().toLower();
    if (act == QLatin1String("request_graceful_exit")) {
        return true;
    }
    if (act == QLatin1String("hotkey") || act == QLatin1String("key_combo")) {
        bool hasAlt = false, hasCtrl = false, hasF4 = false, hasQ = false;
        for (const QJsonValue &kv : params.value(QLatin1String("keys")).toArray()) {
            const QString k = kv.toString().trimmed().toLower();
            if (k == QLatin1String("alt")) hasAlt = true;
            else if (k == QLatin1String("ctrl") || k == QLatin1String("control")) hasCtrl = true;
            else if (k == QLatin1String("f4")) hasF4 = true;
            else if (k == QLatin1String("q")) hasQ = true;
        }
        // Alt+F4 (close window/app), Ctrl+Q (quit app), Ctrl+F4 (close MDI document/app frame)
        if ((hasAlt && hasF4) || (hasCtrl && hasQ) || (hasCtrl && hasF4)) {
            return true;
        }
        return false;
    }
    if (act == QLatin1String("click")) {
        const QString name = params.value(QLatin1String("target_name")).toString();
        const QString path = params.value(QLatin1String("target_path")).toString();
        // Check leaf segment of path if present
        QString leaf = path;
        const int sep = path.lastIndexOf(QLatin1Char('>'));
        if (sep >= 0) leaf = path.mid(sep + 1).trimmed();
        return isSessionDestructiveLabel(name) || isSessionDestructiveLabel(leaf);
    }
    return false;
}

bool FailureAttributor::isDependencyChainBlock(const QString &reasonCode, const QString &detail) {
    const QString rc = reasonCode.trimmed().toUpper();
    if (rc == QLatin1String("UPSTREAM_FAILED")) {
        return true;
    }
    if (rc == QLatin1String("PRECONDITION_NOT_MET")) {
        static const QStringList kDepSignals = {
            QStringLiteral("NEW_DOC_OPENED"),
            QStringLiteral("APP_BUSINESS_READY"),
            QStringLiteral("PREFLIGHT_PASSED"),
            QStringLiteral("dependency"),
            QStringLiteral("upstream"),
            QStringLiteral("TC-"),
            QStringLiteral("BASE-"),
        };
        if (detail.isEmpty() || containsAnyCi(detail, kDepSignals)) {
            return true;
        }
    }
    return false;
}

AttributionDecision FailureAttributor::classifyFailure(const QString &reasonCode,
                                                       const QString &detail,
                                                       const QString &wineLogExcerpt,
                                                       bool precededBySessionDestructiveAction,
                                                       qint64 msSinceLastAction) {
    AttributionDecision dec;
    const QString rc = reasonCode.trimmed().toUpper();
    const QString combined = rc + QLatin1Char('\n') + detail + QLatin1Char('\n') + wineLogExcerpt;
    dec.normalizedReason = rc;

    // 1. Known ENV issues (xattr missing, sandbox/bwrap/Xvfb/Xephyr unavailable, capability missing)
    static const QStringList kFatalEnvSignals = {
        QStringLiteral("WINE_REPARSE_XATTR_MISSING"),
        QStringLiteral("user.WINEREPARSE"),
        QStringLiteral("AppVIsvSubsystems32.dll"),
        QStringLiteral("AppVIsvSubsystems64.dll"),
        QStringLiteral("SANDBOX_PREPARE_FAILED"),
        QStringLiteral("USER_NAMESPACE_UNAVAILABLE"),
        QStringLiteral("DISPLAY_START_FAILED"),
        QStringLiteral("XVFB_UNAVAILABLE"),
        QStringLiteral("BWRAP_UNAVAILABLE"),
    };
    if (containsAnyCi(combined, kFatalEnvSignals)) {
        dec.attribution = FailureAttribution::Env;
        dec.countAsAppDefect = false;
        dec.isFatalEnvBlock = true;
        if (containsAnyCi(combined, {QStringLiteral("WINEREPARSE"), QStringLiteral("AppVIsvSubsystems")})) {
            dec.normalizedReason = QStringLiteral("WINE_REPARSE_XATTR_MISSING");
            dec.fixSuggestion = QStringLiteral(
                "Restore user.WINEREPARSE xattrs during L1 package preparation (matching postinst setfattr) "
                "or run against the installed /opt package root.");
        } else {
            dec.fixSuggestion = QStringLiteral("Verify host bwrap/userns/Xvfb runtime dependencies before re-running.");
        }
        return dec;
    }

    if (rc == QLatin1String("CAPABILITY_MISSING")
        || rc == QLatin1String("AI_UNAVAILABLE")
        || rc == QLatin1String("LOGIN_REQUIRED")) {
        dec.attribution = FailureAttribution::Env;
        dec.countAsAppDefect = false;
        dec.isFatalEnvBlock = false;
        dec.fixSuggestion = QStringLiteral("Provide the required runtime capability, vision model, or login session.");
        return dec;
    }

    // 2. Known FRAMEWORK issues (probe crash/timeout, internal display capture driver fault, fast-pass guard)
    static const QStringList kFrameworkSignals = {
        QStringLiteral("CONTROL_PROBE_CRASHED"),
        QStringLiteral("CONTROL_PROBE_FAILED"),
        QStringLiteral("CONTROL_PROBE_UNAVAILABLE"),
        QStringLiteral("FAST_PASS_NO_EVIDENCE_GUARD"),
        QStringLiteral("REPORT_PUBLISH_FAILED"),
        QStringLiteral("UNREGISTERED_ACTION"),
        QStringLiteral("ACTION_NOT_IMPLEMENTED"),
    };
    if (containsAnyCi(rc, kFrameworkSignals)
        || containsAnyCi(detail, {QStringLiteral("wv-win32-probe"), QStringLiteral("internal driver error")})) {
        dec.attribution = FailureAttribution::Framework;
        dec.countAsAppDefect = false;
        dec.fixSuggestion = QStringLiteral("Inspect WineVerity probe/driver logs; do not classify as an application defect.");
        return dec;
    }

    // 3. TEST_DESIGN issues (traceable session-destructive test action, missing business assertion, missing sample)
    if ((rc == QLatin1String("APP_SESSION_LOST") || rc == QLatin1String("WINDOW_CLOSED"))
        && precededBySessionDestructiveAction
        && (msSinceLastAction < 0 || msSinceLastAction <= 2000)) {
        dec.attribution = FailureAttribution::TestDesign;
        dec.countAsAppDefect = false;
        dec.fixSuggestion = QStringLiteral("Mark destructive case with teardown=relaunch or schedule it at the end of the plan.");
        return dec;
    }
    if (rc == QLatin1String("NO_BUSINESS_ASSERTION")
        || rc == QLatin1String("NO_VERIFIED_ASSERTION")
        || rc == QLatin1String("RENDER_SAMPLE_MISSING")) {
        dec.attribution = FailureAttribution::TestDesign;
        dec.countAsAppDefect = false;
        dec.fixSuggestion = QStringLiteral("Attach an explicit business/visual assertion or sample fixture to the test case.");
        return dec;
    }

    // 4. Default for confirmed assertion failures, crashes, ANR, document/save failures -> APP defect!
    dec.attribution = FailureAttribution::App;
    dec.countAsAppDefect = true;
    return dec;
}

} // namespace wv
