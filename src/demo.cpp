#include <winsock2.h>

#include "demo.hpp"
#include "gateway.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <chrono>
#include <thread>

namespace ai {
namespace {

using Json = nlohmann::json;
using Clock = std::chrono::steady_clock;
constexpr unsigned short port = 17487;
constexpr std::string_view demoCode = "AI-DEMO-2026";
constexpr std::string_view demoKey = "demo-local-key-2026";
constexpr std::size_t requestLimit = 128 * 1024;
const std::string host = "127.0.0.1:" + std::to_string(port);
const std::string origin = "http://" + host;

struct Model {
    std::string_view tool;
    std::string_view protocol;
    std::string_view name;
};

constexpr std::array models{
    Model{"codex", "openai_responses", "gpt-5.4"},
    Model{"claude-desktop", "anthropic", "claude-sonnet-4-6"},
    Model{"claude-code", "anthropic", "claude-sonnet-4-6"},
    Model{"dsh", "openai_chat", "deepseek-chat"},
    Model{"codebuddy-ide", "openai_chat", "deepseek-chat"},
};

struct Socket {
    SOCKET value = INVALID_SOCKET;
    explicit Socket(SOCKET handle) : value(handle) {}
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    ~Socket() { if (value != INVALID_SOCKET) closesocket(value); }
    operator SOCKET() const { return value; }
};

struct Winsock {
    Winsock() {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) throw UserError(L"无法初始化本机演示服务。");
    }
    ~Winsock() { WSACleanup(); }
};

std::string_view header(std::string_view lines, std::string_view name) {
    while (!lines.empty()) {
        const auto end = lines.find("\r\n");
        const auto line = lines.substr(0, end);
        const auto colon = line.find(':');
        if (colon == name.size() && std::equal(name.begin(), name.end(), line.begin(),
            [](char expected, unsigned char actual) { return expected == std::tolower(actual); })) {
            auto value = line.substr(colon + 1);
            const auto first = value.find_first_not_of(" \t");
            if (first == value.npos) return {};
            return value.substr(first, value.find_last_not_of(" \t") - first + 1);
        }
        if (end == lines.npos) break;
        lines.remove_prefix(end + 2);
    }
    return {};
}

struct Request {
    std::string route;
    std::string authorization;
    Json body;
};

Request readRequest(SOCKET connection) {
    std::array<char, 4096> chunk{};
    std::string data;
    std::size_t bodyAt = 0, length = 0;
    const auto deadline = Clock::now() + std::chrono::seconds(2);
    while (Clock::now() < deadline) {
        const auto count = recv(connection, chunk.data(), static_cast<int>(chunk.size()), 0);
        if (count <= 0) break;
        data.append(chunk.data(), static_cast<std::size_t>(count));
        if (!bodyAt) {
            const auto end = data.find("\r\n\r\n");
            if (end == data.npos && data.size() < 8192) continue;
            if (end == data.npos || end >= 8192) return {};
            const auto first = data.find("\r\n");
            const auto fields = std::string_view(data).substr(first + 2, end - first - 2);
            if (header(fields, "host") != host || !header(fields, "transfer-encoding").empty()) return {};
            const auto size = header(fields, "content-length");
            if (size.empty()) return {};
            const auto parsed = std::from_chars(size.data(), size.data() + size.size(), length);
            if (parsed.ec != std::errc{} || parsed.ptr != size.data() + size.size() || length > requestLimit) return {};
            bodyAt = end + 4;
        }
        if (data.size() < bodyAt + length) continue;

        const auto first = data.find("\r\n");
        const auto start = std::string_view(data).substr(0, first);
        const auto routeEnd = start.find(' ', 5);
        if (!start.starts_with("POST ") || routeEnd == start.npos) return {};
        const auto fields = std::string_view(data).substr(first + 2, bodyAt - first - 6);
        const auto body = std::string_view(data).substr(bodyAt, length);
        return {std::string(start.substr(5, routeEnd - 5)), std::string(header(fields, "authorization")),
                Json::parse(body, nullptr, false)};
    }
    return {};
}

struct Reply {
    const char* status;
    Json body;
};

Reply respond(const Request& request) {
    if (!request.body.is_object()) return {"400 Bad Request", {{"error", "invalid request"}}};
    if (request.route == "/activate") {
        const auto code = request.body.find("activation_code");
        if (code == request.body.end() || *code != demoCode) return {"401 Unauthorized", {{"error", "invalid activation code"}}};
        const auto tool = request.body.find("tool");
        for (const auto& model : models) {
            if (tool == request.body.end() || *tool != model.tool) continue;
            return {"200 OK", {{"base_url", origin + (model.protocol == "anthropic" ? "" : "/v1")},
                {"api_key", demoKey}, {"protocol", model.protocol}, {"model", model.name}, {"auth", "bearer"}}};
        }
        return {"404 Not Found", {{"error", "unknown tool"}}};
    }
    if (!request.authorization.starts_with("Bearer ") || std::string_view(request.authorization).substr(7) != demoKey) {
        return {"401 Unauthorized", {{"error", "invalid demo key"}}};
    }
    if (request.route == "/v1/responses") {
        return {"200 OK", {{"object", "response"}, {"status", "completed"}, {"output", Json::array({
            Json{{"type", "message"}, {"role", "assistant"}, {"content", Json::array({
                Json{{"type", "output_text"}, {"text", "OK"}, {"annotations", Json::array()}}
            })}}})}}};
    }
    if (request.route == "/v1/messages") {
        return {"200 OK", {{"type", "message"}, {"role", "assistant"}, {"stop_reason", "end_turn"},
            {"content", Json::array({Json{{"type", "text"}, {"text", "OK"}}})}}};
    }
    if (request.route == "/v1/chat/completions") {
        return {"200 OK", {{"object", "chat.completion"}, {"choices", Json::array({
            Json{{"index", 0}, {"finish_reason", "stop"}, {"message", {{"role", "assistant"}, {"content", "OK"}}}}
        })}}};
    }
    return {"404 Not Found", {{"error", "unknown endpoint"}}};
}

void sendReply(SOCKET connection, const Reply& reply) {
    const auto body = reply.body.dump();
    const auto http = std::string("HTTP/1.1 ") + reply.status +
        "\r\nContent-Type: application/json\r\nCache-Control: no-store\r\nConnection: close\r\nContent-Length: " +
        std::to_string(body.size()) + "\r\n\r\n" + body;
    std::string_view unsent(http);
    while (!unsent.empty()) {
        const auto count = send(connection, unsent.data(), static_cast<int>(unsent.size()), 0);
        if (count <= 0) break;
        unsent.remove_prefix(static_cast<std::size_t>(count));
    }
}

class DemoServer {
public:
    DemoServer() {
        if (listener == INVALID_SOCKET) throw UserError(L"无法创建本机演示服务端口。");
        const BOOL exclusive = TRUE;
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_port = htons(port);
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) != 0 ||
            bind(listener, reinterpret_cast<const sockaddr*>(&address), sizeof(address)) != 0 ||
            listen(listener, SOMAXCONN) != 0) {
            throw UserError(L"无法启动本机演示服务。请关闭旧版助手，再试一次。");
        }
        worker = std::jthread([this](std::stop_token stop) { serve(stop); });
    }

private:
    void serve(std::stop_token stop) const {
        while (!stop.stop_requested()) {
            fd_set ready{};
            FD_SET(listener, &ready);
            timeval wait{0, 150000};
            if (select(0, &ready, nullptr, nullptr, &wait) <= 0) continue;
            const Socket connection(accept(listener, nullptr, nullptr));
            if (connection == INVALID_SOCKET) continue;
            const DWORD timeout = 700;
            setsockopt(connection, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            setsockopt(connection, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
            try {
                sendReply(connection, respond(readRequest(connection)));
            } catch (const std::exception&) {
                // Close this connection and continue to serve other local requests.
            }
        }
    }

    Winsock winsock;
    Socket listener{socket(AF_INET, SOCK_STREAM, IPPROTO_TCP)};
    std::jthread worker;
};

} // namespace

bool isDemoGateway(const GatewayConfig& config) {
    return config.key == demoKey && config.auth == "bearer" &&
           config.baseUrl == (config.protocol == "anthropic" ? origin : origin + "/v1");
}

void startDemoServer() {
    static const DemoServer server;
}

Response demoRequest(std::wstring_view path, std::wstring_view headers, std::string_view body) {
    startDemoServer();
    return loopbackPost(port, path, headers, body, requestLimit);
}

Response demoInferenceRequest(std::wstring_view url, std::wstring_view headers, std::string_view body) {
    const auto prefix = wide(origin);
    if (!url.starts_with(prefix) || !url.substr(prefix.size()).starts_with(L'/')) throw UserError(L"演示接口地址无效。");
    return demoRequest(url.substr(prefix.size()), headers, body);
}

} // namespace ai
