#include "installer.hpp"

#include <appmodel.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <softpub.h>
#include <wincrypt.h>
#include <wintrust.h>
#include <xmllite.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cwchar>
#include <fstream>
#include <memory>

namespace ai {
namespace {

constexpr std::uint64_t MiB = 1024 * 1024;
constexpr wchar_t toolHubDownload[] = L"https://mail.zidian6666.xyz:8090/api/v1/download?tool=";
constexpr wchar_t codeBuddyUrl[] =
    L"https://download.codebuddy.cn/aiide/win32-x64-user/WorkBuddyCode-win32-x64-user-5.1.0.46905490-03118aa3-cn.exe";
constexpr auto codeBuddyHash = "20bfe2551c933121ad6ab30a24ba906e5b028f07801b1fefd587994345d77654";
constexpr wchar_t ccSwitchUrl[] =
    L"https://github.com/farion1231/cc-switch/releases/download/v4.0.60/CC-Switch-v4.0.60-Windows-Portable.zip";
constexpr auto ccSwitchHash = "dbb039d205b5f53716e15f99ed3c5e78629b563ca9d33c78e7943cc629e930f0";
constexpr wchar_t codexStorePage[] = L"https://apps.microsoft.com/detail/9PLM9XGG6VKS";
constexpr wchar_t claudeStorePage[] = L"https://apps.microsoft.com/detail/9P6K58THS811?gl=CN&hl=zh-CN";
constexpr wchar_t codexStoreCommand[] = L"--open-codex-store";
constexpr wchar_t claudeStoreCommand[] = L"--open-claude-store";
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

bool signedBy(const fs::path& path, std::wstring_view publisher = {}) {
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
        if (publisher.empty()) {
            matches = true;
        } else if (cert && cert->pCert) {
            wchar_t name[512]{};
            CertGetNameStringW(cert->pCert, CERT_NAME_SIMPLE_DISPLAY_TYPE, 0, nullptr, name, std::size(name));
            matches = name == publisher;
        }
    }
    trust.dwStateAction = WTD_STATEACTION_CLOSE;
    WinVerifyTrust(noWindow, &policy, &trust);
    return matches;
}

DWORD runAndWait(const fs::path& file, const std::wstring& arguments, bool visible, HWND adminOwner = nullptr) {
    SHELLEXECUTEINFOW shell{};
    shell.cbSize = sizeof(shell);
    shell.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    shell.hwnd = adminOwner;
    shell.lpVerb = adminOwner ? L"runas" : L"open";
    shell.lpFile = file.c_str();
    shell.lpParameters = arguments.empty() ? nullptr : arguments.c_str();
    const auto parent = file.parent_path();
    shell.lpDirectory = parent.c_str();
    shell.nShow = visible ? SW_SHOWNORMAL : SW_HIDE;
    if (!ShellExecuteExW(&shell) || !shell.hProcess) {
        if (GetLastError() == ERROR_CANCELLED) throw InstallCancelled();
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

fs::path systemTool(const wchar_t* name) {
    wchar_t system[MAX_PATH]{};
    if (!GetSystemDirectoryW(system, std::size(system))) throw UserError(L"无法定位 Windows 系统工具。");
    return fs::path(system) / name;
}

std::optional<DownloadInfo> downloadToolHub(std::wstring_view product, std::wstring_view variant, const fs::path& file,
                                            std::uint64_t limit, const DownloadOptions& download,
                                            const std::function<void(InstallStage)>& report) {
    const auto url = toolHubDownload + std::wstring(product) + L"&" + std::wstring(variant);
    DownloadInfo info;
    try {
        downloadFile(url, file, limit, download, &info);
    } catch (const DownloadError&) {
        return std::nullopt;
    }
    report(InstallStage::Checking);
    if (info.sha256.size() != 64 || info.sha256.find_first_not_of("0123456789abcdefABCDEF") != info.sha256.npos) {
        throw UserError(L"ToolHub 未返回有效的安装包 SHA-256 校验值。");
    }
    for (auto& digit : info.sha256) {
        if (digit >= 'A' && digit <= 'F') digit += 'a' - 'A';
    }
    verifySha256(file, info.sha256);
    return info;
}

void verifyMsixIdentity(Tool tool, const fs::path& package) {
    if (!signedBy(package)) throw UserError(L"无法验证 MSIX 安装包的数字签名。");
    const auto fail = [] { throw UserError(L"MSIX 安装包与所选工具的 Windows 包标识不符。"); };
    const TempDirectory extracted(package.parent_path());
    const auto arguments = L"-xf \"" + package.wstring() + L"\" -C \"" + extracted.path.wstring() + L"\" AppxManifest.xml";
    if (runAndWait(systemTool(L"tar.exe"), arguments, false) != 0) fail();
    const auto manifest = extracted.path / L"AppxManifest.xml";
    if (!fs::is_regular_file(fs::symlink_status(manifest)) || fs::file_size(manifest) > MiB) fail();

    const auto release = [](IUnknown* object) { object->Release(); };
    IStream* stream = nullptr;
    if (FAILED(SHCreateStreamOnFileEx(manifest.c_str(), STGM_READ | STGM_SHARE_DENY_WRITE, 0, FALSE, nullptr, &stream))) fail();
    const std::unique_ptr<IStream, decltype(release)> input(stream, release);
    IXmlReader* reader = nullptr;
    if (FAILED(CreateXmlReader(IID_PPV_ARGS(&reader), nullptr))) fail();
    const std::unique_ptr<IXmlReader, decltype(release)> xml(reader, release);
    if (FAILED(reader->SetProperty(XmlReaderProperty_DtdProcessing, DtdProcessing_Prohibit)) ||
        FAILED(reader->SetInput(stream))) fail();

    const auto attribute = [&](const wchar_t* name) -> std::wstring {
        const wchar_t* value = nullptr;
        UINT length = 0;
        if (reader->MoveToAttributeByName(name, nullptr) != S_OK || FAILED(reader->GetValue(&value, &length))) fail();
        std::wstring result(value, length);
        if (reader->MoveToElement() != S_OK) fail();
        return result;
    };
    XmlNodeType node{};
    while (reader->Read(&node) == S_OK) {
        if (node != XmlNodeType_Element) continue;
        const wchar_t* element = nullptr;
        UINT depth = 0, length = 0;
        if (FAILED(reader->GetDepth(&depth)) || FAILED(reader->GetLocalName(&element, &length))) fail();
        if (depth != 1 || std::wstring_view(element, length) != L"Identity") continue;
        auto name = attribute(L"Name"), publisher = attribute(L"Publisher");
        if (attribute(L"ProcessorArchitecture") != L"x64") fail();
        PACKAGE_ID id{};
        id.name = name.data();
        id.publisher = publisher.data();
        wchar_t family[256]{};
        UINT32 size = std::size(family);
        if (PackageFamilyNameFromId(&id, &size, family) != ERROR_SUCCESS) fail();
        for (const auto expected : storePackageFamilies(tool)) {
            if (expected && CompareStringOrdinal(family, -1, expected, -1, TRUE) == CSTR_EQUAL) return;
        }
        break;
    }
    fail();
}

std::string downloadClaudeCode(std::wstring_view repository, const fs::path& staging, const DownloadOptions& download) {
    const auto versionFile = staging / L"release-version";
    downloadFile(std::wstring(repository) + L"/latest", versionFile, 128, download);
    auto version = readFile(versionFile, 128);
    const auto last = version.find_last_not_of(" \r\n\t");
    if (last != version.npos) version.resize(last + 1);
    checkClaudeCodeVersion(version);
    downloadFile(std::wstring(repository) + L"/" + wide(version) + L"/win32-x64/claude.exe",
                 staging / L"claude.exe", 512 * MiB, download);
    return version;
}

std::string downloadClaudeCodePackage(std::wstring_view registry, const fs::path& staging, const DownloadOptions& download,
                                      const std::function<void(InstallStage)>& report) {
    const auto packageUrl = std::wstring(registry) + claudeCodePackage;
    const auto metadata = staging / L"package.json";
    constexpr auto metadataLimit = 64 * 1024;
    downloadFile(packageUrl + L"/latest", metadata, metadataLimit, download);
    const auto release = nlohmann::json::parse(readFile(metadata, metadataLimit), nullptr, false);
    if (!release.is_object() || !release.contains("version") || !release["version"].is_string()) {
        throw DownloadError(L"普通网络不能下载。Claude Code npm 渠道未返回有效版本号。");
    }
    const auto version = release["version"].get<std::string>();
    checkClaudeCodeVersion(version);

    const auto archive = staging / L"claude-code.tgz";
    downloadFile(packageUrl + L"/-/claude-code-win32-x64-" + wide(version) + L".tgz", archive, 512 * MiB, download);
    report(InstallStage::Unpacking);
    const auto args = L"-xf \"" + archive.wstring() + L"\" -C \"" + staging.wstring() +
                      L"\" --strip-components 1 package/claude.exe";
    if (runAndWait(systemTool(L"tar.exe"), args, false) != 0) {
        throw UserError(L"无法解压 Claude Code 安装包。");
    }
    return version;
}

std::string fetchClaudeCode(const fs::path& staging, const DownloadOptions& download,
                             const std::function<void(InstallStage)>& report) {
    for (const auto* source : {claudeCodeReleases, claudeCodeBucket}) {
        try {
            return downloadClaudeCode(source, staging, download);
        } catch (const DownloadError&) {
            fs::remove(staging / L"claude.exe");
        }
    }
    try {
        return downloadClaudeCodePackage(npmRegistry, staging, download, report);
    } catch (const DownloadError&) {
        return downloadClaudeCodePackage(npmMirror, staging, download, report);
    }
}

InstallResult installClaudeCode(const fs::path& destination, const DownloadOptions& download,
                               const std::function<void(InstallStage)>& report) {
    const TempDirectory staging(destination.parent_path());
    const auto binary = staging.path / L"claude.exe";
    const auto mirror = downloadToolHub(L"claude-code", L"arch=x64&format=exe", binary, 512 * MiB, download, report);
    const auto version = mirror ? mirror->version : wide(fetchClaudeCode(staging.path, download, report));
    report(InstallStage::Checking);
    if (!fs::is_regular_file(fs::symlink_status(binary)) || !signedBy(binary, L"Anthropic, PBC") ||
        !detectExecutable(Tool::ClaudeCode, binary)) {
        throw UserError(L"无法验证 Claude Code 可执行文件的发布者或格式。");
    }

    requireEmptyDirectory(destination, Tool::ClaudeCode);
    report(InstallStage::Installing);
    fs::create_directories(destination);
    const auto executable = destination / L"claude.exe";
    if (!MoveFileExW(binary.c_str(), executable.c_str(), MOVEFILE_WRITE_THROUGH)) {
        throw UserError(L"无法保存 Claude Code，请检查安装目录。");
    }
    auto installation = detectExecutable(Tool::ClaudeCode, executable);
    if (installation && installation.version.empty()) installation.version = version;
    return {std::move(installation), {}};
}

void unpackSwitch(const fs::path& archive, const fs::path& destination, const std::function<void(InstallStage)>& report) {
    fs::create_directories(destination.parent_path());
    const TempDirectory staging(destination.parent_path());
    const auto args = L"-xf \"" + archive.wstring() + L"\" -C \"" + staging.path.wstring() +
                      L"\" cc-switch.exe portable.ini";
    if (runAndWait(systemTool(L"tar.exe"), args, false) != 0 || !detectExecutable(Tool::Switch, staging.path / L"cc-switch.exe") ||
        !fs::is_regular_file(staging.path / L"portable.ini")) {
        throw UserError(L"无法解压官方 CC Switch 便携包。");
    }
    report(InstallStage::Installing);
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

DWORD requestStore(Tool tool) {
    const auto executable = modulePath();
    if (executable.empty()) return ERROR_OPEN_FAILED;
    auto command = L"\"" + executable.wstring() + L"\" " +
        (tool == Tool::Codex ? codexStoreCommand : claudeStoreCommand);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &startup, &process)) return ERROR_OPEN_FAILED;
    CloseHandle(process.hThread);

    // Windows shell activation can stay pending if the Store window is closed during startup.
    const auto wait = WaitForSingleObject(process.hProcess, 5000);
    DWORD code = ERROR_OPEN_FAILED;
    if (wait == WAIT_TIMEOUT) TerminateProcess(process.hProcess, ERROR_TIMEOUT);
    if (wait == WAIT_OBJECT_0) GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    if (wait == WAIT_TIMEOUT) throw UserError(L"打开 Microsoft Store 超时，请重试。");
    return code;
}

std::wstring claudeDeploymentError(DWORD code) {
    wchar_t error[11]{};
    std::swprintf(error, std::size(error), L"0x%08lX", static_cast<unsigned long>(code));
    return L"Claude Desktop MSIX 部署失败（" + std::wstring(error) + L"）";
}

std::wstring workBuddyInstallArguments(const fs::path& installer, const fs::path& destination) {
    std::ifstream input(installer, std::ios::binary);
    if (!input) throw UserError(L"无法读取 WorkBuddy 安装包。");
    std::string prefix(MiB, '\0');
    input.read(prefix.data(), static_cast<std::streamsize>(prefix.size()));
    if (input.bad()) throw UserError(L"无法读取 WorkBuddy 安装包。");
    prefix.resize(static_cast<std::size_t>(input.gcount()));
    // WorkBuddy ships both NSIS packages and older Inno Setup packages.
    constexpr std::string_view nsisHeader = "\xEF\xBE\xAD\xDE" "NullsoftInst";
    if (prefix.find(nsisHeader) != prefix.npos) return L"/D=" + destination.wstring();
    return L"/DIR=\"" + destination.wstring() + L"\"";
}

InstallResult installCodexOffline(HWND owner, const DownloadOptions& download, const std::function<void(InstallStage)>& report) {
    const TempDirectory work(appDataDirectory() / L"Downloads");
    const auto package = work.path / L"ChatGPT.msix";
    const auto license = work.path / L"ChatGPT-License.xml";
    if (!downloadToolHub(L"codex-desktop", L"arch=all&format=xml", license, MiB, download, [](InstallStage) {}) ||
        !downloadToolHub(L"codex-desktop", L"arch=x64&format=msix", package, 1500 * MiB, download, report)) {
        throw DownloadError(L"普通网络不能下载 Codex 安装包或许可证。");
    }
    verifyMsixIdentity(Tool::Codex, package);
    report(InstallStage::Deploying);
    const auto args = L"/Online /Add-ProvisionedAppxPackage /PackagePath:\"" + package.wstring() +
        L"\" /LicensePath:\"" + license.wstring() + L"\" /Region:all /NoRestart";
    const auto code = runAndWait(systemTool(L"dism.exe"), args, false, owner);
    if (code == ERROR_CANCELLED || code == static_cast<DWORD>(HRESULT_FROM_WIN32(ERROR_CANCELLED))) {
        throw InstallCancelled();
    }
    if (code != ERROR_SUCCESS && code != ERROR_SUCCESS_REBOOT_REQUIRED) {
        throw UserError(L"Codex 离线安装失败（DISM 错误 " + std::to_wstring(code) + L"）。");
    }
    auto installation = detectInstallation(Tool::Codex, {});
    return {std::move(installation), code == ERROR_SUCCESS_REBOOT_REQUIRED ?
        L"Codex 已预配，请重启 Windows 完成安装。" : L"Codex 已预配，请注销并重新登录 Windows 完成安装。"};
}

} // namespace

void openToolStore(Tool tool) {
    if (!hasStoreInstaller(tool)) throw UserError(L"当前工具没有 Microsoft Store 安装入口。");
    const auto code = requestStore(tool);
    if (code == ERROR_NETWORK_UNREACHABLE) {
        throw DownloadError(L"普通网络不能下载。Microsoft Store 页面无法直连。");
    }
    if (code != ERROR_SUCCESS) throw UserError(L"无法打开 Microsoft Store 页面。");
}

std::optional<int> runStoreLauncher(std::wstring_view commandLine) {
    if (commandLine == codexStoreCommand) {
        if (!directEndpointReachable(codexStorePage)) return ERROR_NETWORK_UNREACHABLE;
        return openShell(L"ms-windows-store://pdp/?productid=9PLM9XGG6VKS") || openShell(codexStorePage) ?
            ERROR_SUCCESS : ERROR_OPEN_FAILED;
    }
    if (commandLine == claudeStoreCommand) {
        return openShell(L"ms-windows-store://pdp/?productid=9P6K58THS811") || openShell(claudeStorePage) ?
            ERROR_SUCCESS : ERROR_OPEN_FAILED;
    }
    return std::nullopt;
}

InstallResult installDesktopTool(HWND owner, Tool tool, const fs::path& destination,
                                 const DownloadOptions& download,
                                 const std::function<void(InstallStage)>& report) {
    if (tool == Tool::Codex) {
        return installCodexOffline(owner, download, report);
    }

    if (toolInfo(tool).configurablePath) requireEmptyDirectory(destination, tool);
    if (tool == Tool::ClaudeCode) return installClaudeCode(destination, download, report);
    const TempDirectory work(appDataDirectory() / L"Downloads");
    if (tool == Tool::Switch) {
        const auto zip = work.path / L"CC-Switch.zip";
        downloadFile(ccSwitchUrl, zip, 128 * MiB, download);
        report(InstallStage::Checking);
        verifySha256(zip, ccSwitchHash);
        report(InstallStage::Unpacking);
        unpackSwitch(zip, destination, report);
        auto installation = detectExecutable(tool, destination / L"cc-switch.exe");
        if (installation && installation.version.empty()) installation.version = L"4.0.60";
        return {std::move(installation), {}};
    }

    const auto installer = work.path / L"Setup.exe";
    std::wstring parameters;
    switch (tool) {
    case Tool::Claude: {
        const auto package = work.path / L"Claude.msix";
        if (!downloadToolHub(L"claude-desktop", L"arch=x64&format=msix", package, 650 * MiB, download, report)) {
            throw DownloadError(L"普通网络不能下载 Claude Desktop 安装包。");
        }
        verifyMsixIdentity(tool, package);
        report(InstallStage::Deploying);
        const auto code = installStorePackage(package);
        if (code == ERROR_CANCELLED || code == static_cast<DWORD>(HRESULT_FROM_WIN32(ERROR_CANCELLED))) {
            throw InstallCancelled();
        }
        if (code != ERROR_SUCCESS) throw UserError(claudeDeploymentError(code) + L"。");
        return {detectInstallation(tool, {}), {}};
    }
    case Tool::DeepSeek:
        if (!downloadToolHub(L"deepseek-harness", L"arch=x64&format=exe", installer, 900 * MiB, download, report)) {
            downloadFile(L"https://download.deepseek.com/desktop/dsh-latest-windows-x64.exe", installer, 900 * MiB, download);
        }
        report(InstallStage::Checking);
        if (!signedBy(installer, L"Hangzhou DeepSeek Artificial Intelligence Co., Ltd.")) {
            throw UserError(L"无法验证 DeepSeek 安装程序的发布者。");
        }
        parameters = L"/D=" + destination.wstring();
        break;
    case Tool::CodeBuddy: {
        const auto mirror = downloadToolHub(L"codebuddy-ide", L"arch=x64&format=exe", installer, 480 * MiB, download, report);
        if (!mirror) {
            downloadFile(codeBuddyUrl, installer, 480 * MiB, download);
            report(InstallStage::Checking);
            verifySha256(installer, codeBuddyHash);
        } else if (mirror->sha256 != codeBuddyHash && !signedBy(installer, L"Tencent Technology (Shenzhen) Company Limited")) {
            throw UserError(L"无法验证 CodeBuddy 安装程序的发布者。");
        }
        parameters = L"/DIR=\"" + destination.wstring() + L"\"";
        break;
    }
    case Tool::WorkBuddy:
        if (!downloadToolHub(L"workbuddy", L"arch=x64&format=exe", installer, 900 * MiB, download, report)) {
            throw DownloadError(L"普通网络不能下载 WorkBuddy 安装包，请稍后重试。");
        }
        if (!signedBy(installer, L"Tencent Technology (Shenzhen) Company Limited")) {
            throw UserError(L"无法验证 WorkBuddy 安装程序的发布者。");
        }
        parameters = workBuddyInstallArguments(installer, destination);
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
    return {std::move(installation), {}};
}

LaunchResult launchImport(const Installation& manager, Tool tool, const std::wstring& link) {
    if (!supportsImport(manager, tool) || !link.starts_with(L"ccswitch://v1/import?")) {
        return {LaunchState::Failed, ERROR_INVALID_PARAMETER};
    }
    return launchApplication(manager, false, L"\"" + link + L"\"");
}

} // namespace ai
