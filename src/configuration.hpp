#pragma once

#include "gateway.hpp"

namespace ai {

std::wstring importLink(Tool tool, const GatewayConfig& config, bool enableAfterImport = true);
bool codexImportNeedsLoginProtection();
bool configurationMatches(Tool tool, const GatewayConfig& config);
void prepareClaudeDeployment(const fs::path& localAppData);
bool finalizeClaudeDesktopGateway(const fs::path& localAppData, const GatewayConfig& config);
bool finalizeClaudeCodeGateway(const fs::path& settings, const fs::path& global, const GatewayConfig& config);
bool finalizeGatewayConfiguration(Tool tool, const GatewayConfig& config);
void removeUninstalledConfiguration(Tool tool, const fs::path& storage);
fs::path localModelsFile(Tool tool);
bool hasLocalModelsBackup(Tool tool, const fs::path& storage);
void applyLocalModels(Tool tool, const GatewayConfig& config, const fs::path& models, const fs::path& storage);
void restoreLocalModels(Tool tool, const fs::path& models, const fs::path& storage);

} // namespace ai
