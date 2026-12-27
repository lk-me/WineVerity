#pragma once

#include "ai/ai_gateway.h"
#include "engine/case_executor.h"
#include "engine/high_explorer.h"
#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "probe/control_probe.h"

#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>

namespace wv {

struct UiNavStep {
    QString name;
    QString role;
    QString className;
    QString fullPath;
    QRect lastRect;

    QJsonObject toJson() const;
};

struct DiscoveredUiElement {
    QString signature;
    QString windowTitle;
    QString name;
    QString role;
    QString className;
    QString sourceLayer;
    QString parentPath;
    QString fullPath;
    QString shortcutHint;
    QRect rect;
    int depth = 0;
    bool expandable = false;
    bool expandedDuringCrawl = false;
    QList<UiNavStep> navigationChain;

    QJsonObject toJson() const;
};

struct DeepCrawlOptions {
    int maxCrawlDepth = 6;
    int maxExpandClicks = 240;     // Safety cap on live tab/menu/dropdown expansion clicks
    int maxCrawlDurationMs = 90000;// Soft live crawl duration budget (0 = unlimited; ignored when settle=0)
    int maxAuthoredCases = 3500;   // Target capacity for Office-scale suites (>= 3000)
    int maxExecuteCases = 30;      // Live execution budget during this run (0 = catalog only)
    int postClickSettleMs = 150;   // UI settle delay after opening tab/dropdown
    bool useAiComboAugment = true; // Ask AI to synthesize cross-control workflow cases from discovered tree
    bool includeMultiDimensionVariants = true;
};

struct DeepCrawlResult {
    bool ok = false;
    bool stoppedEarly = false;
    QString stoppedReason;
    int depthReached = 0;
    int totalControlsDiscovered = 0;
    int subitemsDiscovered = 0;
    int tabsExpanded = 0;
    int dropdownsExpanded = 0;
    QList<DiscoveredUiElement> elements;
    QList<TestCaseSpec> authoredCases;      // Full cataloged post-login cases (up to maxAuthoredCases)
    QList<TestCaseSpec> executedCases;      // Subset actually executed live against the app
    QStringList verifiedBusinessEffectIds;
    QStringList dispatchOnlyUnverifiedIds;
    QMap<QString, int> authoredByModule;
    QString discoveredTreeRelPath;
    QString authoredCasesRelPath;
    QString exportedLowProfilePath;
    QList<AiVisualFinding> visualFindings;

    QJsonObject toTreeJson() const;
};

// Post-login deep hierarchical UI crawler & large-scale test case author:
// - Recursively expands visible Ribbon tabs, Win32 menus, dropdown/split buttons, and nested submenus
//   (e.g. "插入 > 表格 > 插入列") while enforcing PrivacyGuard and safe Escape unwind.
// - Automatically authors comprehensive, deduplicated, LOW-replayable TestCaseSpecs across all
//   discovered visible controls and nested sub-items (scaling cleanly to 3,000+ cases on Office suites).
// - Strictly separates authored/cataloged cases from live-executed & verified cases (never fabricates PASS).
class DeepUiCrawler {
public:
    using ProgressCallback = std::function<void(int percent, const QString &detail)>;

    static DeepCrawlResult crawlAndAuthor(RunSession &session,
                                          RunRecorder &recorder,
                                          const CaseExecutor &caseExecutor,
                                          AiGateway *aiGateway,
                                          const DeepCrawlOptions &opts = DeepCrawlOptions{},
                                          ProgressCallback onProgress = nullptr);

    // Pure deterministic case authoring over a discovered hierarchical UI element set (unit-testable & reusable)
    static QList<TestCaseSpec> authorCasesFromElements(const QList<DiscoveredUiElement> &elements,
                                                       const QString &targetPlatform,
                                                       const ActionRegistry &registry,
                                                       const QSet<QString> &reservedIds,
                                                       int maxCases,
                                                       bool includeMultiDimensionVariants,
                                                       QMap<QString, int> *byModuleOut = nullptr,
                                                       bool includeResizeVariants = true);

    static bool exportDiscoveredTreeJson(const DeepCrawlResult &result,
                                         const QString &outputPath,
                                         QString *errorOut = nullptr);

    static bool exportAuthoredCatalogJson(const QList<TestCaseSpec> &cases,
                                          const QString &baseProfileId,
                                          const QString &outputPath,
                                          QString *errorOut = nullptr);
};

} // namespace wv
