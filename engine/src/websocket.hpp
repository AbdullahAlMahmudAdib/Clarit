#pragma once
// Minimal WebSocket server over loopback TCP: RFC6455 handshake, masked
// client frames, fragmentation reassembly, ping/pong/close, per-connection
// writer thread with an ordered outbound queue. No external dependencies.
// Upstream behaviour preserved at the bridge layer above this (hello auth
// timeout, 48 MiB max message, one binary frame in flight per connection).
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace lucid {

struct WsMessage {
    bool binary = false;
    std::string data;  // bytes (may contain NULs)
};

class WsConnection : public std::enable_shared_from_this<WsConnection> {
public:
    using MessageHandler = std::function<void(const std::shared_ptr<WsConnection> &, WsMessage)>;
    using CloseHandler = std::function<void(const std::shared_ptr<WsConnection> &)>;

    WsConnection(int fd, uint64_t id, MessageHandler onMessage, CloseHandler onClose);
    ~WsConnection();

    WsConnection(const WsConnection &) = delete;
    WsConnection &operator=(const WsConnection &) = delete;

    void start();  // handshake (if needed) already done by server; spawns reader+writer
    bool sendText(const std::string &text);
    bool sendBinary(const uint8_t *data, size_t len);
    bool sendBinary(const std::vector<uint8_t> &data) { return sendBinary(data.data(), data.size()); }
    void close();
    bool alive() const { return alive_.load(); }
    uint64_t id() const { return id_; }
    int pendingBinary() const { return pendingBinary_.load(); }

private:
    struct OutFrame {
        uint8_t opcode;
        std::string payload;
    };
    void readerLoop();
    void writerLoop();
    bool handshake();
    bool sendRaw(const uint8_t *data, size_t len);
    bool enqueue(uint8_t opcode, std::string payload);

    int fd_;
    uint64_t id_;
    MessageHandler onMessage_;
    CloseHandler onClose_;
    std::atomic<bool> alive_{true};
    std::atomic<bool> closeNotified_{false};
    std::atomic<int> pendingBinary_{0};

    std::mutex sendMutex_;
    std::queue<OutFrame> outQueue_;
    std::condition_variable outCv_;
    bool writerDone_ = false;  // guarded by sendMutex_
    std::thread readerThread_;
    std::thread writerThread_;
    std::string leftover_;  // bytes read past the handshake header
};

class WsServer {
public:
    using ConnFactory = std::function<void(const std::shared_ptr<WsConnection> &)>;
    WsServer(uint16_t port, WsConnection::MessageHandler onMessage, WsConnection::CloseHandler onClose);
    ~WsServer();
    bool start(std::string &error);
    void stop();
    std::vector<std::shared_ptr<WsConnection>> connections();

private:
    void acceptLoop();
    uint16_t port_;
    WsConnection::MessageHandler onMessage_;
    WsConnection::CloseHandler onClose_;
    int listenFd_ = -1;
    std::thread acceptThread_;
    std::atomic<bool> running_{false};
    std::mutex registryMutex_;
    std::vector<std::weak_ptr<WsConnection>> registry_;
    std::atomic<uint64_t> nextId_{1};
};

}  // namespace lucid
