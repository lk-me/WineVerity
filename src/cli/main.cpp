#include "ai/ai_gateway.h"
#include "ai/app_case_author.h"
#include "analyzer/package_analyzer.h"
#include "arch/arch_probe.h"
#include "display/xephyr_display_driver.h"
#include "display/xvfb_display_driver.h"
#include "engine/dynamic_replay_planner.h"
#include "engine/test_runner.h"
#include "engine/vnc_takeover.h"
#include "parity/parity_comparator.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "regression/regression_pack.h"
#include "report/report_writer.h"
#include "spec/requirements_spec.h"
#include "tutorial/tutorial_ingestor.h"
#include "util/qt_compat.h"
#include "windows/windows_replay_runner.h"
#include "wine_trace/wine_call_index.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <memory>
#include <poll.h>
#include <unistd.h>

namespace {

std::atomic<bool> g_cancelFlag{false};

void handleSignal(int) {
    g_cancelFlag.store(true);
}

void printUsage() {
    std::fputs(
        "WineVerity CLI v0.2.0\n"
        "Usage:\n"
        "  wineverity-cli --version\n"
        "  wineverity-cli probe-host\n"
        "  wineverity-cli analyze <path-to-deb|desktop|sh|exe>\n"
        "  wineverity-cli spec-extract <doc.md> --app <app_id> --entry <entry_id> --out <requirements.json> [--profile <id>] [--draft-cases-out <cases.json>] [--json]\n"
        "  wineverity-cli spec-sync <requirements.json> [--doc <updated.md>] [--version <new_version>] [--out <updated.json>] [--json]\n"
        "  wineverity-cli spec-check <input> [--requirements <path>] [--profile <id>] [--profiles-dir <dir>] [--json]\n"
        "  wineverity-cli archive-regression <report_dir> --repo <regression_root> [--change <desc>] [--json]\n"
        "  wineverity-cli approve-baseline <archived_run_dir> --repo <regression_root> [--note <text>] [--accept-partial-scope] [--json]\n"
        "  wineverity-cli replay-stress <stress_recipe.json> <input> [--profiles-dir <dir>] [--report-dir <dir>] [--display <xvfb|xephyr>] [--ready-timeout-ms <N>] [--exit-timeout-ms <N>] [--allow-target-override] [--allow-candidate-recipe] [--expected-recipe-sha256 <hex>] [--trace-wine-api] [--trace-modules <csv>] [--change <desc>] [--json]\n"
        "  wineverity-cli select-regression --repo <regression_root> [--changed-files f1,f2,...] [--wine-repo <dir> --git-diff <rev>] [--json]\n"
        "  wineverity-cli compare <report_dir_a> <report_dir_b> [--out <dir>] [--cases <csv>] [--allow-legacy-unmarked] [--ai] [--ai-provider <id>] [--ai-model <name>] [--ai-config <path>] [--json]\n"
        "  wineverity-cli windows-replay <wine_report_dir> [--adapter <direct_vnc|qemu|virtualbox|vmware>] [--vnc-host <host>] [--vnc-port <port>] [--vnc-password <pwd>] [--qmp <sock|tcp:h:p>] [--qga <sock|tcp:h:p>] [--vm <name|vmx>] [--snapshot <name>] [--revert-snapshot] [--guest-user <u>] [--guest-password <p>] [--guest-exe <path>] [--launch-guest] [--win-agent <url>] [--payload <path>] [--allow-payload-mismatch] [--out-dir <dir>] [--compare-out <dir>] [--cases <csv>] [--ai] [--ai-provider <id>] [--ai-model <name>] [--ai-config <path>] [--json]\n"
        "  wineverity-cli export-report <report_dir|file.md> --out <out.html|out.pdf> [--format <html|pdf>] [--title <text>] [--json]\n"
        "  wineverity-cli md2pdf <file.md> <out.pdf> [--title <text>] [--json]\n"
        "  wineverity-cli ai-test [--ai-provider <deepseek|openai|dashscope|zhipu|moonshot|siliconflow|ollama|custom>] [--ai-endpoint <url>] [--ai-model <name>] [--ai-vision-model <name>] [--ai-api-key <key>] [--ai-api-key-file <path>] [--ai-api-key-env <VAR>] [--ai-text-only] [--ai-config <path>] [--save] [--json]\n"
        "  wineverity-cli tutorial-fetch <input-or-app-name> [--app-version <ver>] [--tutorial-file <path>] [--tutorial-video <path>] [--tutorial-url <url>] [--web-tutorial|--no-web-tutorial] [--search-provider <auto|bocha|tavily|searxng|bing|public_docs|off>] [--search-api-key <key>] [--search-endpoint <url>] [--no-tutorial-cache] [--out-dir <dir>] [--ai] [--ai-config <path>] [--json]\n"
        "  wineverity-cli ai-plan <input> [--entry <id>] [--profile <id>] [--profiles-dir <dir>] [--out-dir <dir>] [--min-cases <N>] [--tutorial-file <path>] [--tutorial-video <path>] [--tutorial-url <url>] [--web-tutorial|--no-web-tutorial] [--search-provider <id>] [--search-api-key <key>] [--search-endpoint <url>] [--no-tutorial-cache] [--ai] [--ai-provider <id>] [--ai-endpoint <url>] [--ai-model <name>] [--ai-api-key <key>] [--ai-api-key-file <path>] [--ai-api-key-env <VAR>] [--ai-config <path>] [--json]\n"
        "  wineverity-cli run <input> [options]\n"
        "    --display <xvfb|xephyr>     Display backend (default: xvfb)\n"
        "    --entry <entry_id>          Select candidate entry when package has multiple entries\n"
        "    --profile <profile_id>      Override domain profile (e.g. PROFILE_UTILITY_TOOL)\n"
        "    --requirements <path>       Reviewed product requirements.json for version & coverage check\n"
        "    --profiles-dir <dir>        Directory containing profile JSON templates\n"
        "    --report-dir <dir>          Base directory for output run reports\n"
        "    --intensity <low|high>      Test intensity (default: low; high requires --ai)\n"
        "    --ai                        Enable AI mode (IP-1..IP-4, IP-6)\n"
        "    --ai-provider <id>          Preset: deepseek|openai|dashscope|zhipu|moonshot|siliconflow|ollama|custom\n"
        "    --ai-endpoint <url>         OpenAI-compatible / DeepSeek / Ollama API base URL\n"
        "    --ai-model <name>           Model name (e.g. deepseek-flash or deepseek-v4-pro)\n"
        "    --ai-vision-model <name>    Optional separate VLM model name (empty follows --ai-model; probed actively)\n"
        "    --ai-api-key <key>          Direct API key (e.g. sk-...)\n"
        "    --ai-api-key-file <path>    Read API key from a local file\n"
        "    --ai-api-key-env <VAR>      Environment variable holding API key (e.g. DEEPSEEK_API_KEY)\n"
        "    --ai-text-only              Disable image_url uploads (structured control-tree text mode)\n"
        "    --ai-config <path>          Load AI config JSON (default: ~/.config/WineVerity/ai_config.json)\n"
        "    --max-vision-calls <N>      Max VLM calls per run (default: 80)\n"
        "    --max-text-calls <N>        Max text LLM calls per run (default: 120)\n"
        "    --max-explore-depth <N>     Max HIGH exploration / UI crawl depth (default: 6)\n"
        "    --ai-doc-cases              Step 1: enable built-in AI doc dialogue & 100+ case authoring / unknown-app universal suite\n"
        "    --tutorial-file <path>      Upload getting-started doc/image or folder (.md/.txt/.html/.pdf/.docx/.odt/.png/.jpg/.srt/.vtt, repeatable)\n"
        "    --tutorial-video <path>     Upload getting-started video file or video folder (.mp4/.mkv/.webm/.mov/.avi + sidecar .srt/.vtt, repeatable)\n"
        "    --tutorial-dir <dir>        Upload a folder containing tutorial videos/docs/subtitles (recursive, natural sort, repeatable)\n"
        "    --tutorial-url <url>        Fetch explicit tutorial webpage URL (repeatable)\n"
        "    --web-tutorial              Enable hybrid automatic web tutorial search (default on with AI; degrades cleanly offline)\n"
        "    --no-web-tutorial           Disable automatic web tutorial search\n"
        "    --search-provider <id>      Web search backend: auto|bocha|tavily|searxng|bing|public_docs|off\n"
        "    --search-api-key <key>      Optional Search API key (Bocha / Tavily / Bing)\n"
        "    --search-endpoint <url>     Optional custom search endpoint (e.g. SearXNG URL)\n"
        "    --no-tutorial-cache         Skip ~/.cache/WineVerity/tutorials cache\n"
        "    --min-planned-cases <N>     Step-1 target minimum cases for known large apps (default: 120)\n"
        "    --deep-ui-crawl             Post-login deep recursive UI/submenu crawler & 3,000+ case authoring\n"
        "    --max-authored-cases <N>    Max post-login authored UI cases (default: 3500)\n"
        "    --max-exec-dynamic-cases <N> Live execution sample cap for discovered UI cases (default: 30)\n"
        "    --replay-catalog <REPORT_DIR> Phase-2: replay generated UI cases from a previous report (requires --ai)\n"
        "    --replay-count <N>          Number of catalog cases to replay (default: --max-exec-dynamic-cases)\n"
        "    --export-dynamic-profile <path>  Save AI-discovered cases as LOW replay profile\n"
        "    --login <skip|manual_takeover|interactive>  Login gate strategy\n"
        "    --vnc-timeout-ms <N>        Manual VNC login takeover timeout (default: 180000)\n"
        "    --keep-sandbox              Retain temporary sandbox after teardown\n"
        "    --verify-second-launch      Re-launch once reusing same task prefix\n"
        "    --exit-action <wm_close|return_key>\n"
        "    --ready-timeout-ms <N>      Override readiness timeout (Office default: 120000 ms)\n"
        "    --stable-window-ms <N>      Override BASE-02 continuous stability window (Office default: 3000 ms)\n"
        "    --max-auto-relaunch <N>     Override controlled session relaunch budget (default: 1, Office: 2)\n"
        "    --exit-timeout-ms <N>       Override graceful exit timeout\n"
        "    --file-arg <arg>            Pass file argument for %f/%F (repeatable)\n"
        "    --json                      Print full JSON summary to stdout\n",
        stdout);
}

void printJson(const QJsonObject &obj) {
    const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
    std::fwrite(bytes.constData(), 1, static_cast<size_t>(bytes.size()), stdout);
}

QString resolveDefaultProfilesDir() {
    const QString exeDir = QCoreApplication::applicationDirPath();
    const QStringList candidates = {
        exeDir + QStringLiteral("/../share/wineverity/profiles"),
        QDir::currentPath() + QStringLiteral("/profiles"),
        QStringLiteral(WV_DEFAULT_PROFILES_DIR),
    };
    for (const QString &c : candidates) {
        if (QFileInfo(c + QStringLiteral("/baseline_l0.json")).isFile()
            && QFileInfo(c + QStringLiteral("/action_registry.json")).isFile()) {
            return c;
        }
    }
    return QStringLiteral(WV_DEFAULT_PROFILES_DIR);
}

struct CliAiOverrides {
    QString configPath;
    QString providerId;
    bool hasEndpoint = false;
    QString endpoint;
    bool hasModel = false;
    QString model;
    bool hasVisionModel = false;
    QString visionModel;
    bool hasApiKey = false;
    QString apiKey;
    bool hasApiKeyFile = false;
    QString apiKeyFile;
    bool hasApiKeyEnvVar = false;
    QString apiKeyEnvVar;
    bool forceTextOnly = false;
    bool hasMaxVisionCalls = false;
    int maxVisionCalls = 80;
    bool hasMaxTextCalls = false;
    int maxTextCalls = 120;
    bool hasMaxExploreDepth = false;
    int maxExploreDepth = 6;
    bool hasMinPlannedCases = false;
    int minPlannedCases = 120;
    bool hasMaxAuthoredCases = false;
    int maxAuthoredCases = 3500;
    bool hasMaxExecDynamicCases = false;
    int maxExecDynamicCases = 30;
    bool hasSearchProvider = false;
    QString searchProvider;
    bool hasSearchEndpoint = false;
    QString searchEndpoint;
    bool hasSearchApiKey = false;
    QString searchApiKey;
};

bool resolveCliAiConfig(const CliAiOverrides &ov, wv::AiConfig *out, QString *errOut) {
    if (errOut) errOut->clear();
    if (out) *out = wv::AiConfig{};
    wv::AiConfig cfg;

    // 1. Load saved config if explicitly requested via --ai-config, or default user config when not ignored
    if (!ov.configPath.isEmpty()) {
        QString loadErr;
        if (!wv::AiConfig::loadFromFile(ov.configPath, &cfg, &loadErr)) {
            if (errOut) *errOut = loadErr;
            return false;
        }
    } else if (!ov.hasEndpoint && !qEnvironmentVariableIsSet("WINEVERITY_IGNORE_SAVED_AI_CONFIG")) {
        wv::AiConfig saved;
        if (wv::AiConfig::loadFromFile(wv::AiConfig::defaultConfigPath(), &saved)) {
            if (ov.providerId.isEmpty() || saved.providerId.compare(ov.providerId, Qt::CaseInsensitive) == 0) {
                cfg = saved;
            }
        }
    }

    // 2. Apply --ai-provider preset (preserving any already-loaded key unless overridden)
    if (!ov.providerId.isEmpty()) {
        wv::AiProviderPreset preset;
        if (!wv::AiConfig::findProviderPreset(ov.providerId, &preset)) {
            if (errOut) {
                *errOut = QStringLiteral("Unknown --ai-provider '%1' (expected deepseek|openai|dashscope|zhipu|moonshot|siliconflow|ollama|custom)")
                              .arg(ov.providerId);
            }
            return false;
        }
        const QString preservedKey = cfg.apiKey;
        const QString preservedKeyFile = cfg.apiKeyFile;
        cfg = wv::AiConfig::fromProviderPreset(preset.id);
        cfg.apiKey = preservedKey;
        cfg.apiKeyFile = preservedKeyFile;
    }

    // 3. Apply explicit CLI overrides (highest priority)
    if (ov.hasEndpoint) cfg.endpoint = ov.endpoint;
    if (ov.hasModel) cfg.model = ov.model;
    if (ov.hasVisionModel) cfg.visionModel = ov.visionModel;
    if (ov.hasApiKey) cfg.apiKey = ov.apiKey;
    if (ov.hasApiKeyFile) cfg.apiKeyFile = ov.apiKeyFile;
    if (ov.hasApiKeyEnvVar) cfg.apiKeyEnvVar = ov.apiKeyEnvVar;
    if (ov.forceTextOnly) cfg.allowVisionInput = false;
    if (ov.hasMaxVisionCalls) cfg.maxVisionCalls = ov.maxVisionCalls;
    if (ov.hasMaxTextCalls) cfg.maxTextCalls = ov.maxTextCalls;
    if (ov.hasMaxExploreDepth) cfg.maxExploreDepth = ov.maxExploreDepth;
    if (ov.hasMinPlannedCases) cfg.minPlannedCasesForKnownApp = ov.minPlannedCases;
    if (ov.hasMaxAuthoredCases) cfg.maxAuthoredUiCases = ov.maxAuthoredCases;
    if (ov.hasMaxExecDynamicCases) cfg.maxExecDynamicCases = ov.maxExecDynamicCases;
    if (ov.hasSearchProvider) cfg.webSearchProvider = ov.searchProvider.trimmed().toLower();
    if (ov.hasSearchEndpoint) cfg.webSearchEndpoint = ov.searchEndpoint.trimmed();
    if (ov.hasSearchApiKey) cfg.webSearchApiKey = ov.searchApiKey.trimmed();

    if (cfg.providerId.isEmpty() || cfg.providerId == QLatin1String("custom")) {
        cfg.providerId = wv::AiConfig::inferProviderId(cfg.endpoint);
    }
    if (out) *out = cfg;
    return true;
}

} // namespace

int main(int argc, char **argv) {
    const bool needsGuiPdf = (argc >= 2)
                             && (std::strcmp(argv[1], "export-report") == 0
                                 || std::strcmp(argv[1], "md2pdf") == 0);
    if (needsGuiPdf && qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        // Offscreen QPA lets Qt5 QPdfWriter + QTextDocument render PDFs cleanly even over headless SSH
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    std::unique_ptr<QCoreApplication> appPtr = needsGuiPdf
        ? std::unique_ptr<QCoreApplication>(new QGuiApplication(argc, argv))
        : std::unique_ptr<QCoreApplication>(new QCoreApplication(argc, argv));
    QCoreApplication &app = *appPtr;
    app.setApplicationName(QStringLiteral("WineVerity"));
    app.setApplicationVersion(QStringLiteral("0.2.0"));

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    const QStringList args = app.arguments();
    if (args.size() < 2 || args[1] == QLatin1String("-h") || args[1] == QLatin1String("--help")) {
        printUsage();
        return 0;
    }

    if (args[1] == QLatin1String("export-report") || args[1] == QLatin1String("md2pdf")) {
        const bool isMd2Pdf = (args[1] == QLatin1String("md2pdf"));
        if (args.size() < 3 || args[2] == QLatin1String("-h") || args[2] == QLatin1String("--help")) {
            printUsage();
            return (args.size() >= 3) ? 0 : 2;
        }
        QString inputPath = args[2];
        QString outPath;
        QString format = isMd2Pdf ? QStringLiteral("pdf") : QString();
        QString title;
        bool jsonMode = false;

        int argIdx = 3;
        if (isMd2Pdf && argIdx < args.size() && !args[argIdx].startsWith(QLatin1String("--"))) {
            outPath = args[argIdx++];
        }
        for (int i = argIdx; i < args.size(); ++i) {
            const QString &a = args[i];
            auto nextVal = [&](QString *dst) -> bool {
                if (i + 1 >= args.size()) {
                    std::fprintf(stderr, "ERROR: missing value for %s\n", qPrintable(a));
                    return false;
                }
                *dst = args[++i];
                return true;
            };
            if (a == QLatin1String("--out")) {
                if (!nextVal(&outPath)) return 2;
            } else if (a == QLatin1String("--format")) {
                if (!nextVal(&format)) return 2;
            } else if (a == QLatin1String("--title")) {
                if (!nextVal(&title)) return 2;
            } else if (a == QLatin1String("--json")) {
                jsonMode = true;
            } else {
                std::fprintf(stderr, "ERROR: unknown option '%s'\n", qPrintable(a));
                return 2;
            }
        }

        if (outPath.trimmed().isEmpty()) {
            std::fputs("ERROR: --out <output.html|output.pdf> is required\n", stderr);
            return 2;
        }
        if (format.trimmed().isEmpty()) {
            if (outPath.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) format = QStringLiteral("pdf");
            else if (outPath.endsWith(QLatin1String(".html"), Qt::CaseInsensitive)
                     || outPath.endsWith(QLatin1String(".htm"), Qt::CaseInsensitive)) {
                format = QStringLiteral("html");
            } else {
                std::fputs("ERROR: specify --format html|pdf or use a .html/.pdf output extension\n", stderr);
                return 2;
            }
        }
        format = format.trimmed().toLower();
        if (format != QLatin1String("html") && format != QLatin1String("pdf")) {
            std::fputs("ERROR: --format must be html or pdf\n", stderr);
            return 2;
        }

        QFileInfo inFi(inputPath);
        QString mdPath = inFi.isDir() ? QDir(inputPath).filePath(QStringLiteral("report.md")) : inputPath;
        QFile mdFile(mdPath);
        if (!mdFile.open(QIODevice::ReadOnly)) {
            const QString err = QStringLiteral("Cannot open Markdown source: %1").arg(mdPath);
            if (jsonMode) printJson(QJsonObject{{"ok", false}, {"error", err}});
            else std::fprintf(stderr, "ERROR: %s\n", qPrintable(err));
            return 1;
        }
        const QString mdContent = QString::fromUtf8(mdFile.readAll());
        mdFile.close();
        if (title.trimmed().isEmpty()) {
            title = QFileInfo(mdPath).completeBaseName();
        }

        QString err;
        const bool ok = (format == QLatin1String("pdf"))
                            ? wv::ReportWriter::markdownToPdf(mdContent, outPath, title, &err)
                            : wv::ReportWriter::exportHtml(mdContent, outPath, title, &err);
        if (jsonMode) {
            printJson(QJsonObject{
                {"ok", ok},
                {"source", mdPath},
                {"output", QFileInfo(outPath).absoluteFilePath()},
                {"format", format},
                {"size_bytes", ok ? QFileInfo(outPath).size() : 0},
                {"error", err},
            });
        } else if (ok) {
            std::printf("Exported %s (%lld bytes): %s\n",
                        qPrintable(format.toUpper()),
                        static_cast<long long>(QFileInfo(outPath).size()),
                        qPrintable(QFileInfo(outPath).absoluteFilePath()));
        } else {
            std::fprintf(stderr, "ERROR: %s\n", qPrintable(err));
        }
        return ok ? 0 : 1;
    }

    if (args[1] == QLatin1String("--version")) {
        std::printf("WineVerity %s\n", qPrintable(app.applicationVersion()));
        return 0;
    }

    if (args[1] == QLatin1String("probe-host")) {
        const wv::HostEnvironment env = wv::ArchProbe::probeHost();
        printJson(env.toJson());
        return 0;
    }

    if (args[1] == QLatin1String("analyze")) {
        if (args.size() < 3) {
            std::fputs("ERROR: analyze requires an input path\n", stderr);
            return 2;
        }
        wv::AppManifest manifest;
        QString err;
        if (!wv::PackageAnalyzer::analyze(args[2], &manifest, &err)) {
            printJson(QJsonObject{{"ok", false}, {"error", err}});
            return 1;
        }
        QJsonObject out = manifest.toJson();
        out.insert(QStringLiteral("ok"), true);
        printJson(out);
        return 0;
    }

    if (args[1] == QLatin1String("spec-extract")) {
        if (args.size() < 3) {
            std::fputs("ERROR: spec-extract requires <doc.md>\n", stderr);
            return 2;
        }
        const QString docPath = args[2];
        QString appId, entryId = QStringLiteral("main"), productName, targetProfile, edition, language, arch;
        QString outPath, draftCasesOut, profilesDir = resolveDefaultProfilesDir();
        bool jsonMode = false;
        for (int i = 3; i < args.size(); ++i) {
            const QString &a = args[i];
            auto nextVal = [&](QString *dst) -> bool {
                if (i + 1 >= args.size()) {
                    std::fprintf(stderr, "ERROR: missing value for %s\n", qPrintable(a));
                    return false;
                }
                *dst = args[++i];
                return true;
            };
            if (a == QLatin1String("--app")) { if (!nextVal(&appId)) return 2; }
            else if (a == QLatin1String("--entry")) { if (!nextVal(&entryId)) return 2; }
            else if (a == QLatin1String("--product-name")) { if (!nextVal(&productName)) return 2; }
            else if (a == QLatin1String("--profile")) { if (!nextVal(&targetProfile)) return 2; }
            else if (a == QLatin1String("--edition")) { if (!nextVal(&edition)) return 2; }
            else if (a == QLatin1String("--language")) { if (!nextVal(&language)) return 2; }
            else if (a == QLatin1String("--arch")) { if (!nextVal(&arch)) return 2; }
            else if (a == QLatin1String("--out")) { if (!nextVal(&outPath)) return 2; }
            else if (a == QLatin1String("--draft-cases-out")) { if (!nextVal(&draftCasesOut)) return 2; }
            else if (a == QLatin1String("--profiles-dir")) { if (!nextVal(&profilesDir)) return 2; }
            else if (a == QLatin1String("--json")) { jsonMode = true; }
            else {
                std::fprintf(stderr, "ERROR: unknown spec-extract option '%s'\n", qPrintable(a));
                return 2;
            }
        }
        if (appId.isEmpty()) appId = QFileInfo(docPath).completeBaseName();

        wv::ProductRequirementsSpec spec;
        QString err;
        if (!wv::RequirementsSpecManager::extractFromProductDoc(
                docPath, appId, entryId, productName, targetProfile, edition, language, arch, &spec, &err)) {
            printJson(QJsonObject{{"ok", false}, {"error", err}});
            return 1;
        }
        if (!outPath.isEmpty()) {
            if (!wv::RequirementsSpecManager::saveToFile(outPath, spec, &err)) {
                printJson(QJsonObject{{"ok", false}, {"error", err}});
                return 1;
            }
        }
        QString regErr;
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profilesDir, &regErr);
        QStringList draftWarns;
        const QList<wv::TestCaseSpec> drafts = wv::RequirementsSpecManager::generateDraftCases(
            spec, reg.isLoaded() ? &reg : nullptr, &draftWarns);
        QJsonArray draftArr;
        for (const auto &c : drafts) draftArr.append(c.toJson());
        if (!draftCasesOut.isEmpty()) {
            QFile df(draftCasesOut);
            QDir().mkpath(QFileInfo(draftCasesOut).absolutePath());
            if (!df.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                printJson(QJsonObject{{"ok", false}, {"error", QStringLiteral("Cannot write %1").arg(draftCasesOut)}});
                return 1;
            }
            df.write(QJsonDocument(QJsonObject{{"cases", draftArr}}).toJson(QJsonDocument::Indented));
        }
        QJsonArray warnArr;
        for (const QString &w : draftWarns) warnArr.append(w);
        QJsonObject out{
            {"ok", true},
            {"spec", spec.toJson()},
            {"spec_sha256", spec.specSha256},
            {"draft_cases_count", drafts.size()},
            {"draft_cases", draftArr},
            {"warnings", warnArr},
        };
        if (jsonMode || outPath.isEmpty()) {
            printJson(out);
        } else {
            std::printf("Extracted %d requirement(s) and %d draft case(s) to %s\n",
                        spec.requirements.size(), drafts.size(), qPrintable(outPath));
        }
        return 0;
    }

    if (args[1] == QLatin1String("spec-sync")) {
        if (args.size() < 3) {
            std::fputs("ERROR: spec-sync requires <requirements.json>\n", stderr);
            return 2;
        }
        const QString reqPath = args[2];
        QString updatedDoc, newVer, outPath;
        bool jsonMode = false;
        for (int i = 3; i < args.size(); ++i) {
            const QString &a = args[i];
            auto nextVal = [&](QString *dst) -> bool {
                if (i + 1 >= args.size()) return false;
                *dst = args[++i];
                return true;
            };
            if (a == QLatin1String("--doc")) { if (!nextVal(&updatedDoc)) return 2; }
            else if (a == QLatin1String("--version")) { if (!nextVal(&newVer)) return 2; }
            else if (a == QLatin1String("--out")) { if (!nextVal(&outPath)) return 2; }
            else if (a == QLatin1String("--json")) { jsonMode = true; }
            else {
                std::fprintf(stderr, "ERROR: unknown spec-sync option '%s'\n", qPrintable(a));
                return 2;
            }
        }
        wv::ProductRequirementsSpec existing;
        QString err;
        if (!wv::RequirementsSpecManager::loadFromFile(reqPath, &existing, &err)) {
            printJson(QJsonObject{{"ok", false}, {"error", err}});
            return 1;
        }
        wv::ProductRequirementsSpec updated;
        QStringList affected;
        if (!wv::RequirementsSpecManager::detectDocOrVersionChanges(
                existing, updatedDoc, newVer, &updated, &affected, &err)) {
            printJson(QJsonObject{{"ok", false}, {"error", err}});
            return 1;
        }
        if (!outPath.isEmpty()) {
            if (!wv::RequirementsSpecManager::saveToFile(outPath, updated, &err)) {
                printJson(QJsonObject{{"ok", false}, {"error", err}});
                return 1;
            }
        }
        QJsonArray affArr;
        for (const QString &id : affected) affArr.append(id);
        QJsonObject out{
            {"ok", true},
            {"affected_requirement_ids", affArr},
            {"affected_count", affected.size()},
            {"spec_sha256", updated.specSha256},
            {"spec", updated.toJson()},
        };
        if (jsonMode || outPath.isEmpty()) {
            printJson(out);
        } else {
            std::printf("Synced requirements to %s (%d affected)\n", qPrintable(outPath), affected.size());
        }
        return 0;
    }

    if (args[1] == QLatin1String("spec-check")) {
        if (args.size() < 3) {
            std::fputs("ERROR: spec-check requires <input>\n", stderr);
            return 2;
        }
        const QString inputPath = args[2];
        QString reqPath, explicitProfile, entryId, profilesDir = resolveDefaultProfilesDir();
        wv::Intensity intensity = wv::Intensity::Low;
        bool aiEnabled = false;
        bool jsonMode = false;
        for (int i = 3; i < args.size(); ++i) {
            const QString &a = args[i];
            auto nextVal = [&](QString *dst) -> bool {
                if (i + 1 >= args.size()) return false;
                *dst = args[++i];
                return true;
            };
            if (a == QLatin1String("--requirements")) { if (!nextVal(&reqPath)) return 2; }
            else if (a == QLatin1String("--profile")) { if (!nextVal(&explicitProfile)) return 2; }
            else if (a == QLatin1String("--entry")) { if (!nextVal(&entryId)) return 2; }
            else if (a == QLatin1String("--profiles-dir")) { if (!nextVal(&profilesDir)) return 2; }
            else if (a == QLatin1String("--intensity")) {
                QString v;
                if (!nextVal(&v) || !wv::parseIntensity(v, &intensity)) return 2;
            } else if (a == QLatin1String("--ai")) { aiEnabled = true; }
            else if (a == QLatin1String("--json")) { jsonMode = true; }
            else {
                std::fprintf(stderr, "ERROR: unknown spec-check option '%s'\n", qPrintable(a));
                return 2;
            }
        }
        wv::AppManifest manifest;
        QString err;
        if (!wv::PackageAnalyzer::analyze(inputPath, &manifest, &err) || manifest.entries.isEmpty()) {
            printJson(QJsonObject{{"ok", false}, {"error", err.isEmpty() ? QStringLiteral("No entries") : err}});
            return 1;
        }
        wv::CandidateEntry sel = manifest.entries.first();
        if (!entryId.isEmpty()) {
            for (const auto &e : manifest.entries) {
                if (e.entryId == entryId) { sel = e; break; }
            }
        }
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profilesDir, &err);
        wv::TestPlan plan;
        QList<wv::ValidationError> errs;
        QString brc, bmsg;
        if (!wv::PlanCompiler::compile(sel, profilesDir, explicitProfile, intensity, aiEnabled,
                                       QStringLiteral("skip"), &reg, &plan, &errs, &brc, &bmsg)) {
            printJson(QJsonObject{{"ok", false}, {"reason_code", brc}, {"error", bmsg}});
            return 1;
        }
        if (reqPath.isEmpty()) {
            reqPath = wv::RequirementsSpecManager::discoverForEntry(profilesDir, manifest, sel, plan.appProfile);
        }
        wv::ProductRequirementsSpec spec;
        bool loaded = false;
        if (!reqPath.isEmpty()) {
            loaded = wv::RequirementsSpecManager::loadFromFile(reqPath, &spec, &err);
            if (!loaded) {
                printJson(QJsonObject{{"ok", false}, {"error", err}});
                return 1;
            }
        }
        const wv::RequirementCoverageSummary cov = wv::RequirementsSpecManager::evaluatePlanCoverage(
            loaded ? &spec : nullptr, plan, manifest, sel);
        QJsonObject out = cov.toJson();
        out.insert(QStringLiteral("ok"), true);
        out.insert(QStringLiteral("app_profile"), plan.appProfile);
        if (jsonMode || true) {
            printJson(out);
        }
        return 0;
    }

    if (args[1] == QLatin1String("archive-regression")) {
        if (args.size() < 3) {
            std::fputs("ERROR: archive-regression requires <report_dir> --repo <dir>\n", stderr);
            return 2;
        }
        const QString reportDir = args[2];
        QString repoRoot;
        QStringList changes;
        bool jsonMode = false;
        for (int i = 3; i < args.size(); ++i) {
            const QString &a = args[i];
            if (a == QLatin1String("--repo") && i + 1 < args.size()) repoRoot = args[++i];
            else if (a == QLatin1String("--change") && i + 1 < args.size()) changes.append(args[++i]);
            else if (a == QLatin1String("--json")) jsonMode = true;
            else {
                std::fprintf(stderr, "ERROR: unknown archive-regression option '%s'\n", qPrintable(a));
                return 2;
            }
        }
        if (repoRoot.isEmpty()) {
            std::fputs("ERROR: archive-regression requires --repo <dir>\n", stderr);
            return 2;
        }
        wv::RegressionArchiveInfo info;
        QString err;
        if (!wv::RegressionPack::archiveRun(reportDir, repoRoot, changes, &info, &err)) {
            printJson(QJsonObject{{"ok", false}, {"error", err}});
            return 1;
        }
        QJsonObject out = info.toJson();
        out.insert(QStringLiteral("ok"), true);
        if (jsonMode || true) printJson(out);
        return 0;
    }

    if (args[1] == QLatin1String("approve-baseline")) {
        if (args.size() < 3) {
            std::fputs("ERROR: approve-baseline requires <archived_run_dir> --repo <dir>\n", stderr);
            return 2;
        }
        const QString archivedDir = args[2];
        QString repoRoot, note;
        bool jsonMode = false;
        wv::BaselineApprovalOptions approvalOpts;
        for (int i = 3; i < args.size(); ++i) {
            const QString &a = args[i];
            if (a == QLatin1String("--repo") && i + 1 < args.size()) repoRoot = args[++i];
            else if (a == QLatin1String("--note") && i + 1 < args.size()) note = args[++i];
            else if (a == QLatin1String("--accept-partial-scope")) approvalOpts.acceptPartialScope = true;
            else if (a == QLatin1String("--json")) jsonMode = true;
            else {
                std::fprintf(stderr, "ERROR: unknown approve-baseline option '%s'\n", qPrintable(a));
                return 2;
            }
        }
        if (repoRoot.isEmpty()) {
            std::fputs("ERROR: approve-baseline requires --repo <dir>\n", stderr);
            return 2;
        }
        QString err;
        if (!wv::RegressionPack::approveBaseline(repoRoot, archivedDir, note, &err, approvalOpts)) {
            printJson(QJsonObject{{"ok", false}, {"error", err}});
            return 1;
        }
        if (jsonMode || true) {
            printJson(QJsonObject{
                {"ok", true},
                {"archived_run_dir", archivedDir},
                {"baseline_status", QStringLiteral("approved")},
                {"accept_partial_scope", approvalOpts.acceptPartialScope},
            });
        }
        return 0;
    }

    if (args[1] == QLatin1String("replay-stress")) {
        if (args.size() < 4) {
            std::fputs("ERROR: replay-stress requires <stress_recipe.json> <input>\n", stderr);
            return 2;
        }
        wv::RunOptions opts;
        opts.fixedStressReplay = true;
        opts.stressRecipePath = args[2];
        opts.inputPath = args[3];
        opts.profilesDir = resolveDefaultProfilesDir();
        opts.cancelFlag = &g_cancelFlag;
        opts.aiEnabled = false;
        QString displayBackend = QStringLiteral("xvfb");
        bool jsonMode = false;

        for (int i = 4; i < args.size(); ++i) {
            const QString &a = args[i];
            auto nextVal = [&](QString *dst) -> bool {
                if (i + 1 >= args.size()) return false;
                *dst = args[++i];
                return true;
            };
            if (a == QLatin1String("--display")) { if (!nextVal(&displayBackend)) return 2; }
            else if (a == QLatin1String("--entry")) { if (!nextVal(&opts.entryId)) return 2; }
            else if (a == QLatin1String("--profiles-dir")) { if (!nextVal(&opts.profilesDir)) return 2; }
            else if (a == QLatin1String("--report-dir")) { if (!nextVal(&opts.reportBaseDir)) return 2; }
            else if (a == QLatin1String("--ready-timeout-ms")) { QString v; if (!nextVal(&v)) return 2; opts.readyTimeoutMsOverride = v.toInt(); }
            else if (a == QLatin1String("--exit-timeout-ms")) { QString v; if (!nextVal(&v)) return 2; opts.gracefulExitTimeoutMsOverride = v.toInt(); }
            else if (a == QLatin1String("--change")) { QString v; if (!nextVal(&v)) return 2; opts.intentionalChanges.append(v); }
            else if (a == QLatin1String("--allow-target-override")) { opts.allowRecipeTargetOverride = true; }
            else if (a == QLatin1String("--allow-candidate-recipe")) { opts.allowCandidateRecipe = true; }
            else if (a == QLatin1String("--expected-recipe-sha256")) { if (!nextVal(&opts.expectedRecipeSha256)) return 2; }
            else if (a == QLatin1String("--trace-wine-api")) { opts.traceWineApi = true; }
            else if (a == QLatin1String("--trace-modules")) {
                QString v;
                if (!nextVal(&v)) return 2;
                for (const QString &m : v.split(QLatin1Char(','), wv::kSkipEmptyParts)) {
                    opts.traceModules.append(m.trimmed());
                }
            }
            else if (a == QLatin1String("--keep-sandbox")) { opts.retainSandbox = true; }
            else if (a == QLatin1String("--json")) { jsonMode = true; }
            else {
                std::fprintf(stderr, "ERROR: unknown replay-stress option '%s'\n", qPrintable(a));
                return 2;
            }
        }

        wv::TestRunner runner([displayBackend](const QString &workDir) -> wv::IDisplayDriver * {
            if (displayBackend.compare(QLatin1String("xephyr"), Qt::CaseInsensitive) == 0) {
                return new wv::XephyrDisplayDriver(workDir);
            }
            return new wv::XvfbDisplayDriver(workDir);
        });
        const wv::RunOutcome outcome = runner.run(opts);
        if (jsonMode || true) {
            printJson(QJsonObject{
                {"run_id", outcome.result.runId},
                {"execution_mode", outcome.result.executionMode},
                {"verdict", wv::toString(outcome.result.summary.verdict)},
                {"run_status", wv::toString(outcome.result.runStatus)},
                {"report_dir", outcome.reportDir},
                {"published", outcome.published},
                {"stress_steps", outcome.result.stressStepResults},
                {"summary", outcome.result.summary.toJson()},
            });
        }
        return (outcome.published
                && outcome.result.runStatus == wv::RunStatus::Completed
                && (outcome.result.summary.verdict == wv::Verdict::Pass
                    || outcome.result.summary.verdict == wv::Verdict::ConditionalPass))
            ? 0 : 1;
    }

    if (args[1] == QLatin1String("select-regression")) {
        QString repoRoot, wineRepo, gitDiffSpec;
        QStringList changedFiles;
        bool jsonMode = false;
        for (int i = 2; i < args.size(); ++i) {
            const QString &a = args[i];
            if (a == QLatin1String("--repo") && i + 1 < args.size()) repoRoot = args[++i];
            else if (a == QLatin1String("--changed-files") && i + 1 < args.size()) {
                for (const QString &p : args[++i].split(QLatin1Char(','), wv::kSkipEmptyParts)) {
                    changedFiles.append(p.trimmed());
                }
            } else if (a == QLatin1String("--changed-file") && i + 1 < args.size()) {
                changedFiles.append(args[++i].trimmed());
            } else if (a == QLatin1String("--wine-repo") && i + 1 < args.size()) {
                wineRepo = args[++i];
            } else if (a == QLatin1String("--git-diff") && i + 1 < args.size()) {
                gitDiffSpec = args[++i];
            } else if (a == QLatin1String("--json")) {
                jsonMode = true;
            } else {
                std::fprintf(stderr, "ERROR: unknown select-regression option '%s'\n", qPrintable(a));
                return 2;
            }
        }
        if (repoRoot.isEmpty()) {
            std::fputs("ERROR: select-regression requires --repo <regression_root>\n", stderr);
            return 2;
        }
        if (!wineRepo.isEmpty()) {
            QStringList gitFiles;
            QString gitErr;
            if (!wv::WineCallIndex::collectChangedFilesFromGit(wineRepo, gitDiffSpec, &gitFiles, &gitErr)) {
                printJson(QJsonObject{{"ok", false}, {"error", gitErr}});
                return 1;
            }
            for (const QString &gf : gitFiles) {
                if (!changedFiles.contains(gf)) changedFiles.append(gf);
            }
        }
        if (changedFiles.isEmpty()) {
            std::fputs("ERROR: select-regression requires --changed-files or --wine-repo\n", stderr);
            return 2;
        }
        wv::RegressionSelectionResult sel;
        QString err;
        if (!wv::WineCallIndex::selectRegressionForChangedFiles(repoRoot, changedFiles, &sel, &err)) {
            printJson(QJsonObject{{"ok", false}, {"error", err}});
            return 1;
        }
        QJsonObject out = sel.toJson();
        out.insert(QStringLiteral("ok"), true);
        if (jsonMode || true) printJson(out);
        return 0;
    }

    if (args[1] == QLatin1String("compare")) {
        if (args.size() < 4) {
            std::fputs("ERROR: compare requires <report_dir_a> <report_dir_b>\n", stderr);
            return 2;
        }
        QString outDir;
        QStringList selectedCases;
        bool jsonMode = false;
        bool allowLegacyUnmarked = false;
        bool enableAi = false;
        CliAiOverrides aiOv;
        for (int i = 4; i < args.size(); ++i) {
            if (args[i] == QLatin1String("--out")) {
                if (i + 1 >= args.size()) {
                    std::fputs("ERROR: missing value for --out\n", stderr);
                    return 2;
                }
                outDir = args[++i];
            } else if (args[i] == QLatin1String("--cases")) {
                if (i + 1 >= args.size()) {
                    std::fputs("ERROR: missing value for --cases\n", stderr);
                    return 2;
                }
                for (const QString &c : args[++i].split(QLatin1Char(','), wv::kSkipEmptyParts)) {
                    selectedCases.append(c.trimmed());
                }
            } else if (args[i] == QLatin1String("--json")) {
                jsonMode = true;
            } else if (args[i] == QLatin1String("--allow-legacy-unmarked")) {
                allowLegacyUnmarked = true;
            } else if (args[i] == QLatin1String("--ai")) {
                enableAi = true;
            } else if (args[i] == QLatin1String("--ai-provider") && i + 1 < args.size()) {
                aiOv.providerId = args[++i];
            } else if (args[i] == QLatin1String("--ai-model") && i + 1 < args.size()) {
                aiOv.model = args[++i];
                aiOv.hasModel = true;
            } else if (args[i] == QLatin1String("--ai-endpoint") && i + 1 < args.size()) {
                aiOv.endpoint = args[++i];
                aiOv.hasEndpoint = true;
            } else if (args[i] == QLatin1String("--ai-config") && i + 1 < args.size()) {
                aiOv.configPath = args[++i];
            } else if (args[i] == QLatin1String("--ai-api-key") && i + 1 < args.size()) {
                aiOv.apiKey = args[++i];
            } else {
                std::fprintf(stderr, "ERROR: unknown compare option '%s'\n", qPrintable(args[i]));
                return 2;
            }
        }
        std::unique_ptr<wv::AiGateway> aiGw;
        if (enableAi) {
            wv::AiConfig aiCfg;
            QString aiErr;
            if (!resolveCliAiConfig(aiOv, &aiCfg, &aiErr)) {
                printJson(QJsonObject{{"ok", false}, {"error", aiErr}});
                return 2;
            }
            aiCfg.enabled = true;
            aiGw = std::make_unique<wv::AiGateway>(aiCfg);
        }
        wv::ComparisonReport rep;
        QString err;
        if (!wv::ParityComparator::compareRuns(args[2], args[3], outDir, &rep, &err,
                                               allowLegacyUnmarked, selectedCases, aiGw.get(), &g_cancelFlag)) {
            printJson(QJsonObject{{"ok", false}, {"error", err}});
            return 1;
        }
        if (jsonMode) {
            QJsonObject out = rep.toJson();
            out.insert(QStringLiteral("ok"), true);
            printJson(out);
        } else {
            const QByteArray md = wv::ParityComparator::renderMarkdown(rep).toUtf8();
            std::fwrite(md.constData(), 1, static_cast<size_t>(md.size()), stdout);
        }
        return 0;
    }

    if (args[1] == QLatin1String("windows-replay")) {
        if (args.size() < 3 || args[2] == QLatin1String("-h") || args[2] == QLatin1String("--help")) {
            printUsage();
            return (args.size() < 3) ? 2 : 0;
        }
        wv::WindowsReplayOptions wopts;
        wopts.sourceWineReportDir = args[2];
        wopts.cancelFlag = &g_cancelFlag;
        bool jsonMode = false;
        bool enableAi = false;
        CliAiOverrides aiOv;
        for (int i = 3; i < args.size(); ++i) {
            const QString &a = args[i];
            auto nextVal = [&](QString *dst) -> bool {
                if (i + 1 >= args.size()) {
                    std::fprintf(stderr, "ERROR: missing value for %s\n", qPrintable(a));
                    return false;
                }
                *dst = args[++i];
                return true;
            };
            QString tmp;
            if (a == QLatin1String("--adapter")) {
                if (!nextVal(&tmp)) return 2;
                if (!wv::parseWindowsAdapterType(tmp, &wopts.targetConfig.adapterType)) {
                    std::fprintf(stderr, "ERROR: unknown --adapter '%s'\n", qPrintable(tmp));
                    return 2;
                }
            } else if (a == QLatin1String("--vnc-host")) {
                if (!nextVal(&wopts.targetConfig.vncHost)) return 2;
            } else if (a == QLatin1String("--vnc-port")) {
                if (!nextVal(&tmp)) return 2;
                wopts.targetConfig.vncPort = static_cast<quint16>(tmp.toInt());
            } else if (a == QLatin1String("--vnc-password")) {
                if (!nextVal(&wopts.targetConfig.vncPassword)) return 2;
            } else if (a == QLatin1String("--qmp")) {
                if (!nextVal(&wopts.targetConfig.qmpEndpoint)) return 2;
            } else if (a == QLatin1String("--qga")) {
                if (!nextVal(&wopts.targetConfig.qgaEndpoint)) return 2;
            } else if (a == QLatin1String("--vm")) {
                if (!nextVal(&wopts.targetConfig.vmIdentifier)) return 2;
            } else if (a == QLatin1String("--snapshot")) {
                if (!nextVal(&wopts.targetConfig.snapshotName)) return 2;
            } else if (a == QLatin1String("--revert-snapshot")) {
                wopts.revertSnapshotBeforeRun = true;
            } else if (a == QLatin1String("--guest-user")) {
                if (!nextVal(&wopts.targetConfig.guestUser)) return 2;
            } else if (a == QLatin1String("--guest-password")) {
                if (!nextVal(&wopts.targetConfig.guestPassword)) return 2;
            } else if (a == QLatin1String("--guest-exe")) {
                if (!nextVal(&wopts.targetConfig.guestExePath)) return 2;
            } else if (a == QLatin1String("--launch-guest")) {
                wopts.launchGuestAppBeforeRun = true;
            } else if (a == QLatin1String("--win-agent")) {
                if (!nextVal(&wopts.targetConfig.winAgentUrl)) return 2;
            } else if (a == QLatin1String("--payload")) {
                if (!nextVal(&wopts.localPayloadPath)) return 2;
            } else if (a == QLatin1String("--allow-payload-mismatch")) {
                wopts.allowPayloadMismatch = true;
            } else if (a == QLatin1String("--out-dir")) {
                if (!nextVal(&wopts.outputReportBaseDir)) return 2;
            } else if (a == QLatin1String("--compare-out")) {
                if (!nextVal(&wopts.compareOutputDir)) return 2;
            } else if (a == QLatin1String("--cases")) {
                if (!nextVal(&tmp)) return 2;
                for (const QString &c : tmp.split(QLatin1Char(','), wv::kSkipEmptyParts)) {
                    wopts.selectedCaseIds.append(c.trimmed());
                }
            } else if (a == QLatin1String("--ai")) {
                enableAi = true;
            } else if (a == QLatin1String("--ai-provider")) {
                if (!nextVal(&aiOv.providerId)) return 2;
            } else if (a == QLatin1String("--ai-model")) {
                if (!nextVal(&aiOv.model)) return 2;
                aiOv.hasModel = true;
            } else if (a == QLatin1String("--ai-endpoint")) {
                if (!nextVal(&aiOv.endpoint)) return 2;
                aiOv.hasEndpoint = true;
            } else if (a == QLatin1String("--ai-config")) {
                if (!nextVal(&aiOv.configPath)) return 2;
            } else if (a == QLatin1String("--ai-api-key")) {
                if (!nextVal(&aiOv.apiKey)) return 2;
            } else if (a == QLatin1String("--json")) {
                jsonMode = true;
            } else {
                std::fprintf(stderr, "ERROR: unknown windows-replay option '%s'\n", qPrintable(a));
                return 2;
            }
        }
        std::unique_ptr<wv::AiGateway> aiGw;
        if (enableAi) {
            wv::AiConfig aiCfg;
            QString aiErr;
            if (!resolveCliAiConfig(aiOv, &aiCfg, &aiErr)) {
                printJson(QJsonObject{{"ok", false}, {"error", aiErr}});
                return 2;
            }
            aiCfg.enabled = true;
            aiGw = std::make_unique<wv::AiGateway>(aiCfg);
            wopts.aiGateway = aiGw.get();
        }
        const wv::WindowsReplayOutcome wout = wv::WindowsReplayRunner::run(wopts);
        if (jsonMode) {
            QJsonObject out{
                {"ok", wout.ok},
                {"error", wout.errorMessage},
                {"payload_verification_status", wout.payloadVerificationStatus},
                {"capabilities", wout.capabilities.toJson()},
                {"windows_report_dir", wout.windowsReportDir},
                {"windows_verdict", wv::toString(wout.windowsResult.summary.verdict)},
                {"windows_summary", wout.windowsResult.summary.toJson()},
                {"comparison_executed", wout.comparisonExecuted},
                {"comparison_dir", wout.comparisonDir},
            };
            if (wout.comparisonExecuted) {
                out.insert(QStringLiteral("comparison"), wout.comparisonReport.toJson());
            }
            printJson(out);
        } else {
            std::printf("Windows Replay : %s\n", wout.ok ? "OK" : "FAILED");
            std::printf("Capabilities   : %s\n", qPrintable(wout.capabilities.summary));
            std::printf("Report Dir     : %s\n", qPrintable(wout.windowsReportDir));
            if (!wout.errorMessage.isEmpty()) {
                std::printf("Error          : %s\n", qPrintable(wout.errorMessage));
            }
            if (wout.comparisonExecuted) {
                std::printf("Compare Dir    : %s (gate=%s)\n",
                            qPrintable(wout.comparisonDir),
                            wout.comparisonReport.regressionGatePassed ? "PASS" : "BLOCKED");
            }
        }
        return wout.ok ? 0 : 1;
    }

    if (args[1] == QLatin1String("ai-test")) {
        CliAiOverrides aiOv;
        bool saveCfg = false;
        bool jsonMode = false;
        for (int i = 2; i < args.size(); ++i) {
            const QString &a = args[i];
            auto nextVal = [&](QString *dst) -> bool {
                if (i + 1 >= args.size()) {
                    std::fprintf(stderr, "ERROR: missing value for %s\n", qPrintable(a));
                    return false;
                }
                *dst = args[++i];
                return true;
            };
            if (a == QLatin1String("-h") || a == QLatin1String("--help")) {
                printUsage();
                return 0;
            } else if (a == QLatin1String("--ai-provider")) {
                if (!nextVal(&aiOv.providerId)) return 2;
            } else if (a == QLatin1String("--ai-endpoint")) {
                if (!nextVal(&aiOv.endpoint)) return 2;
                aiOv.hasEndpoint = true;
            } else if (a == QLatin1String("--ai-model")) {
                if (!nextVal(&aiOv.model)) return 2;
                aiOv.hasModel = true;
            } else if (a == QLatin1String("--ai-vision-model")) {
                if (!nextVal(&aiOv.visionModel)) return 2;
                aiOv.hasVisionModel = true;
            } else if (a == QLatin1String("--ai-api-key")) {
                if (!nextVal(&aiOv.apiKey)) return 2;
                aiOv.hasApiKey = true;
            } else if (a == QLatin1String("--ai-api-key-file")) {
                if (!nextVal(&aiOv.apiKeyFile)) return 2;
                aiOv.hasApiKeyFile = true;
            } else if (a == QLatin1String("--ai-api-key-env")) {
                if (!nextVal(&aiOv.apiKeyEnvVar)) return 2;
                aiOv.hasApiKeyEnvVar = true;
            } else if (a == QLatin1String("--ai-text-only")) {
                aiOv.forceTextOnly = true;
            } else if (a == QLatin1String("--ai-config")) {
                if (!nextVal(&aiOv.configPath)) return 2;
            } else if (a == QLatin1String("--save")) {
                saveCfg = true;
            } else if (a == QLatin1String("--json")) {
                jsonMode = true;
            } else {
                std::fprintf(stderr, "ERROR: unknown option '%s'\n", qPrintable(a));
                return 2;
            }
        }

        wv::AiConfig cfg;
        QString resolveErr;
        if (!resolveCliAiConfig(aiOv, &cfg, &resolveErr)) {
            if (jsonMode) {
                printJson(QJsonObject{{"ok", false}, {"error", resolveErr}});
            } else {
                std::fprintf(stderr, "ERROR: %s\n", qPrintable(resolveErr));
            }
            return 2;
        }
        cfg.enabled = true;

        QString savedPath;
        if (saveCfg) {
            const QString targetPath = aiOv.configPath.isEmpty() ? wv::AiConfig::defaultConfigPath() : aiOv.configPath;
            QString saveErr;
            if (!wv::AiConfig::saveToFile(targetPath, cfg, &saveErr)) {
                if (jsonMode) {
                    printJson(QJsonObject{{"ok", false}, {"error", saveErr}});
                } else {
                    std::fprintf(stderr, "ERROR: failed to save AI config: %s\n", qPrintable(saveErr));
                }
                return 1;
            }
            savedPath = targetPath;
        }

        wv::AiGateway gw(cfg);
        QStringList models;
        QString detail;
        bool ok = gw.listModels(&models, &detail, &g_cancelFlag);
        if (!ok) {
            // Fallback to checkHealth (handles gateways without /models that support /chat/completions)
            ok = gw.checkHealth(&detail, &g_cancelFlag);
        }

        QJsonArray modelsArr;
        for (const QString &m : models) modelsArr.append(m);
        const QJsonObject out{
            {"ok", ok},
            {"provider_id", cfg.providerId},
            {"endpoint", wv::AiConfig::normalizeEndpointUrl(cfg.endpoint)},
            {"model", cfg.model},
            {"vision_model", cfg.visionModel},
            {"vision_mode", cfg.shouldSendVisionImage() ? QStringLiteral("multimodal") : QStringLiteral("text_only")},
            {"api_key_configured", cfg.hasApiKey()},
            {"api_key_masked", cfg.maskedApiKey()},
            {"models", modelsArr},
            {"detail", detail},
            {"saved_path", savedPath},
        };
        if (jsonMode) {
            printJson(out);
        } else {
            std::printf("AI Connectivity: %s\n", ok ? "OK" : "FAILED");
            std::printf("  Provider   : %s\n", qPrintable(cfg.providerId));
            std::printf("  Endpoint   : %s\n", qPrintable(wv::AiConfig::normalizeEndpointUrl(cfg.endpoint)));
            std::printf("  Model      : %s (%s)\n", qPrintable(cfg.model),
                        cfg.shouldSendVisionImage() ? "multimodal" : "text-only");
            std::printf("  API Key    : %s\n",
                        cfg.hasApiKey() ? qPrintable(cfg.maskedApiKey()) : "(none)");
            std::printf("  Detail     : %s\n", qPrintable(detail));
            if (!savedPath.isEmpty()) {
                std::printf("  Saved To   : %s (mode 0600)\n", qPrintable(savedPath));
            }
        }
        return ok ? 0 : 1;
    }

    if (args[1] == QLatin1String("tutorial-fetch")) {
        if (args.size() < 3 || args[2] == QLatin1String("-h") || args[2] == QLatin1String("--help")) {
            printUsage();
            return (args.size() >= 3) ? 0 : 2;
        }
        const QString targetArg = args[2];
        QString appVersion;
        QString outDir;
        QStringList tutFiles, tutVideos, tutUrls;
        bool webSearch = true;
        bool disableCache = false;
        bool aiEnabled = false;
        bool jsonMode = false;
        CliAiOverrides aiOv;

        for (int i = 3; i < args.size(); ++i) {
            const QString &a = args[i];
            auto nextVal = [&](QString *dst) -> bool {
                if (i + 1 >= args.size()) {
                    std::fprintf(stderr, "ERROR: missing value for %s\n", qPrintable(a));
                    return false;
                }
                *dst = args[++i];
                return true;
            };
            if (a == QLatin1String("--app-version")) { if (!nextVal(&appVersion)) return 2; }
            else if (a == QLatin1String("--out-dir")) { if (!nextVal(&outDir)) return 2; }
            else if (a == QLatin1String("--tutorial-file")) { QString v; if (!nextVal(&v)) return 2; tutFiles.append(v); }
            else if (a == QLatin1String("--tutorial-video")) { QString v; if (!nextVal(&v)) return 2; tutVideos.append(v); }
            else if (a == QLatin1String("--tutorial-dir")) { QString v; if (!nextVal(&v)) return 2; tutVideos.append(v); }
            else if (a == QLatin1String("--tutorial-url")) { QString v; if (!nextVal(&v)) return 2; tutUrls.append(v); }
            else if (a == QLatin1String("--web-tutorial")) { webSearch = true; }
            else if (a == QLatin1String("--no-web-tutorial")) { webSearch = false; }
            else if (a == QLatin1String("--no-tutorial-cache")) { disableCache = true; }
            else if (a == QLatin1String("--search-provider")) { if (!nextVal(&aiOv.searchProvider)) return 2; aiOv.hasSearchProvider = true; }
            else if (a == QLatin1String("--search-endpoint")) { if (!nextVal(&aiOv.searchEndpoint)) return 2; aiOv.hasSearchEndpoint = true; }
            else if (a == QLatin1String("--search-api-key")) { if (!nextVal(&aiOv.searchApiKey)) return 2; aiOv.hasSearchApiKey = true; }
            else if (a == QLatin1String("--ai")) { aiEnabled = true; }
            else if (a == QLatin1String("--ai-config")) { if (!nextVal(&aiOv.configPath)) return 2; aiEnabled = true; }
            else if (a == QLatin1String("--json")) { jsonMode = true; }
            else {
                std::fprintf(stderr, "ERROR: unknown tutorial-fetch option '%s'\n", qPrintable(a));
                return 2;
            }
        }

        wv::TutorialIngestOptions tOpts;
        if (QFileInfo::exists(targetArg)) {
            wv::AppManifest man;
            QString err;
            if (wv::PackageAnalyzer::analyze(targetArg, &man, &err, nullptr, &g_cancelFlag) && !man.entries.isEmpty()) {
                tOpts.appName = man.entries.first().displayName.isEmpty() ? man.debPackage : man.entries.first().displayName;
                tOpts.appVersion = appVersion.isEmpty() ? man.debVersion : appVersion;
                tOpts.packageName = man.debPackage;
            } else {
                tOpts.appName = QFileInfo(targetArg).completeBaseName();
                tOpts.appVersion = appVersion;
            }
        } else {
            tOpts.appName = targetArg;
            tOpts.appVersion = appVersion;
        }

        wv::AiConfig aiCfg;
        QString cfgErr;
        (void)resolveCliAiConfig(aiOv, &aiCfg, &cfgErr);
        std::unique_ptr<wv::AiGateway> gw;
        if (aiEnabled) {
            aiCfg.enabled = true;
            gw = std::make_unique<wv::AiGateway>(aiCfg);
        }

        tOpts.localDocFiles = tutFiles;
        tOpts.localVideoFiles = tutVideos;
        tOpts.userUrls = tutUrls;
        tOpts.enableWebSearch = webSearch;
        tOpts.webSearchProvider = aiCfg.webSearchProvider;
        tOpts.webSearchEndpoint = aiCfg.webSearchEndpoint;
        tOpts.webSearchApiKey = aiCfg.resolveWebSearchApiKey();
        tOpts.maxWebPages = aiCfg.maxWebTutorialPages;
        tOpts.maxVideoKeyframes = aiCfg.maxVideoKeyframes;
        tOpts.disableCache = disableCache;

        const wv::TutorialBundle b = wv::TutorialIngestor::ingest(
            tOpts, gw.get(), nullptr,
            [jsonMode](const wv::TutorialIngestProgress &tp) {
                if (!jsonMode) {
                    std::fprintf(stderr, "[%3d%%] %s\n", std::clamp(tp.percent, 0, 100), qPrintable(tp.detail));
                    std::fflush(stderr);
                }
            },
            &g_cancelFlag);

        QString srcPath, mdPath, expErr;
        if (!outDir.isEmpty()) {
            if (!wv::TutorialIngestor::exportArtifacts(b, outDir, &srcPath, &mdPath, &expErr)) {
                std::fprintf(stderr, "ERROR: %s\n", qPrintable(expErr));
                return 1;
            }
        }
        if (jsonMode) {
            QJsonObject out = b.toJson(false);
            if (!srcPath.isEmpty()) out.insert(QStringLiteral("sources_path"), srcPath);
            if (!mdPath.isEmpty()) out.insert(QStringLiteral("distilled_md_path"), mdPath);
            printJson(out);
        } else {
            std::printf("App           : %s %s\n", qPrintable(b.appName), qPrintable(b.appVersion));
            std::printf("Provider      : %s (cache=%s)\n", qPrintable(b.searchProviderUsed), b.usedWebCache ? "yes" : "no");
            std::printf("Summary       : %s\n", qPrintable(b.summary));
            std::printf("Bundle SHA256 : %s\n", qPrintable(b.bundleSha256));
            if (!srcPath.isEmpty()) {
                std::printf("Sources JSON  : %s\n", qPrintable(srcPath));
                std::printf("Distilled MD  : %s\n", qPrintable(mdPath));
            }
        }
        return b.cancelled ? 1 : 0;
    }

    if (args[1] == QLatin1String("ai-plan")) {
        if (args.size() < 3 || args[2] == QLatin1String("-h") || args[2] == QLatin1String("--help")) {
            printUsage();
            return (args.size() >= 3) ? 0 : 2;
        }
        const QString inputPath = args[2];
        QString entryId, explicitProfile, outDir;
        QString profilesDir = resolveDefaultProfilesDir();
        bool aiEnabled = false;
        bool jsonMode = false;
        int minCases = 120;
        QStringList tutFiles, tutVideos, tutUrls;
        bool webTutorial = true;
        bool webTutorialExplicit = false;
        bool disableTutorialCache = false;
        CliAiOverrides aiOv;

        for (int i = 3; i < args.size(); ++i) {
            const QString &a = args[i];
            auto nextVal = [&](QString *dst) -> bool {
                if (i + 1 >= args.size()) {
                    std::fprintf(stderr, "ERROR: missing value for %s\n", qPrintable(a));
                    return false;
                }
                *dst = args[++i];
                return true;
            };
            if (a == QLatin1String("--entry")) { if (!nextVal(&entryId)) return 2; }
            else if (a == QLatin1String("--profile")) { if (!nextVal(&explicitProfile)) return 2; }
            else if (a == QLatin1String("--profiles-dir")) { if (!nextVal(&profilesDir)) return 2; }
            else if (a == QLatin1String("--out-dir")) { if (!nextVal(&outDir)) return 2; }
            else if (a == QLatin1String("--min-cases")) { QString v; if (!nextVal(&v)) return 2; minCases = std::max(10, v.toInt()); }
            else if (a == QLatin1String("--ai")) { aiEnabled = true; }
            else if (a == QLatin1String("--ai-provider")) { if (!nextVal(&aiOv.providerId)) return 2; aiEnabled = true; }
            else if (a == QLatin1String("--ai-endpoint")) { if (!nextVal(&aiOv.endpoint)) return 2; aiOv.hasEndpoint = true; aiEnabled = true; }
            else if (a == QLatin1String("--ai-model")) { if (!nextVal(&aiOv.model)) return 2; aiOv.hasModel = true; aiEnabled = true; }
            else if (a == QLatin1String("--ai-api-key")) { if (!nextVal(&aiOv.apiKey)) return 2; aiOv.hasApiKey = true; aiEnabled = true; }
            else if (a == QLatin1String("--ai-api-key-file")) { if (!nextVal(&aiOv.apiKeyFile)) return 2; aiOv.hasApiKeyFile = true; aiEnabled = true; }
            else if (a == QLatin1String("--ai-api-key-env")) { if (!nextVal(&aiOv.apiKeyEnvVar)) return 2; aiOv.hasApiKeyEnvVar = true; aiEnabled = true; }
            else if (a == QLatin1String("--ai-config")) { if (!nextVal(&aiOv.configPath)) return 2; aiEnabled = true; }
            else if (a == QLatin1String("--tutorial-file")) { QString v; if (!nextVal(&v)) return 2; tutFiles.append(v); }
            else if (a == QLatin1String("--tutorial-video")) { QString v; if (!nextVal(&v)) return 2; tutVideos.append(v); }
            else if (a == QLatin1String("--tutorial-dir")) { QString v; if (!nextVal(&v)) return 2; tutVideos.append(v); }
            else if (a == QLatin1String("--tutorial-url")) { QString v; if (!nextVal(&v)) return 2; tutUrls.append(v); }
            else if (a == QLatin1String("--web-tutorial")) { webTutorialExplicit = true; webTutorial = true; }
            else if (a == QLatin1String("--no-web-tutorial")) { webTutorialExplicit = true; webTutorial = false; }
            else if (a == QLatin1String("--no-tutorial-cache")) { disableTutorialCache = true; }
            else if (a == QLatin1String("--search-provider")) { if (!nextVal(&aiOv.searchProvider)) return 2; aiOv.hasSearchProvider = true; }
            else if (a == QLatin1String("--search-endpoint")) { if (!nextVal(&aiOv.searchEndpoint)) return 2; aiOv.hasSearchEndpoint = true; }
            else if (a == QLatin1String("--search-api-key")) { if (!nextVal(&aiOv.searchApiKey)) return 2; aiOv.hasSearchApiKey = true; }
            else if (a == QLatin1String("--json")) { jsonMode = true; }
            else {
                std::fprintf(stderr, "ERROR: unknown ai-plan option '%s'\n", qPrintable(a));
                return 2;
            }
        }

        wv::AppManifest manifest;
        QString err;
        if (!wv::PackageAnalyzer::analyze(inputPath, &manifest, &err, nullptr, &g_cancelFlag)) {
            printJson(QJsonObject{{"ok", false}, {"error", err}});
            return 1;
        }
        wv::CandidateEntry selected;
        bool foundEntry = false;
        if (!entryId.isEmpty()) {
            for (const auto &e : manifest.entries) {
                if (e.entryId == entryId) { selected = e; foundEntry = true; break; }
            }
        } else if (!manifest.entries.isEmpty()) {
            selected = manifest.entries.first();
            foundEntry = true;
        }
        if (!foundEntry || !selected.valid) {
            printJson(QJsonObject{{"ok", false}, {"error", QStringLiteral("No valid entry selected for ai-plan")}});
            return 1;
        }

        QString regErr;
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profilesDir, &regErr);
        wv::TestPlan basePlan;
        QList<wv::ValidationError> planErrs;
        QString bCode, bMsg;
        (void)wv::PlanCompiler::compile(selected, profilesDir, explicitProfile,
                                        aiEnabled ? wv::Intensity::High : wv::Intensity::Low,
                                        aiEnabled, QStringLiteral("skip"),
                                        &reg, &basePlan, &planErrs, &bCode, &bMsg);

        std::unique_ptr<wv::AiGateway> gw;
        wv::AiConfig cfg;
        {
            QString resErr;
            if (!resolveCliAiConfig(aiOv, &cfg, &resErr) && aiEnabled) {
                std::fprintf(stderr, "ERROR: %s\n", qPrintable(resErr));
                return 2;
            }
        }
        if (aiEnabled) {
            cfg.enabled = true;
            gw = std::make_unique<wv::AiGateway>(cfg);
        }

        wv::AiAuthoringOptions aOpts;
        aOpts.targetMinCasesKnown = minCases;
        aOpts.intensity = basePlan.intensity;
        const bool effWebTut = webTutorialExplicit
            ? webTutorial
            : (cfg.enableWebTutorialSearch && cfg.webSearchProvider != QLatin1String("off")
               && !qEnvironmentVariableIsSet("WINEVERITY_DISABLE_WEB_TUTORIAL"));
        if (!tutFiles.isEmpty() || !tutVideos.isEmpty() || !tutUrls.isEmpty() || effWebTut) {
            wv::TutorialIngestOptions tOpts;
            tOpts.appName = selected.displayName.isEmpty() ? manifest.debPackage : selected.displayName;
            tOpts.appVersion = manifest.debVersion;
            tOpts.packageName = manifest.debPackage;
            tOpts.domainHint = basePlan.appProfile;
            tOpts.localDocFiles = tutFiles;
            tOpts.localVideoFiles = tutVideos;
            tOpts.userUrls = tutUrls;
            tOpts.enableWebSearch = effWebTut;
            tOpts.webSearchProvider = cfg.webSearchProvider;
            tOpts.webSearchEndpoint = cfg.webSearchEndpoint;
            tOpts.webSearchApiKey = cfg.resolveWebSearchApiKey();
            tOpts.maxWebPages = cfg.maxWebTutorialPages;
            tOpts.maxVideoKeyframes = cfg.maxVideoKeyframes;
            tOpts.disableCache = disableTutorialCache;
            aOpts.tutorialBundle = wv::TutorialIngestor::ingest(
                tOpts, gw.get(), nullptr,
                [jsonMode](const wv::TutorialIngestProgress &tp) {
                    if (!jsonMode) {
                        std::fprintf(stderr, "[TUT %3d%%] %s\n", std::clamp(tp.percent, 0, 100), qPrintable(tp.detail));
                        std::fflush(stderr);
                    }
                },
                &g_cancelFlag);
        }
        auto cb = [jsonMode](const wv::AiAuthoringProgress &ap) {
            if (!jsonMode) {
                std::fprintf(stderr, "[%3d%%] %s\n", std::clamp(ap.percent, 0, 100), qPrintable(ap.detail));
                std::fflush(stderr);
            }
        };
        const wv::AiAuthoringResult ar = wv::AppCaseAuthor::authorCasesWithAiDialogue(
            gw.get(), manifest, selected, basePlan, reg, aOpts, cb, &g_cancelFlag);

        QString docPath, casesPath, txPath, expErr;
        if (ar.ok && !outDir.isEmpty()) {
            if (!wv::AppCaseAuthor::exportAuthoredArtifacts(ar, outDir, &docPath, &casesPath, &txPath, &expErr)) {
                std::fprintf(stderr, "ERROR: %s\n", qPrintable(expErr));
                return 1;
            }
        }
        if (jsonMode) {
            QJsonObject out = ar.toJson();
            if (!docPath.isEmpty()) out.insert(QStringLiteral("doc_path"), docPath);
            if (!casesPath.isEmpty()) out.insert(QStringLiteral("cases_path"), casesPath);
            if (!txPath.isEmpty()) out.insert(QStringLiteral("transcript_path"), txPath);
            printJson(out);
        } else {
            std::printf("Target        : %s %s (%s)\n",
                        qPrintable(ar.recognition.canonicalName),
                        qPrintable(ar.recognition.detectedVersion),
                        ar.recognition.isKnownMajorApp ? "Known Major App" : "Unknown / Universal");
            std::printf("Authored Cases: %d (AI direct=%d, Doc-derived=%d, AI calls=%d)\n",
                        ar.authoredCases.size(), ar.aiParsedCaseCount, ar.docDerivedCaseCount, ar.aiCallsUsed);
            std::printf("Summary       : %s\n", qPrintable(ar.summary));
            if (!docPath.isEmpty()) {
                std::printf("Product Doc   : %s\n", qPrintable(docPath));
                std::printf("Cases JSON    : %s\n", qPrintable(casesPath));
            }
        }
        return ar.ok ? 0 : 1;
    }

    if (args[1] == QLatin1String("run")) {
        if (args.size() < 3) {
            std::fputs("ERROR: run requires an input path\n", stderr);
            return 2;
        }
        if (args[2] == QLatin1String("-h") || args[2] == QLatin1String("--help")) {
            printUsage();
            return 0;
        }
        wv::RunOptions opts;
        opts.inputPath = args[2];
        opts.profilesDir = resolveDefaultProfilesDir();
        opts.cancelFlag = &g_cancelFlag;
        bool jsonMode = false;
        QString displayBackend = QStringLiteral("xvfb");
        CliAiOverrides aiOv;
        QString replayCatalogDir;
        int replayCount = 0;

        for (int i = 3; i < args.size(); ++i) {
            const QString &a = args[i];
            auto nextVal = [&](QString *dst) -> bool {
                if (i + 1 >= args.size()) {
                    std::fprintf(stderr, "ERROR: missing value for %s\n", qPrintable(a));
                    return false;
                }
                *dst = args[++i];
                return true;
            };

            if (a == QLatin1String("--display")) {
                if (!nextVal(&displayBackend)) return 2;
            } else if (a == QLatin1String("--entry")) {
                if (!nextVal(&opts.entryId)) return 2;
            } else if (a == QLatin1String("--profile")) {
                if (!nextVal(&opts.explicitProfileId)) return 2;
            } else if (a == QLatin1String("--requirements")) {
                if (!nextVal(&opts.requirementsPath)) return 2;
            } else if (a == QLatin1String("--profiles-dir")) {
                if (!nextVal(&opts.profilesDir)) return 2;
            } else if (a == QLatin1String("--report-dir")) {
                if (!nextVal(&opts.reportBaseDir)) return 2;
            } else if (a == QLatin1String("--intensity")) {
                QString v;
                if (!nextVal(&v) || !wv::parseIntensity(v, &opts.intensity)) {
                    std::fputs("ERROR: --intensity must be low or high\n", stderr);
                    return 2;
                }
            } else if (a == QLatin1String("--ai")) {
                opts.aiEnabled = true;
            } else if (a == QLatin1String("--ai-provider")) {
                if (!nextVal(&aiOv.providerId)) return 2;
            } else if (a == QLatin1String("--ai-endpoint")) {
                if (!nextVal(&aiOv.endpoint)) return 2;
                aiOv.hasEndpoint = true;
            } else if (a == QLatin1String("--ai-model")) {
                if (!nextVal(&aiOv.model)) return 2;
                aiOv.hasModel = true;
            } else if (a == QLatin1String("--ai-vision-model")) {
                if (!nextVal(&aiOv.visionModel)) return 2;
                aiOv.hasVisionModel = true;
            } else if (a == QLatin1String("--ai-api-key")) {
                if (!nextVal(&aiOv.apiKey)) return 2;
                aiOv.hasApiKey = true;
            } else if (a == QLatin1String("--ai-api-key-file")) {
                if (!nextVal(&aiOv.apiKeyFile)) return 2;
                aiOv.hasApiKeyFile = true;
            } else if (a == QLatin1String("--ai-api-key-env")) {
                if (!nextVal(&aiOv.apiKeyEnvVar)) return 2;
                aiOv.hasApiKeyEnvVar = true;
            } else if (a == QLatin1String("--ai-text-only")) {
                aiOv.forceTextOnly = true;
            } else if (a == QLatin1String("--ai-config")) {
                if (!nextVal(&aiOv.configPath)) return 2;
            } else if (a == QLatin1String("--max-vision-calls")) {
                QString v;
                if (!nextVal(&v)) return 2;
                aiOv.hasMaxVisionCalls = true;
                aiOv.maxVisionCalls = std::max(1, v.toInt());
            } else if (a == QLatin1String("--max-text-calls")) {
                QString v;
                if (!nextVal(&v)) return 2;
                aiOv.hasMaxTextCalls = true;
                aiOv.maxTextCalls = std::max(1, v.toInt());
            } else if (a == QLatin1String("--max-explore-depth")) {
                QString v;
                if (!nextVal(&v)) return 2;
                aiOv.hasMaxExploreDepth = true;
                aiOv.maxExploreDepth = std::max(1, v.toInt());
            } else if (a == QLatin1String("--ai-doc-cases")) {
                opts.enableAiDocAuthoring = true;
            } else if (a == QLatin1String("--tutorial-file")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.tutorialFiles.append(v);
            } else if (a == QLatin1String("--tutorial-video")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.tutorialVideos.append(v);
            } else if (a == QLatin1String("--tutorial-dir")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.tutorialVideos.append(v);
            } else if (a == QLatin1String("--tutorial-url")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.tutorialUrls.append(v);
            } else if (a == QLatin1String("--web-tutorial")) {
                opts.webTutorialSearchExplicit = true;
                opts.enableWebTutorialSearch = true;
            } else if (a == QLatin1String("--no-web-tutorial")) {
                opts.webTutorialSearchExplicit = true;
                opts.enableWebTutorialSearch = false;
            } else if (a == QLatin1String("--no-tutorial-cache")) {
                opts.disableTutorialCache = true;
            } else if (a == QLatin1String("--search-provider")) {
                if (!nextVal(&aiOv.searchProvider)) return 2;
                aiOv.hasSearchProvider = true;
            } else if (a == QLatin1String("--search-endpoint")) {
                if (!nextVal(&aiOv.searchEndpoint)) return 2;
                aiOv.hasSearchEndpoint = true;
            } else if (a == QLatin1String("--search-api-key")) {
                if (!nextVal(&aiOv.searchApiKey)) return 2;
                aiOv.hasSearchApiKey = true;
            } else if (a == QLatin1String("--min-planned-cases")) {
                QString v;
                if (!nextVal(&v)) return 2;
                aiOv.hasMinPlannedCases = true;
                aiOv.minPlannedCases = std::max(10, v.toInt());
            } else if (a == QLatin1String("--deep-ui-crawl")) {
                opts.deepUiCrawl = true;
            } else if (a == QLatin1String("--max-authored-cases")) {
                QString v;
                if (!nextVal(&v)) return 2;
                aiOv.hasMaxAuthoredCases = true;
                aiOv.maxAuthoredCases = std::max(100, v.toInt());
            } else if (a == QLatin1String("--max-exec-dynamic-cases")) {
                QString v;
                if (!nextVal(&v)) return 2;
                aiOv.hasMaxExecDynamicCases = true;
                aiOv.maxExecDynamicCases = std::max(0, v.toInt());
            } else if (a == QLatin1String("--export-dynamic-profile")) {
                if (!nextVal(&opts.exportDynamicProfilePath)) return 2;
            } else if (a == QLatin1String("--replay-catalog")) {
                if (!nextVal(&replayCatalogDir)) return 2;
            } else if (a == QLatin1String("--replay-count")) {
                QString v;
                if (!nextVal(&v)) return 2;
                replayCount = std::max(1, v.toInt());
            } else if (a == QLatin1String("--login")) {
                if (!nextVal(&opts.loginStrategy)) return 2;
            } else if (a == QLatin1String("--vnc-timeout-ms")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.vncTakeoverTimeoutMs = std::max(5000, v.toInt());
            } else if (a == QLatin1String("--keep-sandbox")) {
                opts.retainSandbox = true;
            } else if (a == QLatin1String("--use-installed-opt")) {
                opts.useInstalledAppRoot = true;
            } else if (a == QLatin1String("--verify-second-launch")) {
                opts.verifySecondLaunch = true;
            } else if (a == QLatin1String("--exit-action")) {
                if (!nextVal(&opts.exitAction)) return 2;
            } else if (a == QLatin1String("--ready-timeout-ms")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.readyTimeoutMsOverride = v.toInt();
            } else if (a == QLatin1String("--stable-window-ms")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.stableWindowMsOverride = std::max(0, v.toInt());
            } else if (a == QLatin1String("--max-auto-relaunch")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.maxAutoRelaunchOverride = std::max(0, v.toInt());
            } else if (a == QLatin1String("--exit-timeout-ms")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.gracefulExitTimeoutMsOverride = v.toInt();
            } else if (a == QLatin1String("--file-arg")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.fileArgs.append(v);
            } else if (a == QLatin1String("--change")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.intentionalChanges.append(v);
            } else if (a == QLatin1String("--trace-wine-api")) {
                opts.traceWineApi = true;
            } else if (a == QLatin1String("--trace-modules")) {
                QString v;
                if (!nextVal(&v)) return 2;
                for (const QString &m : v.split(QLatin1Char(','), wv::kSkipEmptyParts)) {
                    opts.traceModules.append(m.trimmed());
                }
            } else if (a == QLatin1String("--json")) {
                jsonMode = true;
            } else {
                std::fprintf(stderr, "ERROR: unknown option '%s'\n", qPrintable(a));
                return 2;
            }
        }

        if (opts.aiEnabled || opts.deepUiCrawl || opts.webTutorialSearchExplicit
            || !opts.tutorialFiles.isEmpty() || !opts.tutorialVideos.isEmpty() || !opts.tutorialUrls.isEmpty()
            || aiOv.hasSearchProvider || aiOv.hasSearchEndpoint || aiOv.hasSearchApiKey) {
            QString resolveErr;
            if (!resolveCliAiConfig(aiOv, &opts.aiConfig, &resolveErr)) {
                if (opts.aiEnabled) {
                    std::fprintf(stderr, "ERROR: %s\n", qPrintable(resolveErr));
                    return 2;
                }
            }
            opts.aiConfig.enabled = opts.aiEnabled;
            if (opts.aiEnabled) {
                opts.aiModel = opts.aiConfig.model;
            }
        }

        if (!replayCatalogDir.isEmpty()) {
            // Phase-2: replay a previous run's generated dynamic UI catalog (same planner as the GUI button)
            QList<wv::TestCaseSpec> catalog;
            QString catErr;
            if (!wv::DynamicReplayPlanner::loadCatalogFromReportDir(replayCatalogDir, &catalog, &catErr) || catalog.isEmpty()) {
                std::fprintf(stderr, "ERROR: cannot load replay catalog: %s\n", qPrintable(catErr.isEmpty() ? QStringLiteral("empty catalog") : catErr));
                return 2;
            }
            if (!opts.aiEnabled) {
                std::fprintf(stderr, "ERROR: --replay-catalog requires --ai (Phase-2 replay runs in HIGH + AI mode)\n");
                return 2;
            }
            wv::DynamicReplayPlanStats ps;
            ps.recordedRectsBackfilled = wv::DynamicReplayPlanner::backfillRecordedRects(
                catalog, replayCatalogDir + QStringLiteral("/replay_bundle/discovered_ui_tree.json"));
            const int cap = replayCount > 0 ? replayCount : std::max(1, opts.aiConfig.maxExecDynamicCases);
            const QList<wv::TestCaseSpec> chosen = wv::DynamicReplayPlanner::selectForReplay(catalog, cap, &ps);
            std::fprintf(stderr, "Replay plan   : %s\n", qPrintable(ps.summaryEn()));
            opts.intensity = wv::Intensity::High;
            opts.enableAiDocAuthoring = false;
            opts.deepUiCrawl = false;
            opts.executeGeneratedDynamicCases = false;
            opts.dynamicCatalogReplayMode = true;
            opts.dynamicReplayCases = chosen;
        }

        if (opts.loginStrategy == QLatin1String("manual_takeover")
            || opts.loginStrategy == QLatin1String("interactive")) {
            opts.takeoverCallback = [](const wv::VncTakeoverInfo &info) -> wv::TakeoverOutcome {
                std::fprintf(stderr,
                             "\n=== WineVerity Manual Login Takeover ===\n"
                             "Login dialog  : %s\n"
                             "VNC address   : %s:%d (localhost only)\n"
                             "One-time pass : %s\n"
                             "Press ENTER after completing login, or type 'skip' + ENTER to skip: ",
                             qPrintable(info.loginWindowTitle),
                             qPrintable(info.host), info.port,
                             qPrintable(info.oneTimePassword));
                std::fflush(stderr);

                int remaining = info.timeoutMs;
                while (remaining > 0) {
                    if (g_cancelFlag.load()) return wv::TakeoverOutcome::Cancelled;
                    pollfd pfd{};
                    pfd.fd = STDIN_FILENO;
                    pfd.events = POLLIN;
                    const int rc = ::poll(&pfd, 1, 200);
                    if (rc > 0 && (pfd.revents & POLLIN)) {
                        char line[64] = {};
                        if (std::fgets(line, sizeof(line), stdin)) {
                            const QString ans = QString::fromUtf8(line).trimmed().toLower();
                            if (ans == QLatin1String("skip") || ans == QLatin1String("s")) {
                                return wv::TakeoverOutcome::Skipped;
                            }
                            return wv::TakeoverOutcome::Completed;
                        }
                        return wv::TakeoverOutcome::Skipped;
                    }
                    remaining -= 200;
                }
                return wv::TakeoverOutcome::TimedOut;
            };
        }

        wv::TestRunner runner([displayBackend](const QString &workDir) -> wv::IDisplayDriver * {
            if (displayBackend.compare(QLatin1String("xephyr"), Qt::CaseInsensitive) == 0) {
                return new wv::XephyrDisplayDriver(workDir);
            }
            return new wv::XvfbDisplayDriver(workDir);
        });
        const wv::RunOutcome outcome = runner.run(opts);

        if (jsonMode) {
            QJsonObject out{
                {"run_id", outcome.result.runId},
                {"entry_id", outcome.result.entryId},
                {"verdict", wv::toString(outcome.result.summary.verdict)},
                {"run_status", wv::toString(outcome.result.runStatus)},
                {"cleanup_status", wv::toString(outcome.result.cleanupStatus)},
                {"report_dir", outcome.reportDir},
                {"published", outcome.published},
                {"publish_error", outcome.publishError},
                {"summary", outcome.result.summary.toJson()},
                {"telemetry", outcome.result.telemetry.toJson()},
            };
            if (!outcome.result.aiExploration.isEmpty()) {
                out.insert(QStringLiteral("ai_exploration"), outcome.result.aiExploration);
            }
            if (!outcome.result.aiDiagnostics.isEmpty()) {
                out.insert(QStringLiteral("ai_diagnostics"), outcome.result.aiDiagnostics);
            }
            printJson(out);
        } else {
            std::printf("Run ID        : %s\n", qPrintable(outcome.result.runId));
            std::printf("Verdict       : %s (%s)\n",
                        qPrintable(wv::toString(outcome.result.summary.verdict)),
                        qPrintable(outcome.result.summary.verdictReason));
            std::printf("Run / Cleanup : %s / %s\n",
                        qPrintable(wv::toString(outcome.result.runStatus)),
                        qPrintable(wv::toString(outcome.result.cleanupStatus)));
            std::printf("Pass / Cover  : %s | %s\n",
                        qPrintable(outcome.result.summary.fixedExecPassRateText),
                        qPrintable(outcome.result.summary.fixedCoverageRateText));
            if (outcome.published) {
                std::printf("Report Dir    : %s (PUBLISHED)\n", qPrintable(outcome.reportDir));
            } else {
                std::printf("Report Status : PUBLISH_FAILED (%s)\n", qPrintable(outcome.publishError));
                std::printf("Target Dir    : %s (NOT PUBLISHED)\n", qPrintable(outcome.reportDir));
            }
        }

        if (outcome.published
            && outcome.result.runStatus == wv::RunStatus::Completed
            && (outcome.result.summary.verdict == wv::Verdict::Pass
                || outcome.result.summary.verdict == wv::Verdict::ConditionalPass)) {
            return 0;
        }
        return 1;
    }

    std::fprintf(stderr, "ERROR: unknown subcommand '%s'\n", qPrintable(args[1]));
    printUsage();
    return 2;
}
