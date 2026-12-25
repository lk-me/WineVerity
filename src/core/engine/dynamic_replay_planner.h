#pragma once

#include "plan/plan_compiler.h"

#include <QList>
#include <QString>

namespace wv {

// Phase-2 dynamic catalog replay planning shared by GUI and CLI:
//  - loads replay_bundle/authored_ui_cases.json,
//  - backfills Phase-1 recorded geometry (recorded_rect) from replay_bundle/discovered_ui_tree.json,
//  - applies an honest catalog quality gate (OCR noise / status-bar text / off-screen targets are not
//    real clickable controls) and reports every exclusion count,
//  - selects up to N cases in a stable priority order.
struct DynamicReplayPlanStats {
    int catalogTotal = 0;
    int excludedOcrNoise = 0;
    int excludedStatusText = 0;
    int excludedOffscreen = 0;
    int replayable = 0;
    int selected = 0;
    int recordedRectsBackfilled = 0;
    int stepsWithRecordedRect = 0;
    int clickStepsTotal = 0;

    int excludedTotal() const { return excludedOcrNoise + excludedStatusText + excludedOffscreen; }
    QString summaryZh() const;
    QString summaryEn() const;
};

class DynamicReplayPlanner {
public:
    static bool loadCatalogFromReportDir(const QString &reportDir, QList<TestCaseSpec> *out, QString *errorOut = nullptr);

    // Adds recorded_rect to click steps missing it, matched by sanitized target_path (then unique target_name).
    static int backfillRecordedRects(QList<TestCaseSpec> &cases, const QString &discoveredTreeJsonPath);

    // Non-actionable passive text such as "452.2k/0 字节", "100%", "1280 x 800 像素".
    static bool isNonActionableStatusText(const QString &label);

    static QList<TestCaseSpec> selectForReplay(const QList<TestCaseSpec> &catalog,
                                               int maxCount,
                                               DynamicReplayPlanStats *statsOut = nullptr);
};

} // namespace wv
