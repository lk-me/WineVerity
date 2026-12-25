#pragma once

#include "probe/capability_probe.h"
#include "probe/control_probe.h"

#include <QImage>
#include <QJsonObject>
#include <QList>
#include <QPoint>
#include <QRect>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>

namespace wv {

class AiGateway;
class IDisplayDriver;
class RunRecorder;
class RunSession;

struct LocatorTarget {
    QString targetName;
    QString targetRole;
    QString targetClass;
    QString targetPath;
    QString preferredLocator;   // Optional replay hint: prefer same strategy first
    QString officeVersionHint;  // Optional version check for KeyTips map
    QString uiLanguageHint;     // Optional UI language check for KeyTips map (e.g. "zh_CN", "en_US")
    QRect recordedRect;         // Optional screen rect where Phase-1 crawl observed this control (verified by OCR before use)
};

struct LocatorMatch {
    bool ok = false;
    bool executedDirectly = false; // True for KeyTips accelerator (keys already dispatched & step-verified)
    bool verified = false;         // True when observable effect/OCR verification succeeded
    bool unverified = false;       // True when action was dispatched (e.g. KeyTips Alt) but unverified -> DISPATCHED_UNVERIFIED
    bool ambiguous = false;        // R9 hard block: multiple matches -> CLICK_TARGET_AMBIGUOUS (0 clicks)
    bool destructive = false;      // R9 hard block: destructive control -> CLICK_TARGET_DESTRUCTIVE
    QString strategyUsed;          // "win32_control_tree" | "keytips_accelerator" | "offline_ocr" | "vision_som"
    double confidence = 0.0;       // Dynamic confidence in [0.0, 0.99]; KeyTips is NEVER hardcoded 1.0!
    QPoint clickPoint;
    QRect bounds;
    ControlNode matchedControl;
    QString reasonCode;
    QString detail;
    QStringList triedStrategies;
    QStringList keytipStepLogs;
};

using OcrFrameCallback = std::function<QList<ControlNode>(const QImage &frame, const QPoint &winOrigin)>;
using LiveProbeCallback = std::function<ControlTreeSnapshot()>;

struct LocatorContext {
    IDisplayDriver *display = nullptr;
    quint64 windowId = 0;
    QRect windowGeometry;
    QString windowTitle;
    const ControlTreeSnapshot *controlTree = nullptr;
    QJsonObject keytipsMap;
    CapabilityReport capabilities;
    AiGateway *aiGateway = nullptr;
    const std::atomic<bool> *cancelFlag = nullptr;
    OcrFrameCallback ocrOverride; // Optional deterministic OCR hook for unit tests
    LiveProbeCallback liveProbeCallback; // Optional live re-probe hook after parent menu expansion
};

class ILocatorStrategy {
public:
    virtual ~ILocatorStrategy() = default;
    virtual QString name() const = 0;
    virtual LocatorMatch locate(const LocatorTarget &target, const LocatorContext &ctx) = 0;
};

class LocatorChain {
public:
    // Executes ordered strategies:
    //   win32_control_tree -> keytips_accelerator -> offline_ocr -> vision_som
    // Moves target.preferredLocator to the front when set (for consistent replay).
    // Short-circuits immediately on R9 ambiguous/destructive hits.
    static LocatorMatch locate(const LocatorTarget &target, const LocatorContext &ctx);

    // Individual strategy helpers exposed for targeted testing and diagnostics
    static LocatorMatch locateViaControlTree(const LocatorTarget &target, const LocatorContext &ctx);
    static LocatorMatch locateViaKeyTips(const LocatorTarget &target, const LocatorContext &ctx);
    static LocatorMatch locateViaOfflineOcr(const LocatorTarget &target, const LocatorContext &ctx);
    static LocatorMatch locateViaVisionSom(const LocatorTarget &target, const LocatorContext &ctx);
    // Phase-1 recorded geometry anchor: OCR-reads ONLY the recorded rect region and clicks it when the
    // live text fuzzily matches the target label (never clicks the recorded coordinate unverified).
    static LocatorMatch locateViaRecordedAnchor(const LocatorTarget &target, const LocatorContext &ctx);
    // Last-resort deterministic fallback (after vision) for targets with Phase-1 recorded geometry when OCR on the
    // app's rendering is too weak: requires visible non-blank content at the recorded rect and, for sub-menu items,
    // an open popup covering that point. Marked verified=false (low confidence) so reports show it is geometry-based.
    static LocatorMatch locateViaRecordedGeometry(const LocatorTarget &target, const LocatorContext &ctx);

    // Normalized label similarity in [0,1] (mnemonic/shortcut stripped; containment counts as 1.0).
    static double labelSimilarity(const QString &expected, const QString &observed);

    // Helper: validates whether keytips_map matches requested office version / UI language
    static bool isKeyTipsMapCompatible(const QJsonObject &keytipsMap,
                                       const QString &officeVersionHint,
                                       const QString &uiLanguageHint,
                                       QString *mismatchReasonOut = nullptr);

    // Removes crawler-internal synthetic container segments ("顶部选项卡", "弹出菜单", "功能区", ...)
    // from a '>' path so only real on-screen labels remain (e.g. "顶部选项卡 > 编辑 > 弹出菜单 > 拷贝" -> "编辑 > 拷贝").
    static QString sanitizeSyntheticPath(const QString &path);
    static bool isSyntheticContainerSegment(const QString &segment);

    // True when a locator failure was caused by AI/vision budget exhaustion or AI transport timeout
    // (framework resource limits), NOT by the target genuinely being absent from the screen.
    static bool isTransientLocatorResourceFailure(const QString &detail);

    // Heuristic for OCR fragments that are not real controls (shortcut columns like "CtrhC"/"Ctrl+O",
    // single glyphs, pure digits/punctuation). Only applied to OCR-sourced labels.
    static bool isLikelyOcrNoiseLabel(const QString &label);
};

} // namespace wv
