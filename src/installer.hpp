#pragma once

#include "network.hpp"

namespace ai {

enum class InstallStage { Downloading, Checking, Unpacking, Running };

struct InstallResult {
    bool external = false;
    Installation installation;
    std::wstring guidance;
};

InstallResult installDesktopTool(Tool tool, const fs::path& destination,
                                 const std::function<void(InstallStage)>& report);
LaunchResult launchImport(const Installation& manager, Tool tool, const std::wstring& link);

} // namespace ai
