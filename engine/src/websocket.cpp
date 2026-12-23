#include "websocket.hpp"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <stdexcept>

namespace lucid {
namespace {

// ---------- SHA-1 (FIPS 180-1), self-contained ----------
struct Sha1 {
    uint32_t h[5] = {0x67452301u, 0xEFCDAB89u, 0x98BADCFEu, 0x10325476u, 0xC3D2E1F0u};
    uint64_t totalLen = 0;
    uint8_t block[64];
    size_t blockLen = 0;

    static uint32_t rotl(uint32_t x, int n) { return (x << n) | (x >> (32 - n)); }
    void process(const uint8_t *p) {
        uint32_t w[80];
        for (int i = 0; i < 16; ++i)
            w[i] = (static_cast<uint32_t>(p[i * 4]) << 24) | (static_cast<uint32_t>(p[i * 4 + 1]) << 16) |
                   (static_cast<uint32_t>(p[i * 4 + 2]) << 8) | p[i * 4 + 3];
        for (int i = 16; i < 80; ++i) w[i] = rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i) {
            uint32_t f, k;
            if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
            else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
            else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
            else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
            uint32_t tmp = rotl(a, 5) + f + e + k + w[i];
            e = d; d = c; c = rotl(b, 30); b = a; a = tmp;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e;
    }
    void update(const uint8_t *data, size_t len) {
        totalLen += len;
        while (len > 0) {
            size_t take = std::min(len, 64 - blockLen);
            std::memcpy(block + blockLen, data, take);
            blockLen += take; data += take; len -= take;
            if (blockLen == 64) { process(block); blockLen = 0; }
        }
    }
    std::array<uint8_t, 20> finish() {
        uint64_t bits = totalLen * 8;
        uint8_t pad = 0x80;
        update(&pad, 1);
        uint8_t zero = 0;
        while (blockLen != 56) update(&zero, 1);
        uint8_t lenBuf[8];
        for (int i = 0; i < 8; ++i) lenBuf[i] = static_cast<uint8_t>(bits >> (56 - 8 * i));
        // append length without counting it in totalLen semantics (final block)
        for (int i = 0; i < 8; ++i) {
            block[blockLen++] = lenBuf[i];
            if (blockLen == 64) { process(block); blockLen = 0; }
        }
        std::array<uint8_t, 20> out{};
        for (int i = 0; i < 5; ++i)
            for (int j = 0; j < 4; ++j) out[i * 4 + j] = static_cast<uint8_t>(h[i] >> (24 - 8 * j));
        return out;
    }
};

std::string base64Encode(const uint8_t *data, size_t len) {
    static const char *tbl = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = static_cast<uint32_t>(data[i]) << 16;
        if (i + 1 < len) v |= static_cast<uint32_t>(data[i + 1]) << 8;
        if (i + 2 < len) v |= data[i + 2];
        out += tbl[(v >> 18) & 63];
        out += tbl[(v >> 12) & 63];
        out += (i + 1 < len) ? tbl[(v >> 6) & 63] : '=';
        out += (i + 2 < len) ? tbl[v & 63] : '=';
    }
    return out;
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}
std::string trim(const std::string &s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

constexpr size_t kMaxMessage = 48ull << 20;  // upstream maximumMessageSize

bool sendAllFd(int fd, const uint8_t *data, size_t len) {
    while (len > 0) {
        ssize_t n = ::send(fd, data, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        data += n; len -= static_cast<size_t>(n);
    }
    return true;
}

}  // namespace

WsConnection::WsConnection(int fd, uint64_t id, MessageHandler onMessage, CloseHandler onClose)
    : fd_(fd), id_(id), onMessage_(std::move(onMessage)), onClose_(std::move(onClose)) {}

WsConnection::~WsConnection() {
    close();
    auto joinOrDetach = [](std::thread &t) {
        if (!t.joinable()) return;
        if (t.get_id() == std::this_thread::get_id()) t.detach();
        else t.join();
    };
    joinOrDetach(readerThread_);
    joinOrDetach(writerThread_);
}

void WsConnection::start() {
    auto self = shared_from_this();
    writerThread_ = std::thread([self] { self->writerLoop(); });
    readerThread_ = std::thread([self] { self->readerLoop(); });
}

void WsConnection::close() {
    bool expected = true;
    if (!alive_.compare_exchange_strong(expected, false)) return;
    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        writerDone_ = true;
    }
    outCv_.notify_all();
    ::shutdown(fd_, SHUT_RDWR);
    ::close(fd_);
    fd_ = -1;
}

bool WsConnection::enqueue(uint8_t opcode, std::string payload) {
    if (!alive_) return false;
    if (opcode == 0x2) pendingBinary_++;
    {
        std::lock_guard<std::mutex> lk(sendMutex_);
        if (writerDone_) return false;
        outQueue_.push(OutFrame{opcode, std::move(payload)});
    }
    outCv_.notify_one();
    return true;
}

bool WsConnection::sendText(const std::string &text) { return enqueue(0x1, text); }
bool WsConnection::sendBinary(const uint8_t *data, size_t len) {
    if (!alive_ || len == 0) return len == 0 && alive_.load();
    return enqueue(0x2, std::string(reinterpret_cast<const char *>(data), len));
}

void WsConnection::writerLoop() {
    while (true) {
        OutFrame frame;
        {
            std::unique_lock<std::mutex> lk(sendMutex_);
            outCv_.wait(lk, [this] { return writerDone_ || !outQueue_.empty(); });
            if (writerDone_) return;
            frame = std::move(outQueue_.front());
            outQueue_.pop();
        }
        // encode header
        std::string hdr;
        hdr += static_cast<char>(0x80 | frame.opcode);
        uint64_t len = frame.payload.size();
        if (len < 126) hdr += static_cast<char>(len);
        else if (len <= 0xFFFF) {
            hdr += static_cast<char>(126);
            hdr += static_cast<char>((len >> 8) & 0xFF);
            hdr += static_cast<char>(len & 0xFF);
        } else {
            hdr += static_cast<char>(127);
            for (int i = 7; i >= 0; --i) hdr += static_cast<char>((len >> (8 * i)) & 0xFF);
        }
        bool ok = sendAllFd(fd_, reinterpret_cast<const uint8_t *>(hdr.data()), hdr.size()) &&
                  (len == 0 || sendAllFd(fd_, reinterpret_cast<const uint8_t *>(frame.payload.data()), len));
        if (frame.opcode == 0x2) pendingBinary_--;
        if (!ok) { close(); return; }
    }
}

bool WsConnection::handshake() {
    std::string buf;
    char tmp[4096];
    while (buf.find("\r\n\r\n") == std::string::npos) {
        if (buf.size() > 16384) return false;
        ssize_t n = ::recv(fd_, tmp, sizeof(tmp), 0);
        if (n <= 0) return false;
        buf.append(tmp, static_cast<size_t>(n));
    }
    // Preserve any pipelined bytes past the header for the reader loop.
    {
        size_t hdrEnd = buf.find("\r\n\r\n");
        if (hdrEnd != std::string::npos) leftover_ = buf.substr(hdrEnd + 4);
    }
    std::string key;
    std::string line1;
    size_t pos = 0;
    auto getLine = [&] {
        size_t e = buf.find("\r\n", pos);
        std::string l = buf.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
        pos = (e == std::string::npos) ? buf.size() : e + 2;
        return l;
    };
    line1 = getLine();
    if (line1.rfind("GET ", 0) != 0) return false;
    bool upgrade = false;
    while (true) {
        std::string l = getLine();
        if (l.empty()) break;
        size_t colon = l.find(':');
        if (colon == std::string::npos) continue;
        std::string name = lower(trim(l.substr(0, colon)));
        std::string value = trim(l.substr(colon + 1));
        if (name == "upgrade" && lower(value).find("websocket") != std::string::npos) upgrade = true;
        if (name == "sec-websocket-key") key = value;
    }
    if (!upgrade || key.empty()) return false;
    Sha1 sha;
    std::string joined = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    sha.update(reinterpret_cast<const uint8_t *>(joined.data()), joined.size());
    auto digest = sha.finish();
    std::string accept = base64Encode(digest.data(), digest.size());
    std::string resp = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: " +
                       accept + "\r\n\r\n";
    return sendAllFd(fd_, reinterpret_cast<const uint8_t *>(resp.data()), resp.size());
}

void WsConnection::readerLoop() {
    bool hs = handshake();
    if (hs) {
        std::string buf = leftover_;
        buf.reserve(1 << 20);
        std::string assembled;
        uint8_t assembledOpcode = 0;
        bool assembling = false;
        auto readMore = [&]() -> bool {
            char tmp[65536];
            ssize_t n = ::recv(fd_, tmp, sizeof(tmp), 0);
            if (n <= 0) return false;
            buf.append(tmp, static_cast<size_t>(n));
            return true;
        };
        auto need = [&](size_t k) {
            while (buf.size() < k) if (!readMore()) return false;
            return true;
        };
        while (alive_) {
            if (!need(2)) break;
            const uint8_t *p = reinterpret_cast<const uint8_t *>(buf.data());
            bool fin = (p[0] & 0x80) != 0;
            uint8_t opcode = p[0] & 0x0F;
            bool masked = (p[1] & 0x80) != 0;
            uint64_t len = p[1] & 0x7F;
            size_t hdr = 2;
            if (len == 126) {
                if (!need(4)) break;
                p = reinterpret_cast<const uint8_t *>(buf.data());
                len = (static_cast<uint64_t>(p[2]) << 8) | p[3];
                hdr = 4;
            } else if (len == 127) {
                if (!need(10)) break;
                p = reinterpret_cast<const uint8_t *>(buf.data());
                len = 0;
                for (int i = 0; i < 8; ++i) len = (len << 8) | p[2 + i];
                hdr = 10;
            }
            if (len > kMaxMessage) break;  // protocol violation: drop connection
            uint8_t maskKey[4] = {0, 0, 0, 0};
            if (masked) {
                if (!need(hdr + 4)) break;
                p = reinterpret_cast<const uint8_t *>(buf.data());
                std::memcpy(maskKey, p + hdr, 4);
                hdr += 4;
            }
            if (!need(hdr + static_cast<size_t>(len))) break;
            p = reinterpret_cast<const uint8_t *>(buf.data());
            std::string payload(reinterpret_cast<const char *>(p + hdr), static_cast<size_t>(len));
            if (masked) {
                for (size_t i = 0; i < payload.size(); ++i)
                    payload[i] = static_cast<char>(static_cast<uint8_t>(payload[i]) ^ maskKey[i & 3]);
            }
            buf.erase(0, hdr + static_cast<size_t>(len));

            if (opcode == 0x9) {  // ping -> pong
                enqueue(0xA, std::move(payload));
                continue;
            }
            if (opcode == 0xA) continue;  // pong
            if (opcode == 0x8) {          // close
                enqueue(0x8, std::move(payload));
                break;
            }
            if (opcode == 0x0) {  // continuation
                if (!assembling) break;
                assembled += payload;
                if (assembled.size() > kMaxMessage) break;
                if (fin) {
                    WsMessage msg;
                    msg.binary = assembledOpcode == 0x2;
                    msg.data = std::move(assembled);
                    assembled.clear();
                    assembling = false;
                    if (onMessage_) onMessage_(shared_from_this(), std::move(msg));
                }
                continue;
            }
            if (opcode == 0x1 || opcode == 0x2) {
                if (assembling) break;
                if (fin) {
                    WsMessage msg;
                    msg.binary = opcode == 0x2;
                    msg.data = std::move(payload);
                    if (onMessage_) onMessage_(shared_from_this(), std::move(msg));
                } else {
                    assembling = true;
                    assembledOpcode = opcode;
                    assembled = std::move(payload);
                }
                continue;
            }
            break;  // unknown opcode
        }
    }
    close();
    if (!closeNotified_.exchange(true) && onClose_) onClose_(shared_from_this());
}

WsServer::WsServer(uint16_t port, WsConnection::MessageHandler onMessage, WsConnection::CloseHandler onClose)
    : port_(port), onMessage_(std::move(onMessage)), onClose_(std::move(onClose)) {}

WsServer::~WsServer() { stop(); }

bool WsServer::start(std::string &error) {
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
        ::close(listenFd_);
        listenFd_ = -1;
        return false;
    }
    if (::listen(listenFd_, 16) < 0) { error = "listen() failed"; ::close(listenFd_); listenFd_ = -1; return false; }
    running_ = true;
    acceptThread_ = std::thread([this] { acceptLoop(); });
    return true;
}

void WsServer::stop() {
    if (!running_.exchange(false)) return;
    if (listenFd_ >= 0) { ::shutdown(listenFd_, SHUT_RDWR); ::close(listenFd_); listenFd_ = -1; }
    if (acceptThread_.joinable()) acceptThread_.join();
    for (auto &c : connections()) c->close();
}

std::vector<std::shared_ptr<WsConnection>> WsServer::connections() {
    std::lock_guard<std::mutex> lk(registryMutex_);
    std::vector<std::shared_ptr<WsConnection>> out;
    for (auto &w : registry_) if (auto sp = w.lock()) if (sp->alive()) out.push_back(sp);
    registry_.erase(std::remove_if(registry_.begin(), registry_.end(),
                                     [](const std::weak_ptr<WsConnection> &w) { return w.expired(); }),
                    registry_.end());
    return out;
}

void WsServer::acceptLoop() {
    while (running_) {
        sockaddr_in addr{};
        socklen_t alen = sizeof(addr);
        int fd = ::accept(listenFd_, reinterpret_cast<sockaddr *>(&addr), &alen);
        if (fd < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int one = 1;
        ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        auto conn = std::make_shared<WsConnection>(fd, nextId_++, onMessage_, onClose_);
        {
            std::lock_guard<std::mutex> lk(registryMutex_);
            registry_.emplace_back(conn);
        }
        conn->start();  // internal threads hold a strong self-reference
    }
}

}  // namespace lucid
