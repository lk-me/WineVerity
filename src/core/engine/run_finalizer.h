#pragma once

#include "engine/run_recorder.h"
#include "engine/run_session.h"

namespace wv {

// Single idempotent finalizer covering normal, blocked, cancelled, and I/O-error exits.
// Guarantees at-most-once evidence archiving, resource reclamation, aggregation, and publish.
class RunFinalizer {
public:
    RunFinalizer(RunSession &session, RunRecorder &recorder);

    RunOutcome finish(bool attemptPublish = true);

    int publishAttemptCount() const { return m_publishAttempts; }

private:
    RunSession &m_session;
    RunRecorder &m_recorder;
    int m_publishAttempts = 0;
};

} // namespace wv
