#include "engine/high_explorer.h"

#include "ai/privacy_guard.h"
#include "probe/control_probe.h"
#include "probe/som_annotator.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

namespace wv {

QJsonObject ExplorationSummary::toJson() const {
    QJsonArray findingsArr;
    for (const auto &f : visualFindings) findingsArr.append(f.toJson());
    return QJsonObject{
        {"ran", ran},
        {"max_depth", maxDepth},
        {"depth_reached", depthReached},
        {"controls_discovered", controlsDiscovered},
        {"controls_approved", controlsApproved},
        {"steps_proposed", stepsProposed},
        {"steps_executed", stepsExecuted},
        {"steps_skipped_or_rejected", stepsSkippedOrRejected},
        {"vision_calls_used", visionCallsUsed},
        {"stopped_early", stoppedEarly},
        {"stopped_reason", stoppedReason},
        {"exported_profile_path", exportedProfilePath},
        {"visual_findings", findingsArr},
    };
}

ExplorationSummary HighIntensityExplorer::explore(RunSession &session,
                                                  RunRecorder &recorder,
                                                  const CaseExecutor &caseExecutor,
                                                  AiGateway &aiGateway) {
    ExplorationSummary summary;
    summary.ran = true;
    summary.maxDepth = aiGateway.config().maxExploreDepth;

    IDisplayDriver *display = session.display();
    if (!display || !session.mainWindowReady || session.mainWindow.windowId == 0) {
        summary.stoppedEarly = true;
        summary.stoppedReason = QStringLiteral("NO_MAIN_WINDOW");
        return summary;
    }

    IControlProbe *probe = session.controlProbe();
    if (!probe || !probe->isAvailable()) {
        summary.stoppedEarly = true;
        summary.stoppedReason = QStringLiteral("CONTROL_PROBE_UNAVAILABLE");
        recorder.recordWarning(QStringLiteral("HIGH exploration stopped: Win32 control probe unavailable"));
        return summary;
    }

    QList<TestCaseSpec> executedSpecs;
    QStringList historySummary;
    const QString scopeKey = QStringLiteral("%1:%2")
                                 .arg(session.result().manifest.inputSha256.left(12),
                                      session.result().entryId);

    const int maxSteps = std::max(1, aiGateway.config().maxDynamicCases);
    for (int depth = 1; depth <= aiGateway.config().maxExploreDepth && executedSpecs.size() < maxSteps; ++depth) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            summary.stoppedEarly = true;
            summary.stoppedReason = QStringLiteral("CANCELLED");
            break;
        }
        if (aiGateway.isVisionBudgetExhausted()) {
            summary.stoppedEarly = true;
            summary.stoppedReason = QStringLiteral("AI_BUDGET_EXHAUSTED");
            recorder.recordWarning(QStringLiteral("HIGH exploration stopped: AI vision call budget exhausted"));
            break;
        }

        const quint64 activeId = display->activeWindow();
        if (activeId != 0 && activeId != session.mainWindow.windowId) {
            // Check IP-3 popup classification before deciding whether to dismiss or stop
            QString popTitle;
            for (const auto &w : display->listWindows()) {
                if (w.windowId == activeId) { popTitle = w.title; break; }
            }
            const ControlTreeSnapshot popTree = probe->probe(session, 5000);
            const AiPopupDecision dec = aiGateway.classifyPopup(popTitle, {}, &popTree, session.options().cancelFlag);
            if (dec.ok && dec.allowAutoDismiss) {
                const QStringList dismissKeys = (dec.dismissAction == QLatin1String("return"))
                    ? QStringList{QStringLiteral("Return")}
                    : QStringList{QStringLiteral("Escape")};
                (void)display->sendKeyCombo(dismissKeys, activeId, session.options().cancelFlag);
                recorder.recordEvent(QStringLiteral("explore"), {}, {}, QStringLiteral("POPUP_DISMISSED"),
                                     QStringLiteral("SAFE_ONBOARDING"), dec.explanation);
            } else {
                summary.stoppedEarly = true;
                summary.stoppedReason = dec.reasonCode.isEmpty() ? QStringLiteral("FOCUS_LOST_OR_SENSITIVE_POPUP") : dec.reasonCode;
                recorder.recordWarning(QStringLiteral("HIGH exploration stopped on popup '%1': %2")
                                           .arg(popTitle, summary.stoppedReason));
                break;
            }
        }

        const ControlTreeSnapshot tree = probe->probe(session, 8000);
        if (!tree.valid) {
            summary.stoppedEarly = true;
            summary.stoppedReason = QStringLiteral("CONTROL_PROBE_FAILED");
            recorder.recordWarning(QStringLiteral("HIGH exploration stopped: %1").arg(tree.error));
            break;
        }

        const PrivacyCheckResult priv = PrivacyGuard::checkScreenContext(session.mainWindow.title, &tree);
        if (!priv.safeToSend) {
            summary.stoppedEarly = true;
            summary.stoppedReason = QStringLiteral("PRIVACY_BLOCKED");
            recorder.recordWarning(QStringLiteral("HIGH exploration halted on sensitive UI: %1").arg(priv.blockReason));
            break;
        }

        const QImage rawFrame = display->captureWindow(session.mainWindow.windowId);
        if (rawFrame.isNull()) {
            summary.stoppedEarly = true;
            summary.stoppedReason = QStringLiteral("DISPLAY_CAPTURE_FAILED");
            break;
        }

        QPoint frameOrigin = session.mainWindow.geometry.topLeft();
        for (const WindowInfo &w : display->listWindows()) {
            if (w.windowId == session.mainWindow.windowId && w.geometry.isValid()) {
                session.mainWindow.geometry = w.geometry;
                frameOrigin = w.geometry.topLeft();
                break;
            }
        }
        const SomAnnotationResult som = SomAnnotator::annotate(rawFrame, tree, frameOrigin);
        int discoveredHere = 0;
        for (const auto &w : tree.windows) discoveredHere += w.controls.size();
        summary.controlsDiscovered = std::max(summary.controlsDiscovered, discoveredHere);
        summary.controlsApproved = std::max(summary.controlsApproved, som.totalMarkedControls);
        summary.depthReached = depth;

        const QString somEv = recorder.saveScreenshot(
            QStringLiteral("explore_depth%1_som").arg(depth), som.annotatedImage);
        Q_UNUSED(somEv);

        const AiExploreProposal prop = aiGateway.proposeExplorationStep(
            som.annotatedImage, session.mainWindow.title, tree, som.markToControl,
            historySummary, depth, scopeKey, session.options().cancelFlag);
        summary.visionCallsUsed = aiGateway.visionCallsUsed();

        if (!prop.ok) {
            if (prop.reasonCode == QLatin1String("AI_BUDGET_EXHAUSTED")
                || prop.reasonCode == QLatin1String("AI_UNAVAILABLE")
                || prop.reasonCode == QLatin1String("AI_TIMEOUT")
                || prop.reasonCode == QLatin1String("AI_HTTP_ERROR")
                || prop.reasonCode == QLatin1String("PRIVACY_BLOCKED")
                || prop.reasonCode == QLatin1String("CANCELLED")) {
                summary.stoppedEarly = true;
                summary.stoppedReason = prop.reasonCode;
                recorder.recordWarning(QStringLiteral("HIGH exploration stopped (%1): %2").arg(prop.reasonCode, prop.detail));
                break;
            }
            summary.stepsSkippedOrRejected += 1;
            recorder.recordEvent(QStringLiteral("explore"), {}, {}, QStringLiteral("REJECTED"),
                                 prop.reasonCode, prop.detail);
            continue;
        }

        if (prop.done) {
            recorder.recordEvent(QStringLiteral("explore"), {}, {}, QStringLiteral("DONE"), {}, prop.detail);
            break;
        }

        summary.stepsProposed += 1;

        // Synthesize a validated dynamic TestCaseSpec (LOW-replayable actions only)
        TestCaseSpec dynCase;
        dynCase.caseId = QStringLiteral("TC-AI-EXP-%1").arg(executedSpecs.size() + 1, 3, 10, QLatin1Char('0'));
        dynCase.name = prop.caseName;
        dynCase.category = CategoryId::Interaction;
        dynCase.severity = prop.suggestedSeverity;
        dynCase.required = false;
        dynCase.intensity = Intensity::Low; // Replayable under LOW constraints (Section 9.1)
        dynCase.source = CaseSource::AiRuntimeExpanded;
        dynCase.dependsOn = QStringList{QStringLiteral("BASE-02")};
        dynCase.platforms = QStringList{session.targetPlatform};
        dynCase.preconditions = QStringList{QStringLiteral("APP_BUSINESS_READY")};

        if (prop.action == QLatin1String("click")) {
            const ControlNode ctrl = som.markToControl.value(prop.targetMarkId);
            dynCase.requiresCaps = QStringList{QStringLiteral("pointer"), QStringLiteral("display_capture")};
            StepSpec s1;
            s1.id = QStringLiteral("s1");
            s1.action = QStringLiteral("click");
            s1.params = QJsonObject{
                {"x", ctrl.rect.center().x()},
                {"y", ctrl.rect.center().y()},
                {"button", 1},
                {"timeout_ms", 5000},
            };
            dynCase.steps.append(s1);
            historySummary.append(QStringLiteral("click(%1)").arg(ctrl.name));
        } else if (prop.action == QLatin1String("hotkey")) {
            dynCase.requiresCaps = QStringList{QStringLiteral("keyboard"), QStringLiteral("window_match")};
            QJsonArray kArr;
            for (const QString &k : prop.keys) kArr.append(k);
            StepSpec s1;
            s1.id = QStringLiteral("s1");
            s1.action = QStringLiteral("hotkey");
            s1.params = QJsonObject{{"keys", kArr}, {"timeout_ms", 3000}};
            dynCase.steps.append(s1);
            historySummary.append(QStringLiteral("hotkey(%1)").arg(prop.keys.join(QLatin1Char('+'))));
        }

        // Always append deterministic post-action assertion (never pass without verified assertion)
        StepSpec assertStep;
        assertStep.id = QStringLiteral("s%1").arg(dynCase.steps.size() + 1);
        assertStep.action = QStringLiteral("assert_frame_not_blank");
        assertStep.params = QJsonObject{{"timeout_ms", 3000}};
        dynCase.steps.append(assertStep);

        // Validate synthesized steps against frozen ActionRegistry before execution
        QList<ValidationError> stepErrs;
        bool validSteps = true;
        for (const auto &st : dynCase.steps) {
            QJsonObject rawObj = st.params;
            rawObj.insert(QStringLiteral("id"), st.id);
            rawObj.insert(QStringLiteral("action"), st.action);
            if (!session.actionRegistry().validateStep(dynCase.caseId, st.id, rawObj, &stepErrs)) {
                validSteps = false;
            }
        }
        if (!validSteps) {
            summary.stepsSkippedOrRejected += 1;
            recorder.recordEvent(QStringLiteral("explore"), dynCase.caseId, {}, QStringLiteral("REJECTED"),
                                 QStringLiteral("AI_STEP_SCHEMA_INVALID"),
                                 stepErrs.isEmpty() ? QStringLiteral("Invalid step") : stepErrs.first().format());
            continue;
        }

        const CaseStatus st = caseExecutor.executeCase(dynCase, QStringLiteral("explore"), session, recorder);
        summary.stepsExecuted += 1;
        if (st == CaseStatus::Pass || st == CaseStatus::Fail) {
            executedSpecs.append(dynCase);
        }

        // IP-4 advisory visual review on post-action keyframe (when budget permits)
        if (!aiGateway.isVisionBudgetExhausted() && !session.isCancelled()) {
            const QImage postFrame = display->captureWindow(session.mainWindow.windowId);
            if (!postFrame.isNull()) {
                const AiVisualReview vr = aiGateway.reviewVisualKeyframe(
                    postFrame, session.mainWindow.title, &tree, dynCase.caseId, session.options().cancelFlag);
                summary.visionCallsUsed = aiGateway.visionCallsUsed();
                if (vr.ok && !vr.findings.isEmpty()) {
                    summary.visualFindings.append(vr.findings);
                }
            }
        }
    }

    // Persist discovered dynamic cases into replay_bundle/dynamic_cases.json (and optional explicit export path)
    if (!executedSpecs.isEmpty()) {
        const QString bundlePath = session.outcome().reportDir + QStringLiteral("/replay_bundle/dynamic_cases.json");
        QString exportErr;
        if (exportDynamicCasesAsLowProfile(executedSpecs, session.result().plan.appProfile, bundlePath, &exportErr)) {
            summary.exportedProfilePath = QStringLiteral("replay_bundle/dynamic_cases.json");
        } else {
            recorder.recordWarning(QStringLiteral("Failed to persist dynamic cases: %1").arg(exportErr));
        }

        if (!session.options().exportDynamicProfilePath.isEmpty()) {
            QString extErr;
            if (!exportDynamicCasesAsLowProfile(executedSpecs, session.result().plan.appProfile,
                                                session.options().exportDynamicProfilePath, &extErr)) {
                recorder.recordWarning(QStringLiteral("Failed to export dynamic profile to %1: %2")
                                           .arg(session.options().exportDynamicProfilePath, extErr));
            }
        }
    }

    return summary;
}

bool HighIntensityExplorer::exportDynamicCasesAsLowProfile(const QList<TestCaseSpec> &dynamicSpecs,
                                                           const QString &baseProfileId,
                                                           const QString &outputJsonPath,
                                                           QString *errorOut) {
    if (errorOut) errorOut->clear();
    if (dynamicSpecs.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("No dynamic cases to export");
        return false;
    }

    QJsonArray casesArr;
    for (TestCaseSpec spec : dynamicSpecs) {
        // Hard Section 9.1 constraint: persisted runtime cases replay strictly under LOW intensity
        spec.intensity = Intensity::Low;
        spec.hasStressProfile = false;
        spec.stressProfile = QJsonObject{};
        spec.source = CaseSource::AiPlanned;
        casesArr.append(spec.toJson());
    }

    const QJsonObject root{
        {"schema_version", QStringLiteral("0.2")},
        {"profile_id", baseProfileId + QStringLiteral("_DYNAMIC_EXPORT")},
        {"extends", baseProfileId},
        {"display_name", QStringLiteral("AI 探索沉淀用例（LOW 安全回放）")},
        {"default_lifecycle", QStringLiteral("GUI")},
        {"cases", casesArr},
    };

    const QFileInfo fi(outputJsonPath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("Cannot create parent directory for %1").arg(outputJsonPath);
        return false;
    }
    QFile f(outputJsonPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        if (errorOut) *errorOut = QStringLiteral("Cannot write dynamic profile JSON: %1").arg(outputJsonPath);
        return false;
    }
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (f.write(bytes) != bytes.size() || !f.flush()) {
        if (errorOut) *errorOut = QStringLiteral("Short write saving dynamic profile JSON: %1").arg(outputJsonPath);
        return false;
    }
    return true;
}

} // namespace wv
