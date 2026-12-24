#include "gateway.hpp"
#include "demo.hpp"

#include <wincrypt.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>

namespace ai {
namespace {

using Json = nlohmann::json;
constexpr auto limit = 1024 * 1024;

std::string trim(std::string_view value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == value.npos) return {};
    return std::string(value.substr(first, value.find_last_not_of(" \t\r\n") - first + 1));
}

bool safeToken(std::string_view value, std::size_t max) {
    return !value.empty() && value.size() <= max && std::all_of(value.begin(), value.end(),
        [](unsigned char c) { return c >= 0x21 && c <= 0x7e; });
}

bool allowedProtocol(Tool tool, std::string_view protocol) {
    switch (tool) {
    case Tool::Codex: return protocol == "openai_responses";
    case Tool::Claude:
    case Tool::ClaudeCode: return protocol == "anthropic";
    case Tool::DeepSeek: return protocol == "openai_chat" || protocol == "openai_responses" || protocol == "anthropic";
    case Tool::CodeBuddy: return protocol == "openai_chat";
    case Tool::Switch: return false;
    }
    return false;
}

fs::path configPath(Tool tool, const fs::path& directory) {
    return directory / (wide(toolInfo(tool).id) + L".json");
}

std::string getString(const Json& json, std::string_view key, std::string fallback = {}) {
    const auto value = json.find(key);
    if (value == json.end()) return fallback;
    if (!value->is_string()) throw UserError(L"服务返回的配置格式不正确。");
    return value->get<std::string>();
}

std::string normalizeBaseUrl(std::string value, std::string_view protocol) {
    while (value.ends_with('/')) value.pop_back();
    if (value.find_first_of(",\"") != value.npos || !validHttpsUrl(wide(value))) {
        throw UserError(L"服务返回的 API 地址无效。");
    }
    if (protocol == "anthropic") {
        if (value.ends_with("/v1/messages")) value.resize(value.size() - 12);
        else if (value.ends_with("/v1")) value.resize(value.size() - 3);
    } else {
        const std::string_view suffix = protocol == "openai_responses" ? "/responses" : "/chat/completions";
        if (value.ends_with(suffix)) value.resize(value.size() - suffix.size());
        if (value.find('/', 8) == value.npos) value += "/v1";
    }
    if (!validHttpsUrl(wide(value))) throw UserError(L"服务返回的 API 地址无效。");
    return value;
}

void checkStatus(DWORD status, bool exchange) {
    if (status >= 200 && status < 300) return;
    if (status == 401 || status == 403 || (exchange && status == 410)) {
        throw UserError(exchange ? L"激活码无效、已失效或无权领取当前工具的配置。"
                                 : L"API Key 无效或无模型权限，请重新获取。");
    }
    if (status == 402) throw UserError(L"额度不足，请检查账户余额。");
    if (status == 429) throw UserError(L"服务限流，请稍后重试。");
    if (status == 404) throw UserError(exchange ? L"找不到激活接口，请检查服务端地址。"
                                               : L"找不到模型或 API 路径，请检查网关配置。");
    if (status >= 300 && status < 400) throw UserError(L"服务返回了重定向，请使用最终的 HTTPS 地址。");
    throw UserError(L"服务请求失败（HTTP " + std::to_wstring(status) + L"）。");
}

} // namespace

bool GatewayConfig::expired() const {
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch()).count();
    return expiresAt != 0 && expiresAt <= now;
}

std::wstring activationEndpoint() {
    if (const auto value = environment(L"AI_ACCESS_ACTIVATION_URL"); !value.empty()) return value;
    const auto file = modulePath().parent_path() / L"activation-endpoint.txt";
    if (!fs::exists(file)) return {};
    auto content = readFile(file, 8192);
    if (content.starts_with("\xef\xbb\xbf")) content.erase(0, 3);
    return wide(trim(content));
}

GatewayConfig parseGatewayConfig(Tool tool, std::string_view body) {
    const auto json = Json::parse(body, nullptr, false);
    if (!json.is_object()) throw UserError(L"服务返回的配置格式不正确。");
    GatewayConfig config;
    config.protocol = getString(json, "protocol");
    config.key = getString(json, "api_key");
    config.model = getString(json, "model");
    config.auth = getString(json, "auth", "bearer");
    if (!allowedProtocol(tool, config.protocol)) throw UserError(L"当前桌面工具不支持服务返回的接口协议。");
    if (!safeToken(config.key, 4096) || !safeToken(config.model, 256) || config.model.find(',') != config.model.npos) {
        throw UserError(L"服务返回的 API Key 或模型名无效。");
    }
    if (config.auth != "bearer" && !(config.protocol == "anthropic" && config.auth == "x-api-key")) {
        throw UserError(L"当前协议不支持服务返回的鉴权方式。");
    }
    if ((tool == Tool::Claude || tool == Tool::ClaudeCode) && config.auth != "bearer") {
        throw UserError(L"通过 CC Switch 导入 Claude 配置请使用 Bearer 鉴权。");
    }
    config.baseUrl = getString(json, "base_url");
    if (!isDemoGateway(config)) config.baseUrl = normalizeBaseUrl(std::move(config.baseUrl), config.protocol);
    if (const auto expiry = json.find("expires_at"); expiry != json.end() && !expiry->is_null()) {
        if (!expiry->is_number_integer()) throw UserError(L"服务返回的失效时间无效。");
        config.expiresAt = expiry->get<std::int64_t>();
        if (config.expiresAt <= 0) throw UserError(L"服务返回的失效时间无效。");
    }
    return config;
}

GatewayConfig acquireConfiguration(Tool tool, std::wstring_view activationCode) {
    auto code = trim(utf8(activationCode));
    if (code.empty()) throw UserError(L"请输入激活码。");
    if (code.size() > 2048) throw UserError(L"激活码过长。");
    const auto endpoint = activationEndpoint();
    const auto request = Json{{"activation_code", code}, {"tool", toolInfo(tool).id}, {"client_version", "0.1.0"}}.dump();
    SecureZeroMemory(code.data(), code.size());
    constexpr wchar_t headers[] = L"Content-Type: application/json\r\nAccept: application/json\r\n";
    const auto response = endpoint.empty() ? demoRequest(L"/activate", headers, request) :
                                             httpsRequest(L"POST", endpoint, headers, request, limit);
    checkStatus(response.status, true);
    auto config = parseGatewayConfig(tool, response.body);
    if (config.expired()) throw UserError(L"服务返回的 API Key 已到期。");
    return config;
}

std::string protect(std::string_view secret) {
    DATA_BLOB input{static_cast<DWORD>(secret.size()),
                    reinterpret_cast<BYTE*>(const_cast<char*>(secret.data()))};
    DATA_BLOB output{};
    if (!CryptProtectData(&input, L"AI Access Assistant", nullptr, nullptr, nullptr,
                          CRYPTPROTECT_UI_FORBIDDEN, &output)) throw UserError(L"Windows 无法加密本地凭证。");
    static constexpr char digits[] = "0123456789abcdef";
    std::string result(output.cbData * 2, '\0');
    for (DWORD index = 0; index < output.cbData; ++index) {
        result[index * 2] = digits[output.pbData[index] >> 4];
        result[index * 2 + 1] = digits[output.pbData[index] & 15];
    }
    LocalFree(output.pbData);
    return result;
}

std::string unprotect(std::string_view encryptedHex) {
    if (encryptedHex.empty() || encryptedHex.size() % 2) throw UserError(L"本地加密数据已损坏。");
    const auto nibble = [](char c) -> unsigned {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        throw UserError(L"本地加密数据已损坏。");
    };
    std::vector<BYTE> encrypted(encryptedHex.size() / 2);
    for (std::size_t index = 0; index < encrypted.size(); ++index) {
        encrypted[index] = static_cast<BYTE>((nibble(encryptedHex[2 * index]) << 4) | nibble(encryptedHex[2 * index + 1]));
    }
    DATA_BLOB input{static_cast<DWORD>(encrypted.size()), encrypted.data()};
    DATA_BLOB output{};
    if (!CryptUnprotectData(&input, nullptr, nullptr, nullptr, nullptr,
                            CRYPTPROTECT_UI_FORBIDDEN, &output)) {
        throw UserError(L"此 Windows 用户无法读取本地密钥，请重新获取。");
    }
    std::string result(reinterpret_cast<char*>(output.pbData), output.cbData);
    SecureZeroMemory(output.pbData, output.cbData);
    LocalFree(output.pbData);
    return result;
}

void saveConfiguration(Tool tool, const GatewayConfig& config, const fs::path& directory) {
    Json json{{"base_url", config.baseUrl}, {"protocol", config.protocol}, {"model", config.model},
              {"auth", config.auth}, {"protected_api_key", protect(config.key)}};
    if (config.expiresAt) json["expires_at"] = config.expiresAt;
    writeFileAtomic(configPath(tool, directory), json.dump(2) + "\n");
}

std::optional<GatewayConfig> loadConfiguration(Tool tool, const fs::path& directory) {
    const auto path = configPath(tool, directory);
    if (!fs::exists(path)) return std::nullopt;
    auto json = Json::parse(readFile(path, limit), nullptr, false);
    if (!json.is_object()) throw UserError(L"本地配置格式错误，请重新获取。");
    json["api_key"] = unprotect(getString(json, "protected_api_key"));
    return parseGatewayConfig(tool, json.dump());
}

std::wstring gatewayClipboardText(const GatewayConfig& config) {
    return L"API 地址: " + wide(config.baseUrl) + L"\r\nAPI Key: " + wide(config.key);
}

std::string inferenceUrl(const GatewayConfig& config) {
    if (config.protocol == "anthropic") return config.baseUrl + "/v1/messages";
    if (config.protocol == "openai_responses") return config.baseUrl + "/responses";
    return config.baseUrl + "/chat/completions";
}

void testConnection(const GatewayConfig& config) {
    if (config.expired()) throw UserError(L"API Key 已到期，请重新获取。");
    const bool responses = config.protocol == "openai_responses";
    Json body{{"model", config.model}, {"stream", false}};
    std::wstring headers = L"Accept: application/json\r\nContent-Type: application/json\r\n";
    if (config.auth == "x-api-key") headers += L"x-api-key: " + wide(config.key) + L"\r\n";
    else headers += L"Authorization: Bearer " + wide(config.key) + L"\r\n";
    if (responses) {
        body["input"] = "Reply with OK.";
        body["max_output_tokens"] = 16;
    } else {
        body["messages"] = Json::array({Json{{"role", "user"}, {"content", "Reply with OK."}}});
        if (config.protocol == "anthropic") {
            body["max_tokens"] = 16;
            headers += L"anthropic-version: 2023-06-01\r\n";
        } else {
            body["max_completion_tokens"] = 16;
        }
    }
    const auto url = wide(inferenceUrl(config));
    const auto request = body.dump();
    const auto result = isDemoGateway(config) ? demoInferenceRequest(url, headers, request) :
                                                httpsRequest(L"POST", url, headers, request, limit);
    checkStatus(result.status, false);
    const auto data = Json::parse(result.body, nullptr, false);
    const char* contentField = responses ? "output" : config.protocol == "anthropic" ? "content" : "choices";
    if (!data.is_object() || data.contains("error") || !data.contains(contentField) ||
        !data.at(contentField).is_array() || data.at(contentField).empty()) {
        throw UserError(L"服务返回了响应，但格式不匹配当前模型协议。");
    }
}

} // namespace ai
