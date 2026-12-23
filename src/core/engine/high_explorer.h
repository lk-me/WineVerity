#pragma once

#include "ai/ai_gateway.h"
#include "engine/case_executor.h"
#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "plan/plan_compiler.h"

#include <QJsonObject>
#include <QList>
#include <QString>

#include <functional>

namespace wv {

struct ExplorationSummary {
    bool ran = false;
    bool deepUiCrawlRan = false;
    int maxDepth = 0;
    int depthReached = 0;
    int controlsDiscovered = 0;
    int subitemsDiscovered = 0;
    int tabsExpanded = 0;
    int dropdownsExpanded = 0;
    int controlsApproved = 0;
    int authoredUiCasesCount = 0;
    int stepsProposed = 0;
    int stepsExecuted = 0;
    int stepsSkippedOrRejected = 0;
    int visionCallsUsed = 0;
    bool stoppedEarly = false;
    QString stoppedReason;
    QString exportedProfilePath;
    QString discoveredTreePath;
    QString authoredCasesPath;
    QMap<QString, int> authoredCasesByModule;
    QStringList sampleUiPaths;
    QStringList verifiedBusinessEffectCases;
    QStringList dispatchOnlyUnverifiedCases;
    QList<AiVisualFinding> visualFindings;

    QJsonObject toJson() const;
};

// Executes M2 HIGH-intensity AI-guided dynamic exploration (IP-2 / IP-3 / IP-4),
// records runtime-expanded dynamic cases separately from fixed plan coverage,
// and exports verified dynamic cases constrained to LOW-intensity replay.
class HighIntensityExplorer {
public:
    using ProgressCallback = std::function<void(int /*0..100*/, const QString &)>;

    static ExplorationSummary explore(RunSession &session,
                                      RunRecorder &recorder,
                                      const CaseExecutor &caseExecutor,
                                      AiGateway &aiGateway,
                                      ProgressCallback progressCb = {});

    // Persists dynamic runtime-expanded cases as a LOW-constrained replayable profile JSON.
    static bool exportDynamicCasesAsLowProfile(const QList<TestCaseSpec> &dynamicSpecs,
                                               const QString &baseProfileId,
                                               const QString &outputJsonPath,
                                               QString *errorOut = nullptr);
};

} // namespace wv
