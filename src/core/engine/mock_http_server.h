#pragma once

#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include <atomic>
#include <mutex>
#include <thread>

namespace wv {

struct MockHttpRoute {
    QString route;
    QByteArray body;
    QString contentType = QStringLiteral("text/html; charset=utf-8");
    QString attachmentFilename;
    QString sha256;
    int hitCount = 0;
    QString lastMethod;
    QString lastPeer;
};

// Lightweight localhost-only HTTP/1.1 mock server running on a dedicated background thread
// so Wine/Win32 clients receive immediate responses even while TestRunner runs synchronously.
class MockHttpServer {
public:
    MockHttpServer();
    ~MockHttpServer();

    MockHttpServer(const MockHttpServer &) = delete;
    MockHttpServer &operator=(const MockHttpServer &) = delete;

    bool start(QString *errorOut = nullptr);
    void stop();
    bool isRunning() const { return m_running.load(); }

    quint16 port() const { return m_port; }
    QString baseUrl() const;

    void registerRoute(const QString &route,
                       const QByteArray &body,
                       const QString &contentType = QStringLiteral("text/html; charset=utf-8"),
                       const QString &attachmentFilename = QString());

    bool hasRoute(const QString &route) const;
    int hitCount(const QString &route) const;
    QString routeSha256(const QString &route) const;
    MockHttpRoute routeSnapshot(const QString &route) const;

private:
    void serveLoop();
    void handleClient(int clientFd, const QString &peerAddr);
    static QString normalizeRoute(const QString &route);

    int m_listenFd = -1;
    quint16 m_port = 0;
    std::atomic<bool> m_running{false};
    std::atomic<bool> m_stopRequested{false};
    std::thread m_thread;
    mutable std::mutex m_mutex;
    QHash<QString, MockHttpRoute> m_routes;
};

} // namespace wv
