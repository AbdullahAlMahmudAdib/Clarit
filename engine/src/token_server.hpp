#pragma once
// Bridge token issuer: GET /token on 127.0.0.1:<port> (default 47812).
// Faithful port of upstream BridgeAuth/BridgeTokenIssuer rules:
//  - allowed Origins: missing/empty, chrome-extension://*, moz-extension://*,
//    safari-web-extension://*, http loopback hosts (127.0.0.1, localhost, ::1)
//  - Origin "null" and everything else: 403, no CORS reflection
//  - OPTIONS /token: 204 allowed / 403 denied; other paths: 404
//  - responses: Cache-Control: no-store, Connection: close; allowed
//    origins are reflected in Access-Control-Allow-Origin.
#include <cstdint>
#include <string>
#include <thread>

namespace lucid {

bool allowsOrigin(const std::string &origin);  // "" means header missing

class TokenServer {
public:
    TokenServer(uint16_t port, std::string token);
    ~TokenServer();
    bool start(std::string &error);
    void stop();

private:
    void acceptLoop();
    void handleClient(int fd);
    void respond(int fd, int status, const std::string &origin, const std::string &body,
                 const std::string &contentType = "text/plain");

    uint16_t port_;
    std::string token_;
    int listenFd_ = -1;
    std::thread acceptThread_;
    bool running_ = false;
};

// Issue (or override) the per-launch token and persist it 0600 under the
// XDG state dir unless LUCID_EPHEMERAL=1. Env override: LUCID_BRIDGE_TOKEN.
std::string issueToken();

}  // namespace lucid
