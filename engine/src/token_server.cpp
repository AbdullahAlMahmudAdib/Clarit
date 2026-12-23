#include "token_server.hpp"

#include "util.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>

namespace lucid {
namespace {

std::string lowerCopy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
std::string trimCopy(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

bool sendAllStr(int fd, const std::string &s) {
    const char *p = s.data();
    size_t left = s.size();
    while (left > 0) {
        ssize_t n = ::send(fd, p, left, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return false;
        }
        p += n; left -= static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

bool allowsOrigin(const std::string &origin) {
    if (origin.empty()) return true;        // missing Origin: same-user case
    if (origin == "null") return false;     // opaque origin (file:// pages)
    if (origin.rfind("chrome-extension://", 0) == 0) return true;
    if (origin.rfind("moz-extension://", 0) == 0) return true;
    if (origin.rfind("safari-web-extension://", 0) == 0) return true;
    // http(s) URL: host must be loopback
    size_t schemeEnd = origin.find("://");
    if (schemeEnd == std::string::npos) return false;
    std::string rest = origin.substr(schemeEnd + 3);
    size_t slash = rest.find('/');
    std::string authority = slash == std::string::npos ? rest : rest.substr(0, slash);
    size_t at = authority.rfind('@');
    if (at != std::string::npos) authority = authority.substr(at + 1);
    std::string host;
    if (!authority.empty() && authority[0] == '[') {  // IPv6 literal
        size_t close = authority.find(']');
        host = authority.substr(1, close == std::string::npos ? std::string::npos : close - 1);
    } else {
        size_t colon = authority.find(':');
        host = colon == std::string::npos ? authority : authority.substr(0, colon);
    }
    return host == "127.0.0.1" || host == "localhost" || host == "::1";
}

std::string issueToken() {
    std::string token;
    if (auto env = envVar("LUCID_BRIDGE_TOKEN")) token = *env;
    else token = generateToken();
    if (!ephemeralMode()) {
        std::string path = stateDir() + "/bridge.token";
        if (!writeFile600(path, token)) logWarn("could not write bridge.token at " + path);
    }
    return token;
}

TokenServer::TokenServer(uint16_t port, std::string token) : port_(port), token_(std::move(token)) {}
TokenServer::~TokenServer() { stop(); }

bool TokenServer::start(std::string &error) {
    listenFd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listenFd_ < 0) { error = "socket() failed"; return false; }
    int one = 1;
    ::setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(0x7F000001);
    addr.sin_port = htons(port_);
    if (::bind(listenFd_, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) < 0) {
        error = "bind() failed on 127.0.0.1:" + std::to_string(port_) + " (" + std::strerror(errno) + ")";
        ::close(listenFd_); listenFd_ = -1; return false;
    }
    if (::listen(listenFd_, 8) < 0) { error = "listen() failed"; ::close(listenFd_); listenFd_ = -1; return false; }
    running_ = true;
    acceptThread_ = std::thread([this] { acceptLoop(); });
    return true;
}

void TokenServer::stop() {
    if (!running_) return;
    running_ = false;
    if (listenFd_ >= 0) { ::shutdown(listenFd_, SHUT_RDWR); ::close(listenFd_); listenFd_ = -1; }
    if (acceptThread_.joinable()) acceptThread_.join();
}

void TokenServer::acceptLoop() {
    while (running_) {
        sockaddr_in addr{};
        socklen_t alen = sizeof(addr);
        int fd = ::accept(listenFd_, reinterpret_cast<sockaddr *>(&addr), &alen);
        if (fd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        std::thread([this, fd] { handleClient(fd); }).detach();
    }
}

void TokenServer::respond(int fd, int status, const std::string &origin, const std::string &body,
                          const std::string &contentType) {
    const char *reason = "Error";
    switch (status) {
        case 200: reason = "OK"; break;
        case 204: reason = "No Content"; break;
        case 400: reason = "Bad Request"; break;
        case 403: reason = "Forbidden"; break;
        case 404: reason = "Not Found"; break;
        case 413: reason = "Payload Too Large"; break;
        default: break;
    }
    std::string out = "HTTP/1.1 " + std::to_string(status) + " " + reason +
                      "\r\nContent-Type: " + contentType +
                      "\r\nContent-Length: " + std::to_string(body.size()) +
                      "\r\nCache-Control: no-store\r\nConnection: close\r\n";
    if (!origin.empty() && allowsOrigin(origin)) {
        out += "Access-Control-Allow-Origin: " + origin +
               "\r\nAccess-Control-Allow-Methods: GET, OPTIONS\r\nVary: Origin\r\n";
    }
    out += "\r\n";
    out += body;
    sendAllStr(fd, out);
}

void TokenServer::handleClient(int fd) {
    std::string buf;
    char tmp[4096];
    timeval tv{};
    tv.tv_sec = 5;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    while (buf.find("\r\n\r\n") == std::string::npos && buf.find("\n\n") == std::string::npos) {
        if (buf.size() > 16384) { respond(fd, 413, "", ""); ::close(fd); return; }
        ssize_t n = ::recv(fd, tmp, sizeof(tmp), 0);
        if (n <= 0) { ::close(fd); return; }
        buf.append(tmp, static_cast<size_t>(n));
    }
    // request line
    std::string method, rawPath;
    {
        size_t sp1 = buf.find(' ');
        size_t sp2 = sp1 == std::string::npos ? std::string::npos : buf.find(' ', sp1 + 1);
        if (sp1 != std::string::npos && sp2 != std::string::npos) {
            method = buf.substr(0, sp1);
            rawPath = buf.substr(sp1 + 1, sp2 - sp1 - 1);
        }
    }
    std::string path = rawPath.substr(0, rawPath.find('?'));
    for (auto &c : method) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    std::string origin;
    size_t pos = buf.find('\n');
    while (pos != std::string::npos && pos + 1 < buf.size()) {
        size_t eol = buf.find('\n', pos + 1);
        std::string line = buf.substr(pos + 1, (eol == std::string::npos ? buf.size() : eol) - pos - 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) break;
        std::string low = lowerCopy(line);
        if (low.rfind("origin:", 0) == 0) origin = trimCopy(line.substr(7));
        pos = eol;
        if (eol == std::string::npos) break;
    }
    const bool allowed = allowsOrigin(origin);
    if (method == "OPTIONS" && path == "/token") {
        respond(fd, allowed ? 204 : 403, allowed ? origin : "", "");
    } else if (method == "GET" && path == "/token") {
        if (allowed) respond(fd, 200, origin, token_, "text/plain; charset=utf-8");
        else respond(fd, 403, "", "");
    } else if (method.empty()) {
        respond(fd, 400, "", "");
    } else {
        respond(fd, 404, allowed ? origin : "", "");
    }
    ::close(fd);
}

}  // namespace lucid
