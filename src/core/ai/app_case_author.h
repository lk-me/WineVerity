#pragma once

#include "ai/ai_gateway.h"
#include "model/types.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "tutorial/tutorial_ingestor.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>

namespace wv {

struct SoftwareRecognition {
    bool isKnownMajorApp = false;
    QString softwareFamily;   // e.g. "microsoft_word", "microsoft_excel", "microsoft_powerpoint", "wps_writer", "unknown_generic"
    QString canonicalName;    // e.g. "Microsoft Word 2024", "WPS Writer", "Unknown Desktop App"
    QString detectedVersion;
    QString domainCategory;   // e.g. "office_word", "office_spreadsheet", "office_presentation", "browser", "im", "utility", "unknown"
    QString recommendedProfileId;
    QStringList matchedSignals;
    QStringList defaultModules;

    QJsonObject toJson() const;
};

struct ProductDocModule {
    QString moduleId;
    QString moduleName;
    CategoryId defaultCategory = CategoryId::Interaction;
    QString summary;
    QStringList subFeatures;
    QStringList menuPaths;
    QStringList shortcuts;

    QJsonObject toJson() const;
};

struct ProductDocOutline {
    QString softwareName;
    QString version;
    QString sourceMode; // "ai_dialogue" | "universal_generic"
    QString markdownDoc;
    QList<ProductDocModule> modules;

    QJsonObject toJson() const;
};

struct AiDialogueMessage {
    QString role;      // "system" | "user" | "assistant"
    QString stage;     // "doc_retrieval" | "module_authoring" | "user_refine" | "universal"
    QString content;
    QString timestampIso;

    QJsonObject toJson() const;
};

struct AiAuthoringProgress {
    int percent = 0; // 0..100, or -1 indeterminate
    QString stage;   // "classify" | "fetch_doc" | "author_module" | "refine" | "done"
    QString detail;
    int modulesCompleted = 0;
    int modulesTotal = 0;
    int casesAuthored = 0;
};

struct LiveUiContext {
    bool available = false;
    QString windowTitle;
    QStringList visibleLabels; // Safe visible labels observed via live Win32 + local OCR probe
    bool keytipsAvailable = false;
    bool controlTreeUsable = false;
    bool offlineOcrAvailable = false;
    bool visionModelAvailable = false;
};

struct AiAuthoringOptions {
    int targetMinCasesKnown = 120;   // Step 1 target for known large software (>= 100)
    int targetMinCasesUnknown = 30;  // Universal target for unknown software
    int casesPerModule = 10;
    bool ensureMinimumCoverage = true;
    Intensity intensity = Intensity::High;
    LiveUiContext liveUi;            // U3: Grounded live workspace UI & probed runtime capabilities
    TutorialBundle tutorialBundle;   // Hybrid web + uploaded doc/video tutorial reference knowledge
};

struct AiAuthoringResult {
    bool ok = false;
    bool cancelled = false;
    bool usedAiDialogue = false;
    SoftwareRecognition recognition;
    ProductDocOutline productDoc;
    TutorialBundle tutorialBundle;
    QList<AiDialogueMessage> transcript;
    QList<TestCaseSpec> authoredCases;
    QMap<QString, int> casesByModule;
    int aiCallsUsed = 0;
    int aiParsedCaseCount = 0;
    int docDerivedCaseCount = 0;
    QString summary;
    QString error;

    QJsonObject toJson() const;
};

// Step-1 Knowledge & Built-In AI Dialogue Case Authoring Engine:
// - Distinguishes known major applications (MS Office Word/Excel/PowerPoint, WPS, browsers, IM, etc.)
//   from unknown software.
// - For unknown software: builds a comprehensive universal generic test suite covering lifecycle,
//   rendering, windowing, menu/shortcut probing, focus, clipboard/input, dialog recovery, and stability.
// - For known large software (e.g., Office): runs a multi-turn built-in AI dialogue that first
//   retrieves/synthesizes structured product usage documentation & functional modules, then authors
//   100+ schema-validated, deduplicated test cases across every functional module, and supports
//   interactive follow-up dialogue refinement.
class AppCaseAuthor {
public:
    using ProgressCallback = std::function<void(const AiAuthoringProgress &)>;

    static SoftwareRecognition classifySoftware(const AppManifest &manifest,
                                                const CandidateEntry &entry,
                                                const QString &profileIdHint = QString());

    // Detects primary live UI language ("zh-CN", "en-US", or "") from observed OCR/Win32 labels.
    static QString detectUiLanguage(const LiveUiContext &liveUi);

    static QList<TestCaseSpec> buildUniversalCasesForUnknownApp(const CandidateEntry &entry,
                                                                const TestPlan &basePlan,
                                                                const ActionRegistry &registry,
                                                                Intensity intensity);

    static AiAuthoringResult authorCasesWithAiDialogue(AiGateway *gateway,
                                                       const AppManifest &manifest,
                                                       const CandidateEntry &entry,
                                                       const TestPlan &basePlan,
                                                       const ActionRegistry &registry,
                                                       const AiAuthoringOptions &opts = AiAuthoringOptions{},
                                                       ProgressCallback onProgress = nullptr,
                                                       const std::atomic<bool> *cancelFlag = nullptr);

    // Interactive follow-up turn inside the built-in AI dialogue studio.
    static bool continueDialogueRefine(AiGateway *gateway,
                                       const QString &userInstruction,
                                       const TestPlan &basePlan,
                                       const ActionRegistry &registry,
                                       AiAuthoringResult *stateInOut,
                                       QString *assistantReplyOut = nullptr,
                                       int *addedCasesOut = nullptr,
                                       const std::atomic<bool> *cancelFlag = nullptr);

    static bool exportAuthoredArtifacts(const AiAuthoringResult &result,
                                        const QString &outputDir,
                                        QString *docPathOut = nullptr,
                                        QString *casesJsonPathOut = nullptr,
                                        QString *transcriptPathOut = nullptr,
                                        QString *errorOut = nullptr);
};

} // namespace wv
