#include "regression/regression_pack.h"
#include "wine_trace/wine_call_index.h"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QtTest/QtTest>

class TestPhase4WineIndex : public QObject {
    Q_OBJECT

private slots:
    void testNormalRunNeverFabricatesWineCalls();
    void testRelayParsingAttributionPrivacyAndDefectClassification();
    void testChangeDrivenSelectionAndEscalation();
};

void TestPhase4WineIndex::testNormalRunNeverFabricatesWineCalls() {
    QList<wv::WineCallRecord> recs;
    QByteArray jsonl;
    QString err;
    QVERIFY(wv::WineCallIndex::parseWineRelayLog(
        QString(), QString(), /*traceEnabled=*/false, {}, &recs, &jsonl, &err));
    QCOMPARE(recs.size(), 1);
    QCOMPARE(recs.first().observationMethod, QStringLiteral("not_collected"));
    QCOMPARE(recs.first().evidenceStatus, QStringLiteral("not_collected"));
    QVERIFY(recs.first().module.isEmpty());
    QVERIFY(recs.first().api.isEmpty());

    wv::RunResult run;
    run.runId = QStringLiteral("run-normal-001");
    run.appName = QStringLiteral("Utility");
    run.entryId = QStringLiteral("main");
    run.traceEnabled = false;
    const QJsonObject wt = wv::WineCallIndex::buildWineTestsDocument(run, recs);
    QCOMPARE(wt.value(QLatin1String("observation_status")).toString(), QStringLiteral("not_collected"));
    QCOMPARE(wt.value(QLatin1String("observed_call_summary_count")).toInt(), 0);
    QVERIFY(wt.value(QLatin1String("tests")).toArray().isEmpty());
}

void TestPhase4WineIndex::testRelayParsingAttributionPrivacyAndDefectClassification() {
    QTemporaryDir td;
    QVERIFY(td.isValid());

    // Create events.jsonl with two distinct CLOCK_MONOTONIC aligned step windows
    const QString evPath = td.filePath(QStringLiteral("events.jsonl"));
    {
        QFile f(evPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("{\"ts\":\"2026-12-17T08:00:00.000Z\",\"mono_ms\":10000,\"start_mono_ms\":9900,\"end_mono_ms\":10200,\"stage\":\"launch\",\"case_id\":\"BASE-02\",\"step_id\":\"s1\",\"status\":\"PASS\"}\n");
        f.write("{\"ts\":\"2026-12-17T08:00:01.000Z\",\"mono_ms\":10500,\"start_mono_ms\":10300,\"end_mono_ms\":11000,\"stage\":\"execute\",\"case_id\":\"TC-UTL-002\",\"step_id\":\"s2\",\"status\":\"PASS\"}\n");
        f.write("{\"ts\":\"2026-12-17T08:00:02.000Z\",\"mono_ms\":11500,\"start_mono_ms\":11200,\"end_mono_ms\":12000,\"stage\":\"execute\",\"case_id\":\"TC-OFF-001\",\"step_id\":\"s3\",\"status\":\"PASS\"}\n");
    }

    // Create authentic Wine +relay,+timestamp log lines including sensitive text in arguments that MUST NOT leak!
    const QString logPath = td.filePath(QStringLiteral("wine_stderr.log"));
    {
        QFile f(logPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write("10.000:0024:Call user32.TrackPopupMenuEx(00010020,00000000,64,78,00010010,00000000) ret=00401200\n");
        f.write("10.050:0024:Ret  user32.TrackPopupMenuEx() retval=00000001 ret=00401200\n");
        f.write("10.500:0024:Call user32.TrackPopupMenuEx(00010020,00000000,64,78,00010010,00000000) ret=00401200\n");
        f.write("11.400:0024:Call kernel32.CreateFileW(L\"C:\\\\secret_doc_password_12345.docx\",40000000) ret=00401500\n");
        f.write("11.410:0024:Ret  kernel32.CreateFileW() retval=00000088 ret=00401500\n");
        f.write("11.450:0024:Call kernel32.WriteFile(00000088,\"TOP_SECRET_BODY_TEXT\",20) ret=00401520\n");
        f.write("11.460:0024:Call gdi32.BitBlt(00010001,0,0,100,100) ret=00401600\n");
        f.write("15.900:0024:Call user32.DefWindowProcW(00010010,000f,0,0) ret=00401700\n");
    }

    QList<wv::WineCallRecord> recs;
    QByteArray jsonl;
    QString err;
    QVERIFY(wv::WineCallIndex::parseWineRelayLog(
        logPath, evPath, /*traceEnabled=*/true,
        QStringList{QStringLiteral("user32"), QStringLiteral("kernel32")},
        &recs, &jsonl, &err));

    // Must NOT include gdi32 (filtered by allowedModules) and MUST NOT leak raw argument/document body!
    const QString jsonlText = QString::fromUtf8(jsonl);
    QVERIFY(!jsonlText.contains(QStringLiteral("gdi32")));
    QVERIFY(!jsonlText.contains(QStringLiteral("TOP_SECRET_BODY_TEXT")));
    QVERIFY(!jsonlText.contains(QStringLiteral("password_12345")));
    QVERIFY(jsonlText.contains(QStringLiteral("TrackPopupMenuEx")));
    QVERIFY(jsonlText.contains(QStringLiteral("CreateFileW")));

    bool sawCandidateOutsideStep = false;
    bool sawAttributedCreateFile = false;
    for (const auto &r : recs) {
        if (r.api == QLatin1String("DefWindowProcW")) {
            sawCandidateOutsideStep = (r.evidenceStatus == QLatin1String("candidate"));
        }
        if (r.api == QLatin1String("CreateFileW") && r.caseId == QLatin1String("TC-OFF-001")) {
            sawAttributedCreateFile = (r.evidenceStatus == QLatin1String("observed"));
        }
    }
    QVERIFY(sawCandidateOutsideStep);
    QVERIFY(sawAttributedCreateFile);

    // Defect classification guardrail: NEVER confirmed_wine_compat_bug without native Windows pass!
    QCOMPARE(wv::WineCallIndex::classifyDefect(QStringLiteral("unverified_on_native_windows"), QStringLiteral("fail")),
             QStringLiteral("wine_version_diff_or_unverified"));
    QCOMPARE(wv::WineCallIndex::classifyDefect(QStringLiteral("fail"), QStringLiteral("fail")),
             QStringLiteral("matches_windows_behavior"));
    QCOMPARE(wv::WineCallIndex::classifyDefect(QStringLiteral("pass"), QStringLiteral("fail")),
             QStringLiteral("confirmed_wine_compat_bug"));
    QCOMPARE(wv::WineCallIndex::classifyDefect(QStringLiteral("pass"), QStringLiteral("pass")),
             QStringLiteral("verified_parity_pass"));

    // Build wine_tests.json and verify only observed modules (user32, kernel32) are emitted
    wv::RunResult run;
    run.runId = QStringLiteral("run-trace-001");
    run.appName = QStringLiteral("WPS Writer");
    run.entryId = QStringLiteral("wps-writer");
    run.traceEnabled = true;
    wv::TestCaseSpec tc;
    tc.caseId = QStringLiteral("TC-OFF-001");
    tc.requirementIds = QStringList{QStringLiteral("REQ-WPS-WRITER-001")};
    run.plan.cases.append(tc);

    const QJsonObject wt = wv::WineCallIndex::buildWineTestsDocument(run, recs);
    QCOMPARE(wt.value(QLatin1String("observation_status")).toString(), QStringLiteral("observed"));
    const QJsonArray tests = wt.value(QLatin1String("tests")).toArray();
    QCOMPARE(tests.size(), 2);
    for (const QJsonValue &tv : tests) {
        const QJsonObject to = tv.toObject();
        QCOMPARE(to.value(QLatin1String("windows_baseline_status")).toString(), QStringLiteral("unverified_on_native_windows"));
        QVERIFY(to.value(QLatin1String("defect_classification")).toString() != QLatin1String("confirmed_wine_compat_bug"));
    }
}

void TestPhase4WineIndex::testChangeDrivenSelectionAndEscalation() {
    QTemporaryDir td;
    QVERIFY(td.isValid());
    const QString repo = td.filePath(QStringLiteral("reg_repo"));

    auto writeFakeArchivedRun = [&](const QString &appId, const QString &entryId, const QString &runId,
                                    const QString &verdict, const QString &mod, const QString &api,
                                    const QString &caseId, bool withStressRecipe, bool approvePtr) -> QString {
        const QString dir = repo + QLatin1Char('/') + appId + QLatin1Char('/') + entryId
            + QStringLiteral("/1.0.0/") + runId;
        QDir().mkpath(dir + QStringLiteral("/replay_bundle"));
        QFile cf(dir + QStringLiteral("/replay_bundle/wine_calls.jsonl"));
        if (cf.open(QIODevice::WriteOnly)) {
            cf.write(QStringLiteral(
                         "{\"case_id\":\"%1\",\"step_id\":\"s1\",\"process_role\":\"business\","
                         "\"module\":\"%2\",\"api\":\"%3\",\"normalized_outcome\":\"ok\","
                         "\"call_count\":4,\"observation_method\":\"wine_relay_bounded\",\"evidence_status\":\"observed\"}\n")
                         .arg(caseId, mod, api).toUtf8());
        }
        QString recipeSha;
        if (withStressRecipe) {
            wv::StressRecipe rec;
            rec.recipeId = QStringLiteral("RECIPE-") + appId;
            rec.appId = appId;
            rec.entryId = entryId;
            rec.appBuild = QStringLiteral("1.0.0");
            rec.appProfile = QStringLiteral("PROFILE_UTILITY_TOOL");
            rec.sourceRunId = runId;
            rec.auditStatus = QStringLiteral("approved_fixed_recipe");
            rec.allowOfflineReplay = true;
            rec.aiGenerationForbidden = true;
            wv::StressRecipeStep st;
            st.caseId = caseId;
            st.caseName = QStringLiteral("Approved stress");
            st.stepId = QStringLiteral("s1");
            st.action = QStringLiteral("stress_hotkey_burst");
            st.severity = wv::Severity::P0;
            st.hotkeyCombos = {QStringList{QStringLiteral("Ctrl"), QStringLiteral("B")}};
            st.rateHz = 10;
            st.durationMs = 1000;
            st.plannedCount = 10;
            st.minRequiredCount = 5;
            st.minLoadRatio = 0.5;
            st.cooldownObserveMs = 500;
            wv::StepSpec postAlive;
            postAlive.id = QStringLiteral("s2");
            postAlive.action = QStringLiteral("assert_business_process_alive");
            postAlive.params = QJsonObject{{"id", QStringLiteral("s2")}, {"action", postAlive.action}, {"timeout_ms", 3000}};
            wv::StepSpec postResp;
            postResp.id = QStringLiteral("s3");
            postResp.action = QStringLiteral("assert_window_responsive");
            postResp.params = QJsonObject{{"id", QStringLiteral("s3")}, {"action", postResp.action}, {"timeout_ms", 5000}};
            st.postStressSteps = {postAlive, postResp};
            rec.steps.append(st);
            rec.recipeSha256 = rec.computeCanonicalSha256();
            recipeSha = rec.recipeSha256;

            QFile sf(dir + QStringLiteral("/replay_bundle/stress_recipe.json"));
            if (sf.open(QIODevice::WriteOnly)) {
                sf.write(QJsonDocument(rec.toJson(true)).toJson(QJsonDocument::Indented));
            }
        }
        if (approvePtr) {
            QFile ptr(repo + QLatin1Char('/') + appId + QLatin1Char('/') + entryId
                      + QStringLiteral("/1.0.0/approved_baseline.json"));
            if (ptr.open(QIODevice::WriteOnly)) {
                ptr.write(QJsonDocument(QJsonObject{
                    {"schema_version", QStringLiteral("0.2")},
                    {"app_id", appId},
                    {"entry_id", entryId},
                    {"app_build", QStringLiteral("1.0.0")},
                    {"run_id", runId},
                    {"archived_run_dir", dir},
                    {"verdict", verdict},
                    {"approved_recipe_path", withStressRecipe ? (dir + QStringLiteral("/replay_bundle/stress_recipe.json")) : QString()},
                    {"approved_recipe_sha256", recipeSha},
                }).toJson());
            }
        }
        return dir;
    };

    const QString utilDir = writeFakeArchivedRun(
        QStringLiteral("utility-app"), QStringLiteral("main"), QStringLiteral("run-u1"),
        QStringLiteral("PASS"), QStringLiteral("user32"), QStringLiteral("TrackPopupMenuEx"),
        QStringLiteral("TC-UTL-002"), true, true);
    const QString wpsDir = writeFakeArchivedRun(
        QStringLiteral("wps"), QStringLiteral("wps-writer"), QStringLiteral("run-w1"),
        QStringLiteral("FAIL"), QStringLiteral("kernel32"), QStringLiteral("CreateFileW"),
        QStringLiteral("TC-OFF-001"), true, false);

    QFile idx(repo + QStringLiteral("/regression_index.json"));
    QVERIFY(idx.open(QIODevice::WriteOnly));
    idx.write(QJsonDocument(QJsonObject{
        {"schema_version", QStringLiteral("0.2")},
        {"runs", QJsonArray{
            QJsonObject{
                {"app_id", QStringLiteral("utility-app")}, {"entry_id", QStringLiteral("main")},
                {"app_build", QStringLiteral("1.0.0")}, {"run_id", QStringLiteral("run-u1")},
                {"archived_run_dir", utilDir}, {"verdict", QStringLiteral("PASS")},
                {"has_stress_recipe", true}, {"has_wine_calls", true},
            },
            QJsonObject{
                {"app_id", QStringLiteral("wps")}, {"entry_id", QStringLiteral("wps-writer")},
                {"app_build", QStringLiteral("1.0.0")}, {"run_id", QStringLiteral("run-w1")},
                {"archived_run_dir", wpsDir}, {"verdict", QStringLiteral("FAIL")},
                {"has_stress_recipe", true}, {"has_wine_calls", true},
            },
        }},
    }).toJson());
    idx.close();

    // 1. Change dlls/user32/menu.c -> selects ONLY utility-app + user32 C tests!
    wv::RegressionSelectionResult selUser;
    QVERIFY(wv::WineCallIndex::selectRegressionForChangedFiles(
        repo, QStringList{QStringLiteral("dlls/user32/menu.c")}, &selUser));
    QCOMPARE(selUser.affectedWineModules, QStringList{QStringLiteral("user32")});
    QVERIFY(selUser.wineCTests.contains(QStringLiteral("dlls/user32/tests/menu.c")));
    QVERIFY(selUser.wineCTests.contains(QStringLiteral("tests/wine_native/user32_menu_focus_test.c")));
    QCOMPARE(selUser.affectedAppCases.size(), 1);
    QCOMPARE(selUser.affectedAppCases[0].toObject().value(QLatin1String("app_id")).toString(), QStringLiteral("utility-app"));
    QCOMPARE(selUser.stressRecipesToReplay.size(), 1);
    QVERIFY(!selUser.escalationRequired);

    // 2. Change dlls/kernel32/file.c -> selects wps + historical FAIL triggers escalation!
    wv::RegressionSelectionResult selK32;
    QVERIFY(wv::WineCallIndex::selectRegressionForChangedFiles(
        repo, QStringList{QStringLiteral("dlls/kernel32/file.c")}, &selK32));
    QCOMPARE(selK32.affectedWineModules, QStringList{QStringLiteral("kernel32")});
    QVERIFY(selK32.wineCTests.contains(QStringLiteral("tests/wine_native/kernel32_doc_roundtrip_test.c")));
    QCOMPARE(selK32.affectedAppCases.size(), 1);
    QCOMPARE(selK32.historicalModuleFailures.size(), 1);
    QVERIFY(selK32.escalationRequired);

    // 3. Change shared core dlls/ntdll/unix/file.c -> triggers shared-core escalation!
    wv::RegressionSelectionResult selCore;
    QVERIFY(wv::WineCallIndex::selectRegressionForChangedFiles(
        repo, QStringList{QStringLiteral("dlls/ntdll/unix/file.c")}, &selCore));
    QVERIFY(selCore.escalationRequired);
    QVERIFY(!selCore.escalationReasons.isEmpty());
}

QTEST_MAIN(TestPhase4WineIndex)
#include "test_phase4_wine_index.moc"
