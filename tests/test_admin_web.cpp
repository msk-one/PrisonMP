#include "test_support.h"

#include "admin_web.h"

#include <chrono>
#include <string>
#include <thread>

// The admin web panel's HTTP layer: parsing, the token and Host checks, and
// a real request over a loopback socket.

namespace {

using prisonmp::AdminWeb;
using prisonmp::HttpParse;
using prisonmp::HttpRequest;
using prisonmp::HttpResponse;

const std::string kToken(64, 'f');

HttpRequest Get(const std::string& path, const std::string& host, const std::string& token) {
    HttpRequest request;
    request.method = "GET";
    request.path = path;
    request.headers["host"] = host;
    if (!token.empty()) {
        request.headers["authorization"] = "Bearer " + token;
    }
    return request;
}

uint64_t NowMs() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

} // namespace

PRISONMP_TEST(admin_http_parser_takes_complete_bounded_requests) {
    HttpRequest request;
    std::string error;
    Check(prisonmp::ParseHttpRequest("GET /api/log?after=12 HTTP/1.1\r\nHost: 127.0.0.1:40120\r\n", request, error) ==
          HttpParse::Incomplete);
    Check(prisonmp::ParseHttpRequest("GET /api/log?after=12 HTTP/1.1\r\nHost: 127.0.0.1:40120\r\nX-A:  b \r\n\r\n",
                                     request, error) == HttpParse::Complete);
    Check(request.method == "GET" && request.path == "/api/log" && request.query == "after=12");
    Check(request.headers.at("host") == "127.0.0.1:40120" && request.headers.at("x-a") == "b");
    Check(prisonmp::QueryValue(request.query, "after") == "12" && prisonmp::QueryValue(request.query, "x").empty());

    const std::string post = "POST /api/command HTTP/1.1\r\nContent-Length: 17\r\n\r\n{\"line\":\"bans\"}";
    Check(prisonmp::ParseHttpRequest(post, request, error) == HttpParse::Incomplete);
    Check(prisonmp::ParseHttpRequest(post + "xx", request, error) == HttpParse::Complete);
    Check(request.body == "{\"line\":\"bans\"}xx");

    Check(prisonmp::ParseHttpRequest("BROKEN\r\n\r\n", request, error) == HttpParse::Invalid);
    Check(prisonmp::ParseHttpRequest("GET nope HTTP/1.1\r\n\r\n", request, error) == HttpParse::Invalid);
    Check(prisonmp::ParseHttpRequest("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n", request, error) ==
          HttpParse::Invalid);
    Check(prisonmp::ParseHttpRequest("POST / HTTP/1.1\r\nContent-Length: 99999\r\n\r\n", request, error) ==
          HttpParse::Invalid);
    Check(prisonmp::ParseHttpRequest("GET / HTTP/1.1\r\nX: " + std::string(9000, 'a'), request, error) ==
          HttpParse::Invalid);

    Check(prisonmp::JsonString("a\"b\\c\n<\x01") == "\"a\\\"b\\\\c\\n\\u003c\\u0001\"");
    HttpResponse page;
    page.contentType = "text/html; charset=utf-8";
    page.body = "<p>";
    const std::string formatted = prisonmp::FormatHttpResponse(page);
    Check(formatted.rfind("HTTP/1.1 200 OK\r\n", 0) == 0);
    Check(formatted.find("Content-Length: 3\r\n") != std::string::npos);
    Check(formatted.find("Content-Security-Policy:") != std::string::npos);
    Check(formatted.find("X-Frame-Options: DENY") != std::string::npos);
}

PRISONMP_TEST(admin_web_checks_token_and_host_then_answers_over_a_socket) {
    Check(enet_initialize() == 0);
    AdminWeb web;
    std::string error;
    Check(!web.Start("127.0.0.1", 0, "short", [](const HttpRequest&) { return HttpResponse{}; }, error));
    int calls = 0;
    Check(web.Start("127.0.0.1", 0, kToken,
                    [&calls](const HttpRequest& request) {
                        ++calls;
                        HttpResponse response;
                        response.body = "{\"path\":" + prisonmp::JsonString(request.path) + "}";
                        return response;
                    },
                    error));
    Check(web.Running() && web.Loopback() && web.Port() != 0);
    const std::string host = "127.0.0.1:" + std::to_string(web.Port());
    Check(web.Handle(Get("/api/state", host, "")).status == 401);
    Check(web.Handle(Get("/api/state", host, std::string(64, 'e'))).status == 401);
    Check(web.Handle(Get("/api/state", "evil.example:" + std::to_string(web.Port()), kToken)).status == 403);
    Check(web.Handle(Get("/", "attacker.example", "")).status == 403);
    Check(calls == 0);
    Check(web.Handle(Get("/api/state", host, kToken)).status == 200);
    Check(web.Handle(Get("/", "localhost:" + std::to_string(web.Port()), "")).status == 200);
    Check(calls == 2);

    ENetSocket client = enet_socket_create(ENET_SOCKET_TYPE_STREAM);
    Check(client != ENET_SOCKET_NULL);
    ENetAddress address{};
    enet_address_set_host_ip(&address, "127.0.0.1");
    address.port = web.Port();
    Check(enet_socket_connect(client, &address) == 0);
    const std::string request = "GET /api/state HTTP/1.1\r\nHost: " + host + "\r\nAuthorization: Bearer " + kToken +
                                "\r\n\r\n";
    ENetBuffer out;
    out.data = const_cast<char*>(request.data());
    out.dataLength = request.size();
    Check(enet_socket_send(client, nullptr, &out, 1) == static_cast<int>(request.size()));
    enet_socket_set_option(client, ENET_SOCKOPT_NONBLOCK, 1);
    std::string response;
    const uint64_t deadline = NowMs() + 3000;
    while (NowMs() < deadline) {
        web.Poll(NowMs());
        enet_uint32 condition = ENET_SOCKET_WAIT_RECEIVE;
        if (enet_socket_wait(client, &condition, 10) == 0 && (condition & ENET_SOCKET_WAIT_RECEIVE) != 0) {
            char buffer[2048];
            ENetBuffer in;
            in.data = buffer;
            in.dataLength = sizeof(buffer);
            const int received = enet_socket_receive(client, nullptr, &in, 1);
            if (received <= 0) {
                break;
            }
            response.append(buffer, static_cast<size_t>(received));
        }
    }
    enet_socket_destroy(client);
    Check(response.rfind("HTTP/1.1 200 OK", 0) == 0);
    Check(response.find("{\"path\":\"/api/state\"}") != std::string::npos);
    Check(calls == 3);
    web.Stop();
    Check(!web.Running());
    enet_deinitialize();
}
