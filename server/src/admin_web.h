#pragma once

#include <enet/enet.h>

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace prisonmp {

// The admin web panel's HTTP side: a small HTTP/1.1 server polled from the
// server loop (no threads), one request per connection. Every /api/ request
// needs "Authorization: Bearer <token>"; on a loopback address the Host
// header must name that address, so another site cannot reach the panel
// through DNS rebinding.

constexpr size_t kMaxHttpHeaderBytes = 8 * 1024;
constexpr size_t kMaxHttpBodyBytes = 16 * 1024;
constexpr size_t kMaxAdminConnections = 16;
constexpr uint64_t kAdminRequestTimeoutMs = 5000;

struct HttpRequest {
    std::string method;
    std::string path;
    std::string query;
    // Lower-case names.
    std::map<std::string, std::string> headers;
    std::string body;
};

struct HttpResponse {
    int status = 200;
    std::string contentType = "application/json";
    std::string body;
};

enum class HttpParse { Incomplete, Complete, Invalid };

HttpParse ParseHttpRequest(std::string_view data, HttpRequest& out, std::string& error);
std::string FormatHttpResponse(const HttpResponse& response);
// The panel's single page (admin_page.cpp).
const char* AdminPageHtml();
// A JSON string literal, quotes included.
std::string JsonString(std::string_view text);
// The value of key in a query string such as "after=12&x=1", or empty.
std::string QueryValue(std::string_view query, std::string_view key);

class AdminWeb {
public:
    using Handler = std::function<HttpResponse(const HttpRequest&)>;

    AdminWeb() = default;
    AdminWeb(const AdminWeb&) = delete;
    AdminWeb& operator=(const AdminWeb&) = delete;
    ~AdminWeb();

    // host is an IPv4 address or "localhost"; port 0 picks a free one.
    bool Start(const std::string& host, uint16_t port, const std::string& token, Handler handler,
               std::string& error);
    void Poll(uint64_t nowMs);
    void Stop();
    bool Running() const { return listener_ != ENET_SOCKET_NULL; }
    uint16_t Port() const { return port_; }
    bool Loopback() const { return loopback_; }
    // Authorization, Host and routing checks, then the handler.
    HttpResponse Handle(const HttpRequest& request) const;

private:
    struct Connection {
        ENetSocket socket = ENET_SOCKET_NULL;
        std::string in;
        std::string out;
        size_t sent = 0;
        bool responded = false;
        uint64_t deadlineMs = 0;
    };
    void Close(Connection& connection);

    ENetSocket listener_ = ENET_SOCKET_NULL;
    uint16_t port_ = 0;
    bool loopback_ = true;
    std::string token_;
    Handler handler_;
    std::vector<Connection> connections_;
};

} // namespace prisonmp
