#pragma once

#include "engine/run_recorder.h"
#include "engine/run_session.h"

#include <QString>

namespace wv {

enum class TakeoverOutcome {
    Completed,
    Skipped,
    TimedOut,
    Cancelled,
    Unavailable
};

struct VncTakeoverInfo {
    QString host = QStringLiteral("127.0.0.1");
    int port = 0;
    QString oneTimePassword; // Ephemeral per-takeover password; NEVER written to logs/reports
    QString displayName;
    QString loginWindowTitle;
    int timeoutMs = 180000;
};

struct VncTakeoverResult {
    TakeoverOutcome outcome = TakeoverOutcome::Unavailable;
    QString reasonCode;
    QString detail;
};

// Manages isolated localhost-only x11vnc manual login takeover (Section 5.3.2):
// pauses automated input/capture/AI, generates 0600 ephemeral password,
// cleans up x11vnc + password file on return, and re-verifies window ownership/focus.
class VncTakeoverManager {
public:
    static VncTakeoverResult performTakeover(RunSession &session,
                                             RunRecorder &recorder);
};

} // namespace wv
