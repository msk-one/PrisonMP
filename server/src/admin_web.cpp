#include "admin_web.h"

#include <algorithm>
#include <cctype>
#include <cstdio>

namespace prisonmp {

namespace {

std::string Lower(std::string_view text) {
    std::string out(text);
    std::transform(out.begin(), out.end(), out.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return out;
}

std::string_view TrimSpaces(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
        text.remove_prefix(1);
    }
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
        text.remove_suffix(1);
    }
    return text;
}

bool SecretEquals(const std::string& expected, const std::string& given) {
    if (expected.empty() || expected.size() != given.size()) {
        return false;
    }
    unsigned char difference = 0;
    for (size_t i = 0; i < expected.size(); ++i) {
        difference |= static_cast<unsigned char>(expected[i] ^ given[i]);
    }
    return difference == 0;
}

const char* StatusText(int status) {
    switch (status) {
    case 200:
        return "OK";
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 413:
        return "Payload Too Large";
    case 503:
        return "Service Unavailable";
    default:
        return "Error";
    }
}

HttpResponse Error(int status, const std::string& message) {
    HttpResponse response;
    response.status = status;
    response.body = "{\"error\":" + JsonString(message) + "}";
    return response;
}

} // namespace

HttpParse ParseHttpRequest(std::string_view data, HttpRequest& out, std::string& error) {
    const size_t headerEnd = data.find("\r\n\r\n");
    if (headerEnd == std::string_view::npos) {
        if (data.size() > kMaxHttpHeaderBytes) {
            error = "headers too large";
            return HttpParse::Invalid;
        }
        return HttpParse::Incomplete;
    }
    if (headerEnd > kMaxHttpHeaderBytes) {
        error = "headers too large";
        return HttpParse::Invalid;
    }
    HttpRequest request;
    const std::string_view head = data.substr(0, headerEnd);
    size_t lineEnd = head.find("\r\n");
    const std::string_view requestLine = head.substr(0, lineEnd);
    const size_t firstSpace = requestLine.find(' ');
    const size_t secondSpace = firstSpace == std::string_view::npos ? firstSpace : requestLine.find(' ', firstSpace + 1);
    if (secondSpace == std::string_view::npos || requestLine.substr(secondSpace + 1).rfind("HTTP/1.", 0) != 0) {
        error = "bad request line";
        return HttpParse::Invalid;
    }
    request.method = std::string(requestLine.substr(0, firstSpace));
    const std::string_view target = requestLine.substr(firstSpace + 1, secondSpace - firstSpace - 1);
    if (target.empty() || target[0] != '/') {
        error = "bad target";
        return HttpParse::Invalid;
    }
    const size_t question = target.find('?');
    request.path = std::string(target.substr(0, question));
    if (question != std::string_view::npos) {
        request.query = std::string(target.substr(question + 1));
    }
    while (lineEnd != std::string_view::npos) {
        const size_t next = head.find("\r\n", lineEnd + 2);
        const std::string_view line = head.substr(lineEnd + 2, next == std::string_view::npos ? std::string_view::npos : next - lineEnd - 2);
        lineEnd = next;
        const size_t colon = line.find(':');
        if (colon == std::string_view::npos || colon == 0) {
            error = "bad header";
            return HttpParse::Invalid;
        }
        request.headers[Lower(TrimSpaces(line.substr(0, colon)))] = std::string(TrimSpaces(line.substr(colon + 1)));
    }
    if (request.headers.count("transfer-encoding") != 0) {
        error = "chunked bodies are not supported";
        return HttpParse::Invalid;
    }
    size_t length = 0;
    if (const auto it = request.headers.find("content-length"); it != request.headers.end()) {
        const std::string& text = it->second;
        if (text.empty() || text.size() > 7 ||
            !std::all_of(text.begin(), text.end(), [](char c) { return c >= '0' && c <= '9'; })) {
            error = "bad content-length";
            return HttpParse::Invalid;
        }
        length = static_cast<size_t>(std::stoul(text));
        if (length > kMaxHttpBodyBytes) {
            error = "body too large";
            return HttpParse::Invalid;
        }
    }
    if (data.size() < headerEnd + 4 + length) {
        return HttpParse::Incomplete;
    }
    request.body = std::string(data.substr(headerEnd + 4, length));
    out = std::move(request);
    return HttpParse::Complete;
}

std::string FormatHttpResponse(const HttpResponse& response) {
    std::string out = "HTTP/1.1 " + std::to_string(response.status) + " " + StatusText(response.status) + "\r\n";
    out += "Content-Type: " + response.contentType + "\r\n";
    out += "Content-Length: " + std::to_string(response.body.size()) + "\r\n";
    out += "Connection: close\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff\r\n"
           "X-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n";
    if (response.contentType.rfind("text/html", 0) == 0) {
        out += "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; "
               "style-src 'unsafe-inline'; connect-src 'self'; img-src data:; base-uri 'none'; "
               "form-action 'none'; frame-ancestors 'none'\r\n";
    }
    out += "\r\n";
    out += response.body;
    return out;
}

std::string JsonString(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        switch (c) {
        case '"':
            out += "\\\"";
            break;
        case '\\':
            out += "\\\\";
            break;
        case '\n':
            out += "\\n";
            break;
        case '\r':
            out += "\\r";
            break;
        case '\t':
            out += "\\t";
            break;
        default:
            if (byte < 0x20 || byte == 0x7f) {
                char escaped[8];
                std::snprintf(escaped, sizeof(escaped), "\\u%04x", byte);
                out += escaped;
            } else if (c == '<') {
                out += "\\u003c";
            } else {
                out += c;
            }
        }
    }
    out += "\"";
    return out;
}

std::string QueryValue(std::string_view query, std::string_view key) {
    size_t start = 0;
    while (start <= query.size()) {
        const size_t amp = query.find('&', start);
        const std::string_view pair = query.substr(start, amp == std::string_view::npos ? std::string_view::npos : amp - start);
        const size_t equals = pair.find('=');
        if (pair.substr(0, equals) == key) {
            return equals == std::string_view::npos ? std::string() : std::string(pair.substr(equals + 1));
        }
        if (amp == std::string_view::npos) {
            break;
        }
        start = amp + 1;
    }
    return {};
}

AdminWeb::~AdminWeb() {
    Stop();
}

bool AdminWeb::Start(const std::string& host, uint16_t port, const std::string& token, Handler handler,
                     std::string& error) {
    Stop();
    if (token.size() < 32) {
        error = "admin token too short";
        return false;
    }
    ENetAddress address{};
    if (enet_address_set_host_ip(&address, host == "localhost" ? "127.0.0.1" : host.c_str()) != 0) {
        error = "admin_web needs an IPv4 address";
        return false;
    }
    address.port = port;
    loopback_ = host == "localhost" || host.rfind("127.", 0) == 0;
    ENetSocket socket = enet_socket_create(ENET_SOCKET_TYPE_STREAM);
    if (socket == ENET_SOCKET_NULL) {
        error = "cannot create the admin socket";
        return false;
    }
#ifndef _WIN32
    enet_socket_set_option(socket, ENET_SOCKOPT_REUSEADDR, 1);
#endif
    if (enet_socket_bind(socket, &address) != 0 || enet_socket_listen(socket, 16) != 0 ||
        enet_socket_set_option(socket, ENET_SOCKOPT_NONBLOCK, 1) != 0) {
        enet_socket_destroy(socket);
        error = "cannot listen on " + host + ":" + std::to_string(port) + " (in use?)";
        return false;
    }
    ENetAddress bound{};
    if (enet_socket_get_address(socket, &bound) == 0) {
        port_ = bound.port;
    } else {
        port_ = port;
    }
    listener_ = socket;
    token_ = token;
    handler_ = std::move(handler);
    return true;
}

void AdminWeb::Close(Connection& connection) {
    if (connection.socket != ENET_SOCKET_NULL) {
        enet_socket_shutdown(connection.socket, ENET_SOCKET_SHUTDOWN_READ_WRITE);
        enet_socket_destroy(connection.socket);
        connection.socket = ENET_SOCKET_NULL;
    }
}

void AdminWeb::Stop() {
    for (Connection& connection : connections_) {
        Close(connection);
    }
    connections_.clear();
    if (listener_ != ENET_SOCKET_NULL) {
        enet_socket_destroy(listener_);
        listener_ = ENET_SOCKET_NULL;
    }
}

HttpResponse AdminWeb::Handle(const HttpRequest& request) const {
    if (loopback_) {
        const auto host = request.headers.find("host");
        const std::string port = ":" + std::to_string(port_);
        if (host == request.headers.end() ||
            (host->second != "127.0.0.1" + port && host->second != "localhost" + port)) {
            return Error(403, "wrong Host header");
        }
    }
    if (request.path.rfind("/api/", 0) == 0) {
        const auto authorization = request.headers.find("authorization");
        const std::string prefix = "Bearer ";
        if (authorization == request.headers.end() || authorization->second.rfind(prefix, 0) != 0 ||
            !SecretEquals(token_, authorization->second.substr(prefix.size()))) {
            return Error(401, "missing or wrong token");
        }
    }
    if (!handler_) {
        return Error(503, "no handler");
    }
    return handler_(request);
}

void AdminWeb::Poll(uint64_t nowMs) {
    if (listener_ == ENET_SOCKET_NULL) {
        return;
    }
    while (true) {
        ENetAddress peer{};
        const ENetSocket accepted = enet_socket_accept(listener_, &peer);
        if (accepted == ENET_SOCKET_NULL) {
            break;
        }
        if (connections_.size() >= kMaxAdminConnections) {
            enet_socket_destroy(accepted);
            continue;
        }
        enet_socket_set_option(accepted, ENET_SOCKOPT_NONBLOCK, 1);
        Connection connection;
        connection.socket = accepted;
        connection.deadlineMs = nowMs + kAdminRequestTimeoutMs;
        connections_.push_back(std::move(connection));
    }
    for (Connection& connection : connections_) {
        if (connection.socket == ENET_SOCKET_NULL) {
            continue;
        }
        if (nowMs > connection.deadlineMs) {
            Close(connection);
            continue;
        }
        if (!connection.responded) {
            enet_uint32 condition = ENET_SOCKET_WAIT_RECEIVE;
            if (enet_socket_wait(connection.socket, &condition, 0) != 0) {
                Close(connection);
                continue;
            }
            if ((condition & ENET_SOCKET_WAIT_RECEIVE) == 0) {
                continue;
            }
            char buffer[4096];
            ENetBuffer chunk;
            chunk.data = buffer;
            chunk.dataLength = sizeof(buffer);
            const int received = enet_socket_receive(connection.socket, nullptr, &chunk, 1);
            if (received <= 0) {
                Close(connection);
                continue;
            }
            connection.in.append(buffer, static_cast<size_t>(received));
            HttpRequest request;
            std::string error;
            const HttpParse parsed = ParseHttpRequest(connection.in, request, error);
            if (parsed == HttpParse::Incomplete) {
                continue;
            }
            const HttpResponse response =
                parsed == HttpParse::Invalid ? Error(error.find("large") != std::string::npos ? 413 : 400, error)
                                             : Handle(request);
            connection.out = FormatHttpResponse(response);
            connection.responded = true;
        }
        while (connection.sent < connection.out.size()) {
            ENetBuffer chunk;
            chunk.data = connection.out.data() + connection.sent;
            chunk.dataLength = connection.out.size() - connection.sent;
            const int sent = enet_socket_send(connection.socket, nullptr, &chunk, 1);
            if (sent < 0) {
                Close(connection);
                break;
            }
            if (sent == 0) {
                break;
            }
            connection.sent += static_cast<size_t>(sent);
        }
        if (connection.socket != ENET_SOCKET_NULL && connection.sent >= connection.out.size() && connection.responded) {
            Close(connection);
        }
    }
    connections_.erase(std::remove_if(connections_.begin(), connections_.end(),
                                      [](const Connection& connection) { return connection.socket == ENET_SOCKET_NULL; }),
                       connections_.end());
}

} // namespace prisonmp
