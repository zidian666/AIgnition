#pragma once

#include "network.hpp"

namespace ai {

enum class InstallStage { Downloading, Cancelling, Checking, Unpacking, Installing, Running, Deploying };

class InstallCancelled : public UserError {
public:
    InstallCancelled() : UserError(L"已取消安装。") {}
};

struct InstallResult {
    Installation installation;
    std::wstring guidance;
};

constexpr bool hasStoreInstaller(Tool tool) { return tool == Tool::Codex || tool == Tool::Claude; }

InstallResult installDesktopTool(HWND owner, Tool tool, const fs::path& destination,
                                 const DownloadOptions& download,
                                 const std::function<void(InstallStage)>& report);
void openToolStore(Tool tool);
std::optional<int> runStoreLauncher(std::wstring_view commandLine);
LaunchResult launchImport(const Installation& manager, Tool tool, const std::wstring& link);

} // namespace ai
