#pragma once

#include "engine/step_executor.h"

#include <QList>
#include <QString>

namespace wv {

struct ListeningEndpoint {
    QString protocol; // "tcp", "tcp6", "unix"
    QString address;
    quint16 port = 0;
    qint64 pid = 0;
    QString processName;
};

// Registers network & service-daemon actions:
//   start_mock_http_server, assert_mock_http_hit, trigger_mock_download,
//   assert_download_sha256, scan_task_listening_ports.
class NetworkActions {
public:
    static void registerActions(StepExecutor &executor);

    // Scans Linux /proc for TCP/TCP6/UNIX listening endpoints owned exclusively by the given PIDs.
    static QList<ListeningEndpoint> scanListeningEndpointsForPids(const QList<ProcessSnapshot> &procs);
};

} // namespace wv
