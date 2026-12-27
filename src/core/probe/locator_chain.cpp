#include "probe/locator_chain.h"

#include "ai/ai_gateway.h"
#include "ai/privacy_guard.h"
#include "display/display_driver.h"
#include "parity/image_diff.h"
#include "probe/som_annotator.h"

#include <QBuffer>
#include <QJsonArray>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QThread>
#include <QVector>

#include <algorithm>
#include <memory>

namespace wv {

namespace {

QString currentWindowTitle(IDisplayDriver *display, quint64 windowId, const QString &fallback) {
    if (!display || windowId == 0) return fallback;
    for (const WindowInfo &w : display->listWindows()) {
        if (w.windowId == windowId && !w.title.isEmpty()) {
            return w.title;
        }
    }
    return fallback;
}

QSet<quint64> currentWindowIds(IDisplayDriver *display) {
    QSet<quint64> ids;
    if (!display) return ids;
    for (const WindowInfo &w : display->listWindows()) {
        ids.insert(w.windowId);
    }
    return ids;
}

QList<ControlNode> runTesseractOnWindowFrame(const QImage &frame, const QPoint &winOrigin, quint64 winId) {
    if (frame.isNull() || frame.width() < 64 || frame.height() < 48) return {};
    const QString tessBin = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
    if (tessBin.isEmpty()) return {};

    bool hasChiSim = false;
    {
        QProcess lp;
        lp.start(tessBin, {QStringLiteral("--list-langs")});
        if (lp.waitForStarted(2000) && lp.waitForFinished(3000) && lp.exitCode() == 0) {
            const QString out = QString::fromUtf8(lp.readAllStandardOutput())
                                + QString::fromUtf8(lp.readAllStandardError());
            hasChiSim = out.contains(QLatin1String("chi_sim"), Qt::CaseInsensitive);
        }
    }
    const QString langs = hasChiSim ? QStringLiteral("chi_sim+eng") : QStringLiteral("eng");
    const QString winHex = QStringLiteral("0x%1").arg(winId, 0, 16);

    auto ocrCrop = [&](const QImage &crop, double scale, const QPoint &subOrigin) -> QList<ControlNode> {
        const QImage ocrInput = ControlTreeSnapshot::preprocessImageForOcr(crop);
        QByteArray png;
        QBuffer buf(&png);
        buf.open(QIODevice::WriteOnly);
        if (!ocrInput.save(&buf, "PNG") || png.isEmpty()) return {};
        QProcess tp;
        tp.start(tessBin, {QStringLiteral("stdin"), QStringLiteral("stdout"),
                           QStringLiteral("-l"), langs,
                           QStringLiteral("--psm"), QStringLiteral("11"),
                           QStringLiteral("tsv")});
        if (!tp.waitForStarted(2000)) return {};
        tp.write(png);
        tp.closeWriteChannel();
        if (!tp.waitForFinished(5000) || tp.exitCode() != 0) {
            tp.kill();
            tp.waitForFinished(500);
            return {};
        }
        QList<ControlNode> nodes = ControlTreeSnapshot::parseTesseractTsv(
            tp.readAllStandardOutput(), QPoint(0, 0), crop.size(), winHex, scale, subOrigin.y());
        for (ControlNode &n : nodes) {
            if (scale > 1.01) {
                n.rect = QRect(static_cast<int>(n.rect.x() / scale),
                               static_cast<int>(n.rect.y() / scale),
                               std::max(8, static_cast<int>(n.rect.width() / scale)),
                               std::max(8, static_cast<int>(n.rect.height() / scale)));
            }
            n.rect.translate(winOrigin + subOrigin);
        }
        return nodes;
    };

    QList<ControlNode> all;
    const int ribbonH = std::min(frame.height(), 235);
    if (ribbonH >= 48) {
        const QImage ribbon = frame.copy(0, 0, frame.width(), ribbonH)
                                  .scaled(frame.width() * 2, ribbonH * 2,
                                          Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
        all.append(ocrCrop(ribbon, 2.0, QPoint(0, 0)));
    }
    if (frame.height() > ribbonH + 30) {
        const int bodyY = std::max(0, ribbonH - 16);
        const int bodyH = std::min(frame.height() - bodyY, 440);
        if (bodyH >= 40) {
            const QImage body = frame.copy(0, bodyY, frame.width(), bodyH)
                                    .scaled((frame.width() * 3) / 2, (bodyH * 3) / 2,
                                            Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
            all.append(ocrCrop(body, 1.5, QPoint(0, bodyY)));
        }
    }
    return all;
}

QString normalizeUiLabelForMatch(const QString &raw) {
    QString s = raw.trimmed();
    // Strip trailing shortcut parentheticals appended by clean_menu_label, e.g. "打开(O)... (Ctrl+O)" -> "打开(O)..."
    static const QRegularExpression kTrailingShortcutRx(
        QStringLiteral(R"(\s*\(((?:Ctrl|Alt|Shift|Win|Cmd|F\d{1,2}|Del|Delete|Ins|Esc|Enter|Tab|Space|Home|End|PgUp|PgDn)[+\w\s\-/]*)\)\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    s.remove(kTrailingShortcutRx);
    s = ControlTreeSnapshot::stripMenuMnemonic(s);
    while (s.endsWith(QLatin1Char('.')) || s.endsWith(QChar(0x2026))) {
        s.chop(1);
    }
    s = ControlTreeSnapshot::stripMenuMnemonic(s);
    return s.trimmed();
}

QStringList bilingualMenuAliases(const QString &label) {
    const QString norm = normalizeUiLabelForMatch(label);
    const QString low = norm.toLower();
    QStringList out;
    if (!norm.isEmpty()) out.append(norm);

    static const QList<QStringList> kAliasGroups = {
        {QStringLiteral("文件"), QStringLiteral("File")},
        {QStringLiteral("编辑"), QStringLiteral("Edit")},
        {QStringLiteral("图像"), QStringLiteral("Image")},
        {QStringLiteral("图层"), QStringLiteral("Layer"), QStringLiteral("Layers")},
        {QStringLiteral("文字"), QStringLiteral("文本"), QStringLiteral("Type")},
        {QStringLiteral("选择"), QStringLiteral("Select")},
        {QStringLiteral("滤镜"), QStringLiteral("Filter")},
        {QStringLiteral("视图"), QStringLiteral("查看"), QStringLiteral("View")},
        {QStringLiteral("窗口"), QStringLiteral("Window")},
        {QStringLiteral("帮助"), QStringLiteral("Help")},
        {QStringLiteral("开始"), QStringLiteral("Home")},
        {QStringLiteral("插入"), QStringLiteral("Insert")},
        {QStringLiteral("页面布局"), QStringLiteral("布局"), QStringLiteral("页面"), QStringLiteral("Layout"), QStringLiteral("Page Layout")},
        {QStringLiteral("公式"), QStringLiteral("Formulas")},
        {QStringLiteral("数据"), QStringLiteral("Data")},
        {QStringLiteral("审阅"), QStringLiteral("Review")},
        {QStringLiteral("设计"), QStringLiteral("Design")},
        {QStringLiteral("工具"), QStringLiteral("Tools")},
        {QStringLiteral("格式"), QStringLiteral("Format")},
        {QStringLiteral("新建"), QStringLiteral("New")},
        {QStringLiteral("打开"), QStringLiteral("Open")},
        {QStringLiteral("打开为"), QStringLiteral("Open As")},
        {QStringLiteral("打开为智能对象"), QStringLiteral("Open as Smart Object")},
        {QStringLiteral("最近打开文件"), QStringLiteral("Open Recent")},
        {QStringLiteral("关闭"), QStringLiteral("Close")},
        {QStringLiteral("关闭全部"), QStringLiteral("Close All")},
        {QStringLiteral("存储"), QStringLiteral("保存"), QStringLiteral("Save")},
        {QStringLiteral("存储为"), QStringLiteral("另存为"), QStringLiteral("Save As")},
        {QStringLiteral("存储为 Web 所用格式"), QStringLiteral("Save for Web"), QStringLiteral("Save for Web & Devices")},
        {QStringLiteral("恢复"), QStringLiteral("Revert")},
        {QStringLiteral("置入"), QStringLiteral("Place"), QStringLiteral("Place Embedded")},
        {QStringLiteral("导入"), QStringLiteral("Import")},
        {QStringLiteral("导出"), QStringLiteral("Export")},
        {QStringLiteral("自动"), QStringLiteral("Automate")},
        {QStringLiteral("脚本"), QStringLiteral("Scripts")},
        {QStringLiteral("文件简介"), QStringLiteral("File Info")},
        {QStringLiteral("打印"), QStringLiteral("Print")},
        {QStringLiteral("还原"), QStringLiteral("撤销"), QStringLiteral("Undo")},
        {QStringLiteral("剪切"), QStringLiteral("Cut")},
        {QStringLiteral("拷贝"), QStringLiteral("复制"), QStringLiteral("Copy")},
        {QStringLiteral("粘贴"), QStringLiteral("Paste")},
        {QStringLiteral("填充"), QStringLiteral("Fill")},
        {QStringLiteral("描边"), QStringLiteral("Stroke")},
        {QStringLiteral("自由变换"), QStringLiteral("Free Transform")},
        {QStringLiteral("变换"), QStringLiteral("Transform")},
        {QStringLiteral("选项"), QStringLiteral("首选项"), QStringLiteral("Options"), QStringLiteral("Preferences")},
        {QStringLiteral("模式"), QStringLiteral("Mode")},
        {QStringLiteral("调整"), QStringLiteral("Adjustments")},
        {QStringLiteral("图像大小"), QStringLiteral("Image Size")},
        {QStringLiteral("画布大小"), QStringLiteral("Canvas Size")},
        {QStringLiteral("裁剪"), QStringLiteral("Crop")},
        {QStringLiteral("全部"), QStringLiteral("全选"), QStringLiteral("All"), QStringLiteral("Select All")},
        {QStringLiteral("取消选择"), QStringLiteral("Deselect")},
        {QStringLiteral("重新选择"), QStringLiteral("Reselect")},
        {QStringLiteral("反向"), QStringLiteral("Inverse")},
        {QStringLiteral("色彩范围"), QStringLiteral("Color Range")},
        {QStringLiteral("调整边缘"), QStringLiteral("Refine Edge")},
        {QStringLiteral("修改"), QStringLiteral("Modify")},
        {QStringLiteral("羽化"), QStringLiteral("Feather")},
        {QStringLiteral("变换选区"), QStringLiteral("Transform Selection")},
        {QStringLiteral("载入选区"), QStringLiteral("Load Selection")},
        {QStringLiteral("存储选区"), QStringLiteral("Save Selection")},
        {QStringLiteral("模糊"), QStringLiteral("Blur")},
        {QStringLiteral("锐化"), QStringLiteral("Sharpen")},
        {QStringLiteral("历史记录"), QStringLiteral("History")},
        {QStringLiteral("通道"), QStringLiteral("Channels")},
        {QStringLiteral("路径"), QStringLiteral("Paths")},
        {QStringLiteral("颜色"), QStringLiteral("Color")},
        {QStringLiteral("样式"), QStringLiteral("Styles")},
        {QStringLiteral("动作"), QStringLiteral("Actions")},
        {QStringLiteral("关于"), QStringLiteral("About")},
    };
    for (const QStringList &grp : kAliasGroups) {
        bool hit = false;
        for (const QString &g : grp) {
            if (g.compare(low, Qt::CaseInsensitive) == 0) {
                hit = true;
                break;
            }
        }
        if (hit) {
            for (const QString &g : grp) {
                if (!out.contains(g, Qt::CaseInsensitive)) out.append(g);
            }
        }
    }
    return out;
}

bool detectKeyTipOcrBadge(const QList<ControlNode> &nodes, const QString &expectedKey) {
    const QString wanted = expectedKey.trimmed().toUpper();
    for (const ControlNode &n : nodes) {
        const QString t = n.name.trimmed().toUpper();
        if (t.isEmpty()) continue;
        if (!wanted.isEmpty() && (t == wanted || (t.contains(QStringLiteral("KEYTIP")) && t.contains(wanted)))) {
            return true;
        }
        if (wanted.isEmpty() && ((t.size() == 1 && t[0].isLetter()) || t.contains(QStringLiteral("KEYTIP")))) {
            return true;
        }
    }
    return false;
}

QStringList lookupKeyTipSequence(const QJsonObject &keytipsMap, const LocatorTarget &target) {
    const QJsonObject bindings = keytipsMap.value(QLatin1String("bindings")).isObject()
        ? keytipsMap.value(QLatin1String("bindings")).toObject()
        : keytipsMap;
    if (bindings.isEmpty()) return {};

    auto extractSeq = [&](const QString &key) -> QStringList {
        if (key.isEmpty()) return {};
        auto it = bindings.constFind(key);
        if (it == bindings.constEnd()) {
            for (auto ci = bindings.constBegin(); ci != bindings.constEnd(); ++ci) {
                if (ci.key().compare(key, Qt::CaseInsensitive) == 0) {
                    it = ci;
                    break;
                }
            }
        }
        if (it == bindings.constEnd() || !it.value().isArray()) return {};
        QStringList seq;
        for (const QJsonValue &v : it.value().toArray()) {
            const QString s = v.toString().trimmed();
            if (!s.isEmpty()) seq.append(s);
        }
        return seq;
    };

    QStringList seq = extractSeq(target.targetPath.trimmed());
    if (!seq.isEmpty()) return seq;
    // Try "Tab > Leaf" collapse for 3+ level doc paths like "开始 > 字体 > 加粗" -> "开始 > 加粗"
    if (target.targetPath.contains(QLatin1String(">"))) {
        const QString firstSeg = target.targetPath.section(QLatin1Char('>'), 0, 0).trimmed();
        const QString lastSeg = target.targetPath.section(QLatin1Char('>'), -1).trimmed();
        if (!firstSeg.isEmpty() && !lastSeg.isEmpty() && firstSeg != lastSeg) {
            seq = extractSeq(firstSeg + QStringLiteral(" > ") + lastSeg);
            if (!seq.isEmpty()) return seq;
        }
    }
    seq = extractSeq(target.targetName.trimmed());
    if (!seq.isEmpty()) return seq;

    // Also try leaf segment of a "Parent > Child" path
    if (target.targetPath.contains(QLatin1String(">"))) {
        const QString leaf = target.targetPath.section(QLatin1Char('>'), -1).trimmed();
        seq = extractSeq(leaf);
    }
    return seq;
}

class ControlTreeStrategy final : public ILocatorStrategy {
public:
    QString name() const override { return QStringLiteral("win32_control_tree"); }
    LocatorMatch locate(const LocatorTarget &target, const LocatorContext &ctx) override {
        return LocatorChain::locateViaControlTree(target, ctx);
    }
};

class KeyTipsStrategy final : public ILocatorStrategy {
public:
    QString name() const override { return QStringLiteral("keytips_accelerator"); }
    LocatorMatch locate(const LocatorTarget &target, const LocatorContext &ctx) override {
        return LocatorChain::locateViaKeyTips(target, ctx);
    }
};

class OfflineOcrStrategy final : public ILocatorStrategy {
public:
    QString name() const override { return QStringLiteral("offline_ocr"); }
    LocatorMatch locate(const LocatorTarget &target, const LocatorContext &ctx) override {
        return LocatorChain::locateViaOfflineOcr(target, ctx);
    }
};

class VisionSomStrategy final : public ILocatorStrategy {
public:
    QString name() const override { return QStringLiteral("vision_som"); }
    LocatorMatch locate(const LocatorTarget &target, const LocatorContext &ctx) override {
        return LocatorChain::locateViaVisionSom(target, ctx);
    }
};

class RecordedAnchorStrategy final : public ILocatorStrategy {
public:
    QString name() const override { return QStringLiteral("recorded_anchor_ocr"); }
    LocatorMatch locate(const LocatorTarget &target, const LocatorContext &ctx) override {
        return LocatorChain::locateViaRecordedAnchor(target, ctx);
    }
};

class RecordedGeometryStrategy final : public ILocatorStrategy {
public:
    QString name() const override { return QStringLiteral("recorded_anchor_geometry"); }
    LocatorMatch locate(const LocatorTarget &target, const LocatorContext &ctx) override {
        return LocatorChain::locateViaRecordedGeometry(target, ctx);
    }
};

bool isSessionLosingLabel(const QString &normLabel) {
    static const QStringList kDestructive = {
        QStringLiteral("退出"), QStringLiteral("关闭"), QStringLiteral("注销"), QStringLiteral("切换账户"),
        QStringLiteral("exit"), QStringLiteral("quit"), QStringLiteral("close"),
        QStringLiteral("log out"), QStringLiteral("sign out"), QStringLiteral("logout"),
    };
    const QString low = normLabel.trimmed().toLower();
    for (const QString &k : kDestructive) {
        if (low == k || low.startsWith(k + QLatin1Char(' ')) || low == k + QStringLiteral("全部")) return true;
    }
    return false;
}

int levenshteinDistance(const QString &a, const QString &b) {
    const int n = a.size();
    const int m = b.size();
    if (n == 0) return m;
    if (m == 0) return n;
    QVector<int> prev(m + 1), cur(m + 1);
    for (int j = 0; j <= m; ++j) prev[j] = j;
    for (int i = 1; i <= n; ++i) {
        cur[0] = i;
        for (int j = 1; j <= m; ++j) {
            const int cost = (a.at(i - 1) == b.at(j - 1)) ? 0 : 1;
            cur[j] = std::min({prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + cost});
        }
        std::swap(prev, cur);
    }
    return prev[m];
}

// Plain single-line OCR of a small crop (upscaled, dark-theme aware). Returns raw text or empty.
QString ocrPlainTextOfCrop(const QImage &crop) {
    if (crop.isNull() || crop.width() < 6 || crop.height() < 6) return {};
    const QString tessBin = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
    if (tessBin.isEmpty()) return {};
    static int s_hasChi = -1;
    if (s_hasChi < 0) {
        QProcess lp;
        lp.start(tessBin, {QStringLiteral("--list-langs")});
        s_hasChi = 0;
        if (lp.waitForStarted(2000) && lp.waitForFinished(3000)) {
            const QString out = QString::fromUtf8(lp.readAllStandardOutput() + lp.readAllStandardError());
            s_hasChi = out.contains(QLatin1String("chi_sim")) ? 1 : 0;
        }
    }
    const double scale = crop.height() < 40 ? 3.0 : 2.0;
    const QImage up = crop.scaled(static_cast<int>(crop.width() * scale), static_cast<int>(crop.height() * scale),
                                  Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
    const QImage ocrInput = ControlTreeSnapshot::preprocessImageForOcr(up);
    QByteArray png;
    QBuffer buf(&png);
    buf.open(QIODevice::WriteOnly);
    if (!ocrInput.save(&buf, "PNG") || png.isEmpty()) return {};
    QProcess tp;
    tp.start(tessBin, {QStringLiteral("stdin"), QStringLiteral("stdout"),
                       QStringLiteral("-l"), s_hasChi == 1 ? QStringLiteral("chi_sim+eng") : QStringLiteral("eng"),
                       QStringLiteral("--psm"), QStringLiteral("7")});
    if (!tp.waitForStarted(2000)) return {};
    tp.write(png);
    tp.closeWriteChannel();
    if (!tp.waitForFinished(4000) || tp.exitCode() != 0) {
        tp.kill();
        tp.waitForFinished(500);
        return {};
    }
    return QString::fromUtf8(tp.readAllStandardOutput()).simplified();
}

} // namespace

bool LocatorChain::isKeyTipsMapCompatible(const QJsonObject &keytipsMap,
                                          const QString &officeVersionHint,
                                          const QString &uiLanguageHint,
                                          QString *mismatchReasonOut) {
    if (mismatchReasonOut) mismatchReasonOut->clear();
    if (keytipsMap.isEmpty()) {
        if (mismatchReasonOut) *mismatchReasonOut = QStringLiteral("KEYTIPS_MAP_EMPTY");
        return false;
    }

    const QString mapVer = keytipsMap.value(QLatin1String("office_version")).toString().trimmed();
    const QJsonArray verPrefixes = keytipsMap.value(QLatin1String("supported_version_prefixes")).toArray();
    const QString hintVer = officeVersionHint.trimmed();
    if (!mapVer.isEmpty() && !hintVer.isEmpty()) {
        bool verMatched = hintVer.contains(mapVer, Qt::CaseInsensitive)
                          || mapVer.contains(hintVer, Qt::CaseInsensitive);
        if (!verMatched) {
            for (const QJsonValue &vp : verPrefixes) {
                const QString s = vp.toString().trimmed();
                if (!s.isEmpty() && hintVer.contains(s, Qt::CaseInsensitive)) {
                    verMatched = true;
                    break;
                }
            }
        }
        if (!verMatched) {
            if (mismatchReasonOut) {
                *mismatchReasonOut = QStringLiteral("KEYTIPS_VERSION_MISMATCH (map=%1, runtime=%2)").arg(mapVer, hintVer);
            }
            return false;
        }
    }

    const QJsonArray langs = keytipsMap.value(QLatin1String("supported_languages")).toArray();
    const QString hintLang = uiLanguageHint.trimmed();
    if (!langs.isEmpty() && !hintLang.isEmpty()) {
        bool matched = false;
        for (const QJsonValue &lv : langs) {
            const QString s = lv.toString().trimmed();
            if (s.compare(hintLang, Qt::CaseInsensitive) == 0
                || s.left(2).compare(hintLang.left(2), Qt::CaseInsensitive) == 0) {
                matched = true;
                break;
            }
        }
        if (!matched) {
            if (mismatchReasonOut) {
                *mismatchReasonOut = QStringLiteral("KEYTIPS_LANGUAGE_MISMATCH (runtime=%1)").arg(hintLang);
            }
            return false;
        }
    }
    return true;
}

LocatorMatch LocatorChain::locateViaControlTree(const LocatorTarget &target, const LocatorContext &ctx) {
    LocatorMatch m;
    m.strategyUsed = QStringLiteral("win32_control_tree");
    if (!ctx.controlTree || !ctx.controlTree->valid) {
        m.reasonCode = QStringLiteral("CONTROL_TREE_UNAVAILABLE");
        m.detail = QStringLiteral("Live Win32 control tree unavailable");
        return m;
    }

    const QString tName = target.targetName.trimmed();
    const QString tRole = target.targetRole.trimmed();
    const QString tClass = target.targetClass.trimmed();
    const QString tPath = target.targetPath.trimmed();

    const QRect saneBounds = ctx.windowGeometry.isValid()
        ? ctx.windowGeometry.adjusted(-48, -48, 48, 48)
        : QRect(0, 0, 4096, 4096);
    auto isOnScreenControl = [&](const ControlNode &c) -> bool {
        if (!c.rect.isValid() || c.rect.width() <= 0 || c.rect.height() <= 0) return false;
        const QPoint ctr = c.rect.center();
        if (ctr.x() < 0 || ctr.y() < 0 || ctr.x() > 4096 || ctr.y() > 4096) return false;
        // Guard against offscreen hidden Win32 child widgets (e.g. Photoshop CS6 placing hidden panels at y=10745)
        if (c.sourceLayer != QLatin1String("menu") && ctx.windowGeometry.isValid() && !saneBounds.contains(ctr)) {
            return false;
        }
        return true;
    };

    QList<ControlNode> matches;
    for (const auto &w : ctx.controlTree->windows) {
        for (const auto &c : w.controls) {
            if (c.sourceLayer == QLatin1String("ocr")) continue;
            if (!c.visible || !c.enabled || !isOnScreenControl(c)) continue;
            if (!tName.isEmpty() && c.name.trimmed().compare(tName, Qt::CaseInsensitive) != 0) continue;
            if (!tRole.isEmpty() && c.role.trimmed().compare(tRole, Qt::CaseInsensitive) != 0) continue;
            if (!tClass.isEmpty() && c.className.trimmed().compare(tClass, Qt::CaseInsensitive) != 0) continue;
            if (!tPath.isEmpty()
                && c.fullUiPath().compare(tPath, Qt::CaseInsensitive) != 0
                && c.parentPath.trimmed().compare(tPath, Qt::CaseInsensitive) != 0) {
                continue;
            }
            matches.append(c);
        }
    }

    // Fallback: normalized mnemonic/shortcut stripping + bilingual alias matching on visible Win32/HMENU controls
    // (e.g. target "Open..." / "Save As..." -> Win32 #32768 popup item "打开(O)... (Ctrl+O)" / "存储为(A)... (Shift+Ctrl+S)").
    if (matches.isEmpty()) {
        QString leafWanted = !tName.isEmpty() ? tName : tPath;
        if (leafWanted.contains(QLatin1String(">"))) {
            leafWanted = leafWanted.section(QLatin1Char('>'), -1).trimmed();
        }
        const QStringList aliases = bilingualMenuAliases(leafWanted);
        if (!aliases.isEmpty()) {
            for (const auto &w : ctx.controlTree->windows) {
                for (const auto &c : w.controls) {
                    if (c.sourceLayer == QLatin1String("ocr")) continue;
                    if (!c.visible || !c.enabled || !isOnScreenControl(c)) continue;
                    if (!tRole.isEmpty() && c.role.trimmed().compare(tRole, Qt::CaseInsensitive) != 0) continue;
                    if (!tClass.isEmpty() && c.className.trimmed().compare(tClass, Qt::CaseInsensitive) != 0) continue;
                    const QString cNorm = normalizeUiLabelForMatch(c.name);
                    if (cNorm.isEmpty()) continue;
                    for (const QString &al : aliases) {
                        if (cNorm.compare(al, Qt::CaseInsensitive) == 0) {
                            matches.append(c);
                            break;
                        }
                    }
                }
            }
        }
    }

    if (matches.isEmpty()) {
        m.reasonCode = QStringLiteral("CLICK_TARGET_NOT_FOUND");
        m.detail = QStringLiteral("No Win32 control tree match for '%1'").arg(tPath.isEmpty() ? tName : tPath);
        return m;
    }
    if (matches.size() > 1) {
        m.ambiguous = true;
        m.reasonCode = QStringLiteral("CLICK_TARGET_AMBIGUOUS");
        m.detail = QStringLiteral("Ambiguous Win32 control match (%1 controls); 0 clicks dispatched").arg(matches.size());
        return m;
    }
    if (matches.first().destructive) {
        m.destructive = true;
        m.reasonCode = QStringLiteral("CLICK_TARGET_DESTRUCTIVE");
        m.detail = QStringLiteral("Matched control '%1' is flagged destructive; click blocked").arg(matches.first().name);
        return m;
    }

    m.ok = true;
    m.verified = true;
    m.confidence = 0.95;
    m.matchedControl = matches.first();
    m.bounds = matches.first().rect;
    m.clickPoint = matches.first().rect.center();
    m.detail = QStringLiteral("Located uniquely via Win32 control tree at (%1,%2)")
                   .arg(m.clickPoint.x()).arg(m.clickPoint.y());
    return m;
}

LocatorMatch LocatorChain::locateViaKeyTips(const LocatorTarget &target, const LocatorContext &ctx) {
    LocatorMatch m;
    m.strategyUsed = QStringLiteral("keytips_accelerator");

    if (!ctx.capabilities.keytipsAvailable) {
        m.reasonCode = QStringLiteral("KEYTIPS_UNAVAILABLE");
        m.detail = QStringLiteral("CapabilityProbe reported keytips_available=false for this application");
        return m;
    }

    if (!ctx.display || ctx.windowId == 0) {
        m.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        m.detail = QStringLiteral("No target display/window for KeyTips accelerator");
        return m;
    }

    QString compatErr;
    if (!isKeyTipsMapCompatible(ctx.keytipsMap, target.officeVersionHint, target.uiLanguageHint, &compatErr)) {
        m.reasonCode = QStringLiteral("KEYTIPS_INCOMPATIBLE");
        m.detail = compatErr;
        return m;
    }

    const QStringList keySeq = lookupKeyTipSequence(ctx.keytipsMap, target);
    if (keySeq.isEmpty()) {
        m.reasonCode = QStringLiteral("KEYTIPS_BINDING_NOT_FOUND");
        m.detail = QStringLiteral("No KeyTips binding for '%1'").arg(target.targetPath.isEmpty() ? target.targetName : target.targetPath);
        return m;
    }

    auto probeFrameOcr = [&](const QImage &frame) -> QList<ControlNode> {
        if (frame.isNull()) return {};
        if (ctx.ocrOverride) {
            return ctx.ocrOverride(frame, ctx.windowGeometry.topLeft());
        }
        if (ctx.capabilities.offlineOcrAvailable) {
            return runTesseractOnWindowFrame(frame, ctx.windowGeometry.topLeft(), ctx.windowId);
        }
        return {};
    };

    auto cancelKeyTips = [&]() {
        (void)ctx.display->sendKeyCombo({QStringLiteral("Escape")}, ctx.windowId, ctx.cancelFlag);
    };

    // Step 0: Activate window and press Alt to enter KeyTips overlay, then VERIFY before sending next key!
    if (!ctx.display->activateWindow(ctx.windowId)) {
        m.reasonCode = QStringLiteral("WINDOW_ACTIVATE_FAILED");
        m.detail = QStringLiteral("Could not activate window before Alt KeyTips");
        return m;
    }

    const QImage beforeAlt = ctx.display->captureWindow(ctx.windowId);
    const QString beforeAltTitle = currentWindowTitle(ctx.display, ctx.windowId, ctx.windowTitle);
    const QSet<quint64> beforeAltWins = currentWindowIds(ctx.display);

    const KeyComboResult altRes = ctx.display->sendKeyCombo({QStringLiteral("Alt")}, ctx.windowId, ctx.cancelFlag);
    if (!altRes.ok) {
        m.reasonCode = altRes.reasonCode.isEmpty() ? QStringLiteral("KEYTIPS_ALT_FAILED") : altRes.reasonCode;
        m.detail = altRes.detail;
        return m;
    }
    QThread::msleep(180);

    const QImage afterAlt = ctx.display->captureWindow(ctx.windowId);
    const QString afterAltTitle = currentWindowTitle(ctx.display, ctx.windowId, beforeAltTitle);
    const QSet<quint64> afterAltWins = currentWindowIds(ctx.display);
    double altVisualDiff = 0.0;
    if (!beforeAlt.isNull() && !afterAlt.isNull()) {
        const ImageDiffResult diff = ImageDiff::compare(beforeAlt, afterAlt, QRect(), 8);
        if (diff.comparable) altVisualDiff = diff.pixelDiffRatio;
    }
    const QList<ControlNode> altOcr = probeFrameOcr(afterAlt);
    const bool altOcrHit = detectKeyTipOcrBadge(altOcr, keySeq.first());
    const bool altVisualHit = (altVisualDiff >= 0.0004)
                              || (afterAltTitle != beforeAltTitle)
                              || (afterAltWins != beforeAltWins);

    m.keytipStepLogs.append(QStringLiteral("Alt: ocr=%1, visual_diff=%2")
                                .arg(altOcrHit ? QStringLiteral("hit") : QStringLiteral("none"))
                                .arg(altVisualDiff, 0, 'f', 4));

    if (!altOcrHit && !altVisualHit) {
        cancelKeyTips();
        m.ok = false;
        m.executedDirectly = true;
        m.verified = false;
        m.unverified = true;
        m.confidence = 0.25;
        m.reasonCode = QStringLiteral("KEYTIPS_UNVERIFIED");
        m.detail = QStringLiteral("Pressed Alt for KeyTips but observed neither OCR badge nor visual/state change");
        return m;
    }

    int ocrVerifiedSteps = altOcrHit ? 1 : 0;
    const int totalCheckpoints = 1 + keySeq.size();
    QImage prevFrame = afterAlt;
    QString prevTitle = afterAltTitle;
    QSet<quint64> prevWins = afterAltWins;

    // Step 1..N: Send each accelerator key ONLY after verifying the previous checkpoint!
    for (int i = 0; i < keySeq.size(); ++i) {
        const QString key = keySeq[i].toUpper();
        const KeyComboResult kRes = ctx.display->sendKeyCombo({key}, ctx.windowId, ctx.cancelFlag);
        if (!kRes.ok) {
            cancelKeyTips();
            m.ok = false;
            m.executedDirectly = true;
            m.verified = false;
            m.unverified = true;
            m.confidence = 0.30;
            m.reasonCode = kRes.reasonCode.isEmpty() ? QStringLiteral("KEYTIPS_KEY_FAILED") : kRes.reasonCode;
            m.detail = QStringLiteral("KeyTips step '%1' dispatch failed: %2").arg(key, kRes.detail);
            return m;
        }
        QThread::msleep(180);

        const QImage curFrame = ctx.display->captureWindow(ctx.windowId);
        const QString curTitle = currentWindowTitle(ctx.display, ctx.windowId, prevTitle);
        const QSet<quint64> curWins = currentWindowIds(ctx.display);
        double stepDiff = 0.0;
        if (!prevFrame.isNull() && !curFrame.isNull()) {
            const ImageDiffResult diff = ImageDiff::compare(prevFrame, curFrame, QRect(), 8);
            if (diff.comparable) stepDiff = diff.pixelDiffRatio;
        }
        const QString nextKey = (i + 1 < keySeq.size()) ? keySeq[i + 1].toUpper() : QString();
        const QList<ControlNode> stepOcr = probeFrameOcr(curFrame);
        const bool stepOcrHit = detectKeyTipOcrBadge(stepOcr, nextKey);
        const bool stepVisualHit = (stepDiff >= 0.0004) || (curTitle != prevTitle) || (curWins != prevWins);

        m.keytipStepLogs.append(QStringLiteral("%1: ocr=%2, visual_diff=%3, title_changed=%4")
                                    .arg(key,
                                         stepOcrHit ? QStringLiteral("hit") : QStringLiteral("none"))
                                    .arg(stepDiff, 0, 'f', 4)
                                    .arg(curTitle != prevTitle ? QStringLiteral("true") : QStringLiteral("false")));

        if (!stepOcrHit && !stepVisualHit) {
            cancelKeyTips();
            m.ok = false;
            m.executedDirectly = true;
            m.verified = false;
            m.unverified = true;
            m.confidence = 0.35;
            m.reasonCode = QStringLiteral("KEYTIPS_STEP_UNVERIFIED");
            m.detail = QStringLiteral("KeyTips step %1 ('%2') produced no verifiable OCR/visual/title change")
                           .arg(i + 1).arg(key);
            return m;
        }
        if (stepOcrHit) ocrVerifiedSteps += 1;
        prevFrame = curFrame;
        prevTitle = curTitle;
        prevWins = curWins;
    }

    // Dynamic confidence based on actual step verification (NEVER hardcoded 1.0!)
    if (ocrVerifiedSteps >= totalCheckpoints) {
        m.confidence = 0.90;
    } else if (ocrVerifiedSteps > 0) {
        m.confidence = 0.84;
    } else {
        m.confidence = 0.78;
    }
    m.ok = true;
    m.executedDirectly = true;
    m.verified = true;
    m.detail = QStringLiteral("KeyTips sequence Alt+%1 verified across %2 checkpoint(s) (ocr_verified=%3/%4, conf=%5)")
                   .arg(keySeq.join(QLatin1Char('+')))
                   .arg(totalCheckpoints)
                   .arg(ocrVerifiedSteps)
                   .arg(totalCheckpoints)
                   .arg(m.confidence, 0, 'f', 2);
    return m;
}

LocatorMatch LocatorChain::locateViaOfflineOcr(const LocatorTarget &target, const LocatorContext &ctx) {
    LocatorMatch m;
    m.strategyUsed = QStringLiteral("offline_ocr");
    const QString tName = target.targetName.trimmed();
    const QString leafPath = target.targetPath.contains(QLatin1Char('>'))
        ? target.targetPath.section(QLatin1Char('>'), -1).trimmed()
        : target.targetPath.trimmed();
    const QString wanted = !tName.isEmpty() ? tName : leafPath;
    if (wanted.isEmpty()) {
        m.reasonCode = QStringLiteral("OCR_TARGET_EMPTY");
        m.detail = QStringLiteral("Offline OCR requires non-empty target_name or target_path");
        return m;
    }

    QList<ControlNode> ocrNodes;
    // 1. Reuse already-captured OCR nodes from controlTree if present
    if (ctx.controlTree && ctx.controlTree->valid) {
        for (const auto &w : ctx.controlTree->windows) {
            for (const auto &c : w.controls) {
                if (c.sourceLayer == QLatin1String("ocr") && c.visible && c.enabled && c.rect.isValid()) {
                    ocrNodes.append(c);
                }
            }
        }
    }
    // 2. Otherwise run fresh OCR on live frame (using captureScreen when genuine override-redirect popups are open!)
    if (ocrNodes.isEmpty() && ctx.display && ctx.windowId != 0) {
        bool hasOpenPopups = false;
        if (ctx.display->supportsPopupObservation()) {
            for (const PopupWindowInfo &p : ctx.display->listOverrideRedirectPopups()) {
                if (ControlTreeSnapshot::isLikelyPopupMenuWindow(p, ctx.windowGeometry)) {
                    hasOpenPopups = true;
                    break;
                }
            }
        }
        QImage frame = hasOpenPopups ? ctx.display->captureScreen() : QImage();
        QPoint frameOrigin = QPoint(0, 0);
        if (frame.isNull()) {
            frame = ctx.display->captureWindow(ctx.windowId);
            frameOrigin = ctx.windowGeometry.topLeft();
        }
        if (!frame.isNull()) {
            if (ctx.ocrOverride) {
                ocrNodes = ctx.ocrOverride(frame, frameOrigin);
            } else if (ctx.capabilities.offlineOcrAvailable) {
                ocrNodes = runTesseractOnWindowFrame(frame, frameOrigin, ctx.windowId);
            }
        }
    }

    if (ocrNodes.isEmpty()) {
        m.reasonCode = QStringLiteral("OFFLINE_OCR_UNAVAILABLE");
        m.detail = QStringLiteral("No offline OCR nodes discovered (tesseract_available=%1)")
                       .arg(ctx.capabilities.offlineOcrAvailable ? QStringLiteral("true") : QStringLiteral("false"));
        return m;
    }

    const QString normWanted = normalizeUiLabelForMatch(wanted);
    QList<ControlNode> exactMatches;
    for (const ControlNode &n : ocrNodes) {
        const QString normNode = normalizeUiLabelForMatch(n.name);
        if (n.name.trimmed().compare(wanted, Qt::CaseInsensitive) == 0
            || (!normWanted.isEmpty() && normNode.compare(normWanted, Qt::CaseInsensitive) == 0)) {
            exactMatches.append(n);
        }
    }
    bool matchedViaAlias = false;
    if (exactMatches.isEmpty() && !normWanted.isEmpty()) {
        const QStringList aliases = bilingualMenuAliases(normWanted);
        for (const QString &al : aliases) {
            if (al.compare(normWanted, Qt::CaseInsensitive) == 0) continue;
            for (const ControlNode &n : ocrNodes) {
                if (normalizeUiLabelForMatch(n.name).compare(al, Qt::CaseInsensitive) == 0) {
                    exactMatches.append(n);
                }
            }
            if (!exactMatches.isEmpty()) {
                matchedViaAlias = true;
                break;
            }
        }
    }
    if (exactMatches.isEmpty()) {
        m.reasonCode = QStringLiteral("CLICK_TARGET_NOT_FOUND");
        m.detail = QStringLiteral("Offline OCR did not find exact label '%1' among %2 OCR item(s)")
                       .arg(wanted).arg(ocrNodes.size());
        return m;
    }
    if (exactMatches.size() > 1) {
        // R9 hard block: ambiguous OCR labels MUST NEVER blindly pick the first one!
        m.ambiguous = true;
        m.reasonCode = QStringLiteral("CLICK_TARGET_AMBIGUOUS");
        m.detail = QStringLiteral("Offline OCR found %1 ambiguous matches for '%2'; 0 clicks dispatched")
                       .arg(exactMatches.size()).arg(wanted);
        return m;
    }
    if (exactMatches.first().destructive) {
        m.destructive = true;
        m.reasonCode = QStringLiteral("CLICK_TARGET_DESTRUCTIVE");
        m.detail = QStringLiteral("OCR-matched control '%1' is flagged destructive; click blocked").arg(wanted);
        return m;
    }

    m.ok = true;
    m.verified = true;
    m.confidence = matchedViaAlias ? 0.76 : 0.80;
    m.matchedControl = exactMatches.first();
    m.bounds = exactMatches.first().rect;
    m.clickPoint = exactMatches.first().rect.center();
    m.detail = matchedViaAlias
        ? QStringLiteral("Located uniquely via offline OCR bilingual alias '%1' -> '%2' at (%3,%4)")
              .arg(wanted, exactMatches.first().name).arg(m.clickPoint.x()).arg(m.clickPoint.y())
        : QStringLiteral("Located uniquely via offline OCR '%1' at (%2,%3)")
              .arg(wanted).arg(m.clickPoint.x()).arg(m.clickPoint.y());
    return m;
}

LocatorMatch LocatorChain::locateViaVisionSom(const LocatorTarget &target, const LocatorContext &ctx) {
    LocatorMatch m;
    m.strategyUsed = QStringLiteral("vision_som");
    if (!ctx.capabilities.visionModelAvailable || !ctx.aiGateway || !ctx.aiGateway->config().enabled) {
        m.reasonCode = QStringLiteral("VISION_MODEL_UNAVAILABLE");
        m.detail = QStringLiteral("Probed vision model unavailable for vision_som locator");
        return m;
    }
    if (!ctx.display || ctx.windowId == 0) {
        m.reasonCode = QStringLiteral("NO_TARGET_WINDOW");
        m.detail = QStringLiteral("No display window for vision_som locator");
        return m;
    }
    const PrivacyCheckResult priv = PrivacyGuard::checkScreenContext(ctx.windowTitle, ctx.controlTree);
    if (!priv.safeToSend) {
        m.reasonCode = QStringLiteral("PRIVACY_BLOCKED");
        m.detail = priv.blockReason;
        return m;
    }

    // CRITICAL: When genuine override-redirect dropdown/popup menus (#32768 / owner-drawn Ribbon galleries) are open,
    // captureScreen() includes the floating popup overlay whereas captureWindow(mainWindow) is completely blind to it!
    bool hasOpenPopups = false;
    if (ctx.display->supportsPopupObservation()) {
        for (const PopupWindowInfo &p : ctx.display->listOverrideRedirectPopups()) {
            if (ControlTreeSnapshot::isLikelyPopupMenuWindow(p, ctx.windowGeometry)) {
                hasOpenPopups = true;
                break;
            }
        }
    }
    QImage frame = hasOpenPopups ? ctx.display->captureScreen() : QImage();
    QPoint frameOrigin = QPoint(0, 0);
    QRect frameGeom;
    if (!frame.isNull()) {
        frameGeom = frame.rect();
    } else {
        frame = ctx.display->captureWindow(ctx.windowId);
        frameOrigin = ctx.windowGeometry.topLeft();
        frameGeom = ctx.windowGeometry.isValid() ? ctx.windowGeometry : frame.rect();
    }
    if (frame.isNull()) {
        m.reasonCode = QStringLiteral("SOM_FRAME_UNAVAILABLE");
        m.detail = QStringLiteral("Window frame unavailable for SoM");
        return m;
    }

    // Build effective candidate tree: reuse live Win32 controlTree when rich, and augment/fallback
    // with live offline OCR boxes for owner-drawn Ribbon apps (Excel/Word/WPS) so SoM always has marks!
    ControlTreeSnapshot augmentedTree;
    bool useAugmented = false;
    int leafCount = 0;
    bool hasOcrNodes = false;
    if (ctx.controlTree && ctx.controlTree->valid) {
        for (const auto &w : ctx.controlTree->windows) {
            leafCount += w.controls.size();
            for (const auto &c : w.controls) {
                if (c.sourceLayer == QLatin1String("ocr")) hasOcrNodes = true;
            }
        }
    }
    if (!ctx.controlTree || !ctx.controlTree->valid || (!hasOcrNodes && leafCount <= 20)) {
        QList<ControlNode> ocrNodes;
        if (ctx.ocrOverride) {
            ocrNodes = ctx.ocrOverride(frame, frameOrigin);
        } else if (ctx.capabilities.offlineOcrAvailable) {
            ocrNodes = runTesseractOnWindowFrame(frame, frameOrigin, ctx.windowId);
        }
        if (!ocrNodes.isEmpty()) {
            if (ctx.controlTree && ctx.controlTree->valid) {
                augmentedTree = *ctx.controlTree;
            } else {
                augmentedTree.valid = true;
                augmentedTree.probeName = QStringLiteral("ocr_som_fallback");
                WindowControlTree wt;
                wt.hwndHex = QStringLiteral("0x%1").arg(ctx.windowId, 0, 16);
                wt.title = ctx.windowTitle;
                wt.rect = frameGeom;
                augmentedTree.windows.append(wt);
            }
            if (augmentedTree.windows.isEmpty()) {
                WindowControlTree wt;
                wt.hwndHex = QStringLiteral("0x%1").arg(ctx.windowId, 0, 16);
                wt.title = ctx.windowTitle;
                wt.rect = frameGeom;
                augmentedTree.windows.append(wt);
            }
            augmentedTree.windows.first().controls.append(ocrNodes);
            useAugmented = true;
        }
    }

    ControlTreeSnapshot visionOnlyTree;
    const ControlTreeSnapshot *effectiveTree = useAugmented ? &augmentedTree : ctx.controlTree;
    if (!effectiveTree || !effectiveTree->valid) {
        // Icon-only / post-tab-switch frames may have 0 Win32 and 0 OCR controls;
        // still allow PrivacyGuard-checked VLM visual grounding via normalized coordinates!
        visionOnlyTree.valid = true;
        visionOnlyTree.probeName = QStringLiteral("vision_only");
        effectiveTree = &visionOnlyTree;
    }

    const PrivacyCheckResult augPriv = PrivacyGuard::checkScreenContext(ctx.windowTitle, effectiveTree);
    if (!augPriv.safeToSend) {
        m.reasonCode = QStringLiteral("PRIVACY_BLOCKED");
        m.detail = augPriv.blockReason;
        return m;
    }

    const QImage redactedFrame = PrivacyGuard::redactImageRegions(
        frame, effectiveTree->allSensitiveRects(), frameOrigin);
    const SomAnnotationResult som = SomAnnotator::annotate(redactedFrame, *effectiveTree, frameOrigin);
    const QImage visualInput = !som.annotatedImage.isNull() ? som.annotatedImage : redactedFrame;

    const QString wanted = !target.targetPath.isEmpty() ? target.targetPath : target.targetName;
    const AiVisualTargetMatch vm = ctx.aiGateway->locateTargetOnSomImage(
        visualInput, ctx.windowTitle, wanted, *effectiveTree, som.markToControl, ctx.cancelFlag);
    if (!vm.ok || !vm.found) {
        m.reasonCode = vm.reasonCode.isEmpty() ? QStringLiteral("VISION_SOM_NOT_FOUND") : vm.reasonCode;
        m.detail = !vm.detail.isEmpty() ? vm.detail : QStringLiteral("Vision SoM could not resolve target '%1'").arg(wanted);
        return m;
    }

    if (vm.markId > 0 && som.markToControl.contains(vm.markId)) {
        const ControlNode hit = som.markToControl.value(vm.markId);
        if (hit.destructive) {
            m.destructive = true;
            m.reasonCode = QStringLiteral("CLICK_TARGET_DESTRUCTIVE");
            m.detail = QStringLiteral("Vision SoM resolved destructive control '%1'; blocked").arg(hit.name);
            return m;
        }
        m.ok = true;
        m.verified = true;
        m.confidence = std::clamp(vm.confidence, 0.60, 0.92);
        m.matchedControl = hit;
        m.bounds = hit.rect;
        m.clickPoint = hit.rect.center();
        m.detail = QStringLiteral("Located via PrivacyGuard-redacted vision_som mark #%1 '%2' at (%3,%4)")
                       .arg(vm.markId).arg(hit.name).arg(m.clickPoint.x()).arg(m.clickPoint.y());
        return m;
    }

    // Universal icon-button fallback: VLM returned normalized coordinates (0..1000) for an unlabeled icon or popup item
    if (vm.hasNormPoint && vm.confidence >= 0.68 && frameGeom.isValid()
        && frameGeom.width() >= 64 && frameGeom.height() >= 48) {
        const int gx = std::clamp(frameGeom.left() + (vm.xNorm * frameGeom.width()) / 1000,
                                  frameGeom.left() + 1, frameGeom.right() - 1);
        const int gy = std::clamp(frameGeom.top() + (vm.yNorm * frameGeom.height()) / 1000,
                                  frameGeom.top() + 1, frameGeom.bottom() - 1);
        const QPoint pt(gx, gy);
        if (frameGeom.contains(pt)) {
            // R9 & PrivacyGuard safety check: never click inside any destructive or sensitive leaf control rect!
            for (const auto &w : effectiveTree->windows) {
                for (const auto &c : w.controls) {
                    if (!(c.destructive || c.sensitive) || !c.rect.isValid() || !c.rect.contains(pt)) {
                        continue;
                    }
                    const bool isLargeContainer = (c.role == QLatin1String("control")
                                                   || c.role == QLatin1String("pane")
                                                   || c.role == QLatin1String("window"))
                        && c.rect.width() >= (frameGeom.width() * 7) / 10
                        && c.rect.height() >= (frameGeom.height() * 7) / 10;
                    if (isLargeContainer) continue;
                    m.destructive = true;
                    m.reasonCode = QStringLiteral("CLICK_TARGET_DESTRUCTIVE");
                    m.detail = QStringLiteral("Vision SoM point (%1,%2) intersects blocked control '%3'").arg(gx).arg(gy).arg(c.name);
                    return m;
                }
            }
            m.ok = true;
            m.verified = true;
            m.confidence = std::clamp(vm.confidence, 0.68, 0.86);
            m.bounds = QRect(gx - 12, gy - 12, 24, 24);
            m.clickPoint = pt;
            m.detail = QStringLiteral("Located via PrivacyGuard-redacted vision_som visual point (%1,%2) (%3)")
                           .arg(gx).arg(gy).arg(vm.detail);
            return m;
        }
    }

    m.reasonCode = QStringLiteral("VISION_SOM_NOT_FOUND");
    m.detail = QStringLiteral("Vision SoM could not resolve target '%1'").arg(wanted);
    return m;
}

LocatorMatch LocatorChain::locate(const LocatorTarget &target, const LocatorContext &ctx) {
    QList<std::shared_ptr<ILocatorStrategy>> strategies;
    strategies.append(std::make_shared<ControlTreeStrategy>());
    if (target.recordedRect.isValid()) {
        // Cheap deterministic anchor from Phase-1 crawl (OCR-verified) before KeyTips/OCR/vision
        strategies.append(std::make_shared<RecordedAnchorStrategy>());
    }
    strategies.append(std::make_shared<KeyTipsStrategy>());
    strategies.append(std::make_shared<OfflineOcrStrategy>());
    if (target.recordedRect.isValid()) {
        // Deterministic Phase-1 geometry before VLM grounding: on dark/custom-drawn UIs the crawl's recorded
        // position proved more accurate than VLM points, and it costs no vision budget.
        strategies.append(std::make_shared<RecordedGeometryStrategy>());
    }
    strategies.append(std::make_shared<VisionSomStrategy>());

    // Replay hint: move preferred strategy to front when specified
    const QString pref = target.preferredLocator.trimmed();
    if (!pref.isEmpty()) {
        for (int i = 1; i < strategies.size(); ++i) {
            if (strategies[i]->name() == pref) {
                auto chosen = strategies.takeAt(i);
                strategies.prepend(chosen);
                break;
            }
        }
    }

    const bool visionCanDisambiguate = ctx.capabilities.visionModelAvailable
                                       && ctx.capabilities.somAvailable
                                       && ctx.aiGateway != nullptr
                                       && ctx.aiGateway->config().enabled;

    auto runSinglePass = [&](const LocatorTarget &tgt,
                             const LocatorContext &passCtx,
                             bool skipKeyTips,
                             QStringList *triedOut) -> LocatorMatch {
        QStringList tried;
        LocatorMatch unverifiedFallback;
        bool hasUnverified = false;
        LocatorMatch deferredAmbiguous;
        bool hasDeferredAmbiguous = false;
        LocatorMatch lastFail;

        for (const auto &strat : strategies) {
            if (skipKeyTips && strat->name() == QLatin1String("keytips_accelerator")) {
                continue;
            }
            tried.append(strat->name());
            LocatorMatch res = strat->locate(tgt, passCtx);
            res.triedStrategies = tried;
            if (res.destructive) {
                // R9 hard short-circuit: NEVER bypass destructive control rejection!
                if (triedOut) *triedOut = tried;
                return res;
            }
            if (res.ambiguous) {
                // R9: when OCR finds duplicate labels AND vision_som is enabled, allow VLM SoM
                // one disambiguation attempt; if vision cannot uniquely ground it, still return CLICK_TARGET_AMBIGUOUS!
                if (strat->name() == QLatin1String("offline_ocr") && visionCanDisambiguate) {
                    deferredAmbiguous = res;
                    hasDeferredAmbiguous = true;
                    continue;
                }
                if (triedOut) *triedOut = tried;
                return res;
            }
            if (res.ok) {
                // Cross-check vision grounding against Phase-1 recorded geometry: a VLM point far away from where
                // the crawl actually read this label is treated as a mis-grounding (observed on dark menu bars).
                if (strat->name() == QLatin1String("vision_som") && tgt.recordedRect.isValid()) {
                    const QPoint rc = tgt.recordedRect.center();
                    const int dist = std::abs(res.clickPoint.x() - rc.x()) + std::abs(res.clickPoint.y() - rc.y());
                    if (dist > 80) {
                        LocatorMatch geo = LocatorChain::locateViaRecordedGeometry(tgt, passCtx);
                        if (geo.ok || geo.destructive) {
                            geo.detail = QStringLiteral("Vision point (%1,%2) conflicts with recorded geometry by %3px; %4")
                                             .arg(res.clickPoint.x()).arg(res.clickPoint.y()).arg(dist).arg(geo.detail);
                            tried.append(geo.strategyUsed);
                            geo.triedStrategies = tried;
                            if (triedOut) *triedOut = tried;
                            return geo;
                        }
                    }
                }
                if (triedOut) *triedOut = tried;
                return res;
            }
            if (res.unverified && !hasUnverified) {
                unverifiedFallback = res;
                hasUnverified = true;
            }
            lastFail = res;
        }

        if (triedOut) *triedOut = tried;
        if (hasDeferredAmbiguous) {
            deferredAmbiguous.triedStrategies = tried;
            return deferredAmbiguous;
        }
        if (hasUnverified) {
            unverifiedFallback.triedStrategies = tried;
            return unverifiedFallback;
        }
        if (lastFail.reasonCode.isEmpty()) {
            lastFail.reasonCode = QStringLiteral("CLICK_TARGET_NOT_FOUND");
            lastFail.detail = QStringLiteral("All locator strategies failed (%1)").arg(tried.join(QStringLiteral(", ")));
        }
        lastFail.triedStrategies = tried;
        return lastFail;
    };

    QStringList tried;
    LocatorMatch first = runSinglePass(target, ctx, false, &tried);
    if (first.ok || first.destructive || first.ambiguous || first.unverified) {
        return first;
    }

    // U4: Universal multi-level Ribbon/Menu path walking (e.g. "插入 > 表格", "文件 > 新建", "滤镜 > 模糊 > 高斯模糊"):
    // AI-generated cases may place the '>' hierarchy in either target_path OR target_name; handle both!
    const QString effectivePath = target.targetPath.contains(QLatin1Char('>'))
        ? target.targetPath
        : (target.targetName.contains(QLatin1Char('>')) ? target.targetName : QString());
    if (!effectivePath.isEmpty() && ctx.display && ctx.windowId != 0) {
        const QStringList rawSegs = effectivePath.split(QLatin1Char('>'));
        QStringList segs;
        for (const QString &s : rawSegs) {
            const QString t = s.trimmed();
            if (!t.isEmpty()) segs.append(t);
        }
        const QString parentSeg = segs.size() >= 2 ? segs.first() : QString();
        const QString leafSeg = segs.size() >= 2 ? segs.last() : QString();
        static const QRegularExpression kHotkeyParentRx(
            QStringLiteral("\\((?:Alt|Ctrl|Shift)\\+[A-Z0-9]+\\)"), QRegularExpression::CaseInsensitiveOption);
        const bool parentIsHotkeyTrigger = kHotkeyParentRx.match(parentSeg).hasMatch();
        if (!parentSeg.isEmpty() && !leafSeg.isEmpty() && !parentIsHotkeyTrigger
            && parentSeg.compare(leafSeg, Qt::CaseInsensitive) != 0) {
            // Dismiss any leftover genuine override-redirect popup from an earlier step so clicking parentSeg
            // opens the requested top menu cleanly instead of toggling/colliding with a stale menu.
            if (ctx.display->supportsPopupObservation()) {
                bool hasMenuPopup = false;
                for (const PopupWindowInfo &p : ctx.display->listOverrideRedirectPopups()) {
                    if (ControlTreeSnapshot::isLikelyPopupMenuWindow(p, ctx.windowGeometry)) {
                        hasMenuPopup = true;
                        break;
                    }
                }
                if (hasMenuPopup) {
                    (void)ctx.display->sendKeyCombo({QStringLiteral("Escape")}, ctx.windowId, ctx.cancelFlag);
                    QThread::msleep(160);
                }
            }

            const QStringList parentCandidates = bilingualMenuAliases(parentSeg);

            // Find parent tab/menu via ControlTree -> Top-Ribbon OCR -> VisionSoM
            QPoint parentClickPt;
            bool foundParent = false;
            QString parentMatchedName;
            const QImage preFrame = ctx.display->captureWindow(ctx.windowId);
            QList<ControlNode> freshOcr;
            if (!preFrame.isNull()) {
                if (ctx.ocrOverride) {
                    freshOcr = ctx.ocrOverride(preFrame, ctx.windowGeometry.topLeft());
                } else if (ctx.capabilities.offlineOcrAvailable) {
                    freshOcr = runTesseractOnWindowFrame(preFrame, ctx.windowGeometry.topLeft(), ctx.windowId);
                }
            }
            const int topRibbonMaxY = ctx.windowGeometry.isValid() ? (ctx.windowGeometry.top() + 140) : 140;

            for (const QString &cand : parentCandidates) {
                QList<ControlNode> topTabHits;
                QList<ControlNode> anyHits;
                for (const ControlNode &n : freshOcr) {
                    if (n.destructive || n.sensitive || !n.rect.isValid()) continue;
                    if (normalizeUiLabelForMatch(n.name).compare(cand, Qt::CaseInsensitive) == 0) {
                        anyHits.append(n);
                        if (n.rect.top() <= topRibbonMaxY) topTabHits.append(n);
                    }
                }
                if (topTabHits.size() == 1) {
                    parentClickPt = topTabHits.first().rect.center();
                    parentMatchedName = cand;
                    foundParent = true;
                    break;
                }
                if (anyHits.size() == 1) {
                    parentClickPt = anyHits.first().rect.center();
                    parentMatchedName = cand;
                    foundParent = true;
                    break;
                }
                LocatorTarget pTgt;
                pTgt.targetName = cand;
                const LocatorMatch pm = locateViaControlTree(pTgt, ctx);
                if (pm.ok) {
                    parentClickPt = pm.clickPoint;
                    parentMatchedName = cand;
                    foundParent = true;
                    break;
                }
            }
            // Fallback: locate top menu/tab (e.g. "滤镜", "图层", "选择") via Vision SoM when dark-theme OCR missed it
            if (!foundParent && visionCanDisambiguate) {
                LocatorTarget pVisTgt;
                pVisTgt.targetName = parentSeg;
                pVisTgt.targetPath = parentSeg;
                const LocatorMatch pvm = locateViaVisionSom(pVisTgt, ctx);
                if (pvm.ok && !pvm.destructive && !pvm.ambiguous) {
                    parentClickPt = pvm.clickPoint;
                    parentMatchedName = parentSeg;
                    foundParent = true;
                }
            }

            if (foundParent && ctx.display->activateWindow(ctx.windowId)
                && ctx.display->sendClick(parentClickPt.x(), parentClickPt.y(), 1)) {
                QThread::msleep(380);
                // Re-probe live controls (including newly opened #32768 Win32 popup menus!) after opening parent menu
                ControlTreeSnapshot subTree;
                LocatorContext subCtx = ctx;
                if (ctx.liveProbeCallback) {
                    subTree = ctx.liveProbeCallback();
                    subCtx.controlTree = subTree.valid ? &subTree : nullptr;
                } else {
                    subCtx.controlTree = nullptr;
                }

                // Support 3+ level paths like "滤镜 > 模糊 > 高斯模糊" by stepping through intermediate submenus!
                for (int si = 1; si + 1 < segs.size(); ++si) {
                    LocatorTarget midTgt;
                    midTgt.targetName = segs[si];
                    midTgt.targetPath = segs[si];
                    QStringList midTried;
                    const LocatorMatch midRes = runSinglePass(midTgt, subCtx, true, &midTried);
                    if (midRes.ok && !midRes.destructive && !midRes.ambiguous
                        && ctx.display->sendClick(midRes.clickPoint.x(), midRes.clickPoint.y(), 1)) {
                        QThread::msleep(360);
                        if (ctx.liveProbeCallback) {
                            subTree = ctx.liveProbeCallback();
                            subCtx.controlTree = subTree.valid ? &subTree : nullptr;
                        } else {
                            subCtx.controlTree = nullptr;
                        }
                    } else {
                        break;
                    }
                }

                LocatorTarget leafTgt = target;
                leafTgt.targetName = leafSeg;
                leafTgt.targetPath = leafSeg;
                QStringList subTried;
                LocatorMatch subRes = runSinglePass(leafTgt, subCtx, true, &subTried);
                if (subRes.ok) {
                    subRes.detail = QStringLiteral("Path-walked via parent '%1' (%2,%3) -> %4")
                        .arg(parentMatchedName).arg(parentClickPt.x()).arg(parentClickPt.y()).arg(subRes.detail);
                    subRes.triedStrategies = tried;
                    return subRes;
                }
            }
        }
    }

    return first;
}

double LocatorChain::labelSimilarity(const QString &expected, const QString &observed) {
    static const QRegularExpression kStripRx(QStringLiteral("[\\s\\p{P}\\p{S}]"));
    auto norm = [](const QString &s) {
        QString t = normalizeUiLabelForMatch(s).toLower();
        t.remove(kStripRx);
        return t;
    };
    const QString e = norm(expected);
    const QString o = norm(observed);
    if (e.isEmpty() || o.isEmpty()) return 0.0;
    if (e == o) return 1.0;
    // Crop text that contains the full expected label (e.g. "编辑E" / "拷贝C" with mnemonic residue)
    if (o.contains(e) && o.size() <= e.size() * 2 + 2) return 1.0;
    const int d = levenshteinDistance(e, o);
    return std::max(0.0, 1.0 - static_cast<double>(d) / static_cast<double>(std::max(e.size(), o.size())));
}

LocatorMatch LocatorChain::locateViaRecordedAnchor(const LocatorTarget &target, const LocatorContext &ctx) {
    LocatorMatch m;
    m.strategyUsed = QStringLiteral("recorded_anchor_ocr");
    QString wanted = target.targetName.trimmed();
    if (wanted.isEmpty()) {
        wanted = sanitizeSyntheticPath(target.targetPath).section(QLatin1Char('>'), -1).trimmed();
    }
    if (!target.recordedRect.isValid() || !ctx.display || wanted.isEmpty()) {
        m.reasonCode = QStringLiteral("RECORDED_ANCHOR_UNAVAILABLE");
        m.detail = QStringLiteral("No recorded Phase-1 geometry for '%1'").arg(wanted);
        return m;
    }
    const QImage screen = ctx.display->captureScreen();
    if (screen.isNull()) {
        m.reasonCode = QStringLiteral("RECORDED_ANCHOR_UNAVAILABLE");
        m.detail = QStringLiteral("Screen capture unavailable for recorded anchor verification");
        return m;
    }
    const QRect region = target.recordedRect.adjusted(-10, -5, 10, 5).intersected(screen.rect());
    if (region.width() < 8 || region.height() < 8
        || !screen.rect().contains(target.recordedRect.center())) {
        m.reasonCode = QStringLiteral("CLICK_TARGET_NOT_FOUND");
        m.detail = QStringLiteral("Recorded rect (%1,%2 %3x%4) for '%5' lies outside the live screen")
                       .arg(target.recordedRect.x()).arg(target.recordedRect.y())
                       .arg(target.recordedRect.width()).arg(target.recordedRect.height()).arg(wanted);
        return m;
    }
    const QImage crop = screen.copy(region);
    QString observed;
    if (ctx.ocrOverride) {
        QStringList parts;
        for (const ControlNode &n : ctx.ocrOverride(crop, region.topLeft())) parts.append(n.name);
        observed = parts.join(QLatin1Char(' '));
    } else if (ctx.capabilities.offlineOcrAvailable) {
        observed = ocrPlainTextOfCrop(crop);
    } else {
        m.reasonCode = QStringLiteral("OFFLINE_OCR_UNAVAILABLE");
        m.detail = QStringLiteral("Recorded anchor for '%1' cannot be verified without offline OCR; not clicking blindly").arg(wanted);
        return m;
    }

    const QString normWanted = normalizeUiLabelForMatch(wanted);
    const double sim = labelSimilarity(wanted, observed);
    // Short labels (<= 2 glyphs, e.g. "编辑", "3D") require an exact/contained match; longer labels tolerate OCR slips.
    const double threshold = (normWanted.size() <= 2) ? 0.99 : 0.6;
    if (sim < threshold) {
        m.reasonCode = QStringLiteral("CLICK_TARGET_NOT_FOUND");
        m.detail = QStringLiteral("Recorded anchor OCR read '%1' at (%2,%3) which does not match '%4' (similarity=%5 < %6)")
                       .arg(observed.left(40)).arg(region.x()).arg(region.y()).arg(wanted)
                       .arg(sim, 0, 'f', 2).arg(threshold, 0, 'f', 2);
        return m;
    }

    // Session-losing actions stay blocked even when geometry is known (R9 destructive rule — check BOTH wanted & live OCR!)
    if (isSessionLosingLabel(normWanted) || isSessionLosingLabel(normalizeUiLabelForMatch(observed))) {
        m.destructive = true;
        m.reasonCode = QStringLiteral("CLICK_TARGET_DESTRUCTIVE");
        m.detail = QStringLiteral("Recorded anchor target '%1' (observed '%2') is a session-losing action; click blocked")
                       .arg(wanted, observed.left(40));
        return m;
    }

    m.ok = true;
    m.verified = true;
    m.confidence = std::min(0.9, 0.6 + 0.3 * sim);
    m.bounds = target.recordedRect;
    m.clickPoint = target.recordedRect.center();
    m.matchedControl.name = wanted;
    m.matchedControl.rect = target.recordedRect;
    m.detail = QStringLiteral("Located via Phase-1 recorded anchor at (%1,%2); live OCR '%3' matches '%4' (similarity=%5)")
                   .arg(m.clickPoint.x()).arg(m.clickPoint.y()).arg(observed.left(40), wanted)
                   .arg(sim, 0, 'f', 2);
    return m;
}

LocatorMatch LocatorChain::locateViaRecordedGeometry(const LocatorTarget &target, const LocatorContext &ctx) {
    LocatorMatch m;
    m.strategyUsed = QStringLiteral("recorded_anchor_geometry");
    QString wanted = target.targetName.trimmed();
    const QString cleanPath = sanitizeSyntheticPath(target.targetPath);
    if (wanted.isEmpty()) wanted = cleanPath.section(QLatin1Char('>'), -1).trimmed();
    if (!target.recordedRect.isValid() || !ctx.display || wanted.isEmpty()) {
        m.reasonCode = QStringLiteral("RECORDED_ANCHOR_UNAVAILABLE");
        m.detail = QStringLiteral("No recorded Phase-1 geometry for '%1'").arg(wanted);
        return m;
    }
    if (isSessionLosingLabel(normalizeUiLabelForMatch(wanted))) {
        m.destructive = true;
        m.reasonCode = QStringLiteral("CLICK_TARGET_DESTRUCTIVE");
        m.detail = QStringLiteral("Recorded geometry target '%1' is a session-losing action; click blocked").arg(wanted);
        return m;
    }
    const QImage screen = ctx.display->captureScreen();
    const QPoint center = target.recordedRect.center();
    if (screen.isNull() || !screen.rect().contains(center)) {
        m.reasonCode = QStringLiteral("CLICK_TARGET_NOT_FOUND");
        m.detail = QStringLiteral("Recorded rect for '%1' lies outside the live screen").arg(wanted);
        return m;
    }
    // Popup-menu items (classic Win32 #32768 dropdowns or sub-menus below the Ribbon) are only valid while
    // a genuine override-redirect popup menu covers the recorded point.
    // In-window Ribbon/Tab commands (e.g. WPS/Office "插入 > 表格" rendered inside mainWindow's top Ribbon band)
    // do NOT open an override-redirect popup — verify they sit inside mainWindow's Ribbon band instead!
    const bool isChildItem = cleanPath.contains(QLatin1Char('>'));
    const bool inMainRibbonBand = ctx.windowGeometry.isValid()
        && ctx.windowGeometry.contains(center)
        && (center.y() - ctx.windowGeometry.top()) <= 245;
    const bool rawPathIsPopup = target.targetPath.contains(QStringLiteral("弹出菜单"))
        || target.targetPath.contains(QStringLiteral("下拉菜单"))
        || target.targetPath.contains(QStringLiteral("子菜单"))
        || target.targetPath.contains(QLatin1String("popup menu"), Qt::CaseInsensitive)
        || target.targetPath.contains(QLatin1String("dropdown"), Qt::CaseInsensitive)
        || target.targetPath.contains(QLatin1String("submenu"), Qt::CaseInsensitive);
    const bool requiresOpenPopup = isChildItem
        && (target.targetRole == QLatin1String("menu_item") || rawPathIsPopup || !inMainRibbonBand);
    bool coveredByPopup = false;
    if (requiresOpenPopup && ctx.display->supportsPopupObservation()) {
        for (const PopupWindowInfo &p : ctx.display->listOverrideRedirectPopups()) {
            if (ControlTreeSnapshot::isLikelyPopupMenuWindow(p, ctx.windowGeometry) && p.geometry.contains(center)) {
                coveredByPopup = true;
                break;
            }
        }
        if (!coveredByPopup) {
            m.reasonCode = QStringLiteral("CLICK_TARGET_NOT_FOUND");
            m.detail = QStringLiteral("Parent menu of '%1' is not open: no popup covers recorded point (%2,%3)")
                           .arg(cleanPath).arg(center.x()).arg(center.y());
            return m;
        }
    }
    // The recorded region must show visible content (text/icon), not an empty background.
    // Inside a verified live popup menu, faint disabled gray Win32/Qt text has lower contrast (lumaStdDev ~5-9)
    // while solid empty background stays < 2.0.
    const QRect region = target.recordedRect.intersected(screen.rect());
    const FrameBlankAnalysis blank = IDisplayDriver::analyzeBlankness(screen.copy(region));
    const double minLumaStdDev = coveredByPopup ? 4.0 : 10.0;
    if (blank.lumaStdDev < minLumaStdDev) {
        m.reasonCode = QStringLiteral("CLICK_TARGET_NOT_FOUND");
        m.detail = QStringLiteral("Recorded rect for '%1' shows no visible content now (lumaStdDev=%2 < %3)")
                       .arg(wanted).arg(blank.lumaStdDev, 0, 'f', 1).arg(minLumaStdDev, 0, 'f', 1);
        return m;
    }
    m.ok = true;
    m.verified = false; // geometry-based, not text-verified: reported with low confidence
    m.confidence = 0.55;
    m.bounds = target.recordedRect;
    m.clickPoint = center;
    m.matchedControl.name = wanted;
    m.matchedControl.rect = target.recordedRect;
    m.detail = QStringLiteral("Located via Phase-1 recorded geometry at (%1,%2) (content present, lumaStdDev=%3%4); text not OCR-verified")
                   .arg(center.x()).arg(center.y()).arg(blank.lumaStdDev, 0, 'f', 1)
                   .arg(coveredByPopup
                            ? QStringLiteral(", parent popup open")
                            : (isChildItem && inMainRibbonBand ? QStringLiteral(", in-window ribbon band") : QString()));
    return m;
}

bool LocatorChain::isSyntheticContainerSegment(const QString &segment) {
    static const QSet<QString> kSynthetic = {
        QStringLiteral("顶部选项卡"), QStringLiteral("弹出菜单"), QStringLiteral("功能区"),
        QStringLiteral("下拉菜单"), QStringLiteral("子菜单"),
        QStringLiteral("top tabs"), QStringLiteral("popup menu"), QStringLiteral("ribbon"),
        QStringLiteral("dropdown"), QStringLiteral("submenu"),
    };
    return kSynthetic.contains(segment.trimmed().toLower());
}

QString LocatorChain::sanitizeSyntheticPath(const QString &path) {
    if (!path.contains(QLatin1Char('>'))) {
        return isSyntheticContainerSegment(path) ? QString() : path.trimmed();
    }
    QStringList kept;
    for (const QString &raw : path.split(QLatin1Char('>'))) {
        const QString seg = raw.trimmed();
        if (seg.isEmpty() || isSyntheticContainerSegment(seg)) continue;
        if (!kept.isEmpty() && kept.last().compare(seg, Qt::CaseInsensitive) == 0) continue;
        kept.append(seg);
    }
    return kept.join(QStringLiteral(" > "));
}

bool LocatorChain::isTransientLocatorResourceFailure(const QString &detail) {
    return detail.contains(QLatin1String("Vision call budget exhausted"), Qt::CaseInsensitive)
        || detail.contains(QLatin1String("Text call budget exhausted"), Qt::CaseInsensitive)
        || detail.contains(QLatin1String("AI request timed out"), Qt::CaseInsensitive)
        || detail.contains(QLatin1String("AI_TRANSPORT"), Qt::CaseInsensitive)
        || detail.contains(QLatin1String("AI_BUDGET_EXHAUSTED"), Qt::CaseInsensitive);
}

bool LocatorChain::isLikelyOcrNoiseLabel(const QString &label) {
    const QString t = label.trimmed();
    if (t.isEmpty()) return true;
    // Single glyph (e.g. "出", "图", "上", "长") — OCR fragments of larger items or icons
    if (t.size() <= 1) return true;
    // Pure digits / punctuation / whitespace
    static const QRegularExpression kNoLetters(QStringLiteral("^[\\d\\s\\p{P}\\p{S}]+$"));
    if (kNoLetters.match(t).hasMatch()) return true;
    // Keyboard shortcut column text misread as an item (e.g. "CtrhC", "Ctrl+O", "Shift L", "Shift+Ctrl+S", "Alt+F4", "F5", "Enter", "DEL")
    static const QRegularExpression kShortcut(
        QStringLiteral("^(ctr[lh1i]|shift|alt|cmd|strg)\\s*[+\\-]\\s*\\S{1,14}$"
                       "|^(ctr[lh1i]|shift|alt)\\s+[a-z0-9]{1,2}$"
                       "|^ctr[lh1i]\\s*[a-z0-9]{1,2}$"
                       "|^f[l1i]?\\d{1,2}$"
                       "|^(enter|return|del|ins|esc|bksp|backspace|pgup|pgdn)$"),
        QRegularExpression::CaseInsensitiveOption);
    if (kShortcut.match(t).hasMatch()) return true;
    if (t.contains(QLatin1Char('+'))
        && QRegularExpression(QStringLiteral("(?i)(ctrl|shift|alt)")).match(t).hasMatch()) {
        return true;
    }
    return false;
}

} // namespace wv
