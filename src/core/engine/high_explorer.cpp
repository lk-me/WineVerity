#include "engine/high_explorer.h"

#include "ai/privacy_guard.h"
#include "engine/deep_ui_crawler.h"
#include "parity/image_diff.h"
#include "probe/control_probe.h"
#include "probe/som_annotator.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>

namespace wv {

QJsonObject ExplorationSummary::toJson() const {
    QJsonArray findingsArr;
    for (const auto &f : visualFindings) findingsArr.append(f.toJson());
    QJsonArray verifiedArr, dispatchOnlyArr, samplePathArr;
    for (const QString &cid : verifiedBusinessEffectCases) verifiedArr.append(cid);
    for (const QString &cid : dispatchOnlyUnverifiedCases) dispatchOnlyArr.append(cid);
    for (const QString &sp : sampleUiPaths) samplePathArr.append(sp);
    QJsonObject byModObj;
    for (auto it = authoredCasesByModule.constBegin(); it != authoredCasesByModule.constEnd(); ++it) {
        byModObj.insert(it.key(), it.value());
    }
    QJsonObject obj{
        {"ran", ran},
        {"deep_ui_crawl_ran", deepUiCrawlRan},
        {"max_depth", maxDepth},
        {"depth_reached", depthReached},
        {"controls_discovered", controlsDiscovered},
        {"subitems_discovered", subitemsDiscovered},
        {"tabs_expanded", tabsExpanded},
        {"dropdowns_expanded", dropdownsExpanded},
        {"controls_approved", controlsApproved},
        {"authored_ui_cases_count", authoredUiCasesCount},
        {"steps_proposed", stepsProposed},
        {"steps_executed", stepsExecuted},
        {"steps_skipped_or_rejected", stepsSkippedOrRejected},
        {"vision_calls_used", visionCallsUsed},
        {"stopped_early", stoppedEarly},
        {"stopped_reason", stoppedReason},
        {"exported_profile_path", exportedProfilePath},
        {"verified_business_effect_cases", verifiedArr},
        {"dispatch_only_unverified_cases", dispatchOnlyArr},
        {"visual_findings", findingsArr},
    };
    if (!discoveredTreePath.isEmpty()) obj.insert(QStringLiteral("discovered_tree_path"), discoveredTreePath);
    if (!authoredCasesPath.isEmpty()) obj.insert(QStringLiteral("authored_cases_path"), authoredCasesPath);
    if (!byModObj.isEmpty()) obj.insert(QStringLiteral("authored_cases_by_module"), byModObj);
    if (!samplePathArr.isEmpty()) obj.insert(QStringLiteral("sample_ui_paths"), samplePathArr);
    return obj;
}

ExplorationSummary HighIntensityExplorer::explore(RunSession &session,
                                                  RunRecorder &recorder,
                                                  const CaseExecutor &caseExecutor,
                                                  AiGateway &aiGateway,
                                                  ProgressCallback progressCb) {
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

    // Post-login deep hierarchical UI crawler (recursively discovers Ribbon tabs, menus, dropdown sub-items
    // such as "插入 > 表格 > 插入列" and authors up to 3,500+ replayable cases on Office-scale UIs).
    if (session.options().deepUiCrawl) {
        DeepCrawlOptions crawlOpts;
        crawlOpts.maxCrawlDepth = std::max(2, aiGateway.config().maxExploreDepth);
        crawlOpts.maxAuthoredCases = std::max(100, aiGateway.config().maxAuthoredUiCases);
        crawlOpts.maxExecuteCases = session.options().executeGeneratedDynamicCases
            ? std::max(0, aiGateway.config().maxExecDynamicCases)
            : 0;
        crawlOpts.useAiComboAugment = aiGateway.config().enabled;

        auto crawlProgressCb = [&](int pct, const QString &detail) {
            const int clamped = std::clamp(pct, 0, 100);
            if (progressCb) {
                progressCb(clamped, detail);
            } else if (session.options().callbacks.onProgress) {
                const int mapped = 84 + (clamped * 10) / 100;
                session.options().callbacks.onProgress(mapped, QStringLiteral("ai_explore"), detail);
            }
        };

        const DeepCrawlResult crawl = DeepUiCrawler::crawlAndAuthor(
            session, recorder, caseExecutor, &aiGateway, crawlOpts, crawlProgressCb);

        summary.deepUiCrawlRan = true;
        summary.maxDepth = crawlOpts.maxCrawlDepth;
        summary.depthReached = crawl.depthReached;
        summary.controlsDiscovered = crawl.totalControlsDiscovered;
        summary.subitemsDiscovered = crawl.subitemsDiscovered;
        summary.tabsExpanded = crawl.tabsExpanded;
        summary.dropdownsExpanded = crawl.dropdownsExpanded;
        summary.controlsApproved = crawl.totalControlsDiscovered;
        summary.authoredUiCasesCount = crawl.authoredCases.size();
        summary.stepsProposed = crawl.authoredCases.size();
        summary.stepsExecuted = crawl.executedCases.size();
        summary.visionCallsUsed = aiGateway.visionCallsUsed();
        summary.stoppedEarly = crawl.stoppedEarly;
        summary.stoppedReason = crawl.stoppedReason;
        summary.exportedProfilePath = crawl.exportedLowProfilePath;
        summary.discoveredTreePath = crawl.discoveredTreeRelPath;
        summary.authoredCasesPath = crawl.authoredCasesRelPath;
        summary.authoredCasesByModule = crawl.authoredByModule;
        summary.verifiedBusinessEffectCases = crawl.verifiedBusinessEffectIds;
        summary.dispatchOnlyUnverifiedCases = crawl.dispatchOnlyUnverifiedIds;
        summary.visualFindings = crawl.visualFindings;
        for (int i = 0; i < crawl.elements.size() && summary.sampleUiPaths.size() < 25; ++i) {
            if (crawl.elements[i].depth >= 2 || !crawl.elements[i].parentPath.isEmpty()) {
                summary.sampleUiPaths.append(crawl.elements[i].fullPath);
            }
        }
        if (summary.sampleUiPaths.isEmpty()) {
            for (int i = 0; i < crawl.elements.size() && summary.sampleUiPaths.size() < 20; ++i) {
                summary.sampleUiPaths.append(crawl.elements[i].fullPath);
            }
        }
        session.result().authoredUiCatalog = crawl.authoredCases;
        return summary;
    }

    QList<TestCaseSpec> executedSpecs;
    QStringList historySummary;
    QSet<QString> usedCaseIds;
    for (const auto &c : session.result().plan.cases) usedCaseIds.insert(c.caseId);
    for (auto it = recorder.caseStatuses().constBegin(); it != recorder.caseStatuses().constEnd(); ++it) {
        usedCaseIds.insert(it.key());
    }
    int nextProposalSeq = 1;
    Q_UNUSED(nextProposalSeq);
    auto makeStableDynamicCaseId = [&](const QString &prefix, const QString &semanticKey) -> QString {
        const QByteArray digest = QCryptographicHash::hash(semanticKey.toUtf8(), QCryptographicHash::Sha256).toHex();
        const QString baseId = QStringLiteral("TC-AI-%1-%2").arg(prefix, QString::fromLatin1(digest.left(6)).toUpper());
        if (!usedCaseIds.contains(baseId)) {
            usedCaseIds.insert(baseId);
            return baseId;
        }
        // F2: Strictly preserve distinct IDs for repeated proposals within the same run
        for (int dup = 2; dup < 1000; ++dup) {
            const QString cand = QStringLiteral("%1-%2").arg(baseId).arg(dup);
            if (!usedCaseIds.contains(cand)) {
                usedCaseIds.insert(cand);
                return cand;
            }
        }
        return baseId;
    };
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
        if (aiGateway.isExploreBudgetExhausted()) {
            summary.stoppedEarly = true;
            summary.stoppedReason = QStringLiteral("AI_BUDGET_EXHAUSTED");
            recorder.recordWarning(QStringLiteral("HIGH exploration stopped: AI call budget exhausted"));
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
        // R9: Deterministic semantic case_id derived from action + semantic target + assertion
        // (with F2 per-run deduplication suffix -2/-3 when the same action is proposed repeatedly).
        TestCaseSpec dynCase;
        dynCase.name = prop.caseName;
        dynCase.category = CategoryId::Interaction;
        dynCase.severity = prop.suggestedSeverity;
        dynCase.required = false;
        dynCase.intensity = Intensity::Low; // Replayable under LOW constraints (Section 9.1)
        dynCase.source = CaseSource::AiRuntimeExpanded;
        dynCase.dependsOn = QStringList{QStringLiteral("BASE-02")};
        dynCase.platforms = QStringList{session.targetPlatform};
        dynCase.preconditions = QStringList{QStringLiteral("APP_BUSINESS_READY")};

        bool needsPostBlankAssertion = false;
        if (prop.action == QLatin1String("click")) {
            const ControlNode ctrl = som.markToControl.value(prop.targetMarkId);
            if (ctrl.name.trimmed().isEmpty() && ctrl.role.trimmed().isEmpty() && ctrl.className.trimmed().isEmpty()) {
                summary.stepsSkippedOrRejected += 1;
                recorder.recordEvent(QStringLiteral("explore"), {}, {}, QStringLiteral("REJECTED"),
                                     QStringLiteral("AI_TARGET_SEMANTICS_MISSING"),
                                     QStringLiteral("Proposed click mark_id=%1 lacks semantic control descriptors").arg(prop.targetMarkId));
                continue;
            }
            const QString semKey = QStringLiteral("click|%1|%2|%3|assert_frame_not_blank")
                                       .arg(ctrl.name.trimmed().toLower(),
                                            ctrl.role.trimmed().toLower(),
                                            ctrl.className.trimmed().toLower());
            dynCase.caseId = makeStableDynamicCaseId(QStringLiteral("CLK"), semKey);
            dynCase.requiresCaps = QStringList{QStringLiteral("pointer"), QStringLiteral("display_capture")};
            StepSpec s1;
            s1.id = QStringLiteral("s1");
            s1.action = QStringLiteral("click");
            // R9: Omit static x/y coordinates so LOW replay always relocates semantically via control probe
            s1.params = QJsonObject{
                {"id", s1.id},
                {"action", s1.action},
                {"button", 1},
                {"target_name", ctrl.name},
                {"target_role", ctrl.role},
                {"target_class", ctrl.className},
                {"timeout_ms", 5000},
            };
            dynCase.steps.append(s1);
            needsPostBlankAssertion = true;
            historySummary.append(QStringLiteral("click(%1)").arg(ctrl.name));
        } else if (prop.action == QLatin1String("hotkey")) {
            const QString keySig = prop.keys.join(QLatin1Char('+')).toLower();
            dynCase.caseId = makeStableDynamicCaseId(QStringLiteral("KEY"),
                                                     QStringLiteral("hotkey|%1|assert_frame_not_blank").arg(keySig));
            dynCase.requiresCaps = QStringList{QStringLiteral("keyboard"), QStringLiteral("window_match"), QStringLiteral("display_capture")};
            QJsonArray kArr;
            for (const QString &k : prop.keys) kArr.append(k);
            StepSpec s1;
            s1.id = QStringLiteral("s1");
            s1.action = QStringLiteral("hotkey");
            s1.params = QJsonObject{{"id", s1.id}, {"action", s1.action}, {"keys", kArr}, {"timeout_ms", 3000}};
            dynCase.steps.append(s1);
            needsPostBlankAssertion = true;
            historySummary.append(QStringLiteral("hotkey(%1)").arg(prop.keys.join(QLatin1Char('+'))));
        } else if (prop.action == QLatin1String("assert_window_responsive")) {
            // F3: Execute the exact proposed responsiveness assertion rather than substituting assert_frame_not_blank
            dynCase.caseId = makeStableDynamicCaseId(QStringLiteral("RESP"),
                                                     QStringLiteral("assert_window_responsive"));
            dynCase.requiresCaps = QStringList{QStringLiteral("window_match"), QStringLiteral("window_ping")};
            StepSpec s1;
            s1.id = QStringLiteral("s1");
            s1.action = QStringLiteral("assert_window_responsive");
            s1.params = QJsonObject{{"id", s1.id}, {"action", s1.action}, {"timeout_ms", 5000}};
            dynCase.steps.append(s1);
            historySummary.append(QStringLiteral("assert_window_responsive()"));
        } else if (prop.action == QLatin1String("assert_visible")) {
            // F3: Execute the exact proposed visibility assertion rather than substituting assert_frame_not_blank
            dynCase.caseId = makeStableDynamicCaseId(QStringLiteral("VIS"),
                                                     QStringLiteral("assert_visible"));
            dynCase.requiresCaps = QStringList{QStringLiteral("display_capture"), QStringLiteral("window_match")};
            StepSpec s1;
            s1.id = QStringLiteral("s1");
            s1.action = QStringLiteral("assert_visible");
            s1.params = QJsonObject{{"id", s1.id}, {"action", s1.action}, {"timeout_ms", 5000}};
            dynCase.steps.append(s1);
            historySummary.append(QStringLiteral("assert_visible()"));
        } else {
            summary.stepsSkippedOrRejected += 1;
            recorder.recordEvent(QStringLiteral("explore"), {}, {}, QStringLiteral("REJECTED"),
                                 QStringLiteral("AI_ACTION_UNSUPPORTED"),
                                 QStringLiteral("Unsupported exploration action '%1' rejected without substitution").arg(prop.action));
            continue;
        }

        // Only append post-action frame assertion for interactive actions (click/hotkey);
        // standalone assertion proposals execute their own assertion faithfully (F3).
        if (needsPostBlankAssertion) {
            StepSpec assertStep;
            assertStep.id = QStringLiteral("s%1").arg(dynCase.steps.size() + 1);
            assertStep.action = QStringLiteral("assert_frame_not_blank");
            assertStep.params = QJsonObject{
                {"id", assertStep.id},
                {"action", assertStep.action},
                {"timeout_ms", 3000},
            };
            dynCase.steps.append(assertStep);
        }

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

        QString beforeExploreTitle = session.mainWindow.title;
        for (const WindowInfo &w : display->listWindows()) {
            if (w.windowId == session.mainWindow.windowId) {
                beforeExploreTitle = w.title;
                break;
            }
        }

        const CaseStatus st = caseExecutor.executeCase(dynCase, QStringLiteral("explore"), session, recorder);
        summary.stepsExecuted += 1;

        // R9: Distinguish click dispatch+liveness from real observable business effect!
        // When a HIGH exploration click produces an observable window title or client frame change,
        // persist that assertion onto the exported LOW case so offline replay catches no-op regressions.
        // Actions lacking observable business evidence are explicitly separated in dispatch_only_unverified_cases.
        if (prop.action == QLatin1String("click") && st == CaseStatus::Pass && !dynCase.steps.isEmpty()) {
            QString afterExploreTitle = session.mainWindow.title;
            for (const WindowInfo &w : display->listWindows()) {
                if (w.windowId == session.mainWindow.windowId) {
                    afterExploreTitle = w.title;
                    break;
                }
            }
            const bool titleChanged = !beforeExploreTitle.isEmpty() && !afterExploreTitle.isEmpty()
                && (beforeExploreTitle != afterExploreTitle);
            bool visualChanged = false;
            if (!titleChanged && !rawFrame.isNull()) {
                const QImage afterExploreFrame = display->captureWindow(session.mainWindow.windowId);
                if (!afterExploreFrame.isNull()) {
                    const ImageDiffResult diff = ImageDiff::compare(rawFrame, afterExploreFrame, QRect(), 12);
                    visualChanged = diff.comparable && (diff.pixelDiffRatio >= 0.01);
                }
            }
            if (titleChanged) {
                dynCase.steps[0].params.insert(QStringLiteral("expect_title_change"), true);
                summary.verifiedBusinessEffectCases.append(dynCase.caseId);
            } else if (visualChanged) {
                dynCase.steps[0].params.insert(QStringLiteral("require_observable_effect"), true);
                summary.verifiedBusinessEffectCases.append(dynCase.caseId);
            } else {
                summary.dispatchOnlyUnverifiedCases.append(dynCase.caseId);
                recorder.recordEvent(QStringLiteral("explore"), dynCase.caseId, QStringLiteral("s1"),
                                     QStringLiteral("DISPATCH_ONLY_UNVERIFIED"),
                                     QStringLiteral("NO_OBSERVED_BUSINESS_EFFECT"),
                                     QStringLiteral("Exploration click succeeded in dispatch/liveness but produced no observable title/frame change"));
            }
        }

        // R9: Record EVERY executed dynamic case contract for replay_bundle/dynamic_cases.json & ParityComparator
        session.executedDynamicCases.append(dynCase.toJson());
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

    // R9: ReportWriter atomically stages & publishes replay_bundle/dynamic_cases.json from session.executedDynamicCases.
    if (!session.executedDynamicCases.isEmpty()) {
        summary.exportedProfilePath = QStringLiteral("replay_bundle/dynamic_cases.json");
    }
    if (!executedSpecs.isEmpty() && !session.options().exportDynamicProfilePath.isEmpty()) {
        QString extErr;
        if (!exportDynamicCasesAsLowProfile(executedSpecs, session.result().plan.appProfile,
                                            session.options().exportDynamicProfilePath, &extErr)) {
            recorder.recordWarning(QStringLiteral("Failed to export dynamic profile to %1: %2")
                                       .arg(session.options().exportDynamicProfilePath, extErr));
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
