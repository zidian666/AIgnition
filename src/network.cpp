#include "network.hpp"

#include <winhttp.h>
#include <objbase.h>

#include <array>
#include <algorithm>
#include <chrono>
#include <cwchar>
#include <fstream>
#include <optional>

namespace ai {
namespace {

using Clock = std::chrono::steady_clock;

struct Internet {
    HINTERNET handle = nullptr;
    explicit Internet(HINTERNET handle) : handle(handle) {}
    Internet(const Internet&) = delete;
    Internet& operator=(const Internet&) = delete;
    ~Internet() { if (handle) WinHttpCloseHandle(handle); }
    operator HINTERNET() const { return handle; }
};

struct Url {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port;
};

struct PackageHeaders {
    DownloadInfo package;
    std::wstring contentRange;
};

class NetworkError : public UserError {
public:
    using UserError::UserError;
};

std::optional<Url> parseUrl(std::wstring_view address, bool allowQuery, bool loopback = false) {
    if (address.empty() || address.size() > 4096 || address.find_first_of(L"\\#") != address.npos ||
        std::any_of(address.begin(), address.end(), [](wchar_t c) { return c <= 0x20 || c == 0x7f; })) {
        return std::nullopt;
    }
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength =
        parts.dwUserNameLength = parts.dwPasswordLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(address.data(), static_cast<DWORD>(address.size()), 0, &parts) ||
        parts.nScheme != (loopback ? INTERNET_SCHEME_HTTP : INTERNET_SCHEME_HTTPS) || !parts.dwHostNameLength ||
        parts.dwUserNameLength || parts.dwPasswordLength || (!allowQuery && parts.dwExtraInfoLength)) {
        return std::nullopt;
    }
    Url result{std::wstring(parts.lpszHostName, parts.dwHostNameLength), L"/", parts.nPort};
    if (loopback && result.host != L"127.0.0.1") return std::nullopt;
    if (parts.dwUrlPathLength) result.path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) result.path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    return result;
}

void checkHttp(BOOL succeeded) {
    if (succeeded) return;
    const auto code = GetLastError();
    if (code == ERROR_WINHTTP_TIMEOUT) throw NetworkError(L"网络请求超时。");
    if (code == ERROR_WINHTTP_SECURE_FAILURE) throw NetworkError(L"HTTPS 证书验证失败。");
    throw NetworkError(L"网络请求失败（Windows 错误 " + std::to_wstring(code) + L"）。");
}

std::wstring packageHeader(HINTERNET request, const wchar_t* name) {
    wchar_t value[129]{};
    DWORD size = sizeof(value);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, name, value, &size, WINHTTP_NO_HEADER_INDEX)) return {};
    return value;
}

DWORD transfer(std::wstring_view method, std::wstring_view address, std::wstring_view headers,
               std::string_view body, bool download, std::uint64_t limit, const auto& receive, bool loopback = false,
               PackageHeaders* info = nullptr) {
    const auto url = parseUrl(address, download, loopback);
    if (!url) throw UserError(L"服务地址必须是有效的 HTTPS 地址。");
    const DWORD access = download || loopback ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    const Internet session(WinHttpOpen(L"AI-Access-Assistant/0.1", access,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    checkHttp(session.handle != nullptr);
    checkHttp(WinHttpSetTimeouts(session, 8000, 10000, 15000, 15000));
    const Internet connection(WinHttpConnect(session, url->host.c_str(), url->port, 0));
    checkHttp(connection.handle != nullptr);
    const std::wstring verb(method);
    const Internet request(WinHttpOpenRequest(connection, verb.c_str(), url->path.c_str(),
                                               nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                               loopback ? 0 : WINHTTP_FLAG_SECURE));
    checkHttp(request.handle != nullptr);
    DWORD redirects = download ? WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP
                               : WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    checkHttp(WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)));
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    checkHttp(WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)));
    checkHttp(WinHttpSendRequest(request, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.data(),
                                static_cast<DWORD>(headers.size()),
                                body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                                static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0));
    checkHttp(WinHttpReceiveResponse(request, nullptr));
    DWORD status = 0, length = sizeof(status);
    checkHttp(WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX));
    if (status < 200 || status >= 300) return status;
    if (info) {
        info->package.sha256 = utf8(packageHeader(request, L"X-Package-SHA256"));
        info->package.version = packageHeader(request, L"X-Package-Version");
        info->contentRange = packageHeader(request, L"Content-Range");
    }

    const auto deadline = Clock::now() + (download ? std::chrono::minutes(15) : std::chrono::seconds(25));
    std::array<char, 64 * 1024> buffer{};
    std::uint64_t total = 0;
    for (;;) {
        DWORD count = 0;
        checkHttp(WinHttpReadData(request, buffer.data(), static_cast<DWORD>(buffer.size()), &count));
        if (!count) break;
        total += count;
        if (total > limit) throw UserError(L"响应大小超出限制。");
        if (Clock::now() > deadline) throw NetworkError(L"接收响应超时。");
        if (!receive(std::string_view(buffer.data(), count))) break;
    }
    return status;
}

std::uint64_t transferPackage(std::wstring_view url, std::ofstream& output, std::uint64_t limit, DownloadInfo& package) {
    constexpr std::uint64_t block = 16 * 1024 * 1024;
    const auto deadline = Clock::now() + std::chrono::minutes(20);
    std::uint64_t total = 0, size = 0;
    do {
        const auto start = total;
        const auto end = std::min(start + block, size == 0 ? limit : size) - 1;
        const auto range = L"Range: bytes=" + std::to_wstring(start) + L"-" + std::to_wstring(end) + L"\r\n";
        PackageHeaders headers;
        DWORD status = 0;
        for (unsigned attempt = 0;; ++attempt) {
            try {
                status = transfer(L"GET", url, range, {}, true, limit - start, [&](std::string_view chunk) {
                    output.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                    if (!output) throw UserError(L"写入安装包失败，请检查磁盘空间。");
                    total += chunk.size();
                    if (Clock::now() > deadline) throw DownloadError(L"普通网络不能下载。接收响应超时。");
                    return true;
                }, false, &headers);
                break;
            } catch (const NetworkError&) {
                if (attempt == 1 || Clock::now() >= deadline) throw;
                total = start;
                output.seekp(static_cast<std::streamoff>(start));
                if (!output) throw UserError(L"无法重新写入安装包文件。");
            }
        }
        if (status == 200 && start == 0 && total > 0) {
            package = std::move(headers.package);
            return total;
        }
        if (status != 206) throw DownloadError(L"普通网络不能下载（HTTP " + std::to_wstring(status) + L"）。");
        unsigned long long first = 0, last = 0, fullSize = 0;
        wchar_t trailing{};
        if (std::swscanf(headers.contentRange.c_str(), L"bytes %llu-%llu/%llu%lc", &first, &last, &fullSize, &trailing) != 3 ||
            first != start || last < first || last > end || fullSize <= last || fullSize > limit || total != last + 1 ||
            (size != 0 && (fullSize != size || headers.package.sha256 != package.sha256 ||
                           headers.package.version != package.version))) {
            throw DownloadError(L"普通网络不能下载。ToolHub 的安装包在下载过程中变化或分段响应不完整。");
        }
        if (!size) {
            size = fullSize;
            package = std::move(headers.package);
        }
    } while (total < size);
    return total;
}

} // namespace

bool validHttpsUrl(std::wstring_view url, bool allowQuery) { return parseUrl(url, allowQuery).has_value(); }

Response httpsRequest(std::wstring_view method, std::wstring_view url, std::wstring_view headers,
                      std::string_view body, std::size_t limit) {
    Response result{};
    result.status = transfer(method, url, headers, body, false, limit, [&](std::string_view chunk) {
        result.body.append(chunk);
        return true;
    });
    return result;
}

Response loopbackPost(unsigned short port, std::wstring_view path, std::wstring_view headers,
                      std::string_view body, std::size_t limit) {
    if (!path.starts_with(L'/')) throw UserError(L"本机演示服务路径无效。");
    const auto url = L"http://127.0.0.1:" + std::to_wstring(port) + std::wstring(path);
    Response result{};
    result.status = transfer(L"POST", url, headers, body, false, limit, [&](std::string_view chunk) {
        result.body.append(chunk);
        return true;
    }, true);
    return result;
}

void downloadFile(std::wstring_view url, const fs::path& file, std::uint64_t limit, DownloadInfo* info) {
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    if (!output) throw UserError(L"无法创建安装包下载文件。");
    DWORD status = 0;
    std::optional<std::uint64_t> packageSize;
    try {
        if (info) {
            packageSize = transferPackage(url, output, limit, *info);
            status = 200;
        } else {
            status = transfer(L"GET", url, {}, {}, true, limit, [&](std::string_view chunk) {
                output.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                if (!output) throw UserError(L"写入安装包失败，请检查磁盘空间。");
                return true;
            });
        }
    } catch (const NetworkError& error) {
        throw DownloadError(L"普通网络不能下载。 " + error.message());
    }
    output.close();
    if (!output) throw UserError(L"保存安装包失败。");
    if (status != 200) throw DownloadError(L"普通网络不能下载（HTTP " + std::to_wstring(status) + L"）。");
    if (packageSize && fs::file_size(file) != *packageSize) fs::resize_file(file, *packageSize);
}

bool directEndpointReachable(std::wstring_view url) {
    try {
        const auto status = transfer(L"GET", url, L"Range: bytes=0-4095\r\n", {}, true, 65536,
                                     [](std::string_view) { return false; });
        return status == 200 || status == 206;
    } catch (const UserError&) {
        return false;
    }
}

std::string readFile(const fs::path& path, std::size_t limit) {
    std::error_code error;
    const auto size = fs::file_size(path, error);
    if (error || size > limit) throw UserError(L"无法读取文件，或文件超出大小限制。");
    std::string result(static_cast<std::size_t>(size), '\0');
    std::ifstream input(path, std::ios::binary);
    if (!input || !input.read(result.data(), static_cast<std::streamsize>(result.size()))) {
        throw UserError(L"无法读取文件。");
    }
    return result;
}

fs::path uniqueChild(const fs::path& directory, std::wstring_view prefix) {
    GUID guid{};
    wchar_t text[40]{};
    if (FAILED(CoCreateGuid(&guid)) || !StringFromGUID2(guid, text, std::size(text))) {
        throw UserError(L"无法创建临时文件名。");
    }
    return directory / (std::wstring(prefix) + text);
}

void writeFileAtomic(const fs::path& path, std::string_view contents) {
    fs::create_directories(path.parent_path());
    const auto temp = uniqueChild(path.parent_path(), L".ai-access-");
    try {
        std::ofstream output(temp, std::ios::binary | std::ios::trunc);
        output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
        output.close();
        if (!output || !MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            throw UserError(L"无法保存配置，请检查目录权限或文件是否被占用。");
        }
    } catch (...) {
        std::error_code ignored;
        fs::remove(temp, ignored);
        throw;
    }
}

} // namespace ai
