#pragma once

#include "probe/control_probe.h"

#include <QString>
#include <QStringList>

namespace wv {

class AiGateway;
class RunRecorder;
class RunSession;

struct WorkspaceBootstrapResult {
    bool reachedInteractiveWorkspace = false;
    bool documentWorkspaceReady = false;
    bool dismissedOptionalOverlay = false;
    bool mandatoryLoginGateDetected = false;
    int transitionsPerformed = 0;
    QString finalWindowTitle;
    QStringList visibleLabels;          // Deduplicated safe interactive labels visible in live workspace
    ControlTreeSnapshot finalControlTree;
    QString summary;
};

// U2: Universal Workspace Bootstrapper.
// Generically navigates newly launched desktop apps past optional welcome/QR-login overlays,
// Start/Hub launchers (e.g., WPS "+ 新建 -> 文字/表格", MS Office Start Screen, LibreOffice Start Center,
// unknown app onboarding wizards) into the real interactive workspace — using local OCR, Win32 controls,
// and (when available & non-sensitive) VLM SoM guidance, without hardcoding any single vendor's UI.
class WorkspaceBootstrap {
public:
    static WorkspaceBootstrapResult enterInteractiveWorkspace(RunSession &session,
                                                              RunRecorder &recorder,
                                                              AiGateway *aiGateway = nullptr);
};

} // namespace wv
