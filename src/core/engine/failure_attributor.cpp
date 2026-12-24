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

    // 0. Item #4: Upstream dependency-chain blocks (UPSTREAM_FAILED / dependency PRECONDITION_NOT_MET) -> NONE (NEVER APP!)
    if (isDependencyChainBlock(rc, detail)) {
        dec.attribution = FailureAttribution::None;
        dec.countAsAppDefect = false;
        dec.isFatalEnvBlock = false;
        return dec;
    }

    // 1. Item #9 (F9): Missing user.WINEREPARSE / resolve_reparse_point in ExeHarbor deb -> PACKAGE defect (NOT APP!)
    static const QStringList kPackageXattrSignals = {
        QStringLiteral("WINE_REPARSE_XATTR_MISSING"),
        QStringLiteral("PACKAGE_MISSING_XATTR"),
        QStringLiteral("user.WINEREPARSE"),
        QStringLiteral("resolve_reparse_point"),
        QStringLiteral("AppVIsvSubsystems32.dll"),
        QStringLiteral("AppVIsvSubsystems64.dll"),
    };
    if (containsAnyCi(combined, kPackageXattrSignals)) {
        dec.attribution = FailureAttribution::Package;
        dec.countAsAppDefect = false;
        dec.isFatalEnvBlock = true;
        dec.normalizedReason = QStringLiteral("WINE_REPARSE_XATTR_MISSING");
        dec.fixSuggestion = QStringLiteral(
            "ExeHarbor 打包缺陷（PACKAGE）：deb 包与 /opt 模板中的 Wine NTFS 重解析点（0 字节 '*?' 文件）缺少 user.WINEREPARSE 扩展属性，且 DEBIAN/postinst 未恢复。"
            "修复建议：(1) 在 ExeHarbor 打包阶段导出全部 user.WINEREPARSE 清单，并在 DEBIAN/postinst（Depends: attr）中逐项执行 setfattr -h -n user.WINEREPARSE 恢复；"
            "或 (2) 仿照 microsoft-office-2024 包在打包阶段直接实体化为去掉 '?' 后缀的标准 POSIX 相对符号链接。");
        return dec;
    }

    // 1b. Item #7: AI auth/config errors -> CONFIG; timeouts/network -> ENV
    if (rc == QLatin1String("AI_AUTH_FAILED")
        || rc == QLatin1String("AI_CONFIG_INVALID")
        || containsAnyCi(combined, {QStringLiteral("HTTP 401"), QStringLiteral("HTTP 403"),
                                    QStringLiteral("http=401"), QStringLiteral("http=403"),
                                    QStringLiteral("authentication_error"), QStringLiteral("Authentication Fails"),
                                    QStringLiteral("Unauthorized"), QStringLiteral("Invalid API key"),
                                    QStringLiteral("invalid_api_key"), QStringLiteral("api key"),
                                    QStringLiteral("API key is empty")})) {
        dec.attribution = FailureAttribution::Config;
        dec.countAsAppDefect = false;
        dec.isFatalEnvBlock = false;
        dec.fixSuggestion = QStringLiteral("Check AI API key, model name, and endpoint configuration.");
        return dec;
    }

    // 1c. Known ENV issues (sandbox/bwrap/Xvfb/Xephyr unavailable, capability missing, AI timeout)
    static const QStringList kFatalEnvSignals = {
        QStringLiteral("SANDBOX_PREPARE_FAILED"),
        QStringLiteral("USER_NAMESPACE_UNAVAILABLE"),
        QStringLiteral("DISPLAY_START_FAILED"),
        QStringLiteral("XVFB_UNAVAILABLE"),
        QStringLiteral("BWRAP_UNAVAILABLE"),
        QStringLiteral("ISOLATION_UNAVAILABLE"),
    };
    if (containsAnyCi(combined, kFatalEnvSignals)) {
        dec.attribution = FailureAttribution::Env;
        dec.countAsAppDefect = false;
        dec.isFatalEnvBlock = true;
        dec.fixSuggestion = QStringLiteral("Verify host bwrap/userns/Xvfb runtime dependencies before re-running.");
        return dec;
    }

    if (rc == QLatin1String("CAPABILITY_MISSING")
        || rc == QLatin1String("AI_UNAVAILABLE")
        || rc == QLatin1String("AI_TIMEOUT")
        || rc == QLatin1String("LOGIN_REQUIRED")) {
        dec.attribution = FailureAttribution::Env;
        dec.countAsAppDefect = false;
        dec.isFatalEnvBlock = false;
        dec.fixSuggestion = QStringLiteral("Provide the required runtime capability, reachable AI endpoint, or login session.");
        return dec;
    }

    // 2. Item #4: Known FRAMEWORK issues (locator not found, session unobservable, probe/driver faults)
    static const QStringList kFrameworkSignals = {
        QStringLiteral("CLICK_TARGET_NOT_FOUND"),
        QStringLiteral("UPSTREAM_TARGET_UNLOCATABLE"),
        QStringLiteral("LOCATOR_NOT_FOUND"),
        QStringLiteral("TARGET_NOT_FOUND"),
        QStringLiteral("SESSION_UNOBSERVABLE"),
        QStringLiteral("WINDOW_ACTIVATE_FAILED"),
        QStringLiteral("DISPLAY_CAPTURE_FAILED"),
        QStringLiteral("FRAME_CAPTURE_FAILED"),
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
        dec.fixSuggestion = QStringLiteral("Inspect WineVerity locator/probe/driver logs; do not classify as an application defect.");
        return dec;
    }

    // 3. TEST_DESIGN issues (traceable session-destructive test action, missing business assertion, missing sample/baseline)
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
        || rc == QLatin1String("NO_ACTION_DISPATCHED")
        || rc == QLatin1String("NO_BUSINESS_ASSERTION_DESIGN")
        || rc == QLatin1String("RENDER_SAMPLE_MISSING")
        || rc == QLatin1String("REFERENCE_IMAGE_MISSING")
        || rc == QLatin1String("EXPECTED_TEST_DIALOG")) {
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
