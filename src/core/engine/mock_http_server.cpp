#include "engine/mock_http_server.h"

#include <QCryptographicHash>

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace wv {

MockHttpServer::MockHttpServer() = default;

MockHttpServer::~MockHttpServer() {
    stop();
}

QString MockHttpServer::normalizeRoute(const QString &route) {
    QString r = route.trimmed();
    if (r.isEmpty()) return QStringLiteral("/");
    if (!r.startsWith(QLatin1Char('/'))) {
        r.prepend(QLatin1Char('/'));
    }
    return r;
}

bool MockHttpServer::start(QString *errorOut) {
    if (errorOut) errorOut->clear();
    if (m_running.load()) {
        return true;
    }

    int fd = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        if (errorOut) *errorOut = QStringLiteral("socket() failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        return false;
    }

    int opt = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0; // kernel picks ephemeral loopback port

    if (::bind(fd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) != 0) {
        if (errorOut) *errorOut = QStringLiteral("bind(127.0.0.1:0) failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        ::close(fd);
        return false;
    }

    socklen_t addrLen = sizeof(addr);
    if (::getsockname(fd, reinterpret_cast<sockaddr *>(&addr), &addrLen) != 0) {
        if (errorOut) *errorOut = QStringLiteral("getsockname() failed");
        ::close(fd);
        return false;
    }

    if (::listen(fd, 16) != 0) {
        if (errorOut) *errorOut = QStringLiteral("listen() failed: %1").arg(QString::fromLocal8Bit(std::strerror(errno)));
        ::close(fd);
        return false;
    }

    m_listenFd = fd;
    m_port = ntohs(addr.sin_port);
    m_stopRequested.store(false);
    m_running.store(true);
    m_thread = std::thread(&MockHttpServer::serveLoop, this);
    return true;
}

void MockHttpServer::stop() {
    if (!m_running.load() && m_listenFd < 0) {
        return;
    }
    m_stopRequested.store(true);
    if (m_thread.joinable()) {
        m_thread.join();
    }
    if (m_listenFd >= 0) {
        ::close(m_listenFd);
        m_listenFd = -1;
    }
    m_running.store(false);
    m_port = 0;
}

QString MockHttpServer::baseUrl() const {
    if (m_port == 0) return {};
    return QStringLiteral("http://127.0.0.1:%1").arg(m_port);
}

void MockHttpServer::registerRoute(const QString &route,
                                   const QByteArray &body,
                                   const QString &contentType,
                                   const QString &attachmentFilename) {
    const QString norm = normalizeRoute(route);
    MockHttpRoute r;
    r.route = norm;
    r.body = body;
    r.contentType = contentType.isEmpty() ? QStringLiteral("application/octet-stream") : contentType;
    r.attachmentFilename = attachmentFilename;
    r.sha256 = QString::fromLatin1(QCryptographicHash::hash(body, QCryptographicHash::Sha256).toHex());

    std::lock_guard<std::mutex> lock(m_mutex);
    auto it = m_routes.find(norm);
    if (it != m_routes.end()) {
        r.hitCount = it->hitCount;
        r.lastMethod = it->lastMethod;
        r.lastPeer = it->lastPeer;
    }
    m_routes.insert(norm, r);
}

bool MockHttpServer::hasRoute(const QString &route) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_routes.contains(normalizeRoute(route));
}

int MockHttpServer::hitCount(const QString &route) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_routes.constFind(normalizeRoute(route));
    return (it == m_routes.constEnd()) ? 0 : it->hitCount;
}

QString MockHttpServer::routeSha256(const QString &route) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto it = m_routes.constFind(normalizeRoute(route));
    return (it == m_routes.constEnd()) ? QString() : it->sha256;
}

MockHttpRoute MockHttpServer::routeSnapshot(const QString &route) const {
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_routes.value(normalizeRoute(route));
}

void MockHttpServer::serveLoop() {
    while (!m_stopRequested.load()) {
        pollfd pfd{};
        pfd.fd = m_listenFd;
        pfd.events = POLLIN;
        const int rc = ::poll(&pfd, 1, 50);
        if (rc <= 0) {
            continue;
        }
        if ((pfd.revents & POLLIN) != 0) {
            sockaddr_in peer{};
            socklen_t peerLen = sizeof(peer);
            const int cfd = ::accept4(m_listenFd, reinterpret_cast<sockaddr *>(&peer), &peerLen, SOCK_CLOEXEC);
            if (cfd >= 0) {
                char ipBuf[INET_ADDRSTRLEN] = {};
                ::inet_ntop(AF_INET, &peer.sin_addr, ipBuf, sizeof(ipBuf));
                const QString peerStr = QStringLiteral("%1:%2")
                                            .arg(QString::fromLatin1(ipBuf))
                                            .arg(ntohs(peer.sin_port));
                handleClient(cfd, peerStr);
                ::close(cfd);
            }
        }
    }
}

void MockHttpServer::handleClient(int clientFd, const QString &peerAddr) {
    timeval tv{};
    tv.tv_sec = 2;
    tv.tv_usec = 0;
    ::setsockopt(clientFd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(clientFd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    QByteArray reqBuf;
    char chunk[2048];
    while (reqBuf.size() < 16384) {
        const ssize_t n = ::recv(clientFd, chunk, sizeof(chunk), 0);
        if (n <= 0) break;
        reqBuf.append(chunk, static_cast<int>(n));
        if (reqBuf.contains("\r\n\r\n")) break;
    }
    if (reqBuf.isEmpty()) return;

    const int lineEnd = reqBuf.indexOf("\r\n");
    const QByteArray firstLine = (lineEnd > 0) ? reqBuf.left(lineEnd) : reqBuf.left(256);
    const QList<QByteArray> parts = firstLine.split(' ');
    if (parts.size() < 2) return;

    const QString method = QString::fromLatin1(parts[0]).trimmed();
    QString target = QString::fromLatin1(parts[1]).trimmed();
    const int qPos = target.indexOf(QLatin1Char('?'));
    if (qPos >= 0) target = target.left(qPos);
    const QString normTarget = normalizeRoute(target);

    bool found = false;
    MockHttpRoute routeCopy;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto it = m_routes.find(normTarget);
        if (it != m_routes.end()) {
            it->hitCount += 1;
            it->lastMethod = method;
            it->lastPeer = peerAddr;
            routeCopy = *it;
            found = true;
        }
    }

    QByteArray resp;
    if (found) {
        resp += "HTTP/1.1 200 OK\r\n";
        resp += "Content-Type: " + routeCopy.contentType.toUtf8() + "\r\n";
        resp += "Content-Length: " + QByteArray::number(routeCopy.body.size()) + "\r\n";
        if (!routeCopy.attachmentFilename.isEmpty()) {
            resp += "Content-Disposition: attachment; filename=\"" + routeCopy.attachmentFilename.toUtf8() + "\"\r\n";
        }
        resp += "X-WineVerity-Mock: 1\r\n";
        resp += "Connection: close\r\n\r\n";
        if (method != QLatin1String("HEAD")) {
            resp += routeCopy.body;
        }
    } else {
        const QByteArray body = "Not Found";
        resp += "HTTP/1.1 404 Not Found\r\n";
        resp += "Content-Type: text/plain\r\n";
        resp += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
        resp += "Connection: close\r\n\r\n";
        resp += body;
    }

    const char *ptr = resp.constData();
    qint64 remaining = resp.size();
    while (remaining > 0) {
        const ssize_t sent = ::send(clientFd, ptr, static_cast<size_t>(remaining), MSG_NOSIGNAL);
        if (sent <= 0) break;
        ptr += sent;
        remaining -= sent;
    }
}

} // namespace wv
