#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <atomic>

namespace wv {

class AiGateway;
class IControlProbe;
class IDisplayDriver;
class RunSession;

// A3 Runtime CapabilityReport (Schema 0.3): measured on the live application window
// BEFORE dynamic case compilation/execution so unlocatable semantic click cases are
// accurately marked NOT_SUPPORTED / CAPABILITY_MISSING at planning time.
struct CapabilityReport {
    int controlTreeControlsCount = 0;
    int ribbonControlsCount = 0;
    int controlProbeAttempts = 0;
    bool controlTreeUsable = false;

    bool keytipsAvailable = false;
    QString keytipsOfficeVersion;
    QString keytipsUiLanguage;

    bool tesseractAvailable = false;
    bool tesseractChiSimAvailable = false;
    bool offlineOcrAvailable = false;

    bool visionModelAvailable = false;
    QString visionProbeStatus = QStringLiteral("NOT_PROBED"); // "PROBED_SUPPORTED" | "PROBED_UNSUPPORTED" | "PROBE_FAILED_FALLBACK_TEXT_ONLY" | "DISABLED" | "NOT_PROBED"
    QString visionProbeModel;
    qint64 visionProbeLatencyMs = -1;
    QString visionProbeDetail;
    bool somAvailable = false;

    QString unicodeInputMode = QStringLiteral("unknown"); // "xtest_keysym_batched" | "xclip_paste_verified" | "ascii_only" | "unknown"
    QString effectiveWinePath;
    QString effectiveWineVersion;
    QString systemWinePath;
    QString systemWineVersion;
    QString xattrHealth = QStringLiteral("OK"); // "OK" | "WINE_REPARSE_XATTR_MISSING" | "UNAVAILABLE"

    QStringList availableLocators() const;
    QJsonObject toJson() const;
    static CapabilityReport fromJson(const QJsonObject &obj);
};

class CapabilityProbe {
public:
    // Checks optional local tesseract + chi_sim availability without ever failing if absent.
    static void probeLocalOcr(bool *tesseractAvailOut, bool *chiSimAvailOut);

    // Evaluates control tree richness, keytips, optional OCR, active AI vision probe,
    // Unicode input mode, effective Wine fingerprint, and xattr health.
    static CapabilityReport probeRuntime(RunSession &session,
                                         AiGateway *aiGateway = nullptr,
                                         const std::atomic<bool> *cancelFlag = nullptr);
};

} // namespace wv
