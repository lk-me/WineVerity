#pragma once

#include "ai/ai_gateway.h"
#include "model/types.h"
#include "parity/parity_comparator.h"
#include "report/result_aggregator.h"
#include "windows/windows_target_adapter.h"

#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>

namespace wv {

struct WindowsReplayOptions {
    QString sourceWineReportDir;
    QString outputReportBaseDir;
    QString compareOutputDir;          // Optional: auto-run ParityComparator(Wine vs Windows) into this dir
    QString localPayloadPath;          // Optional: verify SHA-256 against source payload_locator.json
    bool allowPayloadMismatch = false; // Default false: refuse mismatched SHA-256 same-version replay
    bool revertSnapshotBeforeRun = false;
    bool launchGuestAppBeforeRun = false;
    QStringList selectedCaseIds;       // Optional subset of case IDs to focus comparison on
    WindowsTargetConfig targetConfig;
    AiGateway *aiGateway = nullptr;    // Optional: enables IP-5 cross-platform diff analysis
    std::atomic<bool> *cancelFlag = nullptr;
    std::function<void(int pct, const QString &stage, const QString &msg)> progressCallback;
};

struct WindowsReplayOutcome {
    bool ok = false;
    QString errorMessage;
    QString payloadVerificationStatus; // "verified_local_source" | "preinstalled_on_guest" | "sha256_mismatch" | "missing_source"
    WindowsCapabilities capabilities;
    QString windowsReportDir;
    RunResult windowsResult;
    bool comparisonExecuted = false;
    QString comparisonDir;
    ComparisonReport comparisonReport;
};

// M3 Windows cross-platform replay runner (ARCHITECTURE.md §4.7):
// Replays a Wine run's frozen plan against a live Windows target (DirectVNC / QEMU / VirtualBox / VMware),
// writes an independent Schema 0.3 report without mutating the original Wine report,
// and optionally generates a Wine-vs-Windows ParityComparator report (+ IP-5 advisory AI diff).
class WindowsReplayRunner {
public:
    static WindowsReplayOutcome run(const WindowsReplayOptions &opts,
                                    IWindowsTargetAdapter *injectedAdapter = nullptr);
};

} // namespace wv
