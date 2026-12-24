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

    bool expired() const;
};

std::wstring activationEndpoint();
GatewayConfig parseGatewayConfig(Tool tool, std::string_view body);
GatewayConfig acquireConfiguration(Tool tool, std::wstring_view activationCode);
void saveConfiguration(Tool tool, const GatewayConfig& config, const fs::path& directory);
std::optional<GatewayConfig> loadConfiguration(Tool tool, const fs::path& directory);
std::wstring gatewayClipboardText(const GatewayConfig& config);
std::string protect(std::string_view secret);
std::string unprotect(std::string_view encryptedHex);
std::string inferenceUrl(const GatewayConfig& config);
void testConnection(const GatewayConfig& config);

} // namespace ai
