#pragma once

#include "network.hpp"

namespace ai {

struct InstallResult {
    bool external = false;
    Installation installation;
    std::wstring guidance;
};

InstallResult installDesktopTool(Tool tool, const fs::path& destination);
bool launchImport(const Installation& manager, Tool tool, const std::wstring& link);

} // namespace ai
