#pragma once

#include "display/display_driver.h"
#include "report/result_aggregator.h"

#include <QImage>
#include <QRect>
#include <atomic>
#include <functional>

namespace wv {

class IReportStorage;

struct HudEvent {
    QString caseId;
    QString caption;
    QRect highlightRect;
    bool isClick = false;
};

struct RunProgressCallbacks {
    std::function<void(const QString &stage, const QString &detail)> onStage;
    std::function<void(const CaseResult &cr)> onCaseUpdated;
    std::function<void(const QImage &frame, const HudEvent &hud)> onFrame;
};

struct RunOptions {
    QString inputPath;
    QString entryId;              // optional when package has single valid entry
    QString explicitProfileId;    // optional domain profile override
    QString profilesDir;
    QString reportBaseDir;
    Intensity intensity = Intensity::Low;
    bool aiEnabled = false;
    QString aiModel;
    QString loginStrategy = QStringLiteral("skip");
    bool retainSandbox = false;
    bool verifySecondLaunch = false;
    QString exitAction = QStringLiteral("wm_close"); // "wm_close" or "return_key"
    QStringList fileArgs;                            // expanded into %f/%F
    int readyTimeoutMsOverride = 0;                  // 0 -> use profile threshold
    int gracefulExitTimeoutMsOverride = 0;           // 0 -> use profile threshold
    int steadySampleMsOverride = 0;                  // 0 -> default 4000ms
    bool simulateIsolationUnavailable = false;       // for A03 preflight acceptance test
    bool disableProcessTelemetry = false;            // for B02 visual-only driver capability boundary test
    std::atomic<bool> *cancelFlag = nullptr;
    IReportStorage *reportStorage = nullptr;         // optional injectable report storage for deterministic G3 failure tests
    RunProgressCallbacks callbacks;
};

struct RunOutcome {
    RunResult result;
    QString reportDir;
    bool published = false;
    QString publishError;
    QString sandboxRootPath; // populated for debugging / A01 verification when retained
};

class TestRunner {
public:
    using DisplayFactory = std::function<IDisplayDriver *(const QString &workDir)>;

    explicit TestRunner(DisplayFactory displayFactory);

    RunOutcome run(const RunOptions &opts);

private:
    DisplayFactory m_displayFactory;
};

} // namespace wv
