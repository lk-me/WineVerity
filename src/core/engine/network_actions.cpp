#include "engine/network_actions.h"
#include "util/qt_compat.h"

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QThread>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <unistd.h>

namespace wv {

namespace {

QString formatIpv4FromProcHex(const QString &hex) {
    bool ok = false;
    const quint32 val = hex.toUInt(&ok, 16);
    if (!ok) return hex;
    in_addr addr{};
    addr.s_addr = val; // /proc/net/tcp stores IPv4 in host byte order representing network bytes
    char buf[INET_ADDRSTRLEN] = {};
    if (!::inet_ntop(AF_INET, &addr, buf, sizeof(buf))) return hex;
    return QString::fromLatin1(buf);
}

QString formatIpv6FromProcHex(const QString &hex) {
    if (hex.size() != 32) return hex;
    in6_addr addr{};
    for (int i = 0; i < 4; ++i) {
        bool ok = false;
        const quint32 word = hex.mid(i * 8, 8).toUInt(&ok, 16);
        if (!ok) return hex;
        addr.s6_addr32[i] = word;
    }
    char buf[INET6_ADDRSTRLEN] = {};
    if (!::inet_ntop(AF_INET6, &addr, buf, sizeof(buf))) return hex;
    return QString::fromLatin1(buf);
}

void parseProcNetTcp(const QString &procFile,
                     const QString &proto,
                     const QHash<quint64, ProcessSnapshot> &inodeOwners,
                     QList<ListeningEndpoint> *out) {
    QFile f(procFile);
    if (!f.open(QIODevice::ReadOnly)) return;
    // /proc/net/* are 0-byte virtual files; QFile::atEnd() returns true before readAll()!
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (int li = 1; li < lines.size(); ++li) {
        const QString line = QString::fromLatin1(lines[li]).trimmed();
        if (line.isEmpty()) continue;
        const QStringList cols = line.split(QLatin1Char(' '), wv::kSkipEmptyParts);
        if (cols.size() < 10) continue;
        // st == "0A" means TCP_LISTEN
        if (cols[3].compare(QLatin1String("0A"), Qt::CaseInsensitive) != 0) continue;

        bool inodeOk = false;
        const quint64 inode = cols[9].toULongLong(&inodeOk);
        if (!inodeOk || !inodeOwners.contains(inode)) continue;

        const QStringList addrPort = cols[1].split(QLatin1Char(':'));
        if (addrPort.size() != 2) continue;
        bool portOk = false;
        const quint32 portVal = addrPort[1].toUInt(&portOk, 16);
        if (!portOk || portVal > 65535u) continue;

        const ProcessSnapshot &owner = inodeOwners.value(inode);
        ListeningEndpoint ep;
        ep.protocol = proto;
        ep.address = (proto == QLatin1String("tcp6"))
                         ? formatIpv6FromProcHex(addrPort[0])
                         : formatIpv4FromProcHex(addrPort[0]);
        ep.port = static_cast<quint16>(portVal);
        ep.pid = owner.pid;
        ep.processName = owner.comm;
        out->append(ep);
    }
}

void parseProcNetUnix(const QHash<quint64, ProcessSnapshot> &inodeOwners,
                      QList<ListeningEndpoint> *out) {
    QFile f(QStringLiteral("/proc/net/unix"));
    if (!f.open(QIODevice::ReadOnly)) return;
    const QList<QByteArray> lines = f.readAll().split('\n');
    for (int li = 1; li < lines.size(); ++li) {
        const QString line = QString::fromLatin1(lines[li]).trimmed();
        if (line.isEmpty()) continue;
        const QStringList cols = line.split(QLatin1Char(' '), wv::kSkipEmptyParts);
        if (cols.size() < 7) continue;
        // Flags bit 0x10000 (__SO_ACCEPTCON) indicates listening unix socket; State == 01 (SS_UNCONNECTED)
        bool flagsOk = false;
        const quint32 flags = cols[3].toUInt(&flagsOk, 16);
        if (!flagsOk || (flags & 0x10000u) == 0u) continue;

        bool inodeOk = false;
        const quint64 inode = cols[6].toULongLong(&inodeOk);
        if (!inodeOk || !inodeOwners.contains(inode)) continue;

        const ProcessSnapshot &owner = inodeOwners.value(inode);
        ListeningEndpoint ep;
        ep.protocol = QStringLiteral("unix");
        ep.address = (cols.size() >= 8) ? cols[7] : QStringLiteral("(anonymous)");
        ep.port = 0;
        ep.pid = owner.pid;
        ep.processName = owner.comm;
        out->append(ep);
    }
}

QString hashFileSha256(const QString &filePath) {
    QFile f(filePath);
    if (!f.open(QIODevice::ReadOnly)) return {};
    QCryptographicHash h(QCryptographicHash::Sha256);
    if (!h.addData(&f)) return {};
    return QString::fromLatin1(h.result().toHex());
}

QString routeLeafFilename(const QString &route) {
    QString r = route.trimmed();
    const int slash = r.lastIndexOf(QLatin1Char('/'));
    if (slash >= 0) r = r.mid(slash + 1);
    return r.isEmpty() ? QStringLiteral("wv-download.bin") : r;
}

QString findDownloadedFile(const RunSession &session, const QString &filename) {
    QStringList roots;
    roots << session.sandbox().paths().taskFilesDir
          << session.taskDocsDir()
          << (session.sandbox().paths().homeDir + QStringLiteral("/Downloads"))
          << session.sandbox().paths().homeDir;
    const QString pfx = session.sandbox().resolveTaskPrefixPath(session.selectedEntry);
    if (!pfx.isEmpty()) {
        roots << (pfx + QStringLiteral("/drive_c/users"));
    }

    QString bestMatch;
    qint64 bestMtime = -1;
    for (const QString &root : roots) {
        if (!QFileInfo(root).isDir()) continue;
        QDirIterator it(root, QStringList{filename}, QDir::Files, QDirIterator::Subdirectories);
        int scanned = 0;
        while (it.hasNext() && scanned < 2000) {
            const QString candidate = it.next();
            scanned += 1;
            const QFileInfo fi(candidate);
            if (fi.size() > 0 && fi.lastModified().toMSecsSinceEpoch() >= bestMtime) {
                bestMtime = fi.lastModified().toMSecsSinceEpoch();
                bestMatch = candidate;
            }
        }
    }
    return bestMatch;
}

StepResult executeStartMockHttp(const StepSpec &step,
                                StepExecutionContext &ctx,
                                RunSession &session,
                                RunRecorder &recorder) {
    Q_UNUSED(ctx);
    Q_UNUSED(recorder);
    StepResult sr;
    const QString route = step.params.value(QLatin1String("route")).toString().trimmed();
    const QString body = step.params.value(QLatin1String("body")).toString();
    sr.expected = QStringLiteral("Start local loopback mock HTTP server serving '%1'").arg(route);

    QString err;
    MockHttpServer *srv = session.ensureMockHttpServer(&err);
    if (!srv) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("MOCK_HTTP_START_FAILED");
        sr.observed = err.isEmpty() ? QStringLiteral("Failed to bind localhost mock HTTP server") : err;
        return sr;
    }

    srv->registerRoute(route, body.toUtf8(), QStringLiteral("text/html; charset=utf-8"));
    session.runtimeVars.insert(QStringLiteral("MOCK_HTTP_URL"), srv->baseUrl());

    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Mock HTTP server listening at %1 (route=%2, bytes=%3)")
                      .arg(srv->baseUrl(), route)
                      .arg(body.toUtf8().size());
    return sr;
}

StepResult executeAssertMockHttpHit(const StepSpec &step,
                                    StepExecutionContext &ctx,
                                    RunSession &session,
                                    RunRecorder &recorder) {
    Q_UNUSED(ctx);
    Q_UNUSED(recorder);
    StepResult sr;
    const QString route = step.params.value(QLatin1String("route")).toString().trimmed();
    const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(15000);
    sr.expected = QStringLiteral("Local mock HTTP server receives >= 1 request on '%1'").arg(route);

    MockHttpServer *srv = session.mockHttpServer();
    if (!srv || !srv->isRunning()) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("MOCK_HTTP_NOT_STARTED");
        sr.observed = QStringLiteral("Mock HTTP server was not started before assert_mock_http_hit");
        return sr;
    }

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled while waiting for mock HTTP hit on '%1'").arg(route);
            return sr;
        }
        if (srv->hitCount(route) > 0) {
            const MockHttpRoute snap = srv->routeSnapshot(route);
            sr.assertionExecuted = true;
            sr.durationMs = timer.elapsed();
            sr.outcome = StepOutcome::Pass;
            sr.observed = QStringLiteral("Mock route '%1' hit %2 time(s) (method=%3, peer=%4, elapsed=%5 ms)")
                              .arg(route)
                              .arg(snap.hitCount)
                              .arg(snap.lastMethod, snap.lastPeer)
                              .arg(timer.elapsed());
            return sr;
        }
        QThread::msleep(60);
    }

    sr.assertionExecuted = true;
    sr.durationMs = timer.elapsed();
    sr.outcome = StepOutcome::Fail;
    sr.reasonCode = QStringLiteral("MOCK_HTTP_NOT_HIT");
    sr.observed = QStringLiteral("Route '%1' at %2 received 0 requests within %3 ms")
                      .arg(route, srv->baseUrl())
                      .arg(timeoutMs);
    return sr;
}

StepResult executeTriggerMockDownload(const StepSpec &step,
                                      StepExecutionContext &ctx,
                                      RunSession &session,
                                      RunRecorder &recorder) {
    Q_UNUSED(ctx);
    Q_UNUSED(recorder);
    StepResult sr;
    const QString route = step.params.value(QLatin1String("route")).toString().trimmed();
    const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(15000);
    sr.expected = QStringLiteral("Serve deterministic download payload at '%1' and trigger client download").arg(route);

    QString err;
    MockHttpServer *srv = session.ensureMockHttpServer(&err);
    if (!srv) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("MOCK_HTTP_START_FAILED");
        sr.observed = err;
        return sr;
    }

    const QString leaf = routeLeafFilename(route);
    if (!srv->hasRoute(route)) {
        // Deterministic 8 KiB binary payload tied to run_id
        QByteArray payload;
        payload.reserve(8192);
        const QByteArray seed = QStringLiteral("WineVerity-MockDownload-%1-%2\n")
                                    .arg(session.result().runId, route)
                                    .toUtf8();
        while (payload.size() < 8192) {
            payload.append(seed);
        }
        payload.truncate(8192);
        srv->registerRoute(route, payload, QStringLiteral("application/octet-stream"), leaf);
    }

    const int beforeHits = srv->hitCount(route);
    const QString fullUrl = srv->baseUrl() + (route.startsWith(QLatin1Char('/')) ? route : (QStringLiteral("/") + route));

    // Trigger client navigation to download URL via Ctrl+L -> URL -> Return if GUI display is active
    IDisplayDriver *display = session.display();
    if (display && session.mainWindowReady && session.mainWindow.windowId != 0
        && session.availableCaps.contains(QStringLiteral("keyboard"))) {
        const KeyComboResult loc = display->sendKeyCombo(
            {QStringLiteral("Ctrl"), QStringLiteral("L")}, session.mainWindow.windowId, session.options().cancelFlag);
        if (loc.ok) {
            QThread::msleep(60);
            (void)display->sendText(fullUrl, session.mainWindow.windowId, session.options().cancelFlag);
            QThread::msleep(60);
            (void)display->sendKeyCombo({QStringLiteral("Return")}, session.mainWindow.windowId, session.options().cancelFlag);
        }
    }

    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled while waiting for mock download request");
            return sr;
        }
        if (srv->hitCount(route) > beforeHits) {
            ctx.hadInteractiveAction = true;
            ctx.hadObservableBusinessEffect = true;
            sr.dispatchStatus = DispatchStatus::Dispatched;
            sr.verificationStatus = VerificationStatus::Verified;
            sr.outcome = StepOutcome::Pass;
            sr.observed = QStringLiteral("Mock download requested for '%1' (url=%2, sha256=%3)")
                              .arg(leaf, fullUrl, srv->routeSha256(route).left(16));
            return sr;
        }
        QThread::msleep(80);
    }

    sr.outcome = StepOutcome::Fail;
    sr.reasonCode = QStringLiteral("MOCK_DOWNLOAD_NOT_REQUESTED");
    sr.observed = QStringLiteral("Client did not fetch download route '%1' within %2 ms")
                      .arg(fullUrl)
                      .arg(timeoutMs);
    return sr;
}

StepResult executeAssertDownloadSha256(const StepSpec &step,
                                       StepExecutionContext &ctx,
                                       RunSession &session,
                                       RunRecorder &recorder) {
    Q_UNUSED(ctx);
    Q_UNUSED(recorder);
    StepResult sr;
    const QString route = step.params.value(QLatin1String("route")).toString().trimmed();
    const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(15000);
    const QString leaf = routeLeafFilename(route);

    MockHttpServer *srv = session.mockHttpServer();
    if (!srv || !srv->hasRoute(route)) {
        sr.outcome = StepOutcome::Blocked;
        sr.reasonCode = QStringLiteral("MOCK_DOWNLOAD_ROUTE_MISSING");
        sr.expected = QStringLiteral("Registered mock download route '%1'").arg(route);
        sr.observed = QStringLiteral("Route '%1' not registered on mock HTTP server").arg(route);
        return sr;
    }

    const QString expectedSha = srv->routeSha256(route);
    sr.expected = QStringLiteral("Downloaded file '%1' matches SHA-256 %2").arg(leaf, expectedSha.left(16));

    QElapsedTimer timer;
    timer.start();
    QString foundPath;
    QString actualSha;
    while (timer.elapsed() < timeoutMs) {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled while verifying downloaded file SHA-256");
            return sr;
        }
        foundPath = findDownloadedFile(session, leaf);
        if (!foundPath.isEmpty()) {
            actualSha = hashFileSha256(foundPath);
            if (actualSha == expectedSha) {
                sr.assertionExecuted = true;
                sr.durationMs = timer.elapsed();
                sr.outcome = StepOutcome::Pass;
                sr.observed = QStringLiteral("Verified download '%1' (%2 bytes, sha256=%3)")
                                  .arg(QFileInfo(foundPath).fileName())
                                  .arg(QFileInfo(foundPath).size())
                                  .arg(actualSha.left(16));
                return sr;
            }
        }
        QThread::msleep(150);
    }

    sr.assertionExecuted = true;
    sr.durationMs = timer.elapsed();
    if (foundPath.isEmpty()) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("DOWNLOAD_FILE_MISSING");
        sr.observed = QStringLiteral("Downloaded file '%1' not found in task/download directories within %2 ms")
                          .arg(leaf)
                          .arg(timeoutMs);
        return sr;
    }

    sr.outcome = StepOutcome::Fail;
    sr.reasonCode = QStringLiteral("DOWNLOAD_HASH_MISMATCH");
    sr.observed = QStringLiteral("Downloaded file '%1' sha256=%2 != expected %3")
                      .arg(foundPath, actualSha.left(16), expectedSha.left(16));
    return sr;
}

StepResult executeScanTaskListeningPorts(const StepSpec &step,
                                         StepExecutionContext &ctx,
                                         RunSession &session,
                                         RunRecorder &recorder) {
    Q_UNUSED(ctx);
    Q_UNUSED(recorder);
    StepResult sr;
    const int minPorts = step.params.value(QLatin1String("min_ports")).toInt(0);
    const int timeoutMs = step.params.value(QLatin1String("timeout_ms")).toInt(5000);
    sr.expected = QStringLiteral("Scan listening TCP/UNIX endpoints owned by task run_id (min_ports=%1)").arg(minPorts);

    QElapsedTimer timer;
    timer.start();
    QList<ListeningEndpoint> endpoints;
    do {
        if (session.isCancelled()) {
            session.result().runStatus = RunStatus::Cancelled;
            sr.outcome = StepOutcome::Cancelled;
            sr.reasonCode = QStringLiteral("CANCELLED");
            sr.observed = QStringLiteral("Cancelled during scan_task_listening_ports");
            return sr;
        }
        const QList<ProcessSnapshot> procs = session.telemetry().scanTaskProcesses();
        endpoints = NetworkActions::scanListeningEndpointsForPids(procs);
        if (endpoints.size() >= minPorts) {
            break;
        }
        QThread::msleep(120);
    } while (timer.elapsed() < timeoutMs);

    QStringList formatted;
    for (const ListeningEndpoint &ep : endpoints) {
        if (ep.protocol == QLatin1String("unix")) {
            formatted.append(QStringLiteral("unix:%1(pid=%2,%3)").arg(ep.address).arg(ep.pid).arg(ep.processName));
        } else {
            formatted.append(QStringLiteral("%1:%2:%3(pid=%4,%5)")
                                 .arg(ep.protocol, ep.address)
                                 .arg(ep.port)
                                 .arg(ep.pid)
                                 .arg(ep.processName));
        }
    }

    if (endpoints.size() < minPorts) {
        sr.outcome = StepOutcome::Fail;
        sr.reasonCode = QStringLiteral("LISTENING_PORT_MISSING");
        sr.observed = QStringLiteral("Observed %1 task listening endpoint(s) < min_ports=%2 [%3]")
                          .arg(endpoints.size())
                          .arg(minPorts)
                          .arg(formatted.join(QStringLiteral(", ")));
        return sr;
    }

    sr.outcome = StepOutcome::Pass;
    sr.observed = QStringLiteral("Observed %1 task listening endpoint(s): [%2]")
                      .arg(endpoints.size())
                      .arg(formatted.join(QStringLiteral(", ")));
    return sr;
}

} // namespace

QList<ListeningEndpoint> NetworkActions::scanListeningEndpointsForPids(const QList<ProcessSnapshot> &procs) {
    QList<ListeningEndpoint> out;
    QHash<quint64, ProcessSnapshot> inodeOwners;

    for (const ProcessSnapshot &p : procs) {
        if (p.pid <= 0) continue;
        const QDir fdDir(QStringLiteral("/proc/%1/fd").arg(p.pid));
        const QFileInfoList entries = fdDir.entryInfoList(QDir::NoDotAndDotDot | QDir::AllEntries | QDir::System);
        for (const QFileInfo &fi : entries) {
            char linkBuf[256] = {};
            const QByteArray fdPath = QFile::encodeName(fi.filePath());
            const ssize_t n = ::readlink(fdPath.constData(), linkBuf, sizeof(linkBuf) - 1);
            if (n <= 0) continue;
            const QString rawLink = QString::fromLatin1(linkBuf, static_cast<int>(n));
            const int start = rawLink.indexOf(QLatin1String("socket:["));
            if (start >= 0) {
                const int end = rawLink.indexOf(QLatin1Char(']'), start + 8);
                if (end > start + 8) {
                    bool ok = false;
                    const quint64 inode = rawLink.mid(start + 8, end - (start + 8)).toULongLong(&ok);
                    if (ok && inode > 0) {
                        inodeOwners.insert(inode, p);
                    }
                }
            }
        }
    }

    if (inodeOwners.isEmpty()) {
        return out;
    }

    parseProcNetTcp(QStringLiteral("/proc/net/tcp"), QStringLiteral("tcp"), inodeOwners, &out);
    parseProcNetTcp(QStringLiteral("/proc/net/tcp6"), QStringLiteral("tcp6"), inodeOwners, &out);
    parseProcNetUnix(inodeOwners, &out);
    return out;
}

void NetworkActions::registerActions(StepExecutor &executor) {
    executor.registerHandler(QStringLiteral("start_mock_http_server"), executeStartMockHttp);
    executor.registerHandler(QStringLiteral("assert_mock_http_hit"), executeAssertMockHttpHit);
    executor.registerHandler(QStringLiteral("trigger_mock_download"), executeTriggerMockDownload);
    executor.registerHandler(QStringLiteral("assert_download_sha256"), executeAssertDownloadSha256);
    executor.registerHandler(QStringLiteral("scan_task_listening_ports"), executeScanTaskListeningPorts);
}

} // namespace wv
