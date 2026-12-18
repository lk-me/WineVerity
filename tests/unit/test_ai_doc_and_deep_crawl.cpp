#include "ai/ai_gateway.h"
#include "ai/app_case_author.h"
#include "display/display_driver.h"
#include "engine/case_executor.h"
#include "engine/deep_ui_crawler.h"
#include "engine/high_explorer.h"
#include "engine/run_recorder.h"
#include "engine/run_session.h"
#include "engine/step_executor.h"
#include "engine/test_runner.h"
#include "plan/action_registry.h"
#include "plan/plan_compiler.h"
#include "probe/control_probe.h"
#include "report/report_writer.h"
#include "util/qt_compat.h"

#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest/QtTest>

namespace {

// Deterministic mock OpenAI/DeepSeek transport simulating realistic Step-1 multi-turn doc + module authoring
class MockOfficeDocAiTransport final : public wv::IAiTransport {
public:
    int calls = 0;

    bool checkHealth(const wv::AiConfig &, QString *detailOut, const std::atomic<bool> *) override {
        if (detailOut) *detailOut = QStringLiteral("mock deepseek ok");
        return true;
    }

    wv::AiRawResponse chatCompletion(const wv::AiConfig &,
                                     const QString &,
                                     const QString &systemPrompt,
                                     const QString &userText,
                                     const QByteArray &,
                                     const std::atomic<bool> *) override {
        ++calls;
        wv::AiRawResponse r;
        r.ok = true;
        r.httpStatus = 200;

        if (systemPrompt.contains(QLatin1String("Senior QA Architect"))) {
            QJsonArray mods;
            const QStringList names = {
                QStringLiteral("文件与后台管理"), QStringLiteral("开始-剪贴板与字体"),
                QStringLiteral("开始-对齐与数字格式"), QStringLiteral("行列操作与插入列"),
                QStringLiteral("公式与函数引擎"), QStringLiteral("数据排序与筛选"),
                QStringLiteral("数据透视表与条件格式"), QStringLiteral("插入图表与图形"),
                QStringLiteral("页面布局与打印区域"), QStringLiteral("审阅批注与保护"),
                QStringLiteral("视图冻结窗格与缩放"), QStringLiteral("查找替换与高频恢复")
            };
            for (int i = 0; i < names.size(); ++i) {
                QJsonArray feats, menus, keys;
                for (int f = 1; f <= 8; ++f) {
                    feats.append(QStringLiteral("%1-功能点%2").arg(names[i]).arg(f));
                }
                menus.append(QStringLiteral("%1 > 表格 > 插入列").arg(names[i]));
                menus.append(QStringLiteral("%1 > 单元格 > 插入工作表行").arg(names[i]));
                keys.append(QStringLiteral("Ctrl+S"));
                mods.append(QJsonObject{
                    {"module_id", QStringLiteral("OFF%1").arg(i + 1)},
                    {"module_name", names[i]},
                    {"category_id", (i % 3 == 0) ? QStringLiteral("CAT_RENDER") : QStringLiteral("CAT_INTERACTION")},
                    {"summary", QStringLiteral("覆盖 %1 的全部可见按钮、下拉子项与快捷键").arg(names[i])},
                    {"sub_features", feats},
                    {"menu_paths", menus},
                    {"shortcuts", keys},
                });
            }
            const QJsonObject obj{
                {"product_doc_markdown", QStringLiteral("# Microsoft Excel 2024 使用手册\n\n覆盖 12 大功能区模块，含插入工作表列（插入列）、公式函数、数据透视表、冻结窗格与 PDF 导出。")},
                {"modules", mods},
            };
            r.content = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
            return r;
        }

        if (systemPrompt.contains(QLatin1String("Interactive AI QA Assistant"))) {
            QJsonArray extra;
            for (int i = 1; i <= 5; ++i) {
                extra.append(QJsonObject{
                    {"case_id", QStringLiteral("TC-CHAT-REF-%1").arg(i)},
                    {"name", QStringLiteral("追问补充：条件格式与数据透视表边界场景 #%1").arg(i)},
                    {"category_id", QStringLiteral("CAT_INTERACTION")},
                    {"severity", QStringLiteral("P1")},
                    {"steps", QJsonArray{
                        QJsonObject{{"id", "s1"}, {"action", "hotkey"}, {"keys", QJsonArray{"Ctrl", "T"}}},
                        QJsonObject{{"id", "s2"}, {"action", "hotkey"}, {"keys", QJsonArray{"Escape"}}},
                        QJsonObject{{"id", "s3"}, {"action", "assert_frame_not_blank"}}
                    }}
                });
            }
            r.content = QString::fromUtf8(QJsonDocument(QJsonObject{
                {"reply", QStringLiteral("已为您补充 5 条条件格式与数据透视表边界用例。")},
                {"cases", extra},
            }).toJson(QJsonDocument::Compact));
            return r;
        }

        // Per-module authoring turn: return 12 schema-valid cases per module (12 * 12 = 144 AI-authored cases!)
        QJsonArray arr;
        const int batchIdx = calls;
        for (int k = 1; k <= 12; ++k) {
            arr.append(QJsonObject{
                {"case_id", QStringLiteral("TC-AI-M%1-%2").arg(batchIdx).arg(k, 2, 10, QLatin1Char('0'))},
                {"name", QStringLiteral("模块批次%1-全量功能验证用例#%2（含插入列与子项）").arg(batchIdx).arg(k)},
                {"category_id", (k % 4 == 0) ? QStringLiteral("CAT_RENDER") : QStringLiteral("CAT_INTERACTION")},
                {"severity", (k <= 3) ? QStringLiteral("P1") : QStringLiteral("P2")},
                {"steps", QJsonArray{
                    QJsonObject{{"id", "s1"}, {"action", "click"}, {"target_name", QStringLiteral("插入列")}, {"target_path", QStringLiteral("插入 > 表格 > 插入列")}},
                    QJsonObject{{"id", "s2"}, {"action", "assert_frame_not_blank"}},
                    QJsonObject{{"id", "s3"}, {"action", "hotkey"}, {"keys", QJsonArray{"Escape"}}}
                }}
            });
        }
        r.content = QString::fromUtf8(QJsonDocument(QJsonObject{{"cases", arr}}).toJson(QJsonDocument::Compact));
        Q_UNUSED(userText);
        return r;
    }
};

// Realistic mock Office Ribbon UI state machine for post-login deep recursive crawling:
// 10 Ribbon Tabs -> clicking each tab exposes 8 dropdown/split buttons & 12 direct buttons ->
// clicking each dropdown/split button exposes 6 nested sub-items (including "插入 > 表格 > 插入列")!
// Total discovered distinct UI elements = ~600+, yielding >= 3,000 structured replayable cases!
struct FakeRibbonState {
    int activeTab = 0;         // 0..9
    int openDropdown = -1;     // -1 = closed, 0..7 = dropdown within activeTab
    int totalClicks = 0;
    int sensitiveOrDestructiveClicks = 0;
};

class FakeOfficeDisplayDriver final : public wv::IDisplayDriver {
public:
    explicit FakeOfficeDisplayDriver(FakeRibbonState *state) : m_state(state) {}

    QString driverName() const override { return QStringLiteral("fake_office_ribbon"); }
    QStringList capabilities() const override {
        return {QStringLiteral("display_capture"), QStringLiteral("window_match"),
                QStringLiteral("pointer"), QStringLiteral("keyboard"),
                QStringLiteral("window_control"), QStringLiteral("window_ping")};
    }
    QString displayName() const override { return QStringLiteral(":99"); }
    QString xauthFile() const override { return {}; }
    bool start(int, int, QString *) override { return true; }
    void stop() override {}
    bool isRunning() const override { return true; }
    QList<wv::WindowInfo> listWindows() override {
        wv::WindowInfo wi;
        wi.windowId = 0x1001;
        wi.title = QStringLiteral("Book1 - Microsoft Excel [Tab %1 Drop %2]")
                       .arg(m_state->activeTab).arg(m_state->openDropdown);
        wi.geometry = QRect(0, 0, 1280, 800);
        wi.supportsPing = true;
        return {wi};
    }
    quint64 activeWindow() override { return 0x1001; }
    bool activateWindow(quint64) override { return true; }
    bool pingWindow(quint64, int, int *rttMsOut) override {
        if (rttMsOut) *rttMsOut = 2;
        return true;
    }
    QImage captureWindow(quint64) override {
        QImage img(400, 300, QImage::Format_RGB32);
        img.fill(QColor(240 - (m_state->activeTab * 10),
                        242 - ((m_state->openDropdown + 1) * 8),
                        250));
        // Draw non-blank pattern so analyzeBlankness sees real UI content
        for (int y = 20; y < 240; y += 8) {
            for (int x = 20; x < 360; x += 6) {
                img.setPixel(x, y, qRgb(35 + (m_state->activeTab * 15), 70, 140));
            }
        }
        return img;
    }
    QImage captureScreen() override { return captureWindow(0x1001); }
    bool sendClick(int x, int y, int) override {
        m_state->totalClicks += 1;
        // Guard check: sensitive/destructive region parked at y >= 700
        if (y >= 700) {
            m_state->sensitiveOrDestructiveClicks += 1;
            return true;
        }
        // Row 1 (y in [20, 48]): 10 Ribbon tabs spaced by 100px
        if (y >= 20 && y <= 48 && x >= 10 && x < 1010) {
            m_state->activeTab = std::clamp((x - 10) / 100, 0, 9);
            m_state->openDropdown = -1;
            return true;
        }
        // Row 2 (y in [70, 100]): 8 expandable dropdown buttons spaced by 120px
        if (y >= 70 && y <= 100 && x >= 10 && x < 970) {
            m_state->openDropdown = std::clamp((x - 10) / 120, 0, 7);
            return true;
        }
        return true;
    }
    bool sendKeySym(quint32 keysym) override {
        if (keysym == 0xff1b) { // XK_Escape
            m_state->openDropdown = -1;
        }
        return true;
    }
    bool sendKeyDown(quint32 keysym) override {
        if (keysym == 0xff1b) m_state->openDropdown = -1;
        return true;
    }
    bool sendKeyUp(quint32) override { return true; }
    void releaseAllKeys() override {}
    bool closeWindow(quint64) override { return true; }

private:
    FakeRibbonState *m_state = nullptr;
};

class FakeOfficeControlProbe final : public wv::IControlProbe {
public:
    explicit FakeOfficeControlProbe(FakeRibbonState *state) : m_state(state) {}

    QString probeName() const override { return QStringLiteral("fake_office_msaa_probe"); }
    bool isAvailable() const override { return true; }

    wv::ControlTreeSnapshot probe(const wv::RunSession &, int) override {
        static const QStringList kTabs = {
            QStringLiteral("开始"), QStringLiteral("插入"), QStringLiteral("页面布局"),
            QStringLiteral("公式"), QStringLiteral("数据"), QStringLiteral("审阅"),
            QStringLiteral("视图"), QStringLiteral("设计"), QStringLiteral("切换"), QStringLiteral("开发工具")
        };
        static const QStringList kDropdowns = {
            QStringLiteral("表格"), QStringLiteral("单元格插入"), QStringLiteral("字体样式"),
            QStringLiteral("边框格式"), QStringLiteral("图表类型"), QStringLiteral("条件格式"),
            QStringLiteral("页面设置"), QStringLiteral("窗口视图")
        };
        static const QStringList kSubItems = {
            QStringLiteral("插入列"), QStringLiteral("插入行"), QStringLiteral("合并单元格"),
            QStringLiteral("自动调整列宽"), QStringLiteral("应用样式预设"), QStringLiteral("自定义对话框选项")
        };

        wv::ControlTreeSnapshot snap;
        snap.valid = true;
        snap.probeName = probeName();

        wv::WindowControlTree win;
        win.hwndHex = QStringLiteral("0x1001");
        win.pid = 4242;
        win.title = QStringLiteral("Book1 - Microsoft Excel");
        win.className = QStringLiteral("XLMAIN");
        win.rect = QRect(0, 0, 1280, 800);

        int cid = 0;
        // 1. Always expose all 10 top-level Ribbon tabs (y = 20..48)
        for (int t = 0; t < kTabs.size(); ++t) {
            wv::ControlNode tab;
            tab.controlId = QStringLiteral("tab_%1").arg(cid++);
            tab.sourceLayer = QStringLiteral("msaa");
            tab.className = QStringLiteral("NetUIHWND");
            tab.role = QStringLiteral("tab_item");
            tab.name = kTabs[t];
            tab.depth = 1;
            tab.expandable = true;
            tab.rect = QRect(10 + t * 100, 20, 90, 28);
            tab.visible = true;
            tab.enabled = true;
            win.controls.append(tab);
        }

        // 2. Expose Ribbon group buttons & 8 dropdown/split buttons for currently active tab
        const QString tabName = kTabs.value(m_state->activeTab, QStringLiteral("开始"));
        for (int d = 0; d < kDropdowns.size(); ++d) {
            wv::ControlNode dd;
            dd.controlId = QStringLiteral("dd_%1_%2").arg(m_state->activeTab).arg(d);
            dd.sourceLayer = QStringLiteral("msaa");
            dd.className = QStringLiteral("NetUIHWND");
            dd.role = QStringLiteral("dropdown_button");
            dd.name = kDropdowns[d];
            dd.parentPath = tabName;
            dd.depth = 2;
            dd.expandable = true;
            dd.rect = QRect(10 + d * 120, 70, 110, 30);
            dd.visible = true;
            dd.enabled = true;
            win.controls.append(dd);
        }
        // Also 10 regular push buttons per tab
        for (int b = 0; b < 10; ++b) {
            wv::ControlNode btn;
            btn.controlId = QStringLiteral("btn_%1_%2").arg(m_state->activeTab).arg(b);
            btn.sourceLayer = QStringLiteral("msaa");
            btn.className = QStringLiteral("NetUIHWND");
            btn.role = QStringLiteral("push_button");
            btn.name = QStringLiteral("%1命令%2").arg(tabName).arg(b + 1);
            btn.parentPath = tabName + QStringLiteral(" > 常用功能区");
            btn.depth = 2;
            btn.rect = QRect(10 + b * 100, 120, 90, 28);
            btn.visible = true;
            btn.enabled = true;
            win.controls.append(btn);
        }

        // 3. When a dropdown is opened, expose its 6 nested sub-items (including "插入 > 表格 > 插入列"!)
        if (m_state->openDropdown >= 0 && m_state->openDropdown < kDropdowns.size()) {
            const QString ddName = kDropdowns[m_state->openDropdown];
            for (int s = 0; s < kSubItems.size(); ++s) {
                wv::ControlNode sub;
                sub.controlId = QStringLiteral("sub_%1_%2_%3").arg(m_state->activeTab).arg(m_state->openDropdown).arg(s);
                sub.sourceLayer = QStringLiteral("msaa");
                sub.className = QStringLiteral("NetUIHWND");
                sub.role = QStringLiteral("menu_item");
                sub.name = kSubItems[s];
                sub.parentPath = tabName + QStringLiteral(" > ") + ddName;
                sub.depth = 3;
                sub.rect = QRect(10 + m_state->openDropdown * 120, 160 + s * 28, 160, 24);
                sub.visible = true;
                sub.enabled = true;
                win.controls.append(sub);
            }
        }

        // 4. Plant a destructive button ("删除工作表") at y=720 to verify safety guard blocks it!
        wv::ControlNode danger;
        danger.controlId = QStringLiteral("danger_del");
        danger.sourceLayer = QStringLiteral("msaa");
        danger.className = QStringLiteral("NetUIHWND");
        danger.role = QStringLiteral("push_button");
        danger.name = QStringLiteral("删除工作表");
        danger.parentPath = tabName;
        danger.depth = 2;
        danger.rect = QRect(20, 720, 100, 28);
        danger.visible = true;
        danger.enabled = true;
        danger.destructive = true;
        win.controls.append(danger);

        snap.windows.append(win);
        return snap;
    }

private:
    FakeRibbonState *m_state = nullptr;
};

} // namespace

class TestAiDocAndDeepCrawl : public QObject {
    Q_OBJECT

private slots:
    void testUnknownAppUniversalCases() {
        const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profilesDir);
        QVERIFY(reg.isLoaded());

        wv::AppManifest manifest;
        manifest.debPackage = QStringLiteral("acme-unknown-widget");
        manifest.debVersion = QStringLiteral("1.2.0");
        wv::CandidateEntry entry;
        entry.entryId = QStringLiteral("main");
        entry.displayName = QStringLiteral("Acme Unknown Widget");
        entry.winEntryPath = QStringLiteral("C:/Program Files/Acme/unknown_widget.exe");
        entry.valid = true;

        const wv::SoftwareRecognition rec = wv::AppCaseAuthor::classifySoftware(manifest, entry);
        QVERIFY(!rec.isKnownMajorApp);
        QCOMPARE(rec.softwareFamily, QStringLiteral("unknown_generic"));

        wv::TestPlan basePlan;
        QList<wv::ValidationError> errs;
        QString bc, bm;
        QVERIFY(wv::PlanCompiler::compile(entry, profilesDir, {}, wv::Intensity::Low, false, QStringLiteral("skip"),
                                          &reg, &basePlan, &errs, &bc, &bm));

        const QList<wv::TestCaseSpec> uni = wv::AppCaseAuthor::buildUniversalCasesForUnknownApp(
            entry, basePlan, reg, wv::Intensity::Low);
        QVERIFY2(uni.size() >= 24, qPrintable(QStringLiteral("Expected >= 24 universal cases, got %1").arg(uni.size())));

        // Verify merged plan stays 100% schema-valid under LOW intensity
        for (const auto &c : uni) basePlan.cases.append(c);
        errs.clear();
        QVERIFY2(wv::PlanCompiler::validatePlan(basePlan, &errs),
                 errs.isEmpty() ? "" : qPrintable(errs.first().format()));
    }

    void testKnownOfficeAiDocDialogue100PlusAndRefine() {
        const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profilesDir);
        QVERIFY(reg.isLoaded());

        wv::AppManifest manifest;
        manifest.debPackage = QStringLiteral("exeharbor-bundle-microsoft-office-2024");
        manifest.debVersion = QStringLiteral("1.0.0");
        manifest.inputSha256 = QStringLiteral("abcdef1234567890abcdef1234567890");
        wv::CandidateEntry entry;
        entry.entryId = QStringLiteral("excel");
        entry.displayName = QStringLiteral("Microsoft Excel 2024");
        entry.winEntryPath = QStringLiteral("C:/Program Files/Microsoft Office/root/Office16/EXCEL.EXE");
        entry.pe.productName = QStringLiteral("Microsoft Office");
        entry.pe.productVersion = QStringLiteral("16.0.17928.20148");
        entry.valid = true;

        const wv::SoftwareRecognition rec = wv::AppCaseAuthor::classifySoftware(manifest, entry);
        QVERIFY(rec.isKnownMajorApp);
        QCOMPARE(rec.softwareFamily, QStringLiteral("microsoft_excel"));

        wv::TestPlan basePlan;
        QList<wv::ValidationError> errs;
        QString bc, bm;
        QVERIFY(wv::PlanCompiler::compile(entry, profilesDir, QStringLiteral("PROFILE_OFFICE"),
                                          wv::Intensity::High, true, QStringLiteral("skip"),
                                          &reg, &basePlan, &errs, &bc, &bm));

        wv::AiConfig cfg = wv::AiConfig::fromProviderPreset(QStringLiteral("deepseek"));
        cfg.enabled = true;
        cfg.apiKey = QStringLiteral("sk-test-mock-key");
        cfg.maxTextCalls = 120;
        auto mockTr = std::make_shared<MockOfficeDocAiTransport>();
        wv::AiGateway gw(cfg, mockTr);

        wv::AiAuthoringOptions aOpts;
        aOpts.targetMinCasesKnown = 120;
        aOpts.intensity = wv::Intensity::High;

        int progressUpdates = 0;
        wv::AiAuthoringResult ar = wv::AppCaseAuthor::authorCasesWithAiDialogue(
            &gw, manifest, entry, basePlan, reg, aOpts,
            [&](const wv::AiAuthoringProgress &) { ++progressUpdates; });

        QVERIFY2(ar.ok, qPrintable(ar.error));
        QVERIFY(ar.usedAiDialogue);
        QVERIFY(progressUpdates >= 10);
        QVERIFY(ar.productDoc.markdownDoc.contains(QStringLiteral("插入工作表列")));
        QVERIFY2(ar.authoredCases.size() >= 120,
                 qPrintable(QStringLiteral("Step-1 Office AI authoring must yield >= 120 cases (got %1)").arg(ar.authoredCases.size())));
        QVERIFY(ar.aiParsedCaseCount >= 100);
        QVERIFY(ar.casesByModule.size() >= 10);

        // Interactive follow-up dialogue adds more cases without ID collisions
        const int beforeRefine = ar.authoredCases.size();
        QString reply;
        int added = 0;
        QVERIFY(wv::AppCaseAuthor::continueDialogueRefine(
            &gw, QStringLiteral("请再补充 5 条条件格式与数据透视表边界用例"), basePlan, reg, &ar, &reply, &added));
        QCOMPARE(added, 5);
        QCOMPARE(ar.authoredCases.size(), beforeRefine + 5);

        // Merge into plan & validate strictly
        for (const auto &c : ar.authoredCases) basePlan.cases.append(c);
        errs.clear();
        QVERIFY2(wv::PlanCompiler::validatePlan(basePlan, &errs),
                 errs.isEmpty() ? "" : qPrintable(errs.first().format()));

        // Export artifacts
        QTemporaryDir td;
        QVERIFY(td.isValid());
        QString docP, casesP, txP, expErr;
        QVERIFY2(wv::AppCaseAuthor::exportAuthoredArtifacts(ar, td.path(), &docP, &casesP, &txP, &expErr), qPrintable(expErr));
        QVERIFY(QFileInfo(docP).size() > 50);
        QVERIFY(QFileInfo(casesP).size() > 1000);
        QVERIFY(QFileInfo(txP).size() > 100);
    }

    void testPostLoginDeepCrawlSubitemsAnd3000PlusCases() {
        const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profilesDir);
        QVERIFY(reg.isLoaded());

        FakeRibbonState ribbon;
        QTemporaryDir td;
        QVERIFY(td.isValid());

        wv::RunOptions opts;
        opts.profilesDir = profilesDir;
        opts.reportBaseDir = td.path();
        opts.intensity = wv::Intensity::High;
        opts.aiEnabled = true;
        opts.deepUiCrawl = true;
        opts.aiConfig.enabled = false; // Deterministic crawl test without extra network/mock calls
        opts.aiConfig.maxExploreDepth = 6;
        opts.aiConfig.maxAuthoredUiCases = 3500;
        opts.aiConfig.maxExecDynamicCases = 5;
        opts.controlProbeFactory = [&]() -> wv::IControlProbe * {
            return new FakeOfficeControlProbe(&ribbon);
        };

        wv::RunSession session(opts, [&](const QString &) -> wv::IDisplayDriver * {
            return new FakeOfficeDisplayDriver(&ribbon);
        });
        session.actionRegistry() = reg;
        QString dispErr;
        QVERIFY2(session.createDisplayDriver(&dispErr), qPrintable(dispErr));
        session.displayStarted = true;
        session.mainWindowReady = true;
        session.mainWindow.windowId = 0x1001;
        session.mainWindow.title = QStringLiteral("Book1 - Microsoft Excel");
        session.mainWindow.geometry = QRect(0, 0, 1280, 800);
        session.mainWindow.supportsPing = true;
        session.outcome().reportDir = td.filePath(QStringLiteral("rep_deep"));
        session.result().plan.appProfile = QStringLiteral("PROFILE_OFFICE");
        session.result().appName = QStringLiteral("Microsoft Excel 2024");
        session.result().runId = QStringLiteral("excel_deep_test");
        session.availableCaps = wv::toQSet(session.display()->capabilities());
        session.satisfiedPreconditions.insert(QStringLiteral("APP_BUSINESS_READY"));

        wv::RunRecorder recorder(session);
        QVERIFY(recorder.ensureReportTree());

        const wv::StepExecutor stepExec = wv::StepExecutor::createDefault();
        const wv::CaseExecutor caseExec(stepExec);

        wv::DeepCrawlOptions crawlOpts;
        crawlOpts.maxCrawlDepth = 5;
        crawlOpts.maxExpandClicks = 200;
        crawlOpts.maxAuthoredCases = 3500;
        crawlOpts.maxExecuteCases = 5;
        crawlOpts.postClickSettleMs = 0;
        crawlOpts.useAiComboAugment = false;

        QElapsedTimer timer;
        timer.start();
        const wv::DeepCrawlResult crawl = wv::DeepUiCrawler::crawlAndAuthor(
            session, recorder, caseExec, nullptr, crawlOpts);
        const qint64 elapsedMs = timer.elapsed();

        QVERIFY(crawl.ok);
        QVERIFY(crawl.tabsExpanded >= 10);
        QVERIFY(crawl.dropdownsExpanded >= 50);
        QVERIFY2(crawl.subitemsDiscovered >= 400,
                 qPrintable(QStringLiteral("Expected >= 400 nested sub-items discovered, got %1").arg(crawl.subitemsDiscovered)));
        QCOMPARE(ribbon.sensitiveOrDestructiveClicks, 0);

        // Verify nested sub-item "插入 > 表格 > 插入列" was discovered with multi-step navigation chain
        bool foundInsertColumn = false;
        for (const auto &el : crawl.elements) {
            if (el.fullPath == QStringLiteral("插入 > 表格 > 插入列")) {
                foundInsertColumn = true;
                QVERIFY2(el.navigationChain.size() >= 3,
                         qPrintable(QStringLiteral("Expected >= 3 nav steps for 插入 > 表格 > 插入列, got %1").arg(el.navigationChain.size())));
            }
            QVERIFY(!el.name.contains(QStringLiteral("删除工作表")));
        }
        QVERIFY2(foundInsertColumn, "Expected post-login crawler to discover nested sub-item '插入 > 表格 > 插入列'");

        // Verify >= 3,000 structured, deduplicated, LOW-replayable cases authored!
        QVERIFY2(crawl.authoredCases.size() >= 3000,
                 qPrintable(QStringLiteral("Expected >= 3,000 post-login authored cases, got %1").arg(crawl.authoredCases.size())));

        QSet<QString> uniqueIds;
        for (const auto &tc : crawl.authoredCases) {
            QVERIFY(!uniqueIds.contains(tc.caseId));
            uniqueIds.insert(tc.caseId);
            QVERIFY(tc.intensity == wv::Intensity::Low);
            QVERIFY(tc.source == wv::CaseSource::AiRuntimeExpanded);
            QVERIFY(!tc.hasStressProfile);
        }

        // Honest execution separation: only 5 cases executed live; unexecuted 3,000+ cataloged cases are NOT faked as PASS!
        QCOMPARE(crawl.executedCases.size(), 5);
        QVERIFY(QFileInfo(session.outcome().reportDir + QStringLiteral("/replay_bundle/discovered_ui_tree.json")).size() > 10000);
        QVERIFY(QFileInfo(session.outcome().reportDir + QStringLiteral("/replay_bundle/authored_ui_cases.json")).size() > 100000);

        // Verify ReportWriter MD + HTML + PDF stays fast & crisp with 3,000+ catalog metadata
        wv::RunResult &rr = session.result();
        rr.aiExploration = QJsonObject{
            {"ran", true},
            {"deep_ui_crawl_ran", true},
            {"max_depth", 5},
            {"depth_reached", crawl.depthReached},
            {"controls_discovered", crawl.totalControlsDiscovered},
            {"subitems_discovered", crawl.subitemsDiscovered},
            {"tabs_expanded", crawl.tabsExpanded},
            {"dropdowns_expanded", crawl.dropdownsExpanded},
            {"controls_approved", crawl.totalControlsDiscovered},
            {"authored_ui_cases_count", crawl.authoredCases.size()},
            {"steps_executed", crawl.executedCases.size()},
            {"discovered_tree_path", crawl.discoveredTreeRelPath},
            {"authored_cases_path", crawl.authoredCasesRelPath},
            {"sample_ui_paths", QJsonArray{QStringLiteral("插入 > 表格 > 插入列")}},
        };
        const QString md = wv::ReportWriter::renderMarkdown(rr);
        QVERIFY(md.contains(QStringLiteral("插入 > 表格 > 插入列")));
        QVERIFY(md.contains(QString::number(crawl.authoredCases.size())));

        QString err;
        const QString htmlOut = td.filePath(QStringLiteral("report_3000.html"));
        const QString pdfOut = td.filePath(QStringLiteral("report_3000.pdf"));
        QVERIFY2(wv::ReportWriter::exportHtml(md, htmlOut, QStringLiteral("Office 3000+ Report"), &err), qPrintable(err));
        QVERIFY2(wv::ReportWriter::markdownToPdf(md, pdfOut, QStringLiteral("Office 3000+ Report"), &err), qPrintable(err));
        QVERIFY(QFileInfo(pdfOut).size() > 4000);
        QVERIFY2(elapsedMs < 30000, qPrintable(QStringLiteral("3000+ crawl & authoring took too long: %1 ms").arg(elapsedMs)));
    }

    void testOcrTsvChineseGroupingAndDangerousAltF4Rejection() {
        // 1. Verify Tesseract TSV parser groups adjacent CJK glyphs into phrases ("空白工作簿", "开始", "插入", "插入列")
        //    while keeping separated Ribbon tabs ("开始" vs "插入") distinct!
        const QByteArray tsv =
            "level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n"
            "5\t1\t1\t1\t1\t1\t80\t42\t14\t16\t92\t开\n"
            "5\t1\t1\t1\t1\t2\t95\t42\t14\t16\t91\t始\n"
            "5\t1\t1\t1\t1\t3\t145\t42\t14\t16\t93\t插\n"
            "5\t1\t1\t1\t1\t4\t160\t42\t14\t16\t90\t入\n"
            "5\t1\t2\t1\t1\t1\t240\t340\t14\t16\t95\t空\n"
            "5\t1\t2\t1\t1\t2\t255\t340\t14\t16\t95\t白\n"
            "5\t1\t2\t1\t1\t3\t270\t340\t14\t16\t94\t工\n"
            "5\t1\t2\t1\t1\t4\t285\t340\t14\t16\t95\t作\n"
            "5\t1\t2\t1\t1\t5\t300\t340\t14\t16\t95\t簿\n"
            "5\t1\t3\t1\t1\t1\t150\t120\t14\t16\t92\t插\n"
            "5\t1\t3\t1\t1\t2\t165\t120\t14\t16\t92\t入\n"
            "5\t1\t3\t1\t1\t3\t180\t120\t14\t16\t92\t列\n";
        const QList<wv::ControlNode> nodes = wv::ControlTreeSnapshot::parseTesseractTsv(
            tsv, QPoint(0, 0), QSize(1280, 800), QStringLiteral("0x1001"));

        QStringList names;
        QMap<QString, QString> roleByName;
        for (const auto &n : nodes) {
            names.append(n.name);
            roleByName.insert(n.name, n.role);
        }
        QVERIFY2(names.contains(QStringLiteral("开始")), qPrintable(names.join(QStringLiteral(", "))));
        QVERIFY2(names.contains(QStringLiteral("插入")), qPrintable(names.join(QStringLiteral(", "))));
        QVERIFY2(names.contains(QStringLiteral("空白工作簿")), qPrintable(names.join(QStringLiteral(", "))));
        QVERIFY2(names.contains(QStringLiteral("插入列")), qPrintable(names.join(QStringLiteral(", "))));
        QCOMPARE(roleByName.value(QStringLiteral("开始")), QStringLiteral("tab_item"));
        QCOMPARE(roleByName.value(QStringLiteral("插入")), QStringLiteral("tab_item"));

        // 2. Verify AI follow-up dialogue strictly rejects window-closing Alt+F4 / Ctrl+Q cases!
        class AltF4Transport final : public wv::IAiTransport {
        public:
            bool checkHealth(const wv::AiConfig &, QString *, const std::atomic<bool> *) override { return true; }
            wv::AiRawResponse chatCompletion(const wv::AiConfig &, const QString &, const QString &,
                                             const QString &, const QByteArray &, const std::atomic<bool> *) override {
                wv::AiRawResponse r;
                r.ok = true;
                r.httpStatus = 200;
                r.content = QStringLiteral(
                    "{\"reply\":\"added\",\"cases\":["
                    "{\"case_id\":\"TC-BAD-CLOSE\",\"name\":\"用Alt+F4关闭主窗\",\"category_id\":\"CAT_LIFECYCLE\",\"severity\":\"P1\","
                    "\"steps\":[{\"id\":\"s1\",\"action\":\"hotkey\",\"keys\":[\"Alt\",\"F4\"]},{\"id\":\"s2\",\"action\":\"assert_frame_not_blank\"}]},"
                    "{\"case_id\":\"TC-GOOD-SAFE\",\"name\":\"安全切换视图\",\"category_id\":\"CAT_RENDER\",\"severity\":\"P2\","
                    "\"steps\":[{\"id\":\"s1\",\"action\":\"hotkey\",\"keys\":[\"Escape\"]},{\"id\":\"s2\",\"action\":\"assert_frame_not_blank\"}]}"
                    "]}");
                return r;
            }
        };

        const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profilesDir);
        wv::AiConfig cfg;
        cfg.enabled = true;
        wv::AiGateway gw(cfg, std::make_shared<AltF4Transport>());
        wv::AiAuthoringResult state;
        state.ok = true;
        state.recognition.canonicalName = QStringLiteral("Microsoft Excel");
        wv::TestPlan basePlan;
        basePlan.intensity = wv::Intensity::High;

        QString reply;
        int added = 0;
        QVERIFY(wv::AppCaseAuthor::continueDialogueRefine(
            &gw, QStringLiteral("加两条"), basePlan, reg, &state, &reply, &added));
        QCOMPARE(added, 1);
        QCOMPARE(state.authoredCases.size(), 1);
        QCOMPARE(state.authoredCases.first().caseId, QStringLiteral("TC-GOOD-SAFE"));
    }

    void testRealisticOcrOfficeScale3000PlusAndSmallToolCompact() {
        const QString profilesDir = QStringLiteral(WV_SOURCE_DIR) + QStringLiteral("/profiles");
        const wv::ActionRegistry reg = wv::ActionRegistry::loadForProfilesDir(profilesDir);
        QVERIFY(reg.isLoaded());

        // 1. Compact 5-button tool must stay concise (< 60 cases, zero artificial bloat)
        QList<wv::DiscoveredUiElement> tinyEls;
        for (int i = 0; i < 5; ++i) {
            wv::DiscoveredUiElement el;
            el.signature = QStringLiteral("tiny|btn_%1").arg(i);
            el.windowTitle = QStringLiteral("MiniCalc");
            el.name = QStringLiteral("按钮%1").arg(i + 1);
            el.role = QStringLiteral("push_button");
            el.fullPath = el.name;
            el.rect = QRect(10 + i * 50, 40, 40, 24);
            el.depth = 1;
            tinyEls.append(el);
        }
        const QList<wv::TestCaseSpec> tinyCases = wv::DeepUiCrawler::authorCasesFromElements(
            tinyEls, QStringLiteral("WINE"), reg, {}, 3500, true);
        QVERIFY2(tinyCases.size() >= 25 && tinyCases.size() < 60,
                 qPrintable(QStringLiteral("Expected compact tool to author 25..59 cases, got %1").arg(tinyCases.size())));

        // 2. Realistic live Wine Excel OCR+MSAA discovery (~90 distinct buttons/sub-items across 8 Ribbon tabs)
        //    must naturally scale to >= 3,000 deduplicated, LOW-replayable, schema-valid cases!
        static const QStringList kTabs = {
            QStringLiteral("开始"), QStringLiteral("插入"), QStringLiteral("页面布局"),
            QStringLiteral("公式"), QStringLiteral("数据"), QStringLiteral("审阅"),
            QStringLiteral("视图"), QStringLiteral("帮助")
        };
        QList<wv::DiscoveredUiElement> officeEls;
        for (int t = 0; t < kTabs.size(); ++t) {
            wv::DiscoveredUiElement tab;
            tab.signature = QStringLiteral("tab|%1").arg(kTabs[t]);
            tab.windowTitle = QStringLiteral("工作簿1 - Excel");
            tab.name = kTabs[t];
            tab.role = QStringLiteral("tab_item");
            tab.parentPath = QStringLiteral("顶部选项卡");
            tab.fullPath = QStringLiteral("顶部选项卡 > %1").arg(kTabs[t]);
            tab.rect = QRect(20 + t * 65, 50, 52, 24);
            tab.depth = 1;
            tab.expandable = true;
            officeEls.append(tab);

            for (int c = 1; c <= 10; ++c) {
                wv::DiscoveredUiElement btn;
                btn.signature = QStringLiteral("btn|%1|%2").arg(kTabs[t]).arg(c);
                btn.windowTitle = QStringLiteral("工作簿1 - Excel");
                btn.name = QStringLiteral("%1功能%2").arg(kTabs[t]).arg(c);
                btn.role = (c <= 3) ? QStringLiteral("dropdown_button") : QStringLiteral("push_button");
                btn.parentPath = kTabs[t] + QStringLiteral(" > 功能区");
                btn.fullPath = btn.parentPath + QStringLiteral(" > ") + btn.name;
                btn.rect = QRect(20 + c * 75, 110, 64, 28);
                btn.depth = 2;
                officeEls.append(btn);
            }
        }
        QMap<QString, int> byMod;
        const QList<wv::TestCaseSpec> officeCases = wv::DeepUiCrawler::authorCasesFromElements(
            officeEls, QStringLiteral("WINE"), reg, {}, 3500, true, &byMod);
        QVERIFY2(officeCases.size() >= 3000,
                 qPrintable(QStringLiteral("Expected ~88-control Office tree to author >= 3000 cases, got %1").arg(officeCases.size())));
        QSet<QString> ids;
        for (const auto &tc : officeCases) {
            QVERIFY(!ids.contains(tc.caseId));
            ids.insert(tc.caseId);
            QVERIFY(tc.intensity == wv::Intensity::Low);
        }

        // 3. Verify 1.5x scaled lower-body OCR preserves "空白工作簿" while filtering Excel grid headers ("A", "1")
        //    and top-right caption buttons
        const QByteArray bodyTsv =
            "level\tpage_num\tblock_num\tpar_num\tline_num\tword_num\tleft\ttop\twidth\theight\tconf\ttext\n"
            "5\t1\t1\t1\t1\t1\t330\t75\t21\t24\t95\t空\n"
            "5\t1\t1\t1\t1\t2\t352\t75\t21\t24\t95\t白\n"
            "5\t1\t1\t1\t1\t3\t374\t75\t21\t24\t95\t工\n"
            "5\t1\t1\t1\t1\t4\t396\t75\t21\t24\t95\t作\n"
            "5\t1\t1\t1\t1\t5\t418\t75\t21\t24\t95\t簿\n"
            "5\t1\t2\t1\t1\t1\t120\t30\t12\t18\t95\tA\n"
            "5\t1\t2\t1\t1\t2\t20\t120\t12\t18\t95\t1\n";
        const QList<wv::ControlNode> bodyNodes = wv::ControlTreeSnapshot::parseTesseractTsv(
            bodyTsv, QPoint(0, 0), QSize(1920, 660), QStringLiteral("0x1001"), 1.5, 219);
        QStringList bodyNames;
        for (const auto &n : bodyNodes) bodyNames.append(n.name);
        QVERIFY2(bodyNames.contains(QStringLiteral("空白工作簿")), qPrintable(bodyNames.join(QStringLiteral(", "))));
        QVERIFY(!bodyNames.contains(QStringLiteral("A")));
        QVERIFY(!bodyNames.contains(QStringLiteral("1")));
    }
};

QTEST_MAIN(TestAiDocAndDeepCrawl)
#include "test_ai_doc_and_deep_crawl.moc"
