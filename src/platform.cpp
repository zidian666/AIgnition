#include "platform.hpp"

#include <appmodel.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>

#include <algorithm>
#include <chrono>
#include <cwchar>
#include <fstream>
#include <vector>

namespace ai {
namespace detail {
DWORD removeStorePackage(const std::wstring& fullName);
}

namespace {

constexpr auto MiB = 1024ULL * 1024;
constexpr wchar_t preferences[] = L"Software\\AI Access Assistant";
constexpr std::array<ToolInfo, harnessCount + 1> tools{{
    {L"Codex", "codex", L"Codex", {L"Codex.exe", L"ChatGPT.exe", {}}, false, 0},
    {L"Claude Desktop", "claude-desktop", L"Claude Desktop", {L"Claude.exe", {}, {}}, false, 0},
    {L"Claude Code", "claude-code", L"Claude Code", {L"claude.exe", {}, {}}, true, 800 * MiB},
    {L"DeepSeek Harness", "dsh", L"DeepSeek Harness", {L"DeepSeek Harness.exe", {}, {}}, true, 2500 * MiB},
    {L"CodeBuddy IDE", "codebuddy-ide", L"CodeBuddy IDE",
     {L"WorkBuddy Code CN.exe", L"CodeBuddy.exe", L"CodeBuddy CN.exe", L"WorkBuddy Code.exe"}, true, 1800 * MiB},
    {L"WorkBuddy", "workbuddy", L"WorkBuddy", {L"WorkBuddy.exe", L"WorkBuddy-app.exe", {}}, true, 2500 * MiB},
    {L"CC Switch", "cc-switch", L"CC Switch", {L"cc-switch.exe", {}, {}}, true, 300 * MiB},
}};

fs::path knownFolder(REFKNOWNFOLDERID id) {
    PWSTR result = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &result))) return {};
    const fs::path path(result);
    CoTaskMemFree(result);
    return path;
}

std::wstring registryString(HKEY key, const wchar_t* subkey, const wchar_t* value,
                            DWORD view = 0) {
    DWORD size = 0;
    const DWORD flags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | view;
    if (RegGetValueW(key, subkey, value, flags, nullptr, nullptr, &size) != ERROR_SUCCESS ||
        size < sizeof(wchar_t) || size > 128 * 1024) return {};
    std::wstring result(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(key, subkey, value, flags, nullptr, result.data(), &size) != ERROR_SUCCESS) return {};
    result.resize(wcsnlen(result.c_str(), result.size()));
    return result;
}

bool equal(std::wstring_view a, std::wstring_view b) {
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

bool fileExists(const fs::path& path) {
    if (path.empty()) return false;
    const auto attributes = GetFileAttributesW(path.c_str());
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool isConsoleExecutable(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    IMAGE_DOS_HEADER dos{};
    if (!stream.read(reinterpret_cast<char*>(&dos), sizeof(dos)) ||
        dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < static_cast<LONG>(sizeof(dos))) return false;

    stream.seekg(dos.e_lfanew);
    DWORD signature = 0;
    IMAGE_FILE_HEADER file{};
    constexpr auto subsystemOffset = offsetof(IMAGE_OPTIONAL_HEADER64, Subsystem);
    static_assert(subsystemOffset == offsetof(IMAGE_OPTIONAL_HEADER32, Subsystem));
    if (!stream.read(reinterpret_cast<char*>(&signature), sizeof(signature)) || signature != IMAGE_NT_SIGNATURE ||
        !stream.read(reinterpret_cast<char*>(&file), sizeof(file)) ||
        file.SizeOfOptionalHeader < subsystemOffset + sizeof(WORD)) return false;

    stream.seekg(subsystemOffset, std::ios::cur);
    WORD subsystem = 0;
    return stream.read(reinterpret_cast<char*>(&subsystem), sizeof(subsystem)) && subsystem == IMAGE_SUBSYSTEM_WINDOWS_CUI;
}

std::wstring fileVersion(const fs::path& path) {
    DWORD unused = 0;
    auto size = GetFileVersionInfoSizeW(path.c_str(), &unused);
    if (!size) return {};
    std::vector<BYTE> data(size);
    if (!GetFileVersionInfoW(path.c_str(), 0, size, data.data())) return {};
    void* value = nullptr;
    UINT length = 0;
    if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", &value, &length) && length >= 4) {
        const auto* codes = static_cast<const WORD*>(value);
        wchar_t query[64]{};
        std::swprintf(query, std::size(query), L"\\StringFileInfo\\%04x%04x\\ProductVersion",
                      static_cast<unsigned>(codes[0]), static_cast<unsigned>(codes[1]));
        if (VerQueryValueW(data.data(), query, &value, &length) && length > 1) {
            return static_cast<const wchar_t*>(value);
        }
    }
    if (!VerQueryValueW(data.data(), L"\\", &value, &length) || length < sizeof(VS_FIXEDFILEINFO)) return {};
    const auto& version = *static_cast<const VS_FIXEDFILEINFO*>(value);
    return std::to_wstring(HIWORD(version.dwProductVersionMS)) + L"." +
           std::to_wstring(LOWORD(version.dwProductVersionMS)) + L"." +
           std::to_wstring(HIWORD(version.dwProductVersionLS)) + L"." +
           std::to_wstring(LOWORD(version.dwProductVersionLS));
}

Installation inFolder(Tool tool, const fs::path& folder) {
    if (folder.empty()) return {};
    for (const auto name : toolInfo(tool).executables) {
        if (!name.empty()) {
            if (auto found = detectExecutable(tool, folder / name)) return found;
        }
    }
    return {};
}

bool matchesProduct(Tool tool, std::wstring_view name) {
    const auto prefix = [&](std::wstring_view candidate) {
        return name.size() >= candidate.size() && equal(name.substr(0, candidate.size()), candidate);
    };
    switch (tool) {
    case Tool::Codex: return equal(name, L"ChatGPT") || equal(name, L"Codex");
    case Tool::Claude: return equal(name, L"Claude") || equal(name, L"Claude Desktop");
    case Tool::ClaudeCode: return equal(name, L"Claude Code") || equal(name, L"Anthropic.ClaudeCode");
    case Tool::DeepSeek: return equal(name, L"DeepSeek Harness");
    case Tool::CodeBuddy: return prefix(L"CodeBuddy") || prefix(L"WorkBuddy Code");
    case Tool::WorkBuddy: {
        constexpr std::wstring_view versionPrefix = L"WorkBuddy ";
        return equal(name, L"WorkBuddy") || (name.size() > versionPrefix.size() && prefix(versionPrefix) &&
            name[versionPrefix.size()] >= L'0' && name[versionPrefix.size()] <= L'9');
    }
    case Tool::Switch: return equal(name, L"CC Switch");
    }
    return false;
}

struct RegisteredUninstaller {
    std::wstring command;
    std::wstring productCode;
};

Installation fromUninstallRegistry(Tool tool, HKEY root, REGSAM view, const fs::path& executable = {},
                                  RegisteredUninstaller* uninstaller = nullptr) {
    HKEY parent = nullptr;
    if (RegOpenKeyExW(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall",
                      0, KEY_READ | view, &parent) != ERROR_SUCCESS) return {};
    Installation result;
    for (DWORD index = 0; !result; ++index) {
        wchar_t key[512]{};
        DWORD length = std::size(key);
        const auto status = RegEnumKeyExW(parent, index, key, &length, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS || !matchesProduct(tool, registryString(parent, key, L"DisplayName"))) continue;

        result = inFolder(tool, registryString(parent, key, L"InstallLocation"));
        if (!result) {
            auto icon = registryString(parent, key, L"DisplayIcon");
            if (const auto at = icon.find_last_of(L','); at != std::wstring::npos) icon.resize(at);
            if (icon.starts_with(L'"') && icon.ends_with(L'"') && icon.size() > 1) icon = icon.substr(1, icon.size() - 2);
            result = detectExecutable(tool, icon);
        }
        if (result && !executable.empty() &&
            !equal(result.executable.lexically_normal().native(), executable.lexically_normal().native())) {
            result = {};
            continue;
        }
        if (result) {
            auto version = registryString(parent, key, L"DisplayVersion");
            if (!version.empty()) result.version = std::move(version);
            if (uninstaller) {
                DWORD isMsi = 0;
                DWORD size = sizeof(isMsi);
                GUID product{};
                if (RegGetValueW(parent, key, L"WindowsInstaller", RRF_RT_REG_DWORD, nullptr, &isMsi, &size) == ERROR_SUCCESS &&
                    isMsi == 1 && length == 38 && key[0] == L'{' && key[37] == L'}' &&
                    SUCCEEDED(CLSIDFromString(key, &product))) {
                    uninstaller->productCode.assign(key, length);
                } else {
                    uninstaller->command = registryString(parent, key, L"UninstallString");
                }
            }
        }
    }
    RegCloseKey(parent);
    return result;
}

Installation fromPackage(const wchar_t* family) {
    UINT32 count = 0, length = 0;
    if (GetPackagesByPackageFamily(family, &count, nullptr, &length, nullptr) != ERROR_INSUFFICIENT_BUFFER ||
        !count || !length) return {};
    std::vector<PWSTR> packages(count);
    std::vector<wchar_t> names(length);
    if (GetPackagesByPackageFamily(family, &count, packages.data(), &length, names.data()) != ERROR_SUCCESS) return {};

    Installation result;
    UINT64 newest = 0;
    using ReadIds = LONG(WINAPI*)(PACKAGE_INFO_REFERENCE, UINT32*, BYTE*, UINT32*);
    static const ReadIds readIds = [] {
        const auto function = GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "GetPackageApplicationIds");
        ReadIds typed = nullptr;
        static_assert(sizeof(typed) == sizeof(function));
        memcpy(&typed, &function, sizeof(typed));
        return typed;
    }();
    for (UINT32 index = 0; index < count; ++index) {
        const auto name = packages[index];
        UINT32 dataSize = 0;
        if (PackageIdFromFullName(name, 0, &dataSize, nullptr) != ERROR_INSUFFICIENT_BUFFER) continue;
        std::vector<BYTE> data(dataSize);
        if (PackageIdFromFullName(name, 0, &dataSize, data.data()) != ERROR_SUCCESS) continue;
        const auto version = reinterpret_cast<const PACKAGE_ID*>(data.data())->version;
        if (result && version.Version <= newest) continue;
        UINT32 pathSize = 0;
        if (GetPackagePathByFullName(name, &pathSize, nullptr) != ERROR_INSUFFICIENT_BUFFER) continue;
        std::vector<wchar_t> path(pathSize);
        if (GetPackagePathByFullName(name, &pathSize, path.data()) != ERROR_SUCCESS) continue;

        std::wstring appId = std::wstring(family) + L"!App";
        PACKAGE_INFO_REFERENCE reference{};
        if (readIds && OpenPackageInfoByFullName(name, 0, &reference) == ERROR_SUCCESS) {
            UINT32 idsSize = 0, idsCount = 0;
            if (readIds(reference, &idsSize, nullptr, &idsCount) == ERROR_INSUFFICIENT_BUFFER && idsSize) {
                std::vector<BYTE> ids(idsSize);
                if (readIds(reference, &idsSize, ids.data(), &idsCount) == ERROR_SUCCESS && idsCount) {
                    appId = reinterpret_cast<PCWSTR*>(ids.data())[0];
                }
            }
            ClosePackageInfo(reference);
        }
        result = {path.data(), {}, std::move(appId),
                  std::to_wstring(version.Major) + L"." + std::to_wstring(version.Minor) + L"." +
                  std::to_wstring(version.Build) + L"." + std::to_wstring(version.Revision), name};
        newest = version.Version;
    }
    return result;
}

fs::path protocolHandler() {
    const auto command = registryString(HKEY_CLASSES_ROOT, L"ccswitch\\shell\\open\\command", nullptr);
    if (command.empty()) return {};
    int arguments = 0;
    const auto argv = CommandLineToArgvW(command.c_str(), &arguments);
    if (!argv) return {};
    fs::path result;
    if (arguments == 2 && std::wstring_view(argv[1]) == L"%1") result = argv[0];
    LocalFree(argv);
    return result;
}

std::array<int, 3> versionParts(const std::wstring& version) {
    std::array<int, 3> parts{};
    const wchar_t* begin = version.c_str();
    if (*begin == L'v') ++begin;
    for (int& part : parts) {
        wchar_t* end = nullptr;
        part = static_cast<int>(std::wcstol(begin, &end, 10));
        if (end == begin || *end != L'.') break;
        begin = end + 1;
    }
    return parts;
}

} // namespace

const ToolInfo& toolInfo(Tool tool) { return tools.at(static_cast<unsigned>(tool)); }
fs::path localAppData() { return knownFolder(FOLDERID_LocalAppData); }
fs::path userHome() { return knownFolder(FOLDERID_Profile); }
fs::path appDataDirectory() { return localAppData() / L"AI Access Assistant"; }

fs::path modulePath() {
    std::wstring buffer(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (!length || length >= buffer.size()) return {};
    buffer.resize(length);
    return buffer;
}

bool usableInstallPath(const fs::path& path, std::uint64_t requiredSpace) {
    if (!path.is_absolute() || path == path.root_path() ||
        GetDriveTypeW(path.root_path().c_str()) != DRIVE_FIXED) return false;
    ULARGE_INTEGER available{};
    if (!GetDiskFreeSpaceExW(path.root_path().c_str(), &available, nullptr, nullptr) ||
        available.QuadPart < requiredSpace) return false;

    auto ancestor = path;
    for (;;) {
        const auto attributes = GetFileAttributesW(ancestor.c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES) {
            if (!(attributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
            break;
        }
        if (ancestor == ancestor.root_path() || GetLastError() == ERROR_ACCESS_DENIED) return false;
        ancestor = ancestor.parent_path();
    }
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) return false;
    wchar_t suffix[40]{};
    StringFromGUID2(guid, suffix, std::size(suffix));
    const auto temp = ancestor / (std::wstring(L".ai-access-") + suffix + L".tmp");
    const auto handle = CreateFileW(temp.c_str(), GENERIC_WRITE | DELETE, 0, nullptr, CREATE_NEW,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    if (handle == INVALID_HANDLE_VALUE) return false;
    CloseHandle(handle);
    return true;
}

fs::path defaultInstallPath(Tool tool) {
    const auto& info = toolInfo(tool);
    const DWORD drives = GetLogicalDrives();
    for (int index = 25; index >= 0; --index) {
        if (!(drives & (1u << index))) continue;
        const std::wstring root{static_cast<wchar_t>(L'A' + index), L':', L'\\'};
        const auto candidate = fs::path(root) / L"AI工具" / L"Tools" / info.folder;
        if (usableInstallPath(candidate, info.requiredSpace)) return candidate;
    }
    return appDataDirectory() / L"Tools" / info.folder;
}

Installation detectExecutable(Tool tool, const fs::path& file) {
    if (!file.is_absolute() || !fileExists(file)) return {};
    const auto name = file.filename().wstring();
    for (const auto expected : toolInfo(tool).executables) {
        if (!expected.empty() && equal(name, expected)) {
            if ((tool == Tool::ClaudeCode && !isConsoleExecutable(file)) ||
                (tool == Tool::Claude && isConsoleExecutable(file))) return {};
            auto directory = file.parent_path();
            if (tool == Tool::WorkBuddy && equal(name, L"WorkBuddy-app.exe") &&
                equal(directory.parent_path().filename().native(), L"versions")) {
                directory = directory.parent_path().parent_path();
            }
            return {std::move(directory), file, {}, fileVersion(file)};
        }
    }
    return {};
}

Installation detectInstallation(Tool tool, const fs::path& preferred) {
    if (auto result = detectExecutable(tool, preferred)) return result;
    if (auto result = inFolder(tool, preferred)) return result;
    for (const auto family : storePackageFamilies(tool)) {
        if (family) {
            if (auto result = fromPackage(family)) return result;
        }
    }
    if (tool == Tool::Switch) {
        if (auto result = detectExecutable(tool, protocolHandler())) {
            for (const auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
                const auto registered = fromUninstallRegistry(tool, root, KEY_WOW64_64KEY);
                if (registered && equal(registered.executable.wstring(), result.executable.wstring()) &&
                    !registered.version.empty()) result.version = registered.version;
            }
            return result;
        }
    }
    for (const auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        for (const auto view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
            if (auto result = fromUninstallRegistry(tool, root, view)) return result;
        }
    }
    const auto local = localAppData();
    if (tool == Tool::Claude) {
        if (auto result = inFolder(tool, local / L"AnthropicClaude")) return result;
    }
    if (tool == Tool::ClaudeCode) {
        if (auto result = inFolder(tool, userHome() / L".local" / L"bin")) return result;
        if (auto result = inFolder(tool, local / L"Microsoft" / L"WinGet" / L"Links")) return result;
        const auto searchPath = environment(L"PATH");
        std::wstring_view remaining(searchPath);
        while (!remaining.empty()) {
            const auto end = remaining.find(L';');
            auto entry = remaining.substr(0, end);
            if (entry.size() > 1 && entry.front() == L'"' && entry.back() == L'"') {
                entry.remove_prefix(1);
                entry.remove_suffix(1);
            }
            const fs::path directory(entry);
            if (directory.is_absolute()) {
                if (auto result = inFolder(tool, directory)) return result;
            }
            if (end == remaining.npos) break;
            remaining.remove_prefix(end + 1);
        }
    }
    if (tool == Tool::CodeBuddy) {
        if (auto result = inFolder(tool, local / L"Programs" / L"CodeBuddy")) return result;
    }
    if (auto result = inFolder(tool, local / L"Programs" / toolInfo(tool).folder)) return result;
    if (tool == Tool::WorkBuddy) {
        const auto programFiles = knownFolder(FOLDERID_ProgramFiles);
        if (!programFiles.empty()) {
            if (auto result = inFolder(tool, programFiles / toolInfo(tool).folder)) return result;
        }
    }
    if (toolInfo(tool).configurablePath) {
        return inFolder(tool, defaultInstallPath(tool));
    }
    return {};
}

std::array<const wchar_t*, 2> storePackageFamilies(Tool tool) {
    if (tool == Tool::Codex) return {L"OpenAI.Codex_2p2nqsd0c76g0", L"OpenAI.ChatGPT-Desktop_2p2nqsd0c76g0"};
    if (tool == Tool::Claude) return {L"AnthropicPBC.Claude_fnn82j28hfe8t", L"Claude_pzs8sxrjxfjjc"};
    return {};
}

bool supportsImport(const Installation& installation, Tool tool) {
    if (!installation || usesLocalModelFile(tool) || tool == Tool::Switch) return false;
    const auto handler = protocolHandler();
    const bool registered = !handler.empty() && equal(handler.lexically_normal().wstring(),
                                                       installation.executable.lexically_normal().wstring());
    if (!registered && !fileExists(installation.path / L"portable.ini")) return false;
    const auto minimum = tool == Tool::Codex || tool == Tool::ClaudeCode ? std::array{4, 0, 10} : std::array{4, 0, 26};
    return versionParts(installation.version) >= minimum;
}

fs::path chooseExecutable(HWND owner, Tool tool) {
    std::wstring buffer(32768, L'\0');
    std::wstring filter = std::wstring(toolInfo(tool).name) + L" (*.exe)";
    filter += std::wstring(L"\0*.exe\0\0", 8);
    OPENFILENAMEW dialog{};
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = filter.c_str();
    dialog.lpstrFile = buffer.data();
    dialog.nMaxFile = static_cast<DWORD>(buffer.size());
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    dialog.lpstrTitle = L"定位应用程序";
    return GetOpenFileNameW(&dialog) ? fs::path(buffer.c_str()) : fs::path{};
}

fs::path chooseDirectory(HWND owner, const fs::path& initialFolder, const wchar_t* title) {
    IFileOpenDialog* dialog = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&dialog)))) return {};
    FILEOPENDIALOGOPTIONS options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dialog->SetTitle(title);
    IShellItem* initial = nullptr;
    if (SUCCEEDED(SHCreateItemFromParsingName(initialFolder.c_str(), nullptr, IID_PPV_ARGS(&initial)))) {
        dialog->SetFolder(initial);
        initial->Release();
    }
    fs::path result;
    if (SUCCEEDED(dialog->Show(owner))) {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item))) {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result = path;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    dialog->Release();
    return result;
}

bool openShell(const std::wstring& target) {
    SHELLEXECUTEINFOW request{};
    request.cbSize = sizeof(request);
    request.fMask = SEE_MASK_FLAG_NO_UI | SEE_MASK_NOASYNC;
    request.lpVerb = L"open";
    request.lpFile = target.c_str();
    request.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&request) != FALSE;
}

namespace {

struct WindowSearch {
    const Installation& installation;
    DWORD processId;
    bool found = false;
};

BOOL CALLBACK findApplicationWindow(HWND window, LPARAM data) {
    auto& search = *reinterpret_cast<WindowSearch*>(data);
    if (!IsWindowVisible(window) || GetWindow(window, GW_OWNER) || !GetWindowTextLengthW(window)) return TRUE;
    wchar_t windowClass[64]{};
    if (!GetClassNameW(window, windowClass, std::size(windowClass)) ||
        std::wstring_view(windowClass) == L"#32770") return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(window, &pid);
    if (!pid) return TRUE;
    if (pid == search.processId) {
        search.found = true;
        return FALSE;
    }

    const HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return TRUE;
    wchar_t path[32768]{};
    DWORD length = std::size(path);
    const bool found = QueryFullProcessImageNameW(process, 0, path, &length);
    CloseHandle(process);
    if (!found) return TRUE;
    const auto image = std::wstring_view(path, length);
    const auto& app = search.installation;
    if (!app.executable.empty()) {
        search.found = equal(image, app.executable.native());
    } else {
        const auto& folder = app.path.native();
        search.found = !folder.empty() && image.size() > folder.size() &&
                       image[folder.size()] == L'\\' && equal(image.substr(0, folder.size()), folder);
    }
    return !search.found;
}

LaunchResult observeLaunch(const Installation& installation, HANDLE process, DWORD pid) {
    const auto timeout = std::chrono::steady_clock::now() + std::chrono::seconds(12);
    do {
        WindowSearch search{installation, pid};
        EnumWindows(findApplicationWindow, reinterpret_cast<LPARAM>(&search));
        if (search.found) return {LaunchState::Opened};
        if (process && WaitForSingleObject(process, 0) == WAIT_OBJECT_0) {
            DWORD code = 0;
            if (GetExitCodeProcess(process, &code) && code) return {LaunchState::Failed, code};
        }
        Sleep(150);
    } while (std::chrono::steady_clock::now() < timeout);
    return {LaunchState::Requested};
}

} // namespace

LaunchResult launchApplication(const Installation& installation, bool openCodex, const std::wstring& arguments) {
    if (!installation) return {LaunchState::Failed, ERROR_FILE_NOT_FOUND};
    if (openCodex && openShell(L"codex://new")) return observeLaunch(installation, nullptr, 0);
    if (installation.appId.empty()) {
        if (!fileExists(installation.executable)) return {LaunchState::Failed, ERROR_FILE_NOT_FOUND};
        SHELLEXECUTEINFOW request{};
        request.cbSize = sizeof(request);
        request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        request.lpVerb = L"open";
        request.lpFile = installation.executable.c_str();
        request.lpParameters = arguments.empty() ? nullptr : arguments.c_str();
        request.lpDirectory = installation.path.c_str();
        request.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&request)) return {LaunchState::Failed, GetLastError()};
        const auto result = observeLaunch(installation, request.hProcess,
                                          request.hProcess ? GetProcessId(request.hProcess) : 0);
        if (request.hProcess) CloseHandle(request.hProcess);
        return result;
    }
    IApplicationActivationManager* manager = nullptr;
    const auto created = CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_INPROC_SERVER,
                                          IID_PPV_ARGS(&manager));
    if (FAILED(created)) return {LaunchState::Failed, static_cast<DWORD>(created)};
    CoAllowSetForegroundWindow(manager, nullptr);
    DWORD pid = 0;
    const auto status = manager->ActivateApplication(installation.appId.c_str(), nullptr, AO_NONE, &pid);
    manager->Release();
    if (FAILED(status)) return {LaunchState::Failed, static_cast<DWORD>(status)};
    const auto process = pid ? OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr;
    const auto result = observeLaunch(installation, process, pid);
    if (process) CloseHandle(process);
    return result;
}

LaunchResult launchConsole(const Installation& installation, const fs::path& project) {
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(installation.executable.c_str(), nullptr, nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE,
                        nullptr, project.c_str(), &startup, &process)) {
        return {LaunchState::Failed, GetLastError()};
    }
    CloseHandle(process.hThread);
    DWORD code = 0;
    const bool failed = WaitForSingleObject(process.hProcess, 600) == WAIT_OBJECT_0 &&
                        GetExitCodeProcess(process.hProcess, &code) && code != 0;
    CloseHandle(process.hProcess);
    return failed ? LaunchResult{LaunchState::Failed, code} : LaunchResult{LaunchState::Opened};
}

UninstallRoute uninstallRoute(Tool tool, const Installation& installation, const fs::path& managedExecutable) {
    if (installation.executable.empty() || !installation.appId.empty() ||
        (tool != Tool::Switch && tool != Tool::ClaudeCode)) return UninstallRoute::Windows;
    const auto& executable = installation.executable;
    for (const auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        for (const auto view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
            if (fromUninstallRegistry(tool, root, view, executable)) return UninstallRoute::Windows;
        }
    }

    const auto attributes = GetFileAttributesW(executable.c_str());
    const bool localFile = executable.is_absolute() && GetDriveTypeW(executable.root_path().c_str()) == DRIVE_FIXED &&
        attributes != INVALID_FILE_ATTRIBUTES && !(attributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT));
    if (tool == Tool::Switch) {
        return localFile && fileExists(installation.path / L"portable.ini") ?
            UninstallRoute::PortableFile : UninstallRoute::Windows;
    }
    const auto nativeLauncher = userHome() / L".local" / L"bin" / L"claude.exe";
    const auto path = executable.lexically_normal();
    if (localFile && (equal(path.native(), managedExecutable.lexically_normal().native()) ||
                      equal(path.native(), nativeLauncher.lexically_normal().native()))) return UninstallRoute::PortableFile;
    return UninstallRoute::ExternalClaudeCode;
}

namespace {

DWORD runUninstaller(HWND owner, const fs::path& file, const std::wstring& arguments) {
    SHELLEXECUTEINFOW request{};
    request.cbSize = sizeof(request);
    request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    request.hwnd = owner;
    request.lpVerb = L"open";
    request.lpFile = file.c_str();
    request.lpParameters = arguments.empty() ? nullptr : arguments.c_str();
    const auto directory = file.parent_path();
    request.lpDirectory = directory.c_str();
    request.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&request)) return GetLastError();
    if (!request.hProcess) return ERROR_INVALID_HANDLE;
    DWORD code = ERROR_GEN_FAILURE;
    if (WaitForSingleObject(request.hProcess, INFINITE) == WAIT_OBJECT_0) {
        if (!GetExitCodeProcess(request.hProcess, &code)) code = GetLastError();
    }
    CloseHandle(request.hProcess);
    return code;
}

DWORD runRegisteredUninstaller(HWND owner, const Installation& installation, const RegisteredUninstaller& entry) {
    if (!entry.productCode.empty()) {
        wchar_t system[MAX_PATH]{};
        if (!GetSystemDirectoryW(system, std::size(system))) return GetLastError();
        return runUninstaller(owner, fs::path(system) / L"msiexec.exe", L"/x " + entry.productCode + L" /norestart");
    }

    std::wstring_view command(entry.command);
    const auto start = command.find_first_not_of(L" \t");
    if (start == command.npos) return ERROR_NOT_FOUND;
    command.remove_prefix(start);
    fs::path file;
    std::size_t arguments = 0;
    if (command.starts_with(L'"')) {
        const auto end = command.find(L'"', 1);
        if (end == command.npos) return ERROR_NOT_FOUND;
        file = command.substr(1, end - 1);
        arguments = end + 1;
    } else {
        // Some registered uninstallers leave paths with spaces unquoted. Find the executable in the app folder.
        for (auto dot = command.find(L'.'); dot != command.npos; dot = command.find(L'.', dot + 1)) {
            const auto end = dot + 4;
            if (!equal(command.substr(dot, 4), L".exe") ||
                (end != command.size() && command[end] != L' ' && command[end] != L'\t')) continue;
            file = command.substr(0, end);
            arguments = end;
            break;
        }
    }
    if (!file.is_absolute() || !equal(file.extension().wstring(), L".exe") || !fileExists(file) ||
        !equal(file.parent_path().lexically_normal().native(), installation.path.lexically_normal().native())) {
        return ERROR_NOT_FOUND;
    }
    const auto parameters = command.find_first_not_of(L" \t", arguments);
    return runUninstaller(owner, file, parameters == command.npos ? std::wstring{} : std::wstring(command.substr(parameters)));
}

} // namespace

DWORD uninstallWindowsTool(HWND owner, Tool tool, const Installation& installation) {
    if (!installation.packageFullName.empty()) return detail::removeStorePackage(installation.packageFullName);
    if (installation.executable.empty()) return ERROR_NOT_FOUND;
    for (const auto root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        for (const auto view : {KEY_WOW64_64KEY, KEY_WOW64_32KEY}) {
            RegisteredUninstaller entry;
            if (fromUninstallRegistry(tool, root, view, installation.executable, &entry) &&
                (!entry.productCode.empty() || !entry.command.empty())) {
                return runRegisteredUninstaller(owner, installation, entry);
            }
        }
    }
    return ERROR_NOT_FOUND;
}

bool recycleProgramFile(HWND owner, Tool tool, const Installation& installation, const fs::path& managedExecutable) {
    const auto& path = installation.executable;
    if (uninstallRoute(tool, installation, managedExecutable) != UninstallRoute::PortableFile ||
        !detectExecutable(tool, path)) return false;
    IFileOperation* operation = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&operation)))) return false;
    IShellItem* item = nullptr;
    BOOL aborted = TRUE;
    const bool removed = SUCCEEDED(operation->SetOwnerWindow(owner)) &&
        SUCCEEDED(operation->SetOperationFlags(FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION | FOF_WANTNUKEWARNING)) &&
        SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item))) &&
        SUCCEEDED(operation->DeleteItem(item, nullptr)) && SUCCEEDED(operation->PerformOperations()) &&
        SUCCEEDED(operation->GetAnyOperationsAborted(&aborted)) && !aborted && !fileExists(path);
    if (item) item->Release();
    operation->Release();
    return removed;
}

std::wstring readPreference(std::wstring_view key) {
    return registryString(HKEY_CURRENT_USER, preferences, std::wstring(key).c_str());
}

bool writePreference(std::wstring_view key, const std::wstring& value) {
    return RegSetKeyValueW(HKEY_CURRENT_USER, preferences, std::wstring(key).c_str(), REG_SZ,
                           value.c_str(), static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

std::wstring environment(std::wstring_view name) {
    const std::wstring key(name);
    const DWORD length = GetEnvironmentVariableW(key.c_str(), nullptr, 0);
    if (!length) return {};
    std::wstring result(length, L'\0');
    const auto copied = GetEnvironmentVariableW(key.c_str(), result.data(), length);
    if (copied >= length) return {};
    result.resize(copied);
    return result;
}

std::string utf8(std::wstring_view value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (!size) return {};
    std::string result(size, '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                        result.data(), size, nullptr, nullptr);
    return result;
}

std::wstring wide(std::string_view value) {
    if (value.empty()) return {};
    const int size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                         static_cast<int>(value.size()), nullptr, 0);
    if (!size) return {};
    std::wstring result(size, L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), static_cast<int>(value.size()),
                        result.data(), size);
    return result;
}

} // namespace ai
