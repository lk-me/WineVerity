#pragma once

#include "ai/ai_gateway.h"
#include "display/display_driver.h"
#include "probe/control_probe.h"
#include "report/result_aggregator.h"

#include <QImage>
#include <QRect>
#include <atomic>
#include <functional>
#include <memory>

namespace wv {

class IReportStorage;
enum class TakeoverOutcome;
struct VncTakeoverInfo;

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
    using AiTransportFactory = std::function<std::shared_ptr<IAiTransport>()>;
    using ControlProbeFactory = std::function<IControlProbe *()>;
    using TakeoverCallback = std::function<TakeoverOutcome(const VncTakeoverInfo &)>;

    QString inputPath;
    QString entryId;              // optional when package has single valid entry
    QString explicitProfileId;    // optional domain profile override
    QString profilesDir;
    QString reportBaseDir;
    Intensity intensity = Intensity::Low;
    bool aiEnabled = false;
    QString aiModel;
    AiConfig aiConfig;                               // M2 AI endpoint/model/budget settings
    QString exportDynamicProfilePath;                // optional path to export HIGH exploration cases as LOW profile
    QString loginStrategy = QStringLiteral("skip");  // "skip" | "manual_takeover" | "interactive"
    int vncTakeoverTimeoutMs = 180000;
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
    AiTransportFactory aiTransportFactory;           // optional injectable AI transport (defaults to HttpAiTransport)
    ControlProbeFactory controlProbeFactory;         // optional injectable Win32/MSAA control probe
    TakeoverCallback takeoverCallback;               // optional VNC manual login takeover handler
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
