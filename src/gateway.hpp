#pragma once

#include "network.hpp"

#include <optional>

namespace ai {

struct GatewayConfig {
    std::string baseUrl;
    std::string protocol;
    std::string key;
    std::string model;
    std::string auth;
    std::int64_t expiresAt = 0;
    std::string issuedApi;

    bool expired() const;
    const std::string& apiAddress() const { return issuedApi.empty() ? baseUrl : issuedApi; }
};

GatewayConfig parseGatewayConfig(Tool tool, std::string_view body);
GatewayConfig parseToolHubConfig(Tool tool, std::string_view body);
std::string selectToolHubModel(Tool tool, std::string_view body);
bool isClaudeDesktopModel(std::string_view model);
GatewayConfig acquireConfiguration(Tool tool, std::wstring_view activationCode);
void saveConfiguration(Tool tool, const GatewayConfig& config, const fs::path& directory);
std::optional<GatewayConfig> loadConfiguration(Tool tool, const fs::path& directory);
std::wstring gatewayClipboardText(const GatewayConfig& config);
std::string protect(std::string_view secret);
std::string unprotect(std::string_view encryptedHex);
std::string inferenceUrl(const GatewayConfig& config);
void testConnection(const GatewayConfig& config);

} // namespace ai
