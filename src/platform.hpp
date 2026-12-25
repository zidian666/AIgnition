#pragma once

#include <windows.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

namespace ai {

namespace fs = std::filesystem;

inline constexpr wchar_t productName[] = L"AIgnition";

enum class Tool : unsigned { Codex, Claude, ClaudeCode, DeepSeek, CodeBuddy, WorkBuddy, Switch };
inline constexpr auto harnessCount = static_cast<unsigned>(Tool::Switch);
constexpr bool usesLocalModelFile(Tool tool) { return tool == Tool::CodeBuddy || tool == Tool::WorkBuddy; }

struct ToolInfo {
    std::wstring_view name;
    std::string_view id;
    std::wstring_view folder;
    std::array<std::wstring_view, 4> executables;
    bool configurablePath;
    std::uint64_t requiredSpace;
};

struct Installation {
    fs::path path;
    fs::path executable;
    std::wstring appId;
    std::wstring version;
    std::wstring packageFullName{};

    explicit operator bool() const { return !executable.empty() || !appId.empty(); }
};

enum class LaunchState { Failed, Requested, Opened };
enum class UninstallRoute { Windows, PortableFile, ExternalClaudeCode };

struct LaunchResult {
    LaunchState state;
    DWORD code = 0;
};

const ToolInfo& toolInfo(Tool tool);
std::array<const wchar_t*, 2> storePackageFamilies(Tool tool);
fs::path localAppData();
fs::path userHome();
fs::path appDataDirectory();
fs::path modulePath();
fs::path defaultInstallPath(Tool tool);
bool usableInstallPath(const fs::path& path, std::uint64_t requiredSpace);
Installation detectInstallation(Tool tool, const fs::path& preferred);
Installation detectExecutable(Tool tool, const fs::path& file);
bool supportsImport(const Installation& installation, Tool tool);
fs::path chooseExecutable(HWND owner, Tool tool);
fs::path chooseDirectory(HWND owner, const fs::path& initialFolder, const wchar_t* title = L"选择安装目录");
bool openShell(const std::wstring& target);
LaunchResult launchApplication(const Installation& installation, bool openCodex = false,
                               const std::wstring& arguments = {});
LaunchResult launchConsole(const Installation& installation, const fs::path& project);
UninstallRoute uninstallRoute(Tool tool, const Installation& installation, const fs::path& managedExecutable);
DWORD uninstallWindowsTool(HWND owner, Tool tool, const Installation& installation);
DWORD installStorePackage(const fs::path& package);
bool recycleProgramFile(HWND owner, Tool tool, const Installation& installation, const fs::path& managedExecutable);
std::wstring readPreference(std::wstring_view key);
bool writePreference(std::wstring_view key, const std::wstring& value);
std::wstring environment(std::wstring_view name);
std::string utf8(std::wstring_view value);
std::wstring wide(std::string_view value);

} // namespace ai
