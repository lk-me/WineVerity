#include "probe/control_probe.h"

#include "ai/privacy_guard.h"
#include "engine/run_session.h"
#include "util/qt_compat.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QVariant>

#include <algorithm>
#include <array>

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
    // Actual credential/payment/OTP/QR-login fields remain sensitive (redacted & PrivacyGuard blocked).
    // Ambient toolbar buttons like "立即登录" / "Sign in" on a normal workspace are marked destructive below
    // (never clicked by automation) rather than poisoning the entire workspace as a password screen!
    static const QStringList kStrictSensitive = {
        QStringLiteral("password"), QStringLiteral("passwd"), QStringLiteral("secret"),
        QStringLiteral("token"), QStringLiteral("captcha"), QStringLiteral("otp"),
        QStringLiteral("cvv"), QStringLiteral("credit card"),
        QStringLiteral("密码"), QStringLiteral("验证码"), QStringLiteral("扫码登录"),
        QStringLiteral("微信扫码"), QStringLiteral("支付"), QStringLiteral("银行卡")
    };
    if (matchesAnyKeyword(c.name, kStrictSensitive) || matchesAnyKeyword(c.parentPath, kStrictSensitive)) {
        return true;
    }
    const bool isTextInput = (c.role == QLatin1String("text_edit") || c.role == QLatin1String("edit"));
    if (isTextInput) {
        static const QStringList kInputLoginKeywords = {
            QStringLiteral("sign in"), QStringLiteral("log in"), QStringLiteral("login"),
            QStringLiteral("account"), QStringLiteral("账号"), QStringLiteral("登录")
        };
        if (matchesAnyKeyword(c.name, kInputLoginKeywords) || matchesAnyKeyword(c.parentPath, kInputLoginKeywords)) {
            return true;
        }
    }
    return false;
}

bool isSkipLoginPhrase(const QString &text) {
    static const QStringList kSkipPhrases = {
        QStringLiteral("暂不登录"), QStringLiteral("跳过登录"), QStringLiteral("稍后登录"),
        QStringLiteral("以后登录"), QStringLiteral("暂不注册"), QStringLiteral("不登录"),
        QStringLiteral("免登录"), QStringLiteral("未登录"), QStringLiteral("以后再说"),
        QStringLiteral("下次再说"), QStringLiteral("not now"), QStringLiteral("skip sign in"),
        QStringLiteral("skip login"), QStringLiteral("continue without signing in"),
        QStringLiteral("use without"), QStringLiteral("stay signed out"), QStringLiteral("maybe later")
    };
    return matchesAnyKeyword(text, kSkipPhrases);
}

bool classifyDestructiveCpp(const ControlNode &c) {
    if (c.destructive) return true;
    // Explicit skip-login / dismiss-auth-prompt buttons ("暂不登录", "Not now", "Continue without signing in")
    // safely decline sign-in rather than triggering login; never misclassify them as destructive!
    if (isSkipLoginPhrase(c.name)) {
        static const QStringList kHardDestructive = {
            QStringLiteral("delete"), QStringLiteral("format"), QStringLiteral("erase"),
            QStringLiteral("wipe"), QStringLiteral("uninstall"), QStringLiteral("destroy"),
            QStringLiteral("pay"), QStringLiteral("purchase"), QStringLiteral("transfer"),
            QStringLiteral("删除"), QStringLiteral("清空"), QStringLiteral("格式化"),
            QStringLiteral("卸载"), QStringLiteral("付款"), QStringLiteral("购买")
        };
        return matchesAnyKeyword(c.name, kHardDestructive);
    }
    static const QStringList kDestructive = {
        QStringLiteral("delete"), QStringLiteral("remove"), QStringLiteral("format"),
        QStringLiteral("erase"), QStringLiteral("wipe"), QStringLiteral("reset"),
        QStringLiteral("uninstall"), QStringLiteral("destroy"), QStringLiteral("logout"),
        QStringLiteral("sign out"), QStringLiteral("sign in"), QStringLiteral("log in"), QStringLiteral("login"),
        QStringLiteral("close"), QStringLiteral("exit"),
        QStringLiteral("send"), QStringLiteral("pay"), QStringLiteral("purchase"),
        QStringLiteral("transfer"), QStringLiteral("submit"),
        QStringLiteral("删除"), QStringLiteral("清空"), QStringLiteral("格式化"),
        QStringLiteral("卸载"), QStringLiteral("注销"), QStringLiteral("立即登录"), QStringLiteral("登录"),
        QStringLiteral("关闭"), QStringLiteral("退出"), QStringLiteral("发送"), QStringLiteral("付款"), QStringLiteral("购买")
    };
    return matchesAnyKeyword(c.name, kDestructive);
}

QString extractShortcutFromLabel(const QString &name) {
    static const QRegularExpression rx(
        QStringLiteral(R"(\(((?:Ctrl|Alt|Shift|F\d{1,2})(?:\+(?:Ctrl|Alt|Shift|[A-Z0-9]|F\d{1,2}))*)\))"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = rx.match(name);
    return m.hasMatch() ? m.captured(1).trimmed() : QString();
}

QRect parseRectArr(const QJsonArray &arr) {
    if (arr.size() != 4) return {};
    return QRect(arr[0].toInt(), arr[1].toInt(), arr[2].toInt(), arr[3].toInt());
}

} // namespace

QString ControlNode::fullUiPath() const {
    if (parentPath.trimmed().isEmpty()) return name.trimmed();
    if (name.trimmed().isEmpty()) return parentPath.trimmed();
    return parentPath.trimmed() + QStringLiteral(" > ") + name.trimmed();
}

bool ControlNode::isNonInteractiveContainerOrCanvas() const {
    // Only filter generic container/canvas roles (never reject real MSAA/UI controls such as
    // tab_item/push_button/dropdown_button/menu_item that inherit host HWND class "NetUIHWND"!).
    const bool isGenericContainerRole = (role == QLatin1String("control")
                                         || role == QLatin1String("window")
                                         || role == QLatin1String("pane")
                                         || role == QLatin1String("client"));
    const QString lowCls = className.trimmed().toLower();
    const QString lowName = name.trimmed().toLower();
    static const QSet<QString> kHardCanvasNames = {
        QStringLiteral("msodocktop"), QStringLiteral("msodockbottom"),
        QStringLiteral("msodockleft"), QStringLiteral("msodockright"),
        QStringLiteral("msocommandbardock"), QStringLiteral("mso generic control container"),
        QStringLiteral("docview"), QStringLiteral("_wwg"), QStringLiteral("_wwb"),
        QStringLiteral("_wwf"), QStringLiteral("excel7"), QStringLiteral("paneclassdc"),
        QStringLiteral("mdiclient"), QStringLiteral("kstatusbar"), QStringLiteral("msctls_statusbar32"),
    };
    if (kHardCanvasNames.contains(lowName)) {
        return true;
    }
    if ((role == QLatin1String("tab_bar")
         && (lowCls == QLatin1String("systabcontrol32") || lowName == QLatin1String("tab")))
        || (lowCls == QLatin1String("systabcontrol32") && lowName == QLatin1String("tab"))) {
        return true;
    }
    if (!isGenericContainerRole) {
        return false;
    }
    if (kHardCanvasNames.contains(lowCls)
        || lowCls == QLatin1String("netuihwnd")
        || lowCls == QLatin1String("notepad++")
        || lowCls == QLatin1String("scintilla")
        || lowCls == QLatin1String("richedit20w")
        || lowCls == QLatin1String("richedit20a")
        || lowCls == QLatin1String("richedit50w")
        || lowCls == QLatin1String("static")
        || lowCls == QLatin1String("scrollbar")
        || lowCls == QLatin1String("rebarwindow32")
        || lowCls == QLatin1String("workerw")
        || lowCls == QLatin1String("statusbar")) {
        return true;
    }
    // Generic Win32 HWND container whose name is the document window title itself
    // (e.g. "文字文稿6 * - WPS 文字", "文字文稿4 *", "工作簿1 - Excel")
    static const QRegularExpression kDocTitleContainerRx(
        QStringLiteral(R"(((文字文稿|工作簿|演示文稿|文档|Document|Workbook|Presentation)\s*\d+| - WPS\b| - Excel\b| - Word\b| - PowerPoint\b|\s\*$))"),
        QRegularExpression::CaseInsensitiveOption);
    return kDocTitleContainerRx.match(name.trimmed()).hasMatch();
}

bool ControlNode::isSafeInteractive() const {
    if (!visible || !enabled || sensitive || destructive) return false;
    if (!rect.isValid() || rect.width() < 8 || rect.height() < 8) return false;
    static const QStringList kInteractiveRoles = {
        QStringLiteral("push_button"),
        QStringLiteral("dropdown_button"),
        QStringLiteral("split_button"),
        QStringLiteral("check_box"),
        QStringLiteral("radio_button"),
        QStringLiteral("combo_box"),
        QStringLiteral("tab_bar"),
        QStringLiteral("tab_item"),
        QStringLiteral("toolbar"),
        QStringLiteral("toolbar_button"),
        QStringLiteral("menu"),
        QStringLiteral("menu_item"),
        QStringLiteral("list_item"),
        QStringLiteral("tree_item"),
        QStringLiteral("control"),
    };
    return kInteractiveRoles.contains(role);
}

bool ControlNode::isCatalogableUiNode() const {
    if (!enabled || sensitive || destructive) return false;
    if (name.trimmed().isEmpty()) return false;
    if (isNonInteractiveContainerOrCanvas()) return false;
    if (isSafeInteractive()) return true;
    // Also catalog nested Win32/MSAA menu sub-items discovered prior to popup expansion
    if (role == QLatin1String("menu_item") || role == QLatin1String("menu")
        || role == QLatin1String("tab_item") || role == QLatin1String("dropdown_button")
        || role == QLatin1String("split_button") || role == QLatin1String("push_button")
        || role == QLatin1String("check_box") || role == QLatin1String("radio_button")
        || role == QLatin1String("combo_box") || role == QLatin1String("list_item")
        || role == QLatin1String("tree_item") || role == QLatin1String("text_edit")) {
        return visible || sourceLayer == QLatin1String("menu") || !parentPath.trimmed().isEmpty();
    }
    return false;
}

QJsonObject ControlNode::toJson() const {
    QJsonObject obj{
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
    if (!sourceLayer.isEmpty()) obj.insert(QStringLiteral("source_layer"), sourceLayer);
    if (!parentPath.isEmpty()) obj.insert(QStringLiteral("parent_path"), sensitive ? QStringLiteral("[REDACTED]") : parentPath);
    if (!shortcutHint.isEmpty()) obj.insert(QStringLiteral("shortcut_hint"), shortcutHint);
    if (depth > 0) obj.insert(QStringLiteral("depth"), depth);
    if (menuId != 0) obj.insert(QStringLiteral("menu_id"), static_cast<qint64>(menuId));
    if (expandable) obj.insert(QStringLiteral("expandable"), true);
    return obj;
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
            node.sourceLayer = co.value(QLatin1String("source_layer")).toString(QStringLiteral("hwnd"));
            node.className = co.value(QLatin1String("class_name")).toString();
            node.role = co.value(QLatin1String("role")).toString(QStringLiteral("control"));
            node.name = co.value(QLatin1String("name")).toString();
            node.parentPath = co.value(QLatin1String("parent_path")).toString();
            node.shortcutHint = co.value(QLatin1String("shortcut_hint")).toString();
            if (node.shortcutHint.isEmpty()) {
                node.shortcutHint = extractShortcutFromLabel(node.name);
            }
            node.depth = co.value(QLatin1String("depth")).toInt(0);
            node.menuId = static_cast<quint32>(co.value(QLatin1String("menu_id")).toVariant().toULongLong());
            node.rect = parseRectArr(co.value(QLatin1String("rect")).toArray());
            node.visible = co.value(QLatin1String("visible")).toBool(false);
            node.enabled = co.value(QLatin1String("enabled")).toBool(false);
            node.expandable = co.value(QLatin1String("expandable")).toBool(false);
            node.sensitive = co.value(QLatin1String("sensitive")).toBool(false);
            node.destructive = co.value(QLatin1String("destructive")).toBool(false);
            // Independent C++ defense-in-depth classification
            node.sensitive = classifySensitiveCpp(node);
            node.destructive = classifyDestructiveCpp(node);
            if (node.sensitive) {
                node.name = QStringLiteral("[REDACTED]");
                node.parentPath = QStringLiteral("[REDACTED]");
                node.shortcutHint.clear();
            }
            wt.controls.append(node);
        }
        snap.windows.append(wt);
    }

    snap.valid = true;
    return snap;
}

namespace {

bool isCjkChar(QChar ch) {
    const ushort u = ch.unicode();
    return (u >= 0x4E00 && u <= 0x9FFF) || (u >= 0x3400 && u <= 0x4DBF) || (u >= 0xF900 && u <= 0xFAFF);
}

bool containsCjk(const QString &s) {
    for (const QChar ch : s) {
        if (isCjkChar(ch)) return true;
    }
    return false;
}

bool looksLikeExpandableUiLabel(const QString &text) {
    static const QStringList kExpandLabels = {
        QStringLiteral("文件"), QStringLiteral("开始"), QStringLiteral("插入"), QStringLiteral("页面布局"),
        QStringLiteral("布局"), QStringLiteral("公式"), QStringLiteral("数据"), QStringLiteral("审阅"),
        QStringLiteral("视图"), QStringLiteral("设计"), QStringLiteral("切换"), QStringLiteral("动画"),
        QStringLiteral("表格"), QStringLiteral("图表"), QStringLiteral("形状"), QStringLiteral("图片"),
        QStringLiteral("条件格式"), QStringLiteral("套用表格格式"), QStringLiteral("单元格样式"), QStringLiteral("样式"),
        QStringLiteral("边框"), QStringLiteral("排序"), QStringLiteral("筛选"), QStringLiteral("冻结"),
        QStringLiteral("页边距"), QStringLiteral("纸张方向"), QStringLiteral("方向"), QStringLiteral("纸张大小"),
        QStringLiteral("大小"), QStringLiteral("打印"), QStringLiteral("分栏"), QStringLiteral("格式"),
        QStringLiteral("粘贴"), QStringLiteral("字体"), QStringLiteral("字号"), QStringLiteral("填充"),
        QStringLiteral("颜色"), QStringLiteral("合并"), QStringLiteral("对齐"), QStringLiteral("常规"),
        QStringLiteral("自动求和"), QStringLiteral("查找"), QStringLiteral("选择"), QStringLiteral("数据透视"),
        QStringLiteral("插图"), QStringLiteral("图标"), QStringLiteral("加载项"), QStringLiteral("迷你图"),
        QStringLiteral("链接"), QStringLiteral("文本"), QStringLiteral("符号"), QStringLiteral("主题"),
        QStringLiteral("效果"), QStringLiteral("分隔符"), QStringLiteral("背景"), QStringLiteral("函数"),
        QStringLiteral("财务"), QStringLiteral("逻辑"), QStringLiteral("获取数据"), QStringLiteral("验证"),
        QStringLiteral("模拟分析"), QStringLiteral("分级显示"), QStringLiteral("批注"), QStringLiteral("缩放"),
        QStringLiteral("窗口"), QStringLiteral("宏"), QStringLiteral("编辑"), QStringLiteral("图像"),
        QStringLiteral("图层"), QStringLiteral("文字"), QStringLiteral("滤镜"), QStringLiteral("3D"),
        QStringLiteral("帮助"), QStringLiteral("工具"), QStringLiteral("查看"),
        QStringLiteral("File"), QStringLiteral("Edit"), QStringLiteral("Image"), QStringLiteral("Layer"),
        QStringLiteral("Type"), QStringLiteral("Select"), QStringLiteral("Filter"), QStringLiteral("Window"),
        QStringLiteral("Help"), QStringLiteral("Tools"),
        QStringLiteral("Home"), QStringLiteral("Insert"), QStringLiteral("Layout"),
        QStringLiteral("Formulas"), QStringLiteral("Data"), QStringLiteral("Review"), QStringLiteral("View"),
        QStringLiteral("Table"), QStringLiteral("Chart"), QStringLiteral("Format"), QStringLiteral("Styles"),
        QStringLiteral("Paste"), QStringLiteral("Font"), QStringLiteral("Sort"), QStringLiteral("Filter"),
        QStringLiteral("Freeze"), QStringLiteral("Margins"), QStringLiteral("Orientation"), QStringLiteral("Macros"),
    };
    const QString t = text.trimmed();
    for (const QString &kw : kExpandLabels) {
        if (t.compare(kw, Qt::CaseInsensitive) == 0 || t.contains(kw, Qt::CaseInsensitive)) {
            return true;
        }
    }
    return false;
}

bool isPureAsciiSingleOrDigits(const QString &s) {
    if (s.isEmpty()) return true;
    if (s.size() == 1 && !isCjkChar(s[0])) return true;
    bool allDigitsOrPunct = true;
    for (const QChar ch : s) {
        if (!(ch.isDigit() || ch == QLatin1Char('.') || ch == QLatin1Char(',') || ch == QLatin1Char('%'))) {
            allDigitsOrPunct = false;
            break;
        }
    }
    return allDigitsOrPunct;
}

QString cleanOcrLabel(const QString &raw) {
    static const QString kEdgeNoise = QStringLiteral(
        " \t\r\n\"'`“”‘’.,;:!?|-_=+<>~»«•·\\/*^()[]{}");
    QString s = ControlTreeSnapshot::stripMenuMnemonic(raw);
    while (!s.isEmpty() && kEdgeNoise.contains(s.at(0))) {
        s.remove(0, 1);
    }
    while (!s.isEmpty() && kEdgeNoise.contains(s.at(s.size() - 1))) {
        s.chop(1);
    }
    // Strip again in case outer edge noise wrapped a Win32 mnemonic suffix (e.g. "文件(F).")
    s = ControlTreeSnapshot::stripMenuMnemonic(s);
    while (!s.isEmpty() && kEdgeNoise.contains(s.at(s.size() - 1))) {
        s.chop(1);
    }
    return s.trimmed();
}

bool isLikelyIconGibberish(const QString &text, double conf) {
    if (text.isEmpty()) return true;
    if (containsCjk(text)) {
        // Real CJK labels are crisp at >= 38; drop single stray CJK glyphs with low confidence
        if (text.size() == 1 && conf < 62.0) return true;
        return conf < 38.0;
    }
    // Pure non-CJK text: keep known short UI labels (OK, FX, PDF, CSV, XML, VBA, 3D, etc.)
    static const QSet<QString> kKnownShort = {
        QStringLiteral("OK"), QStringLiteral("FX"), QStringLiteral("ID"), QStringLiteral("UI"),
        QStringLiteral("3D"), QStringLiteral("PDF"), QStringLiteral("CSV"), QStringLiteral("XML"),
        QStringLiteral("VBA"), QStringLiteral("SQL"), QStringLiteral("HTML"),
    };
    if (kKnownShort.contains(text.toUpper())) return false;
    // Ribbon icons (clipboard, paint bucket, charts) often OCR as 1-2 char Latin noise ("Xx", "=m", "El", "OO", "Su", "Ar")
    if (text.size() < 3) return true;
    if (conf < 55.0) return true;
    int alphaNum = 0;
    for (const QChar ch : text) {
        if (ch.isLetterOrNumber() || ch == QLatin1Char(' ')) ++alphaNum;
    }
    return alphaNum * 10 < text.size() * 8;
}

QString resolveTesseractLanguages(const QString &tessBin) {
    static QString cached;
    static bool probed = false;
    if (probed) return cached;
    probed = true;
    cached = QStringLiteral("eng");
    QProcess p;
    p.start(tessBin, {QStringLiteral("--list-langs")});
    if (p.waitForStarted(2000) && p.waitForFinished(3000)) {
        const QString out = QString::fromUtf8(p.readAllStandardOutput() + p.readAllStandardError());
        if (out.contains(QLatin1String("chi_sim"))) {
            cached = QStringLiteral("chi_sim+eng");
        }
    }
    return cached;
}

} // namespace

QImage ControlTreeSnapshot::preprocessImageForOcr(const QImage &src, bool *invertedOut) {
    if (invertedOut) *invertedOut = false;
    if (src.isNull() || src.width() <= 0 || src.height() <= 0) {
        return src;
    }
    const QImage gray = src.convertToFormat(QImage::Format_Grayscale8);
    if (gray.isNull()) return src;

    const int w = gray.width();
    const int h = gray.height();
    const int stepY = std::max(1, h / 128);
    const int stepX = std::max(1, w / 256);
    qint64 lumaSum = 0;
    qint64 sampleCount = 0;
    for (int y = 0; y < h; y += stepY) {
        const uchar *row = gray.constScanLine(y);
        for (int x = 0; x < w; x += stepX) {
            lumaSum += row[x];
            ++sampleCount;
        }
    }
    const double meanLuma = (sampleCount > 0) ? (static_cast<double>(lumaSum) / static_cast<double>(sampleCount)) : 255.0;
    if (meanLuma >= 118.0) {
        // Light UI theme: preserve crisp RGB image untouched (zero regression on Office/WPS)
        return src;
    }

    // Dark UI theme (e.g. Photoshop CS6, VS Code, dark-mode apps): invert to dark-ink-on-light-paper
    // and apply gentle percentile contrast stretch so Tesseract LSTM reads small CJK/Latin menus cleanly.
    if (invertedOut) *invertedOut = true;
    QImage out(w, h, QImage::Format_Grayscale8);
    std::array<qint64, 256> hist{};
    for (int y = 0; y < h; ++y) {
        const uchar *inRow = gray.constScanLine(y);
        uchar *outRow = out.scanLine(y);
        for (int x = 0; x < w; ++x) {
            const uchar inv = static_cast<uchar>(255u - inRow[x]);
            outRow[x] = inv;
            hist[inv] += 1;
        }
    }

    const qint64 totalPix = static_cast<qint64>(w) * static_cast<qint64>(h);
    const qint64 loTarget = totalPix / 50;        // 2nd percentile
    const qint64 hiTarget = (totalPix * 49) / 50; // 98th percentile
    int pLo = 0;
    int pHi = 255;
    qint64 accum = 0;
    bool gotLo = false;
    for (int v = 0; v < 256; ++v) {
        accum += hist[static_cast<size_t>(v)];
        if (!gotLo && accum >= loTarget) {
            pLo = v;
            gotLo = true;
        }
        if (accum >= hiTarget) {
            pHi = v;
            break;
        }
    }

    const int span = pHi - pLo;
    if (span >= 24 && span <= 215) {
        std::array<uchar, 256> lut{};
        for (int v = 0; v < 256; ++v) {
            const int mapped = ((v - pLo) * 255) / span;
            lut[static_cast<size_t>(v)] = static_cast<uchar>(std::clamp(mapped, 0, 255));
        }
        for (int y = 0; y < h; ++y) {
            uchar *row = out.scanLine(y);
            for (int x = 0; x < w; ++x) {
                row[x] = lut[row[x]];
            }
        }
    }
    return out;
}

int ControlTreeSnapshot::detectTopMenuBandBottom(const QImage &frame) {
    if (frame.isNull() || frame.width() < 64 || frame.height() < 40) {
        return std::min(frame.height(), 58);
    }
    const int scanH = std::min(frame.height(), 96);
    const QImage gray = frame.copy(0, 0, frame.width(), scanH).convertToFormat(QImage::Format_Grayscale8);
    QVector<double> rowEnergy(scanH, 0.0);
    const int xLim = std::min(gray.width() - 1, 760);
    for (int y = 0; y < scanH; ++y) {
        const uchar *row = gray.constScanLine(y);
        qint64 gradSum = 0;
        for (int x = 2; x < xLim; x += 2) {
            gradSum += std::abs(static_cast<int>(row[x + 1]) - static_cast<int>(row[x - 1]));
        }
        rowEnergy[y] = static_cast<double>(gradSum) / static_cast<double>(std::max(1, xLim / 2));
    }
    bool sawMenuText = false;
    int quietRun = 0;
    for (int y = 18; y < scanH; ++y) {
        if (rowEnergy[y] >= 6.0) {
            sawMenuText = true;
            quietRun = 0;
        } else if (sawMenuText && y >= 32) {
            ++quietRun;
            if (quietRun >= 4) {
                return std::clamp(y + 10, 54, std::min(frame.height(), 82));
            }
        }
    }
    return std::min(frame.height(), 60);
}

QString ControlTreeSnapshot::stripMenuMnemonic(const QString &raw) {
    QString s = raw.trimmed();
    if (s.isEmpty()) return s;
    // Strip Win32/Wine menu accelerator suffixes such as "文件(F)", "文件(F", "编辑（E）", "File(F)", "3D(D)", "帮助(HI)"
    static const QRegularExpression kParenMnemonicRx(
        QStringLiteral(R"(\s*[(（]\s*[A-Za-z]{1,2}\s*[)）]?$)"));
    const QString afterParen = s;
    QString stripped = s;
    stripped.remove(kParenMnemonicRx);
    stripped = stripped.trimmed();
    if (!stripped.isEmpty()) {
        s = stripped;
    } else {
        s = afterParen;
    }
    // Strip OCR-dropped-parens single uppercase mnemonic following a CJK label (e.g. "选择 S" -> "选择", "窗口 W" -> "窗口")
    static const QRegularExpression kCjkTrailingLetterRx(
        QStringLiteral(R"(([\x{4e00}-\x{9fff}])\s+[A-Z]$)"));
    s.replace(kCjkTrailingLetterRx, QStringLiteral("\\1"));
    return s.trimmed();
}

bool ControlTreeSnapshot::isLikelyPopupMenuWindow(const PopupWindowInfo &pw, const QRect &mainWinGeom) {
    if (!pw.geometry.isValid() || pw.geometry.width() < 40 || pw.geometry.height() < 24) {
        return false;
    }
    const QString wt = pw.windowType.trimmed().toLower();
    if (wt == QLatin1String("tooltip")
        || wt == QLatin1String("notification")
        || wt == QLatin1String("splash")
        || wt == QLatin1String("dnd")
        || wt == QLatin1String("desktop")
        || wt == QLatin1String("dock")) {
        return false;
    }
    // Reject full-window / near-full-window override-redirect shadow/overlay containers (common in WPS/Qt under Wine)
    // that cover >= 70% of the main window area: genuine dropdown/context menus are always bounded sub-regions!
    if (mainWinGeom.isValid() && mainWinGeom.width() >= 400 && mainWinGeom.height() >= 300) {
        const qint64 mainArea = static_cast<qint64>(mainWinGeom.width()) * static_cast<qint64>(mainWinGeom.height());
        const QRect inter = pw.geometry.intersected(mainWinGeom);
        const qint64 interArea = (inter.isValid() && inter.width() > 0 && inter.height() > 0)
            ? static_cast<qint64>(inter.width()) * static_cast<qint64>(inter.height())
            : 0;
        const bool spansNearlyWholeWindow =
            (static_cast<qint64>(pw.geometry.width()) * 100LL >= static_cast<qint64>(mainWinGeom.width()) * 85LL
             && static_cast<qint64>(pw.geometry.height()) * 100LL >= static_cast<qint64>(mainWinGeom.height()) * 70LL);
        if (spansNearlyWholeWindow || (mainArea > 0 && interArea * 100LL >= mainArea * 70LL)) {
            return false;
        }
    }
    return true;
}

QList<ControlNode> ControlTreeSnapshot::parseTesseractTsv(const QByteArray &tsvBytes,
                                                          const QPoint &windowOrigin,
                                                          const QSize &windowSize,
                                                          const QString &hwndHex,
                                                          double scaleFactor,
                                                          int regionTopUnscaled) {
    const double invScale = (scaleFactor > 1.01) ? (1.0 / scaleFactor) : 1.0;
    const double unscaledWinW = windowSize.isValid() ? (windowSize.width() * invScale) : 1280.0;
    struct WordBox {
        int block = 0;
        int par = 0;
        int line = 0;
        QRect rect;
        QString text;
        double conf = 0.0;
    };
    QList<WordBox> words;
    const QList<QByteArray> lines = tsvBytes.split('\n');
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray rawLine = lines[i].trimmed();
        if (rawLine.isEmpty()) continue;
        const QList<QByteArray> cols = rawLine.split('\t');
        if (cols.size() < 12) continue;
        const int level = cols[0].toInt();
        if (level != 5) continue; // Word level
        const double conf = cols[10].toDouble();
        if (conf < 32.0) continue;
        const QString txt = cleanOcrLabel(QString::fromUtf8(cols[11]));
        if (txt.isEmpty()) continue;
        // Skip single punctuation noise
        if (txt.size() == 1 && !txt[0].isLetterOrNumber() && !isCjkChar(txt[0])) continue;
        const int x = cols[6].toInt();
        const int y = cols[7].toInt();
        const int w = cols[8].toInt();
        const int h = cols[9].toInt();
        const int maxW = static_cast<int>(600.0 * std::max(1.0, scaleFactor));
        const int maxH = static_cast<int>(120.0 * std::max(1.0, scaleFactor));
        if (w < 6 || h < 8 || w > maxW || h > maxH) continue;
        // Skip top-right OS/caption/account window chrome (e.g. "登录", "Sign in", ?, -, □, ×)
        const double ux = x * invScale;
        const double uy = y * invScale + regionTopUnscaled;
        if (uy < 42.0 && ux > unscaledWinW - 280.0) continue;

        WordBox wb;
        wb.block = cols[2].toInt();
        wb.par = cols[3].toInt();
        wb.line = cols[4].toInt();
        wb.rect = QRect(x, y, w, h);
        wb.text = txt;
        wb.conf = conf;
        words.append(wb);
    }

    // Group adjacent word boxes on the same visual line into coherent Chinese/English UI button phrases
    std::stable_sort(words.begin(), words.end(), [](const WordBox &a, const WordBox &b) {
        if (std::abs(a.rect.center().y() - b.rect.center().y()) > std::max(8, std::min(a.rect.height(), b.rect.height()) / 2)) {
            return a.rect.center().y() < b.rect.center().y();
        }
        return a.rect.left() < b.rect.left();
    });

    QList<WordBox> phrases;
    for (const WordBox &wb : words) {
        bool merged = false;
        if (!phrases.isEmpty()) {
            WordBox &prev = phrases.last();
            const int minH = std::max(8, std::min(prev.rect.height(), wb.rect.height()));
            const bool sameVisualLine = std::abs(prev.rect.center().y() - wb.rect.center().y()) <= std::max(8, minH * 6 / 10);
            const int gapX = wb.rect.left() - prev.rect.right();
            const bool bothCjk = containsCjk(prev.text) && containsCjk(wb.text);
            // Tighter gap threshold for top Ribbon tab row so adjacent tabs ("开始" vs "插入") remain distinct buttons!
            const double prevUy = prev.rect.top() * invScale + regionTopUnscaled;
            const double curUy = wb.rect.top() * invScale + regionTopUnscaled;
            const bool inRibbonTabBand = (curUy <= 84.0 && prevUy <= 84.0);
            const int maxGap = inRibbonTabBand
                ? (bothCjk ? std::max(4, minH * 45 / 100) : std::max(6, minH * 55 / 100))
                : (bothCjk ? std::max(8, minH * 85 / 100) : std::max(8, minH * 75 / 100));
            // Keep app icon badges (e.g. "Ps") separate from adjacent CJK menu labels ("文件") on the top bar
            const bool mixedLogoAndCjkTab = inRibbonTabBand
                && (containsCjk(prev.text) != containsCjk(wb.text))
                && (gapX > 2);
            if (!mixedLogoAndCjkTab && sameVisualLine && gapX >= -4 && gapX <= maxGap
                && (prev.text.size() + wb.text.size()) <= 24) {
                prev.rect = prev.rect.united(wb.rect);
                if (bothCjk) prev.text += wb.text;
                else prev.text += QLatin1Char(' ') + wb.text;
                prev.conf = std::min(prev.conf, wb.conf);
                merged = true;
            }
        }
        if (!merged) {
            phrases.append(wb);
        }
    }

    QList<ControlNode> out;
    int idx = 0;
    for (const WordBox &ph : phrases) {
        const QString name = cleanOcrLabel(ph.text);
        if (name.isEmpty()) continue;
        if (isLikelyIconGibberish(name, ph.conf)) continue;
        // Pad small text bounding box slightly so click center is stable and meets >=8x8 interactive threshold
        QRect localRect = ph.rect.adjusted(-4, -3, 4, 3);
        if (windowSize.isValid()) {
            localRect = localRect.intersected(QRect(QPoint(0, 0), windowSize));
        }
        if (localRect.width() < 8 || localRect.height() < 8) continue;

        const int unscaledTop = static_cast<int>(localRect.top() * invScale) + regionTopUnscaled;
        const int unscaledLeft = static_cast<int>(localRect.left() * invScale);
        const int unscaledW = static_cast<int>(localRect.width() * invScale);
        const int unscaledH = static_cast<int>(localRect.height() * invScale);
        // Drop icon-only vertical tool-strip OCR hallucinations (e.g. Photoshop left toolbox at x<36,y>50 -> "下二")
        // and low-confidence 2-char CJK noise on right-side icon panels (e.g. "因四", "回国", "国医").
        if (unscaledLeft < 36 && unscaledTop > 50 && unscaledW <= 30 && unscaledH <= 20) {
            continue;
        }
        if (unscaledTop > 84 && containsCjk(name) && name.size() <= 2 && ph.conf < 55.0) {
            continue;
        }
        // Skip window title-bar text (e.g. "工作簿1 - Excel") while keeping menus/tabs
        if (unscaledTop < 24 && (name.contains(QLatin1String("Excel"), Qt::CaseInsensitive)
                                 || name.contains(QLatin1String("Word"), Qt::CaseInsensitive)
                                 || name.contains(QLatin1String("PowerPoint"), Qt::CaseInsensitive)
                                 || name.contains(QStringLiteral("工作簿"))
                                 || name.contains(QStringLiteral("文档")))) {
            continue;
        }
        // Skip spreadsheet column letters (A..Z) and row numbers (1..30) in the lower document body
        if (unscaledTop > 210 && isPureAsciiSingleOrDigits(name)) {
            continue;
        }

        ControlNode node;
        node.controlId = QStringLiteral("ocr_%1").arg(++idx);
        node.hwndHex = hwndHex;
        node.sourceLayer = QStringLiteral("ocr");
        node.className = QStringLiteral("OcrTextControl");
        node.name = name;
        node.rect = localRect.translated(windowOrigin);
        node.visible = true;
        node.enabled = true;
        node.depth = 1;

        if ((unscaledTop >= 24 && unscaledTop <= 84)
            || (unscaledTop >= 0 && unscaledTop < 24 && looksLikeExpandableUiLabel(name))) {
            node.role = QStringLiteral("tab_item");
            node.expandable = true;
            node.parentPath = QStringLiteral("顶部选项卡");
        } else if (unscaledTop <= 215 && looksLikeExpandableUiLabel(name)) {
            node.role = QStringLiteral("dropdown_button");
            node.expandable = true;
            node.parentPath = QStringLiteral("功能区");
        } else if (unscaledTop <= 215) {
            node.role = QStringLiteral("push_button");
            node.expandable = false;
            node.parentPath = QStringLiteral("功能区");
        } else {
            node.role = QStringLiteral("push_button");
            node.expandable = looksLikeExpandableUiLabel(name);
        }

        const QString trimmedLower = name.trimmed().toLower();
        const bool isPassiveTopBarLoginPill = (unscaledTop < 64)
            && (static_cast<int>(windowSize.width() * invScale) >= 700)
            && (localRect.left() > windowSize.width() / 2)
            && (trimmedLower == QStringLiteral("登录")
                || trimmedLower == QLatin1String("sign in")
                || trimmedLower == QLatin1String("log in")
                || trimmedLower == QLatin1String("login"));
        if (isPassiveTopBarLoginPill) {
            // Office/WPS main document window carries a passive top-right "登录"/"Sign in" account pill.
            // Mark it destructive (never click!) without falsely flagging the whole document workspace as a login screen.
            node.sensitive = false;
            node.destructive = true;
        } else {
            node.sensitive = classifySensitiveCpp(node);
            node.destructive = classifyDestructiveCpp(node);
        }
        if (node.sensitive) {
            node.name = QStringLiteral("[REDACTED]");
            node.parentPath = QStringLiteral("[REDACTED]");
        }
        out.append(node);
    }

    // Classic Win32 / Qt5 / GTK top menu bar promotion: when the client-area menu bar sits at
    // unscaledTop < 24 (e.g. VLC, LazPaint, Notepad++, Photoshop) and >= 2 sibling items on that
    // horizontal row are already recognized as tab_item, promote ALL sibling non-sensitive items
    // on that exact same horizontal menu-bar row so menus like 播放/音频/视频/字幕/Colors/Encoding
    // are expanded into full sub-menus during DeepUiCrawler!
    int topMenuRowY = -1;
    int topMenuTabCount = 0;
    for (const ControlNode &n : out) {
        const int uTop = static_cast<int>((n.rect.top() - windowOrigin.y()) * invScale) + regionTopUnscaled;
        if (uTop >= 0 && uTop < 24 && n.role == QLatin1String("tab_item") && !n.sensitive && !n.destructive) {
            const int cy = n.rect.center().y();
            int rowCount = 0;
            for (const ControlNode &m : out) {
                const int mTop = static_cast<int>((m.rect.top() - windowOrigin.y()) * invScale) + regionTopUnscaled;
                if (mTop >= 0 && mTop < 24 && m.role == QLatin1String("tab_item")
                    && std::abs(m.rect.center().y() - cy) <= static_cast<int>(10.0 * std::max(1.0, scaleFactor))) {
                    ++rowCount;
                }
            }
            if (rowCount > topMenuTabCount) {
                topMenuTabCount = rowCount;
                topMenuRowY = cy;
            }
        }
    }
    if (topMenuTabCount >= 2 && topMenuRowY >= 0) {
        const int tolY = static_cast<int>(10.0 * std::max(1.0, scaleFactor));
        for (ControlNode &n : out) {
            const int uTop = static_cast<int>((n.rect.top() - windowOrigin.y()) * invScale) + regionTopUnscaled;
            if (uTop >= 0 && uTop < 24
                && std::abs(n.rect.center().y() - topMenuRowY) <= tolY
                && n.role == QLatin1String("push_button")
                && !n.sensitive && !n.destructive) {
                n.role = QStringLiteral("tab_item");
                n.expandable = true;
                n.parentPath = QStringLiteral("顶部选项卡");
            }
        }
    }

    return out;
}

Win32ControlProbe::Win32ControlProbe(QString probeExePath)
    : m_explicitProbeOverride(!probeExePath.isEmpty()) {
    if (m_explicitProbeOverride) {
        m_probeExePath = std::move(probeExePath);
    } else {
        m_probeExePath = resolveProbeExeForArch(false);
        m_probeExePathX64 = resolveProbeExeForArch(true);
        if (m_probeExePath.isEmpty()) {
            m_probeExePath = m_probeExePathX64;
        }
    }
}

QString Win32ControlProbe::resolveProbeExeForArch(bool prefer64Bit) {
    const QString primaryName = prefer64Bit
        ? QStringLiteral("wv-win32-probe-x64.exe")
        : QStringLiteral("wv-win32-probe-x86.exe");
    const QString fallbackName = prefer64Bit
        ? QStringLiteral("wv-win32-probe-x86.exe")
        : QStringLiteral("wv-win32-probe-x64.exe");
    auto searchByName = [](const QString &fname) -> QString {
        QStringList candidates;
        if (QCoreApplication::instance()) {
            const QString exeDir = QCoreApplication::applicationDirPath();
            candidates << (exeDir + QStringLiteral("/../share/wineverity/probes/") + fname)
                       << (exeDir + QStringLiteral("/../../fixtures/") + fname)
                       << (exeDir + QStringLiteral("/../../../fixtures/") + fname);
        }
        candidates << (QDir::currentPath() + QStringLiteral("/build/fixtures/") + fname);
#ifdef WV_DEFAULT_PROFILES_DIR
        candidates << (QDir(QStringLiteral(WV_DEFAULT_PROFILES_DIR)).filePath(QStringLiteral("../build/fixtures/") + fname));
#endif
        for (const QString &p : candidates) {
            const QFileInfo fi(p);
            if (fi.isFile()) return fi.canonicalFilePath();
        }
        return {};
    };
    const QString hit = searchByName(primaryName);
    return !hit.isEmpty() ? hit : searchByName(fallbackName);
}

QString Win32ControlProbe::resolveDefaultProbeExe() {
    return resolveProbeExeForArch(false);
}

bool Win32ControlProbe::isAvailable() const {
    return (!m_probeExePath.isEmpty() && QFileInfo(m_probeExePath).isFile())
        || (!m_probeExePathX64.isEmpty() && QFileInfo(m_probeExePathX64).isFile());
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

    // Fast-path for owner-drawn Ribbon windows (e.g. Office NetUIHWND) that repeatedly yielded
    // <4 named Win32 controls or timed out on WM_GETOBJECT: jump straight to hybrid OCR while
    // keeping native Win32/HMENU/MSAA active whenever the active window changes.
    if (session.mainWindow.windowId != 0 && m_ocrFastPathWindowId != 0
        && session.mainWindow.windowId != m_ocrFastPathWindowId) {
        m_ocrFastPathWindowId = 0;
        m_lowYieldWin32Count = 0;
    }

    QList<PopupWindowInfo> openPopups;
    if (session.display()->supportsPopupObservation()) {
        for (const PopupWindowInfo &pw : session.display()->listOverrideRedirectPopups()) {
            if (ControlTreeSnapshot::isLikelyPopupMenuWindow(pw, session.mainWindow.geometry)) {
                openPopups.append(pw);
            }
        }
    }
    const bool hasOpenPopups = !openPopups.isEmpty();

    // NEVER skip the Win32 probe helper when an override-redirect popup menu (#32768) is currently open!
    const bool skipWin32Helper = (!hasOpenPopups
                                  && session.mainWindow.windowId != 0
                                  && m_ocrFastPathWindowId == session.mainWindow.windowId);
    if (!skipWin32Helper) {
        // Select bitness-matched probe (x64 for win64 prefixes so 64-bit apps expose full HMENU/HWND
        // without WoW64 cross-bitness loss; x86 for explicit win32 prefixes).
        const QString wineArchEnv = session.launchCmd.environment.value(QStringLiteral("WINEARCH")).trimmed().toLower();
        const bool isWin32Prefix = (wineArchEnv == QLatin1String("win32"));
        QString selectedProbeExe = m_probeExePath;
        bool usingX64 = false;
        if (!m_explicitProbeOverride && !isWin32Prefix
            && !m_probeExePathX64.isEmpty() && QFileInfo(m_probeExePathX64).isFile()) {
            selectedProbeExe = m_probeExePathX64;
            usingX64 = true;
        }
        // Stage the read-only probe executable inside the task's bind-mounted sandbox dir
        // because L1Sandbox intentionally hides host /home inside bwrap.
        const QString stagedProbe = session.sandbox().paths().taskFilesDir
            + (usingX64 ? QStringLiteral("/.wv-win32-probe-x64.exe") : QStringLiteral("/.wv-win32-probe-x86.exe"));
        if (!QFileInfo(stagedProbe).isFile()) {
            if (!QFile::copy(selectedProbeExe, stagedProbe)) {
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
        bool win32ProbeOk = true;
        if (!p.waitForStarted(3000) || !p.waitForFinished(std::min(timeoutMs, 4000))) {
            p.kill();
            p.waitForFinished(1000);
            snap.error = QStringLiteral("Win32 control probe timed out after %1 ms").arg(std::min(timeoutMs, 4000));
            win32ProbeOk = false;
            if (session.mainWindow.windowId != 0) {
                m_ocrFastPathWindowId = session.mainWindow.windowId;
            }
        }

        if (win32ProbeOk) {
            const QByteArray stdoutBytes = p.readAllStandardOutput();
            QString parseErr;
            snap = ControlTreeSnapshot::parseJson(stdoutBytes, &parseErr);
            if (!snap.valid && !parseErr.isEmpty()) {
                snap.error = parseErr;
            }
        }
    }

    // Hybrid OCR augmentation for owner-drawn UIs (e.g., Office 2024 NetUIHWND Ribbon, WPS Qt, Electron)
    // where Win32 HWND/MSAA yields very few top Ribbon/menu controls (even if the bottom status bar
    // exposes MSAA buttons!) or times out on WM_GETOBJECT.
    const QPoint winOrigin = session.mainWindow.geometry.isValid()
        ? session.mainWindow.geometry.topLeft()
        : QPoint(0, 0);
    int namedInteractiveCount = 0;
    int ribbonInteractiveCount = 0;
    for (const auto &w : snap.windows) {
        for (const auto &c : w.controls) {
            if (!c.isSafeInteractive() || c.name.trimmed().isEmpty()) continue;
            if (c.role == QLatin1String("control")) continue; // Generic HWND container (e.g. "Ribbon", "状态栏")
            ++namedInteractiveCount;
            if ((c.rect.top() - winOrigin.y()) <= 220) {
                ++ribbonInteractiveCount;
            }
        }
    }
    // Only augment with offline OCR when Win32/MSAA failed or yielded < 3 top-bar interactive controls
    // (e.g. owner-drawn Office NetUIHWND Ribbon, WPS Qt, Electron, or 64-bit Win32 apps like Notepad++ where
    // the 32-bit HWND helper only reports 1 SysTabControl32 and misses the top menu bar!).
    const bool needsOcrAugment = (!snap.valid || namedInteractiveCount == 0 || ribbonInteractiveCount < 3);
    if (!skipWin32Helper && !hasOpenPopups && session.mainWindow.windowId != 0) {
        if (!snap.valid || namedInteractiveCount == 0) {
            ++m_lowYieldWin32Count;
            if (m_lowYieldWin32Count >= 2) {
                m_ocrFastPathWindowId = session.mainWindow.windowId;
            }
        } else {
            m_lowYieldWin32Count = 0;
        }
    }

    // Check if Win32 #32768 MN_GETHMENU already populated named menu items for open popup menus
    int win32PopupMenuItems = 0;
    for (const auto &w : snap.windows) {
        if (w.className.compare(QLatin1String("#32768"), Qt::CaseInsensitive) == 0) {
            for (const auto &c : w.controls) {
                if (c.sourceLayer == QLatin1String("menu") && !c.name.trimmed().isEmpty()) {
                    ++win32PopupMenuItems;
                }
            }
        }
    }
    const bool needsPopupOcr = hasOpenPopups && (win32PopupMenuItems == 0);

    if ((needsOcrAugment || needsPopupOcr) && session.mainWindow.windowId != 0 && session.display()) {
        // Offline tesseract runs 100% locally (zero network upload); always run it so WorkspaceBootstrap
        // and local OCR can inspect titleless login/welcome overlays as well as owner-drawn Ribbons/Qt UIs!
        const QString tessBin = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
        if (!tessBin.isEmpty()) {
            // If an active foreground modal/popup window from the same app is currently occluding mainWindow
            // (e.g. WPS "+ 新建" picker or optional login modal), OCR that foreground window using its real origin!
            quint64 ocrWinId = session.mainWindow.windowId;
            QPoint ocrOrigin = winOrigin;
            QRect ocrRect = session.mainWindow.geometry;
            const quint64 actId = session.display()->activeWindow();
            if (actId != 0 && actId != session.mainWindow.windowId) {
                for (const WindowInfo &w : session.display()->listWindows()) {
                    if (w.windowId != actId) continue;
                    if (w.geometry.isValid() && w.geometry.width() >= 180 && w.geometry.height() >= 120) {
                        ocrWinId = actId;
                        ocrOrigin = w.geometry.topLeft();
                        ocrRect = w.geometry;
                    }
                    break;
                }
            }
            QImage rootFrame = hasOpenPopups ? session.display()->captureScreen() : QImage();
            QImage frame;
            if (!rootFrame.isNull() && ocrRect.isValid()) {
                const QRect clipped = ocrRect.intersected(rootFrame.rect());
                if (clipped.width() >= 100 && clipped.height() >= 80) {
                    frame = rootFrame.copy(clipped);
                    ocrOrigin = clipped.topLeft();
                }
            }
            if (frame.isNull()) {
                frame = session.display()->captureWindow(ocrWinId);
            }
            FrameBlankAnalysis blank = IDisplayDriver::analyzeBlankness(frame);
            // If an active floating/helper child window (e.g. Photoshop detached tool/dock helper)
            // captured blank or invalid, fall back to mainWindow and then composited captureScreen()
            // so DeepUiCrawler / Locator never falsely aborts with CONTROL_PROBE_FAILED!
            if ((frame.isNull() || frame.width() < 100 || frame.height() < 80 || !blank.valid || blank.isBlank)
                && ocrWinId != session.mainWindow.windowId) {
                ocrWinId = session.mainWindow.windowId;
                ocrOrigin = winOrigin;
                ocrRect = session.mainWindow.geometry;
                frame = session.display()->captureWindow(ocrWinId);
                blank = IDisplayDriver::analyzeBlankness(frame);
            }
            if (frame.isNull() || frame.width() < 100 || frame.height() < 80 || !blank.valid || blank.isBlank) {
                if (rootFrame.isNull()) {
                    rootFrame = session.display()->captureScreen();
                }
                if (!rootFrame.isNull()) {
                    const QRect mainClip = session.mainWindow.geometry.isValid()
                        ? session.mainWindow.geometry.intersected(rootFrame.rect())
                        : rootFrame.rect();
                    if (mainClip.width() >= 100 && mainClip.height() >= 80) {
                        frame = rootFrame.copy(mainClip);
                        ocrOrigin = mainClip.topLeft();
                    } else {
                        frame = rootFrame;
                        ocrOrigin = QPoint(0, 0);
                    }
                    blank = IDisplayDriver::analyzeBlankness(frame);
                }
            }
            if (!frame.isNull() && frame.width() >= 100 && frame.height() >= 80 && blank.valid && !blank.isBlank) {
                const QString langs = resolveTesseractLanguages(tessBin);
                const QString winHex = QStringLiteral("0x%1").arg(ocrWinId, 0, 16);

                auto runOcrOnImage = [&](const QImage &img, double scaleFactor, const QPoint &subOrigin,
                                         const QString &psmMode = QStringLiteral("11"),
                                         const QPoint &baseOrigin = QPoint(-99999, -99999)) -> QList<ControlNode> {
                    const QPoint effBase = (baseOrigin.x() == -99999) ? ocrOrigin : baseOrigin;
                    const QImage ocrInput = ControlTreeSnapshot::preprocessImageForOcr(img);
                    QByteArray pngBytes;
                    QBuffer buf(&pngBytes);
                    buf.open(QIODevice::WriteOnly);
                    if (!ocrInput.save(&buf, "PNG") || pngBytes.isEmpty()) return {};
                    QProcess tp;
                    tp.start(tessBin, {QStringLiteral("stdin"), QStringLiteral("stdout"),
                                       QStringLiteral("-l"), langs,
                                       QStringLiteral("--psm"), psmMode,
                                       QStringLiteral("tsv")});
                    if (!tp.waitForStarted(2000)) return {};
                    tp.write(pngBytes);
                    tp.closeWriteChannel();
                    if (!tp.waitForFinished(std::min(timeoutMs, 6000)) || tp.exitCode() != 0) {
                        tp.kill();
                        tp.waitForFinished(500);
                        return {};
                    }
                    const QByteArray tsv = tp.readAllStandardOutput();
                    QList<ControlNode> parsed = ControlTreeSnapshot::parseTesseractTsv(
                        tsv, QPoint(0, 0), img.size(), winHex, scaleFactor, subOrigin.y());
                    for (ControlNode &n : parsed) {
                        if (scaleFactor > 1.01) {
                            const int sx = static_cast<int>(n.rect.x() / scaleFactor);
                            const int sy = static_cast<int>(n.rect.y() / scaleFactor);
                            const int sw = std::max(8, static_cast<int>(n.rect.width() / scaleFactor));
                            const int sh = std::max(8, static_cast<int>(n.rect.height() / scaleFactor));
                            n.rect = QRect(sx, sy, sw, sh);
                        }
                        n.rect.translate(effBase + subOrigin);
                    }
                    return parsed;
                };

                QList<ControlNode> ocrNodes;
                if (needsPopupOcr && !rootFrame.isNull()) {
                    // Independently OCR each visible owner-drawn override-redirect popup menu
                    // (preserves light/dark polarity separately from mainWindow!).
                    for (const PopupWindowInfo &pw : openPopups) {
                        const QRect pr = pw.geometry.intersected(rootFrame.rect());
                        if (pr.width() < 40 || pr.height() < 24) continue;
                        const QImage popCrop = rootFrame.copy(pr)
                                                   .scaled(pr.width() * 2, pr.height() * 2,
                                                           Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                        QList<ControlNode> popNodes = runOcrOnImage(popCrop, 2.0, QPoint(0, 0),
                                                                    QStringLiteral("6"), pr.topLeft());
                        // Universal relative-contrast disabled/grayed item detector for non-native popups
                        // (e.g. Qt5/Lazarus menus when no document/media is loaded): items whose local glyph
                        // contrast is < 42% of the popup's median enabled contrast are marked enabled=false!
                        QVector<double> itemStds;
                        itemStds.reserve(popNodes.size());
                        for (const ControlNode &pn : popNodes) {
                            const QRect nr = pn.rect.intersected(rootFrame.rect());
                            const double sd = (nr.width() >= 6 && nr.height() >= 6)
                                ? IDisplayDriver::analyzeBlankness(rootFrame.copy(nr)).lumaStdDev
                                : 0.0;
                            itemStds.append(sd);
                        }
                        double medianStd = 0.0;
                        if (itemStds.size() >= 4) {
                            QVector<double> sorted = itemStds;
                            std::sort(sorted.begin(), sorted.end());
                            medianStd = sorted[sorted.size() / 2];
                        }
                        for (int pi = 0; pi < popNodes.size(); ++pi) {
                            ControlNode &pn = popNodes[pi];
                            pn.controlId = QStringLiteral("ocr_pop_%1").arg(ocrNodes.size() + 1);
                            pn.role = QStringLiteral("menu_item");
                            pn.parentPath = QStringLiteral("弹出菜单");
                            pn.depth = 2;
                            if (medianStd >= 24.0 && itemStds[pi] > 0.0
                                && itemStds[pi] < medianStd * 0.42 && itemStds[pi] < 16.0) {
                                pn.enabled = false;
                            }
                            ocrNodes.append(pn);
                        }
                    }
                }
                if (needsOcrAugment) {
                    // Adaptive polarity split: ONLY split y=0..30 from y=28..152 when the top menu bar
                    // and the canvas immediately below it have OPPOSITE light/dark polarity (e.g. VLC's
                    // white menu bar over pure-black video canvas)! When both bands share polarity (e.g.
                    // 7-Zip / Notepad++ / WPS / Office / Photoshop), keep a single unbroken 0..152 crop
                    // so menu bars sitting around y=33..47 are NEVER sliced horizontally in half!
                    auto bandMeanLuma = [](const QImage &src, int y0, int y1) -> double {
                        const int cY0 = std::clamp(y0, 0, src.height());
                        const int cY1 = std::clamp(y1, cY0, src.height());
                        if (cY1 - cY0 < 4 || src.width() < 4) return 200.0;
                        const QImage g = src.copy(0, cY0, src.width(), cY1 - cY0).convertToFormat(QImage::Format_Grayscale8);
                        qint64 sum = 0;
                        qint64 cnt = 0;
                        for (int y = 0; y < g.height(); y += 2) {
                            const uchar *row = g.constScanLine(y);
                            for (int x = 0; x < g.width(); x += 4) {
                                sum += row[x];
                                ++cnt;
                            }
                        }
                        return cnt > 0 ? static_cast<double>(sum) / static_cast<double>(cnt) : 200.0;
                    };
                    const int ribbonH = std::min(frame.height(), 152);
                    const double topLuma = bandMeanLuma(frame, 0, std::min(frame.height(), 30));
                    const double belowLuma = bandMeanLuma(frame, std::min(frame.height(), 32), std::min(frame.height(), 120));
                    const bool mixedPolarityTopMenu = (frame.height() >= 80)
                        && ((topLuma >= 125.0) != (belowLuma >= 125.0));

                    QList<ControlNode> ribbonNodes;
                    if (mixedPolarityTopMenu) {
                        const int menuStripH = std::min(frame.height(), 32);
                        const QImage menuCrop = frame.copy(0, 0, frame.width(), menuStripH)
                                                    .scaled(frame.width() * 2, menuStripH * 2,
                                                            Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                        const QList<ControlNode> menuNodes = runOcrOnImage(menuCrop, 2.0, QPoint(0, 0), QStringLiteral("6"));
                        for (ControlNode mn : menuNodes) {
                            mn.controlId = QStringLiteral("ocr_m_%1").arg(ribbonNodes.size() + 1);
                            ribbonNodes.append(mn);
                        }
                        const int ribY = 28;
                        const int ribSubH = ribbonH - ribY;
                        if (ribSubH >= 24) {
                            const QImage ribbonCrop = frame.copy(0, ribY, frame.width(), ribSubH)
                                                          .scaled(frame.width() * 2, ribSubH * 2,
                                                                  Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                            const QList<ControlNode> subRibbonNodes = runOcrOnImage(ribbonCrop, 2.0, QPoint(0, ribY));
                            for (const ControlNode &rn : subRibbonNodes) {
                                bool dup = false;
                                for (const ControlNode &ex : ribbonNodes) {
                                    if (ex.name.compare(rn.name, Qt::CaseInsensitive) == 0
                                        && ex.rect.adjusted(-8, -6, 8, 6).intersects(rn.rect)) {
                                        dup = true;
                                        break;
                                    }
                                }
                                if (!dup) ribbonNodes.append(rn);
                            }
                        }
                    } else if (ribbonH >= 48) {
                        const QImage ribbonCrop = frame.copy(0, 0, frame.width(), ribbonH)
                                                      .scaled(frame.width() * 2, ribbonH * 2,
                                                              Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                        ribbonNodes = runOcrOnImage(ribbonCrop, 2.0, QPoint(0, 0));
                        // Supplemental --psm 6 pass on the adaptively detected top menu bar strip:
                        // --psm 11 sparse OCR frequently misses later horizontal CJK/mnemonic menu items
                        // (e.g. 7-Zip "查看(V) 书签(A) 工具(T) 帮助(H)" or DB Browser "文件 编辑 查看 工具 帮助").
                        const int topStripH = ControlTreeSnapshot::detectTopMenuBandBottom(frame);
                        if (frame.height() >= 80 && topStripH >= 28) {
                            const QImage topStrip = frame.copy(0, 0, frame.width(), topStripH)
                                                        .scaled(frame.width() * 2, topStripH * 2,
                                                                Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                            const QList<ControlNode> topStripNodes = runOcrOnImage(
                                topStrip, 2.0, QPoint(0, 0), QStringLiteral("6"));
                            for (ControlNode tn : topStripNodes) {
                                bool dup = false;
                                for (const ControlNode &ex : ribbonNodes) {
                                    if (ex.rect.adjusted(-6, -5, 6, 5).intersects(tn.rect)
                                        || (ex.name.compare(tn.name, Qt::CaseInsensitive) == 0
                                            && std::abs(ex.rect.center().y() - tn.rect.center().y()) <= 12)) {
                                        dup = true;
                                        break;
                                    }
                                }
                                if (!dup) {
                                    tn.controlId = QStringLiteral("ocr_mb_%1").arg(ribbonNodes.size() + 1);
                                    ribbonNodes.append(tn);
                                }
                            }
                        }
                    }
                    ocrNodes.append(ribbonNodes);
                    // 2) 1.5x upscaled Start-Screen / modal-dialog body region (captures "空白工作簿" & dialog buttons).
                    //    Skip scanning the live document canvas below the Ribbon when ocrWinId is mainWindow AND
                    //    the top menu/Ribbon already yielded >= 6 interactive labels — otherwise typed document text
                    //    and guest info banners pollute the discovered control catalog!
                    const bool isActiveSecondaryWindow = (ocrWinId != session.mainWindow.windowId);
                    if ((isActiveSecondaryWindow || ribbonNodes.size() < 6) && frame.height() > ribbonH + 30) {
                        const int bodyY = std::max(0, ribbonH - 16);
                        const int bodyH = std::min(frame.height() - bodyY, 440);
                        if (bodyH >= 40) {
                            const QImage bodyCrop = frame.copy(0, bodyY, frame.width(), bodyH)
                                                        .scaled((frame.width() * 3) / 2, (bodyH * 3) / 2,
                                                                Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                            const QList<ControlNode> bodyNodes = runOcrOnImage(bodyCrop, 1.5, QPoint(0, bodyY));
                            for (ControlNode bn : bodyNodes) {
                                bn.controlId = QStringLiteral("ocr_b_%1").arg(ocrNodes.size() + 1);
                                ocrNodes.append(bn);
                            }
                        }
                    }
                }

                if (!ocrNodes.isEmpty()) {
                    if (snap.windows.isEmpty()) {
                        WindowControlTree wt;
                        wt.hwndHex = winHex;
                        wt.title = session.mainWindow.title;
                        wt.className = QStringLiteral("OcrWindow");
                        wt.rect = session.mainWindow.geometry.isValid()
                            ? session.mainWindow.geometry
                            : QRect(QPoint(0, 0), frame.size());
                        wt.controls = ocrNodes;
                        snap.windows.append(wt);
                        snap.valid = true;
                        snap.error.clear();
                        snap.probeName = QStringLiteral("win32_ocr_hybrid");
                    } else {
                        int targetWinIdx = 0;
                        int bestArea = -1;
                        for (int wi = 0; wi < snap.windows.size(); ++wi) {
                            const int area = snap.windows[wi].rect.width() * snap.windows[wi].rect.height();
                            if (area > bestArea) {
                                bestArea = area;
                                targetWinIdx = wi;
                            }
                        }
                        snap.windows[targetWinIdx].controls.append(ocrNodes);
                        snap.valid = true;
                        snap.error.clear();
                        snap.probeName = QStringLiteral("win32_hwnd_menu_msaa_ocr");
                    }
                }
            }
        }
    }
    if (!snap.valid && snap.error.isEmpty()) {
        snap.error = QStringLiteral("Hybrid OCR/Win32 control probe found no visible controls (window may be blank or occluded)");
    }
    return snap;
}

} // namespace wv
