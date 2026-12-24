#include "probe/locator_chain.h"

#include "ai/ai_gateway.h"
#include "ai/privacy_guard.h"
#include "display/display_driver.h"
#include "parity/image_diff.h"
#include "probe/som_annotator.h"

#include <QBuffer>
#include <QJsonArray>
#include <QProcess>
#include <QSet>
#include <QStandardPaths>
#include <QThread>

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
    QString s = ControlTreeSnapshot::stripMenuMnemonic(raw);
    while (s.endsWith(QLatin1Char('.')) || s.endsWith(QChar(0x2026))) {
        s.chop(1);
    }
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
        {QStringLiteral("打印"), QStringLiteral("Print")},
        {QStringLiteral("选项"), QStringLiteral("首选项"), QStringLiteral("Options"), QStringLiteral("Preferences")},
        {QStringLiteral("调整"), QStringLiteral("Adjustments")},
        {QStringLiteral("历史记录"), QStringLiteral("History")},
        {QStringLiteral("通道"), QStringLiteral("Channels")},
        {QStringLiteral("路径"), QStringLiteral("Paths")},
        {QStringLiteral("颜色"), QStringLiteral("Color")},
        {QStringLiteral("样式"), QStringLiteral("Styles")},
        {QStringLiteral("动作"), QStringLiteral("Actions")},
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

    QList<ControlNode> matches;
    for (const auto &w : ctx.controlTree->windows) {
        for (const auto &c : w.controls) {
            if (c.sourceLayer == QLatin1String("ocr")) continue;
            if (!c.visible || !c.enabled || !c.rect.isValid()) continue;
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
    // 2. Otherwise run fresh OCR on live window frame (via test override or local tesseract)
    if (ocrNodes.isEmpty() && ctx.display && ctx.windowId != 0) {
        const QImage frame = ctx.display->captureWindow(ctx.windowId);
        if (!frame.isNull()) {
            if (ctx.ocrOverride) {
                ocrNodes = ctx.ocrOverride(frame, ctx.windowGeometry.topLeft());
            } else if (ctx.capabilities.offlineOcrAvailable) {
                ocrNodes = runTesseractOnWindowFrame(frame, ctx.windowGeometry.topLeft(), ctx.windowId);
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

    const QImage frame = ctx.display->captureWindow(ctx.windowId);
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
            ocrNodes = ctx.ocrOverride(frame, ctx.windowGeometry.topLeft());
        } else if (ctx.capabilities.offlineOcrAvailable) {
            ocrNodes = runTesseractOnWindowFrame(frame, ctx.windowGeometry.topLeft(), ctx.windowId);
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
                wt.rect = ctx.windowGeometry.isValid() ? ctx.windowGeometry : frame.rect();
                augmentedTree.windows.append(wt);
            }
            if (augmentedTree.windows.isEmpty()) {
                WindowControlTree wt;
                wt.hwndHex = QStringLiteral("0x%1").arg(ctx.windowId, 0, 16);
                wt.title = ctx.windowTitle;
                wt.rect = ctx.windowGeometry.isValid() ? ctx.windowGeometry : frame.rect();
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
        frame, effectiveTree->allSensitiveRects(), ctx.windowGeometry.topLeft());
    const SomAnnotationResult som = SomAnnotator::annotate(redactedFrame, *effectiveTree, ctx.windowGeometry.topLeft());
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

    // Universal icon-button fallback: VLM returned normalized coordinates (0..1000) for an unlabeled icon
    if (vm.hasNormPoint && vm.confidence >= 0.68 && ctx.windowGeometry.isValid()
        && ctx.windowGeometry.width() >= 64 && ctx.windowGeometry.height() >= 48) {
        const int gx = std::clamp(ctx.windowGeometry.left() + (vm.xNorm * ctx.windowGeometry.width()) / 1000,
                                  ctx.windowGeometry.left() + 1, ctx.windowGeometry.right() - 1);
        const int gy = std::clamp(ctx.windowGeometry.top() + (vm.yNorm * ctx.windowGeometry.height()) / 1000,
                                  ctx.windowGeometry.top() + 1, ctx.windowGeometry.bottom() - 1);
        const QPoint pt(gx, gy);
        if (ctx.windowGeometry.contains(pt)) {
            // R9 & PrivacyGuard safety check: never click inside any destructive or sensitive leaf control rect!
            for (const auto &w : effectiveTree->windows) {
                for (const auto &c : w.controls) {
                    if (!(c.destructive || c.sensitive) || !c.rect.isValid() || !c.rect.contains(pt)) {
                        continue;
                    }
                    const bool isLargeContainer = (c.role == QLatin1String("control")
                                                   || c.role == QLatin1String("pane")
                                                   || c.role == QLatin1String("window"))
                        && c.rect.width() >= (ctx.windowGeometry.width() * 7) / 10
                        && c.rect.height() >= (ctx.windowGeometry.height() * 7) / 10;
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
    strategies.append(std::make_shared<KeyTipsStrategy>());
    strategies.append(std::make_shared<OfflineOcrStrategy>());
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

    // U4: Universal multi-level Ribbon/Menu path walking (e.g. "插入 > 表格" or "页面布局 > 页边距"):
    // When the leaf target is not visible on the current tab/screen (and KeyTips did not handle it),
    // locate & click the parent top-level tab/menu first, wait for the sub-ribbon/menu to render,
    // and then locate the leaf on the freshly revealed screen!
    if (target.targetPath.contains(QLatin1Char('>')) && ctx.display && ctx.windowId != 0) {
        const QString parentSeg = target.targetPath.section(QLatin1Char('>'), 0, 0).trimmed();
        const QString leafSeg = !target.targetName.trimmed().isEmpty()
            ? target.targetName.trimmed()
            : target.targetPath.section(QLatin1Char('>'), -1).trimmed();
        if (!parentSeg.isEmpty() && !leafSeg.isEmpty() && parentSeg.compare(leafSeg, Qt::CaseInsensitive) != 0) {
            const QStringList parentCandidates = bilingualMenuAliases(parentSeg);

            // Find parent tab via ControlTree -> Top-Ribbon OCR -> VisionSoM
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

            if (foundParent && ctx.display->activateWindow(ctx.windowId)
                && ctx.display->sendClick(parentClickPt.x(), parentClickPt.y(), 1)) {
                QThread::msleep(380);
                // Re-probe fresh OCR on the newly revealed tab/menu without stale controlTree
                LocatorContext subCtx = ctx;
                subCtx.controlTree = nullptr;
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

} // namespace wv
