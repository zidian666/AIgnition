#include "installer.hpp"

#include <bcrypt.h>
#include <shellapi.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <fstream>

namespace ai {
namespace {

constexpr std::uint64_t MiB = 1024 * 1024;
constexpr wchar_t codeBuddyUrl[] =
    L"https://download.codebuddy.cn/aiide/win32-x64-user/WorkBuddyCode-win32-x64-user-5.1.0.46905490-03118aa3-cn.exe";
constexpr auto codeBuddyHash = "20bfe2551c933121ad6ab30a24ba906e5b028f07801b1fefd587994345d77654";
constexpr wchar_t ccSwitchUrl[] =
    L"https://github.com/farion1231/cc-switch/releases/download/v4.0.60/CC-Switch-v4.0.60-Windows-Portable.zip";
constexpr auto ccSwitchHash = "dbb039d205b5f53716e15f99ed3c5e78629b563ca9d33c78e7943cc629e930f0";
constexpr wchar_t codexStorePage[] = L"https://apps.microsoft.com/detail/9PLM9XGG6VKS";
constexpr wchar_t claudeStorePage[] = L"https://apps.microsoft.com/detail/9P6K58THS811?gl=CN&hl=zh-CN";
constexpr wchar_t claudeCodeReleases[] = L"https://downloads.claude.ai/claude-code-releases";
constexpr wchar_t claudeCodeBucket[] =
    L"https://storage.googleapis.com/claude-code-dist-86c565f3-f756-42ad-8dfa-d59b1c096819/claude-code-releases";
constexpr wchar_t claudeCodePackage[] = L"/@anthropic-ai/claude-code-win32-x64";
constexpr std::wstring_view npmRegistry = L"https://registry.npmjs.org";
constexpr std::wstring_view npmMirror = L"https://registry.npmmirror.com";

struct TempDirectory {
    fs::path path;
    explicit TempDirectory(const fs::path& parent) : path(uniqueChild(parent, L".ai-access-")) {
        if (!fs::create_directories(path)) throw UserError(L"无法创建独立的安装临时目录。");
    }
    ~TempDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

struct Sha256 {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    ~Sha256() {
        if (hash) BCryptDestroyHash(hash);
        if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    }
};

void verifySha256(const fs::path& file, std::string_view expected) {
    const auto check = [](NTSTATUS result) {
        if (result < 0) throw UserError(L"Windows 无法校验安装包。");
    };
    Sha256 state;
    check(BCryptOpenAlgorithmProvider(&state.algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0));
    check(BCryptCreateHash(state.algorithm, &state.hash, nullptr, 0, nullptr, 0, 0));
    std::ifstream stream(file, std::ios::binary);
    if (!stream) throw UserError(L"无法读取安装包进行校验。");
    std::array<BYTE, 65536> bytes{};
    while (stream.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) || stream.gcount()) {
        check(BCryptHashData(state.hash, bytes.data(), static_cast<ULONG>(stream.gcount()), 0));
    }
    if (!stream.eof() || stream.bad()) throw UserError(L"读取安装包校验数据失败。");
    std::array<BYTE, 32> digest{};
    check(BCryptFinishHash(state.hash, digest.data(), digest.size(), 0));
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    for (const auto byte : digest) {
        result.push_back(digits[byte >> 4]);
        result.push_back(digits[byte & 15]);
    }
    if (result != expected) throw UserError(L"安装包校验失败，下载内容与发布记录不一致。");
}

bool signedBy(const fs::path& path, std::wstring_view publisher) {
    WINTRUST_FILE_INFO file{};
    file.cbStruct = sizeof(file);
    file.pcwszFilePath = path.c_str();
    WINTRUST_DATA trust{};
    trust.cbStruct = sizeof(trust);
    trust.dwUIChoice = WTD_UI_NONE;
    trust.fdwRevocationChecks = WTD_REVOKE_WHOLECHAIN;
    trust.dwUnionChoice = WTD_CHOICE_FILE;
    trust.pFile = &file;
    trust.dwStateAction = WTD_STATEACTION_VERIFY;
    trust.dwProvFlags = WTD_REVOCATION_CHECK_CHAIN_EXCLUDE_ROOT;
    GUID policy = WINTRUST_ACTION_GENERIC_VERIFY_V2;
    bool matches = false;
    const auto noWindow = reinterpret_cast<HWND>(INVALID_HANDLE_VALUE);
    if (WinVerifyTrust(noWindow, &policy, &trust) == ERROR_SUCCESS) {
        const auto data = WTHelperProvDataFromStateData(trust.hWVTStateData);
        const auto signer = data ? WTHelperGetProvSignerFromChain(data, 0, FALSE, 0) : nullptr;
        const auto cert = signer ? WTHelperGetProvCertFromChain(signer, 0) : nullptr;
        if (cert && cert->pCert) {
            wchar_t name[512]{};
            CertGetNameStringW(cert->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, std::size(name));
            matches = name == publisher;
        }
    }
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(noWindow, &policy, &trust);
    return matches;
}

DWORD runAndWait(const fs::path& file, const std::wstring& arguments, bool visible) {
    SHELLEXECUTEINFOW shell{};
    shell.cbSize = sizeof(shell);
    shell.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    shell.lpVerb = L"open";
    shell.lpFile = file.c_str();
    shell.lpParameters = arguments.empty() ? nullptr : arguments.c_str();
    const auto parent = file.parent_path();
    shell.lpDirectory = parent.c_str();
    shell.nShow = visible ? SW_SHOWNORMAL : SW_HIDE;
    if (!ShellExecuteExW(&shell) || !shell.hProcess) {
        if (GetLastError() == ERROR_CANCELLED) throw UserError(L"已取消安装。");
        throw UserError(L"Windows 无法打开安装程序。");
    }
    const auto waited = WaitForSingleObject(shell.hProcess, INFINITE);
    DWORD exitCode = 0;
    const bool exited = waited == WAIT_OBJECT_0 && GetExitCodeProcess(shell.hProcess, &exitCode);
    CloseHandle(shell.hProcess);
    if (!exited) throw UserError(L"无法确认安装程序的结果。");
    return exitCode;
}

bool reusableSwitchFolder(const fs::path& directory) {
    return fs::is_regular_file(directory / L"portable.ini") && !fs::exists(directory / L"cc-switch.exe");
}

void requireEmptyDirectory(const fs::path& destination, Tool tool) {
    if (!usableInstallPath(destination, toolInfo(tool).requiredSpace)) {
        throw UserError(L"安装位置不可写或剩余空间不足，请更改目录。");
    }
    if (fs::exists(destination) && !fs::is_empty(destination) &&
        !(tool == Tool::Switch && reusableSwitchFolder(destination))) {
        throw UserError(L"请选择空目录，避免覆盖已有程序或项目文件。");
    }
}

void checkClaudeCodeVersion(std::string_view version) {
    if (version.empty() || version.front() == '.' || version.back() == '.' || version.find("..") != version.npos ||
        std::count(version.begin(), version.end(), '.') != 2 || version.find_first_not_of("0123456789.") != version.npos) {
        throw DownloadError(L"普通网络不能下载。Claude Code 发布渠道未返回有效版本号。");
    }
}

fs::path systemTar() {
    wchar_t system[MAX_PATH]{};
    if (!GetSystemDirectoryW(system, std::size(system))) throw UserError(L"无法定位 Windows 系统工具。");
    return fs::path(system) / L"tar.exe";
}

std::string downloadClaudeCode(std::wstring_view repository, const fs::path& staging) {
    const auto versionFile = staging / L"release-version";
    downloadFile(std::wstring(repository) + L"/latest", versionFile, 128);
    auto version = readFile(versionFile, 128);
    const auto last = version.find_last_not_of(" \r\n\t");
    if (last != version.npos) version.resize(last + 1);
    checkClaudeCodeVersion(version);
    downloadFile(std::wstring(repository) + L"/" + wide(version) + L"/win32-x64/claude.exe",
                 staging / L"claude.exe", 512 * MiB);
    return version;
}

std::string downloadClaudeCodePackage(std::wstring_view registry, const fs::path& staging,
                                      const std::function<void(InstallStage)>& report) {
    const auto packageUrl = std::wstring(registry) + claudeCodePackage;
    const auto metadata = staging / L"package.json";
    constexpr auto metadataLimit = 64 * 1024;
    downloadFile(packageUrl + L"/latest", metadata, metadataLimit);
    const auto release = nlohmann::json::parse(readFile(metadata, metadataLimit), nullptr, false);
    if (!release.is_object() || !release.contains("version") || !release["version"].is_string()) {
        throw DownloadError(L"普通网络不能下载。Claude Code npm 渠道未返回有效版本号。");
    }
    const auto version = release["version"].get<std::string>();
    checkClaudeCodeVersion(version);

    const auto archive = staging / L"claude-code.tgz";
    downloadFile(packageUrl + L"/-/claude-code-win32-x64-" + wide(version) + L".tgz", archive, 512 * MiB);
    report(InstallStage::Unpacking);
    const auto args = L"-xf \"" + archive.wstring() + L"\" -C \"" + staging.wstring() +
                      L"\" --strip-components 1 package/claude.exe";
    if (runAndWait(systemTar(), args, false) != 0) {
        throw UserError(L"无法解压 Claude Code 安装包。");
    }
    return version;
}

std::string fetchClaudeCode(const fs::path& staging, const std::function<void(InstallStage)>& report) {
    for (const auto* source : {claudeCodeReleases, claudeCodeBucket}) {
        try {
            return downloadClaudeCode(source, staging);
        } catch (const DownloadError&) {
            fs::remove(staging / L"claude.exe");
        }
    }
    try {
        return downloadClaudeCodePackage(npmRegistry, staging, report);
    } catch (const DownloadError&) {
        return downloadClaudeCodePackage(npmMirror, staging, report);
    }
}

InstallResult installClaudeCode(const fs::path& destination, const std::function<void(InstallStage)>& report) {
    const TempDirectory staging(destination.parent_path());
    const auto version = fetchClaudeCode(staging.path, report);
    report(InstallStage::Checking);
    const auto binary = staging.path / L"claude.exe";
    if (!fs::is_regular_file(fs::symlink_status(binary)) || !signedBy(binary, L"Anthropic, PBC") ||
        !detectExecutable(Tool::ClaudeCode, binary)) {
        throw UserError(L"无法验证 Claude Code 可执行文件的发布者或格式。");
    }

    requireEmptyDirectory(destination, Tool::ClaudeCode);
    fs::create_directories(destination);
    const auto executable = destination / L"claude.exe";
    if (!MoveFileExW(binary.c_str(), executable.c_str(), MOVEFILE_WRITE_THROUGH)) {
        throw UserError(L"无法保存 Claude Code，请检查安装目录。");
    }
    auto installation = detectExecutable(Tool::ClaudeCode, executable);
    if (installation && installation.version.empty()) installation.version = wide(version);
    return {false, std::move(installation), {}};
}

void unpackSwitch(const fs::path& archive, const fs::path& destination) {
    fs::create_directories(destination.parent_path());
    const TempDirectory staging(destination.parent_path());
    const auto args = L"-xf \"" + archive.wstring() + L"\" -C \"" + staging.path.wstring() +
                      L"\" cc-switch.exe portable.ini";
    if (runAndWait(systemTar(), args, false) != 0 || !detectExecutable(Tool::Switch, staging.path / L"cc-switch.exe") ||
        !fs::is_regular_file(staging.path / L"portable.ini")) {
        throw UserError(L"无法解压官方 CC Switch 便携包。");
    }
    if (reusableSwitchFolder(destination)) {
        const auto source = staging.path / L"cc-switch.exe";
        const auto target = destination / L"cc-switch.exe";
        if (MoveFileExW(source.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) return;
        throw UserError(L"无法保存 CC Switch，请检查安装位置和文件权限。");
    }
    if (fs::exists(destination) && !fs::is_empty(destination)) {
        throw UserError(L"安装目录已被占用，请重新选择空目录。");
    }
    if (!MoveFileExW(staging.path.c_str(), destination.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        // Windows never replaces a directory with MoveFileEx. Remove only an empty placeholder.
        if (RemoveDirectoryW(destination.c_str()) && MoveFileExW(staging.path.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH)) {
            return;
        }
        throw UserError(L"无法保存 CC Switch，请检查安装目录。");
    }
}

} // namespace

InstallResult installDesktopTool(Tool tool, const fs::path& destination,
                                 const std::function<void(InstallStage)>& report) {
    if (tool == Tool::Codex) {
        if (!directEndpointReachable(codexStorePage)) {
            throw DownloadError(L"普通网络不能下载。Microsoft Store 的 ChatGPT 页面无法直连。");
        }
        if (!openShell(L"ms-windows-store://pdp/?productid=9PLM9XGG6VKS") &&
            !openShell(codexStorePage)) {
            throw UserError(L"无法打开 ChatGPT 的 Microsoft Store 页面。");
        }
        return {true, {}, L"请在 Microsoft Store 中完成安装。"};
    }

    if (toolInfo(tool).configurablePath) requireEmptyDirectory(destination, tool);
    if (tool == Tool::ClaudeCode) return installClaudeCode(destination, report);
    const TempDirectory work(appDataDirectory() / L"Downloads");
    if (tool == Tool::Switch) {
        const auto zip = work.path / L"CC-Switch.zip";
        downloadFile(ccSwitchUrl, zip, 128 * MiB);
        report(InstallStage::Checking);
        verifySha256(zip, ccSwitchHash);
        report(InstallStage::Unpacking);
        unpackSwitch(zip, destination);
        auto installation = detectExecutable(tool, destination / L"cc-switch.exe");
        if (installation && installation.version.empty()) installation.version = L"4.0.60";
        return {false, std::move(installation), {}};
    }

    const auto installer = work.path / L"Setup.exe";
    std::wstring parameters;
    switch (tool) {
    case Tool::Claude:
        try {
            downloadFile(L"https://claude.ai/api/desktop/win32/x64/setup/latest/redirect", installer, 400 * MiB);
        } catch (const DownloadError&) {
            if (directEndpointReachable(claudeStorePage) &&
                (openShell(L"ms-windows-store://pdp/?productid=9P6K58THS811") || openShell(claudeStorePage))) {
                return {true, {}, L"普通网络不能下载 Claude 官方直链。已打开官方 Microsoft Store 入口。"};
            }
            throw;
        }
        report(InstallStage::Checking);
        if (!signedBy(installer, L"Anthropic, PBC")) throw UserError(L"无法验证 Claude 安装程序的发布者。");
        break;
    case Tool::DeepSeek:
        downloadFile(L"https://download.deepseek.com/desktop/dsh-latest-windows-x64.exe", installer, 900 * MiB);
        report(InstallStage::Checking);
        if (!signedBy(installer, L"Hangzhou DeepSeek Artificial Intelligence Co., Ltd.")) {
            throw UserError(L"无法验证 DeepSeek 安装程序的发布者。");
        }
        parameters = L"/D=" + destination.wstring();
        break;
    case Tool::CodeBuddy:
        downloadFile(codeBuddyUrl, installer, 480 * MiB);
        report(InstallStage::Checking);
        verifySha256(installer, codeBuddyHash);
        parameters = L"/DIR=\"" + destination.wstring() + L"\"";
        break;
    default:
        throw UserError(L"未找到当前应用的安装方式。");
    }
    report(InstallStage::Running);
    const auto exitCode = runAndWait(installer, parameters, true);
    auto installation = detectInstallation(tool, destination);
    if (exitCode != 0 && !installation) {
        throw UserError(L"安装程序已取消或失败（退出码 " + std::to_wstring(exitCode) + L"）。");
    }
    return {false, std::move(installation), {}};
}

LaunchResult launchImport(const Installation& manager, Tool tool, const std::wstring& link) {
    if (!supportsImport(manager, tool) || !link.starts_with(L"ccswitch://v1/import?")) {
        return {LaunchState::Failed, ERROR_INVALID_PARAMETER};
    }
    return launchApplication(manager, false, L"\"" + link + L"\"");
}

} // namespace ai
