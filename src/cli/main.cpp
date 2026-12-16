#include "analyzer/package_analyzer.h"
#include "arch/arch_probe.h"
#include "display/xephyr_display_driver.h"
#include "display/xvfb_display_driver.h"
#include "engine/test_runner.h"
#include "engine/vnc_takeover.h"
#include "parity/parity_comparator.h"
#include "report/report_writer.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

#include <atomic>
#include <csignal>
#include <cstdio>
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
        "  wineverity-cli compare <report_dir_a> <report_dir_b> [--out <dir>] [--allow-legacy-unmarked] [--json]\n"
        "  wineverity-cli run <input> [options]\n"
        "    --display <xvfb|xephyr>     Display backend (default: xvfb)\n"
        "    --entry <entry_id>          Select candidate entry when package has multiple entries\n"
        "    --profile <profile_id>      Override domain profile (e.g. PROFILE_UTILITY_TOOL)\n"
        "    --profiles-dir <dir>        Directory containing profile JSON templates\n"
        "    --report-dir <dir>          Base directory for output run reports\n"
        "    --intensity <low|high>      Test intensity (default: low; high requires --ai)\n"
        "    --ai                        Enable AI mode (IP-1..IP-4, IP-6)\n"
        "    --ai-endpoint <url>         OpenAI-compatible / Ollama API base URL\n"
        "    --ai-model <name>           Text/chat model name\n"
        "    --ai-vision-model <name>    Multimodal VLM model name (optional)\n"
        "    --ai-api-key-env <VAR>      Environment variable holding API key\n"
        "    --max-vision-calls <N>      Max VLM calls per run (default: 80)\n"
        "    --max-explore-depth <N>     Max HIGH exploration depth (default: 4)\n"
        "    --export-dynamic-profile <path>  Save AI-discovered cases as LOW replay profile\n"
        "    --login <skip|manual_takeover|interactive>  Login gate strategy\n"
        "    --vnc-timeout-ms <N>        Manual VNC login takeover timeout (default: 180000)\n"
        "    --keep-sandbox              Retain temporary sandbox after teardown\n"
        "    --verify-second-launch      Re-launch once reusing same task prefix\n"
        "    --exit-action <wm_close|return_key>\n"
        "    --ready-timeout-ms <N>      Override readiness timeout\n"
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

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    app.setApplicationName(QStringLiteral("WineVerity"));
    app.setApplicationVersion(QStringLiteral("0.2.0"));

    std::signal(SIGINT, handleSignal);
    std::signal(SIGTERM, handleSignal);

    const QStringList args = app.arguments();
    if (args.size() < 2 || args[1] == QLatin1String("-h") || args[1] == QLatin1String("--help")) {
        printUsage();
        return 0;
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

    if (args[1] == QLatin1String("compare")) {
        if (args.size() < 4) {
            std::fputs("ERROR: compare requires <report_dir_a> <report_dir_b>\n", stderr);
            return 2;
        }
        QString outDir;
        bool jsonMode = false;
        bool allowLegacyUnmarked = false;
        for (int i = 4; i < args.size(); ++i) {
            if (args[i] == QLatin1String("--out")) {
                if (i + 1 >= args.size()) {
                    std::fputs("ERROR: missing value for --out\n", stderr);
                    return 2;
                }
                outDir = args[++i];
            } else if (args[i] == QLatin1String("--json")) {
                jsonMode = true;
            } else if (args[i] == QLatin1String("--allow-legacy-unmarked")) {
                allowLegacyUnmarked = true;
            } else {
                std::fprintf(stderr, "ERROR: unknown compare option '%s'\n", qPrintable(args[i]));
                return 2;
            }
        }
        wv::ComparisonReport rep;
        QString err;
        if (!wv::ParityComparator::compareRuns(args[2], args[3], outDir, &rep, &err, allowLegacyUnmarked)) {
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
                opts.aiConfig.enabled = true;
            } else if (a == QLatin1String("--ai-endpoint")) {
                if (!nextVal(&opts.aiConfig.endpoint)) return 2;
            } else if (a == QLatin1String("--ai-model")) {
                if (!nextVal(&opts.aiConfig.model)) return 2;
                opts.aiModel = opts.aiConfig.model;
            } else if (a == QLatin1String("--ai-vision-model")) {
                if (!nextVal(&opts.aiConfig.visionModel)) return 2;
            } else if (a == QLatin1String("--ai-api-key-env")) {
                if (!nextVal(&opts.aiConfig.apiKeyEnvVar)) return 2;
            } else if (a == QLatin1String("--max-vision-calls")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.aiConfig.maxVisionCalls = std::max(1, v.toInt());
            } else if (a == QLatin1String("--max-explore-depth")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.aiConfig.maxExploreDepth = std::max(1, v.toInt());
            } else if (a == QLatin1String("--export-dynamic-profile")) {
                if (!nextVal(&opts.exportDynamicProfilePath)) return 2;
            } else if (a == QLatin1String("--login")) {
                if (!nextVal(&opts.loginStrategy)) return 2;
            } else if (a == QLatin1String("--vnc-timeout-ms")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.vncTakeoverTimeoutMs = std::max(5000, v.toInt());
            } else if (a == QLatin1String("--keep-sandbox")) {
                opts.retainSandbox = true;
            } else if (a == QLatin1String("--verify-second-launch")) {
                opts.verifySecondLaunch = true;
            } else if (a == QLatin1String("--exit-action")) {
                if (!nextVal(&opts.exitAction)) return 2;
            } else if (a == QLatin1String("--ready-timeout-ms")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.readyTimeoutMsOverride = v.toInt();
            } else if (a == QLatin1String("--exit-timeout-ms")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.gracefulExitTimeoutMsOverride = v.toInt();
            } else if (a == QLatin1String("--file-arg")) {
                QString v;
                if (!nextVal(&v)) return 2;
                opts.fileArgs.append(v);
            } else if (a == QLatin1String("--json")) {
                jsonMode = true;
            } else {
                std::fprintf(stderr, "ERROR: unknown option '%s'\n", qPrintable(a));
                return 2;
            }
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
