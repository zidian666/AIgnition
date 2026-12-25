#pragma once

#include "network.hpp"

namespace ai {

enum class InstallStage { Downloading, Cancelling, Checking, Unpacking, Installing, Running, Deploying, OpeningStore };

struct InstallResult {
    bool external = false;
    Installation installation;
    std::wstring guidance;
};

InstallResult installDesktopTool(HWND owner, Tool tool, const fs::path& destination, bool offlineCodex,
                                 const DownloadOptions& download,
                                 const std::function<void(InstallStage)>& report);
std::optional<int> runStoreLauncher(std::wstring_view commandLine);
LaunchResult launchImport(const Installation& manager, Tool tool, const std::wstring& link);

} // namespace ai
