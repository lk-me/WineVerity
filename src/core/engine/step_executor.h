#pragma once

#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "engine/step_result.h"
#include "plan/plan_compiler.h"

#include <QHash>
#include <QImage>
#include <QString>
#include <QStringList>

#include <functional>

namespace wv {

// Ephemeral per-case execution state; destroyed when a case finishes so
// screenshots/bindings/roundtrip observations can NEVER leak across cases.
struct StepExecutionContext {
    QString caseId;
    bool requiredCase = true;
    const TestCaseSpec *currentCase = nullptr;
    QHash<QString, QImage> boundFrames;
    QHash<QString, QString> boundStrings;
    QHash<QString, QRect> boundRects;
    QString activeDocumentPath;
    QString lastDocumentFilename;
    bool closeAndReopenExecuted = false;
    bool documentClosedObserved = false;
    bool closedBufferCleared = false;
    bool documentReopenedObserved = false;
    bool reopenedTargetMismatch = false;
    QImage postCloseFrame;
    QString postCloseTitle;
    QString postReopenTitle;
    double reopenFrameDiffRatio = -1.0;
    bool observedMenuOpened = false;
    bool observedMenuClosedAfterOpen = false;
    bool gracefulExitDispatched = false;
    bool hadInteractiveAction = false;
    bool hadObservableBusinessEffect = false;
    bool hadNonLivenessAssertion = false;
    bool hadVisualBaselineAssertion = false;
    bool hadBusinessAssertionVerified = false;
    QString crashBacktrace;
    QString lastLocatorUsed;
    double lastLocatorConfidence = 0.0;
    QStringList caseEvidence;
};

// Dispatches frozen StepSpec actions to registered handlers using the session's
// ActionRegistry snapshot. Handlers never directly append CaseResults or Defects.
class StepExecutor {
public:
    using Handler = std::function<StepResult(const StepSpec &step,
                                             StepExecutionContext &ctx,
                                             RunSession &session,
                                             RunRecorder &recorder)>;

    StepExecutor() = default;

    void registerHandler(const QString &actionName, Handler handler);
    bool hasHandler(const QString &actionName) const;
    QStringList registeredActions() const { return m_handlers.keys(); }

    StepResult execute(const StepSpec &step,
                       StepExecutionContext &ctx,
                       RunSession &session,
                       RunRecorder &recorder) const;

    static StepExecutor createDefault();

private:
    QHash<QString, Handler> m_handlers;
};

} // namespace wv
