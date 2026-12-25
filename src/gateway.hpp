#pragma once

#include "network.hpp"

#include <array>
#include <optional>
#include <span>
#include <vector>

namespace ai {

struct GatewayConfig {
    std::string baseUrl;
    std::string protocol;
    std::string key;
    std::string model;
    std::string auth;
    std::int64_t expiresAt = 0;
    std::string issuedApi;
    std::vector<std::string> availableModels;
    std::vector<std::string> chosenModels;

    bool expired() const;
    const std::string& apiAddress() const { return issuedApi.empty() ? baseUrl : issuedApi; }
    std::span<const std::string> selectedModels() const {
        if (!chosenModels.empty()) return chosenModels;
        if (model.empty()) return {};
        return {&model, 1};
    }
};

struct RememberedActivation {
    std::wstring code;
    std::array<bool, harnessCount> acquiredForTool{};
};

GatewayConfig parseGatewayConfig(Tool tool, std::string_view body);
GatewayConfig parseToolHubConfig(Tool tool, std::string_view body);
std::vector<std::string> listToolHubModels(Tool tool, std::string_view body);
bool isClaudeDesktopModel(std::string_view model);
GatewayConfig acquireConfiguration(Tool tool, std::wstring_view activationCode);
void saveConfiguration(Tool tool, const GatewayConfig& config, const fs::path& directory);
std::optional<GatewayConfig> loadConfiguration(Tool tool, const fs::path& directory);
void removeSavedConfiguration(Tool tool, const fs::path& directory);
void saveRememberedActivation(const RememberedActivation& activation, const fs::path& directory);
std::optional<RememberedActivation> loadRememberedActivation(const fs::path& directory);
std::string protect(std::string_view secret);
std::string unprotect(std::string_view encryptedHex);
std::string inferenceUrl(const GatewayConfig& config);
void testConnection(const GatewayConfig& config);

} // namespace ai
