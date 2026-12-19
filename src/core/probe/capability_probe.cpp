#include "probe/capability_probe.h"

#include "ai/ai_gateway.h"
#include "ai/privacy_guard.h"
#include "arch/arch_probe.h"
#include "engine/run_session.h"
#include "probe/control_probe.h"

#include <QJsonArray>
#include <QProcess>
#include <QStandardPaths>
#include <QThread>

namespace wv {

QStringList CapabilityReport::availableLocators() const {
    QStringList locs;
    if (controlTreeUsable) locs.append(QStringLiteral("win32_control_tree"));
    if (keytipsAvailable) locs.append(QStringLiteral("keytips_accelerator"));
    if (offlineOcrAvailable) locs.append(QStringLiteral("offline_ocr"));
    if (visionModelAvailable && somAvailable) locs.append(QStringLiteral("vision_som"));
    return locs;
}

QJsonObject CapabilityReport::toJson() const {
    QJsonArray locArr;
    for (const QString &l : availableLocators()) locArr.append(l);
    return QJsonObject{
        {"control_tree_controls_count", controlTreeControlsCount},
        {"ribbon_controls_count", ribbonControlsCount},
        {"control_probe_attempts", controlProbeAttempts},
        {"control_tree_usable", controlTreeUsable},
        {"keytips_available", keytipsAvailable},
        {"keytips_office_version", keytipsOfficeVersion},
        {"keytips_ui_language", keytipsUiLanguage},
        {"tesseract_available", tesseractAvailable},
        {"tesseract_chi_sim_available", tesseractChiSimAvailable},
        {"offline_ocr_available", offlineOcrAvailable},
        {"vision_model_available", visionModelAvailable},
        {"vision_probe_status", visionProbeStatus},
        {"vision_probe_model", visionProbeModel},
        {"vision_probe_latency_ms", visionProbeLatencyMs},
        {"vision_probe_detail", visionProbeDetail},
        {"som_available", somAvailable},
        {"unicode_input_mode", unicodeInputMode},
        {"effective_wine_path", effectiveWinePath},
        {"effective_wine_version", effectiveWineVersion},
        {"system_wine_path", systemWinePath},
        {"system_wine_version", systemWineVersion},
        {"xattr_health", xattrHealth},
        {"available_locators", locArr},
    };
}

CapabilityReport CapabilityReport::fromJson(const QJsonObject &obj) {
    CapabilityReport c;
    c.controlTreeControlsCount = obj.value(QLatin1String("control_tree_controls_count")).toInt(0);
    c.ribbonControlsCount = obj.value(QLatin1String("ribbon_controls_count")).toInt(0);
    c.controlProbeAttempts = obj.value(QLatin1String("control_probe_attempts")).toInt(0);
    c.controlTreeUsable = obj.value(QLatin1String("control_tree_usable")).toBool(false);
    c.keytipsAvailable = obj.value(QLatin1String("keytips_available")).toBool(false);
    c.keytipsOfficeVersion = obj.value(QLatin1String("keytips_office_version")).toString();
    c.keytipsUiLanguage = obj.value(QLatin1String("keytips_ui_language")).toString();
    c.tesseractAvailable = obj.value(QLatin1String("tesseract_available")).toBool(false);
    c.tesseractChiSimAvailable = obj.value(QLatin1String("tesseract_chi_sim_available")).toBool(false);
    c.offlineOcrAvailable = obj.value(QLatin1String("offline_ocr_available")).toBool(false);
    c.visionModelAvailable = obj.value(QLatin1String("vision_model_available")).toBool(false);
    c.visionProbeStatus = obj.value(QLatin1String("vision_probe_status")).toString(QStringLiteral("NOT_PROBED"));
    c.visionProbeModel = obj.value(QLatin1String("vision_probe_model")).toString();
    c.visionProbeLatencyMs = static_cast<qint64>(obj.value(QLatin1String("vision_probe_latency_ms")).toDouble(-1));
    c.visionProbeDetail = obj.value(QLatin1String("vision_probe_detail")).toString();
    c.somAvailable = obj.value(QLatin1String("som_available")).toBool(false);
    c.unicodeInputMode = obj.value(QLatin1String("unicode_input_mode")).toString(QStringLiteral("unknown"));
    c.effectiveWinePath = obj.value(QLatin1String("effective_wine_path")).toString();
    c.effectiveWineVersion = obj.value(QLatin1String("effective_wine_version")).toString();
    c.systemWinePath = obj.value(QLatin1String("system_wine_path")).toString();
    c.systemWineVersion = obj.value(QLatin1String("system_wine_version")).toString();
    c.xattrHealth = obj.value(QLatin1String("xattr_health")).toString(QStringLiteral("OK"));
    return c;
}

void CapabilityProbe::probeLocalOcr(bool *tesseractAvailOut, bool *chiSimAvailOut) {
    if (tesseractAvailOut) *tesseractAvailOut = false;
    if (chiSimAvailOut) *chiSimAvailOut = false;

    const QString bin = QStandardPaths::findExecutable(QStringLiteral("tesseract"));
    if (bin.isEmpty()) return;

    if (tesseractAvailOut) *tesseractAvailOut = true;
    QProcess p;
    p.start(bin, {QStringLiteral("--list-langs")});
    if (!p.waitForStarted(2000) || !p.waitForFinished(3000) || p.exitCode() != 0) {
        return;
    }
    const QString langs = QString::fromUtf8(p.readAllStandardOutput()) + QLatin1Char('\n')
                          + QString::fromUtf8(p.readAllStandardError());
    if (chiSimAvailOut && langs.contains(QLatin1String("chi_sim"), Qt::CaseInsensitive)) {
        *chiSimAvailOut = true;
    }
}

CapabilityReport CapabilityProbe::probeRuntime(RunSession &session,
                                               AiGateway *aiGateway,
                                               const std::atomic<bool> *cancelFlag) {
    CapabilityReport cap;

    // 1. Item #10: Control tree capability probe on live main window WITH retry (up to 3 attempts)
    // so transient post-transition low-control snapshots (e.g. 2 vs 41 on Excel) do not misclassify capability!
    bool privacyBlockedScreen = false;
    QString privacyBlockReason;
    if (session.controlProbe() && session.controlProbe()->isAvailable() && session.mainWindowReady) {
        int bestInteractive = -1;
        int bestRibbon = 0;
        const int mainTop = session.mainWindow.geometry.isValid() ? session.mainWindow.geometry.top() : 0;
        const int kMaxAttempts = 3;
        for (int attempt = 1; attempt <= kMaxAttempts; ++attempt) {
            if (cancelFlag && cancelFlag->load()) break;
            cap.controlProbeAttempts = attempt;
            const ControlTreeSnapshot snap = session.controlProbe()->probe(session, 5000);
            if (snap.valid) {
                const PrivacyCheckResult priv = PrivacyGuard::checkScreenContext(session.mainWindow.title, &snap);
                if (!priv.safeToSend) {
                    privacyBlockedScreen = true;
                    privacyBlockReason = priv.blockReason;
                }
                int interactiveCount = 0;
                int ribbonCount = 0;
                for (const auto &w : snap.windows) {
                    for (const auto &c : w.controls) {
                        if (!c.visible || !c.enabled) continue;
                        const QString roleLow = c.role.trimmed().toLower();
                        // Exclude generic opaque containers ("control" / "panel" / "window")
                        const bool isGenericContainer = (roleLow.isEmpty()
                                                         || roleLow == QLatin1String("control")
                                                         || roleLow == QLatin1String("panel")
                                                         || roleLow == QLatin1String("window")
                                                         || roleLow == QLatin1String("pane"));
                        if (!isGenericContainer) {
                            ++interactiveCount;
                            if (c.rect.isValid() && c.rect.top() <= mainTop + 220) {
                                ++ribbonCount;
                            }
                        }
                    }
                }
                if (interactiveCount > bestInteractive) {
                    bestInteractive = interactiveCount;
                    bestRibbon = ribbonCount;
                }
                if (interactiveCount >= 8 || ribbonCount >= 4) {
                    break;
                }
            }
            if (attempt < kMaxAttempts && !(cancelFlag && cancelFlag->load())) {
                QThread::msleep(600);
            }
        }
        if (bestInteractive >= 0) {
            cap.controlTreeControlsCount = bestInteractive;
            cap.ribbonControlsCount = bestRibbon;
            cap.controlTreeUsable = (bestInteractive >= 8 || bestRibbon >= 4);
        }
    }

    // 2. Optional offline OCR capability (tesseract / chi_sim in Recommends, never fails if absent)
    probeLocalOcr(&cap.tesseractAvailable, &cap.tesseractChiSimAvailable);
    cap.offlineOcrAvailable = cap.tesseractAvailable;

    // 2b. KeyTips accelerator capability (A4: requires profile keytips_map + keyboard + verification channel)
    const QJsonObject &ktMap = session.result().plan.keytipsMap;
    if (!ktMap.isEmpty()) {
        const QJsonObject bindings = ktMap.value(QLatin1String("bindings")).isObject()
            ? ktMap.value(QLatin1String("bindings")).toObject()
            : ktMap;
        cap.keytipsOfficeVersion = ktMap.value(QLatin1String("office_version")).toString();
        const QJsonArray langs = ktMap.value(QLatin1String("supported_languages")).toArray();
        QStringList langList;
        for (const QJsonValue &lv : langs) {
            if (!lv.toString().isEmpty()) langList.append(lv.toString());
        }
        cap.keytipsUiLanguage = langList.join(QStringLiteral(","));
        const bool canVerify = cap.offlineOcrAvailable || session.availableCaps.contains(QStringLiteral("display_capture"));
        cap.keytipsAvailable = !bindings.isEmpty()
                               && session.availableCaps.contains(QStringLiteral("keyboard"))
                               && canVerify;
    }

    // 3. Active vision capability probe (64x64 PNG random-digit verification; overrides name guessing!)
    // Privacy guard: NEVER trigger outbound vision requests while a sensitive/password screen is active.
    if (aiGateway && aiGateway->config().enabled) {
        if (privacyBlockedScreen) {
            cap.visionModelAvailable = false;
            cap.visionProbeStatus = QStringLiteral("DEFERRED_PRIVACY_SENSITIVE");
            cap.visionProbeModel = !aiGateway->config().visionModel.trimmed().isEmpty()
                ? aiGateway->config().visionModel.trimmed()
                : aiGateway->config().model.trimmed();
            cap.visionProbeDetail = privacyBlockReason.isEmpty()
                ? QStringLiteral("Deferred vision probe on sensitive UI screen")
                : privacyBlockReason;
            cap.somAvailable = false;
        } else {
            const VisionProbeResult vr = aiGateway->hasProbedVision()
                ? aiGateway->lastVisionProbe()
                : aiGateway->probeVisionCapability(cancelFlag);
            cap.visionModelAvailable = vr.supported;
            cap.visionProbeStatus = vr.status;
            cap.visionProbeModel = vr.model;
            cap.visionProbeLatencyMs = vr.latencyMs;
            cap.visionProbeDetail = vr.detail;
            cap.somAvailable = vr.supported && (session.display() != nullptr);
        }
    } else {
        cap.visionModelAvailable = false;
        cap.visionProbeStatus = QStringLiteral("DISABLED");
        cap.somAvailable = false;
    }

    // 4. Unicode input capability
    if (session.display()) {
        const QString lastMode = session.display()->lastTextInputMode();
        if (lastMode != QLatin1String("unknown") && !lastMode.isEmpty()) {
            cap.unicodeInputMode = lastMode;
        } else if (session.display()->supportsClipboard()) {
            cap.unicodeInputMode = QStringLiteral("xclip_paste_verified");
        } else {
            cap.unicodeInputMode = QStringLiteral("xtest_keysym_batched");
        }
    }

    // 5. F11: Effective runtime Wine fingerprint (running /proc/<pid>/exe -> install-manifest -> launcher -> system)
    cap.systemWinePath = session.result().hostEnv.systemWinePath;
    cap.systemWineVersion = session.result().hostEnv.systemWineVersion;

    QList<qint64> runningPids;
    if (!session.options().disableProcessTelemetry) {
        for (const auto &p : session.telemetry().scanTaskProcesses()) {
            if (p.state != 'Z') runningPids.append(p.pid);
        }
    }
    const QString rootfs = session.preparedRootfsDir.isEmpty()
        ? session.sandbox().paths().rootfsDir
        : session.preparedRootfsDir;
    const EffectiveWineInfo ew = ArchProbe::resolveEffectiveWine(
        session.selectedEntry, rootfs, runningPids, session.result().hostEnv,
        session.options().useInstalledAppRoot);
    cap.effectiveWinePath = ew.winePath;
    cap.effectiveWineVersion = ew.wineVersion;
    session.result().hostEnv.effectiveWinePath = ew.winePath;
    session.result().hostEnv.effectiveWineVersion = ew.wineVersion;
    session.result().hostEnv.effectiveWineSource = ew.source;

    if (!session.xattrReport.health.isEmpty()) {
        cap.xattrHealth = session.xattrReport.health;
    }

    return cap;
}

} // namespace wv
