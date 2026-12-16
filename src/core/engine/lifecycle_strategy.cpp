#include "engine/lifecycle_strategy.h"

#include "engine/gui_lifecycle.h"
#include "engine/ui_actions.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QThread>

#include <algorithm>
#include <csignal>

namespace wv {

namespace {

int countAliveBusinessProcs(const RunSession &session, QStringList *namesOut = nullptr) {
    if (namesOut) namesOut->clear();
    int biz = 0;
    const auto procs = session.telemetry().scanTaskProcesses();
    for (const auto &p : procs) {
        if (p.role == ProcessRole::Business && p.state != 'Z') {
            biz += 1;
            if (namesOut && !namesOut->contains(p.comm)) {
                namesOut->append(p.comm);
            }
        }
    }
    return biz;
}

void removeDisplayCaps(QStringList *caps) {
    if (!caps) return;
    caps->removeAll(QStringLiteral("display_capture"));
    caps->removeAll(QStringLiteral("window_match"));
    caps->removeAll(QStringLiteral("window_control"));
    caps->removeAll(QStringLiteral("window_ping"));
    if (!caps->contains(QStringLiteral("process_monitor"))) {
        caps->append(QStringLiteral("process_monitor"));
    }
}

} // namespace

void LifecycleStrategy::adaptBaselineForLifecycle(TestPlan *plan) {
    if (!plan || plan->lifecycle == LifecycleType::Gui) {
        return;
    }

    for (TestCaseSpec &c : plan->cases) {
        if (plan->lifecycle == LifecycleType::Service) {
            if (c.caseId == QLatin1String("BASE-02")
                || c.caseId == QLatin1String("BASE-05")
                || c.caseId == QLatin1String("BASE-06")) {
                removeDisplayCaps(&c.requiresCaps);
            }
        } else if (plan->lifecycle == LifecycleType::Cli) {
            if (c.caseId == QLatin1String("BASE-02") || c.caseId == QLatin1String("BASE-06")) {
                removeDisplayCaps(&c.requiresCaps);
            }
        } else if (plan->lifecycle == LifecycleType::Tray) {
            if (c.caseId == QLatin1String("BASE-05")) {
                c.requiresCaps.removeAll(QStringLiteral("window_ping"));
                if (!c.requiresCaps.contains(QStringLiteral("process_monitor"))) {
                    c.requiresCaps.append(QStringLiteral("process_monitor"));
                }
            }
            if (c.caseId == QLatin1String("BASE-06")) {
                c.requiresCaps.removeAll(QStringLiteral("window_control"));
                if (!c.requiresCaps.contains(QStringLiteral("process_monitor"))) {
                    c.requiresCaps.append(QStringLiteral("process_monitor"));
                }
            }
        }
    }
}

bool LifecycleStrategy::requiresDisplayDriver(LifecycleType lifecycle) {
    return lifecycle == LifecycleType::Gui || lifecycle == LifecycleType::Tray;
}

StepResult LifecycleStrategy::waitBusinessReady(const StepSpec &step,
                                                StepExecutionContext &ctx,
                                                RunSession &session,
                                                RunRecorder &recorder) {
    const LifecycleType lc = session.result().plan.lifecycle;
    if (lc == LifecycleType::Gui) {
        return GuiLifecycle::waitBusinessReady(step, ctx, session, recorder);
    }

    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    QElapsedTimer t;
    t.start();

    const int timeoutMs = session.resolvedReadyTimeoutMs(step.params.value(QLatin1String("timeout_ms")).toInt(30000));

    if (lc == LifecycleType::Cli) {
        sr.expected = QStringLiteral("CLI process finishes cleanly within %1 ms").arg(timeoutMs);
        QProcess &proc = session.appProcess();
        while (t.elapsed() < timeoutMs) {
            if (session.isCancelled()) {
                session.result().runStatus = RunStatus::Cancelled;
                sr.durationMs = t.elapsed();
                sr.outcome = StepOutcome::Cancelled;
                sr.reasonCode = QStringLiteral("CANCELLED");
                sr.observed = QStringLiteral("Cancelled while waiting for CLI completion");
                return sr;
            }
            if (proc.waitForFinished(100) || proc.state() == QProcess::NotRunning) {
                break;
            }
        }
        const QByteArray outBytes = proc.readAllStandardOutput();
        const QByteArray errBytes = proc.readAllStandardError();
        const QString assetsDir = session.outcome().reportDir + QStringLiteral("/assets");
        QDir().mkpath(assetsDir);
        const QString outPath = assetsDir + QStringLiteral("/cli_stdout.log");
        const QString errPath = assetsDir + QStringLiteral("/cli_stderr.log");
        {
            QFile f(outPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(outBytes);
        }
        {
            QFile f(errPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) f.write(errBytes);
        }
        session.cliStdoutPath = QStringLiteral("assets/cli_stdout.log");
        session.cliStderrPath = QStringLiteral("assets/cli_stderr.log");
        ctx.caseEvidence.append(session.cliStdoutPath);
        ctx.caseEvidence.append(session.cliStderrPath);

        if (proc.state() != QProcess::NotRunning) {
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("CLI_TIMEOUT");
            sr.observed = QStringLiteral("CLI process did not exit within %1 ms").arg(timeoutMs);
            return sr;
        }
        session.cliFinished = true;
        session.cliExitCode = (proc.exitStatus() == QProcess::NormalExit) ? proc.exitCode() : -1;
        session.result().telemetry.firstReadyMs = session.launchAttemptTimer.isValid()
            ? session.launchAttemptTimer.elapsed()
            : t.elapsed();
        session.satisfiedPreconditions.insert(QStringLiteral("APP_BUSINESS_READY"));
        sr.durationMs = t.elapsed();
        sr.outcome = StepOutcome::Pass;
        sr.observed = QStringLiteral("CLI process completed in %1 ms (exit_code=%2, stdout=%3B, stderr=%4B)")
                          .arg(t.elapsed())
                          .arg(session.cliExitCode)
                          .arg(outBytes.size())
                          .arg(errBytes.size());
        return sr;
    }

    // TRAY or SERVICE lifecycle
    if (lc == LifecycleType::Tray && session.display() && session.displayStarted) {
        // Probe briefly for a main window first (tray apps often show a config/main window initially)
        StepSpec probeStep = step;
        probeStep.params.insert(QStringLiteral("timeout_ms"), std::min(timeoutMs, 2500));
        const StepResult guiProbe = GuiLifecycle::waitBusinessReady(probeStep, ctx, session, recorder);
        if (guiProbe.outcome == StepOutcome::Pass || guiProbe.outcome == StepOutcome::Cancelled) {
            return guiProbe;
        }
    }

    sr.expected = QStringLiteral("%1 business process stays stably alive (>=1000 ms)").arg(toString(lc));
    QElapsedTimer stableTimer;
    bool seenAlive = false;
    QStringList names;
    while (t.elapsed() < timeoutMs) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.durationMs = t.elapsed();
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled while waiting for %1 process readiness").arg(toString(lc));
            return sr;
        }
        const int alive = countAliveBusinessProcs(session, &names);
        if (alive > 0) {
            if (!seenAlive) {
                seenAlive = true;
                stableTimer.start();
            } else if (stableTimer.elapsed() >= 1000) {
                session.trayOrServiceResidentReady = true;
                session.result().telemetry.firstReadyMs = session.launchAttemptTimer.isValid()
                    ? session.launchAttemptTimer.elapsed()
                    : t.elapsed();
                for (const QString &n : names) {
                    if (!session.result().telemetry.observedBusinessProcesses.contains(n)) {
                        session.result().telemetry.observedBusinessProcesses.append(n);
                    }
                }
                session.satisfiedPreconditions.insert(QStringLiteral("APP_BUSINESS_READY"));
                sr.durationMs = t.elapsed();
                sr.outcome = StepOutcome::Pass;
                sr.observed = QStringLiteral("%1 resident process ready (%2 proc(s): %3)")
                                  .arg(toString(lc))
                                  .arg(alive)
                                  .arg(names.join(QStringLiteral(", ")));
                return sr;
            }
        } else {
            seenAlive = false;
            if (session.appProcess().state() == QProcess::NotRunning && t.elapsed() >= 1200) {
                sr.durationMs = t.elapsed();
                sr.outcome = StepOutcome::Fail;
                sr.reasonCode = QStringLiteral("PROCESS_EXITED_EARLY");
                sr.observed = QStringLiteral("%1 process exited before becoming stably resident (exit_code=%2)")
                                  .arg(toString(lc))
                                  .arg(session.appProcess().exitCode());
                return sr;
            }
        }
        QThread::msleep(120);
    }

    sr.durationMs = t.elapsed();
    sr.outcome = StepOutcome::Fail;
    sr.reasonCode = QStringLiteral("READY_TIMEOUT");
    sr.observed = QStringLiteral("No stably resident %1 business process observed within %2 ms")
                      .arg(toString(lc))
                      .arg(timeoutMs);
    return sr;
}

StepResult LifecycleStrategy::assertBusinessReady(const StepSpec &step,
                                                  StepExecutionContext &ctx,
                                                  RunSession &session,
                                                  RunRecorder &recorder) {
    const LifecycleType lc = session.result().plan.lifecycle;
    if (lc == LifecycleType::Gui || (lc == LifecycleType::Tray && session.mainWindowReady)) {
        return GuiLifecycle::assertWindowReady(step, ctx, session, recorder);
    }

    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;
    sr.assertionExecuted = true;

    if (lc == LifecycleType::Cli) {
        sr.expected = QStringLiteral("CLI process exited cleanly with exit_code == 0");
        if (!session.cliFinished) {
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("CLI_NOT_FINISHED");
            sr.observed = QStringLiteral("CLI process did not finish");
            return sr;
        }
        if (session.cliExitCode != 0) {
            sr.outcome = StepOutcome::Fail;
            sr.reasonCode = QStringLiteral("CLI_NONZERO_EXIT");
            sr.observed = QStringLiteral("CLI exited with non-zero code %1").arg(session.cliExitCode);
            return sr;
        }
        sr.outcome = StepOutcome::Pass;
        sr.observed = QStringLiteral("CLI exited with code 0");
        return sr;
    }

    sr.expected = QStringLiteral("%1 resident business process remains alive").arg(toString(lc));
    QStringList names;
    const int alive = countAliveBusinessProcs(session, &names);
    if (!session.trayOrServiceResidentReady || alive <= 0) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("SERVICE_NOT_READY");
        sr.observed = QStringLiteral("%1 resident readiness failed (alive_business_procs=%2)")
                          .arg(toString(lc))
                          .arg(alive);
        return sr;
    }
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("%1 readiness confirmed (%2 live business proc(s): %3)")
                      .arg(toString(lc))
                      .arg(alive)
                      .arg(names.join(QStringLiteral(", ")));
    return sr;
}

StepResult LifecycleStrategy::assertResponsive(const StepSpec &step,
                                               StepExecutionContext &ctx,
                                               RunSession &session,
                                               RunRecorder &recorder) {
    const LifecycleType lc = session.result().plan.lifecycle;
    if (lc == LifecycleType::Gui || (lc == LifecycleType::Tray && session.mainWindowReady)) {
        return UiActions::assertWindowResponsive(step, ctx, session, recorder);
    }

    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    sr.isAssertion = true;
    sr.assertionExecuted = true;
    sr.expected = QStringLiteral("%1 business process alive and non-zombie").arg(toString(lc));

    QStringList names;
    const int alive = countAliveBusinessProcs(session, &names);
    if (alive <= 0) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("SERVICE_UNRESPONSIVE_EXITED");
        sr.observed = QStringLiteral("No live %1 business process remained during responsiveness check")
                          .arg(toString(lc));
        return sr;
    }
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("%1 service alive (%2 proc(s): %3, window_ping=not_applicable)")
                      .arg(toString(lc))
                      .arg(alive)
                      .arg(names.join(QStringLiteral(", ")));
    return sr;
}

StepResult LifecycleStrategy::requestGracefulExit(const StepSpec &step,
                                                  StepExecutionContext &ctx,
                                                  RunSession &session,
                                                  RunRecorder &recorder) {
    const LifecycleType lc = session.result().plan.lifecycle;
    if (lc == LifecycleType::Gui || (lc == LifecycleType::Tray && session.mainWindowReady)) {
        return GuiLifecycle::requestGracefulExit(step, ctx, session, recorder);
    }

    StepResult sr;
    sr.stepId = step.id;
    sr.action = step.action;
    ctx.gracefulExitDispatched = true;

    if (lc == LifecycleType::Cli && session.cliFinished) {
        sr.expected = QStringLiteral("CLI process already exited cleanly");
        sr.outcome = StepOutcome::Pass;
        sr.observed = QStringLiteral("CLI already exited (exit_code=%1)").arg(session.cliExitCode);
        return sr;
    }

    sr.expected = QStringLiteral("Send SIGTERM to %1 task processes for graceful shutdown").arg(toString(lc));
    int signaled = 0;
    const auto procs = session.telemetry().scanTaskProcesses();
    for (const auto &p : procs) {
        if (p.role == ProcessRole::Business && p.pid > 1) {
            if (::kill(static_cast<pid_t>(p.pid), SIGTERM) == 0) {
                signaled += 1;
            }
        }
    }
    if (session.appProcess().state() != QProcess::NotRunning) {
        session.appProcess().terminate();
    }
    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Dispatched SIGTERM to %1 %2 business process(es)")
                      .arg(signaled)
                      .arg(toString(lc));
    return sr;
}

} // namespace wv
