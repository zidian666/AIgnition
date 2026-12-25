#include "network.hpp"

#include <winhttp.h>
#include <objbase.h>

#include <array>
#include <algorithm>
#include <charconv>
#include <chrono>
#include <cwchar>
#include <fstream>
#include <optional>
#include <utility>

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

struct ContentRange {
    unsigned long long first = 0;
    unsigned long long last = 0;
    unsigned long long size = 0;
};

struct DownloadHeaders {
    DownloadInfo package;
    DWORD status = 0;
    std::optional<std::uint64_t> length;
    std::optional<ContentRange> range;
};

class NetworkError : public UserError {
public:
    using UserError::UserError;
};

std::optional<Url> parseUrl(std::wstring_view address, bool allowQuery) {
    if (address.empty() || address.size() > 4096 || address.find_first_of(L"\\#") != address.npos ||
        std::any_of(address.begin(), address.end(), [](wchar_t c) { return c <= 0x20 || c == 0x7f; })) {
        return std::nullopt;
    }
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength =
        parts.dwUserNameLength = parts.dwPasswordLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(address.data(), static_cast<DWORD>(address.size()), 0, &parts) ||
        parts.nScheme != INTERNET_SCHEME_HTTPS || !parts.dwHostNameLength ||
        parts.dwUserNameLength || parts.dwPasswordLength || (!allowQuery && parts.dwExtraInfoLength)) {
        return std::nullopt;
    }
    Url result{std::wstring(parts.lpszHostName, parts.dwHostNameLength), L"/", parts.nPort};
    if (parts.dwUrlPathLength) result.path.assign(parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength) result.path.append(parts.lpszExtraInfo, parts.dwExtraInfoLength);
    return result;
}

[[noreturn]] void throwHttpError(DWORD code) {
    if (code == ERROR_WINHTTP_TIMEOUT) throw NetworkError(L"网络请求超时。");
    if (code == ERROR_WINHTTP_SECURE_FAILURE) throw NetworkError(L"HTTPS 证书验证失败。");
    throw NetworkError(L"网络请求失败（Windows 错误 " + std::to_wstring(code) + L"）。");
}

void checkHttp(BOOL succeeded) {
    if (!succeeded) throwHttpError(GetLastError());
}

struct Event {
    HANDLE handle = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    Event() { checkHttp(handle != nullptr); }
    ~Event() { CloseHandle(handle); }
    Event(const Event&) = delete;
    Event& operator=(const Event&) = delete;
};

class AsyncDownload {
public:
    explicit AsyncDownload(Internet& owner) {
        constexpr auto notifications = WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE |
            WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE | WINHTTP_CALLBACK_FLAG_READ_COMPLETE |
            WINHTTP_CALLBACK_FLAG_REQUEST_ERROR | WINHTTP_CALLBACK_FLAG_HANDLES;
        checkHttp(WinHttpSetStatusCallback(owner, callback, notifications, 0) != WINHTTP_INVALID_STATUS_CALLBACK);
        auto context = reinterpret_cast<DWORD_PTR>(this);
        checkHttp(WinHttpSetOption(owner, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context)));
        request_ = std::exchange(owner.handle, nullptr);
    }
    ~AsyncDownload() {
        // WinHTTP may still reference this context and the read buffer until the final callback.
        if (WinHttpCloseHandle(request_)) WaitForSingleObject(closed_.handle, INFINITE);
    }
    DWORD wait(BOOL started, std::stop_token stop) {
        if (stop.stop_requested()) throw DownloadCancelled();
        checkHttp(started);
        const std::stop_callback onCancel(stop, [event = cancelled_.handle] { SetEvent(event); });
        const HANDLE events[]{cancelled_.handle, completed_.handle};
        const auto result = WaitForMultipleObjects(static_cast<DWORD>(std::size(events)), events, FALSE, INFINITE);
        if (result == WAIT_OBJECT_0 || stop.stop_requested()) throw DownloadCancelled();
        checkHttp(result == WAIT_OBJECT_0 + 1);
        if (error_) throwHttpError(error_);
        return count_;
    }

private:
    static void CALLBACK callback(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD size) {
        if (!context) return;
        auto& self = *reinterpret_cast<AsyncDownload*>(context);
        switch (status) {
        case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING:
            SetEvent(self.closed_.handle);
            break;
        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR:
            self.error_ = static_cast<const WINHTTP_ASYNC_RESULT*>(info)->dwError;
            SetEvent(self.completed_.handle);
            break;
        case WINHTTP_CALLBACK_STATUS_READ_COMPLETE:
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE:
            self.count_ = size;
            SetEvent(self.completed_.handle);
            break;
        }
    }

    Event completed_, cancelled_, closed_;
    HINTERNET request_ = nullptr;
    DWORD error_ = 0;
    DWORD count_ = 0;
};

std::wstring packageHeader(HINTERNET request, const wchar_t* name) {
    wchar_t value[129]{};
    DWORD size = sizeof(value);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_CUSTOM, name, value, &size, WINHTTP_NO_HEADER_INDEX)) return {};
    return value;
}

std::optional<std::uint64_t> parseContentLength(std::wstring_view value) {
    const auto text = utf8(value);
    std::uint64_t size = 0;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, size);
    return result.ec == std::errc{} && result.ptr == end ? std::optional(size) : std::nullopt;
}

std::optional<ContentRange> parseContentRange(const std::wstring& text) {
    ContentRange range;
    wchar_t trailing{};
    if (std::swscanf(text.c_str(), L"bytes %llu-%llu/%llu%lc", &range.first, &range.last, &range.size, &trailing) != 3 ||
        range.first > range.last || range.last >= range.size) return std::nullopt;
    return range;
}

std::optional<std::uint64_t> packageSize(const DownloadHeaders& headers, std::uint64_t start, std::uint64_t end,
                                         std::uint64_t limit) {
    if (headers.status == 206 && headers.range && headers.range->first == start &&
        headers.range->last <= end && headers.range->size <= limit) return headers.range->size;
    if (headers.status == 200 && start == 0 && headers.length && *headers.length <= limit) return headers.length;
    return std::nullopt;
}

DWORD transfer(std::wstring_view method, std::wstring_view address, std::wstring_view headers,
               std::string_view body, bool download, std::uint64_t limit, const auto& receive, bool direct = false,
               DownloadHeaders* info = nullptr, std::stop_token stop = {}, const std::function<void()>& headersReady = {}) {
    if (stop.stop_requested()) throw DownloadCancelled();
    const auto url = parseUrl(address, download);
    if (!url) throw UserError(L"服务地址必须是有效的 HTTPS 地址。");
    const DWORD access = download || direct ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY;
    const Internet session(WinHttpOpen(L"AI-Access-Assistant/0.1", access,
                                       WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS,
                                       stop.stop_possible() ? WINHTTP_FLAG_ASYNC : 0));
    checkHttp(session.handle != nullptr);
    checkHttp(WinHttpSetTimeouts(session, 8000, 10000, 15000, 15000));
    const Internet connection(WinHttpConnect(session, url->host.c_str(), url->port, 0));
    checkHttp(connection.handle != nullptr);
    const std::wstring verb(method);
    Internet handle(WinHttpOpenRequest(connection, verb.c_str(), url->path.c_str(),
                                      nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    const auto request = handle.handle;
    checkHttp(request != nullptr);
    DWORD redirects = download ? WINHTTP_OPTION_REDIRECT_POLICY_DISALLOW_HTTPS_TO_HTTP
                               : WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    checkHttp(WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &redirects, sizeof(redirects)));
    DWORD disabled = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    checkHttp(WinHttpSetOption(request, WINHTTP_OPTION_DISABLE_FEATURE, &disabled, sizeof(disabled)));
    std::array<char, 64 * 1024> buffer{};
    std::optional<AsyncDownload> async;
    if (stop.stop_possible()) async.emplace(handle);
    const auto wait = [&](BOOL started) {
        if (async) return async->wait(started, stop);
        checkHttp(started);
        return DWORD{0};
    };
    wait(WinHttpSendRequest(request, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.data(),
                            static_cast<DWORD>(headers.size()),
                            body.empty() ? WINHTTP_NO_REQUEST_DATA : const_cast<char*>(body.data()),
                            static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()),
                            async ? reinterpret_cast<DWORD_PTR>(&*async) : 0));
    wait(WinHttpReceiveResponse(request, nullptr));
    DWORD status = 0, length = sizeof(status);
    checkHttp(WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                 WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX));
    if (status < 200 || status >= 300) return status;
    if (info) {
        info->package.sha256 = utf8(packageHeader(request, L"X-Package-SHA256"));
        info->package.version = packageHeader(request, L"X-Package-Version");
        info->status = status;
        info->length = parseContentLength(packageHeader(request, L"Content-Length"));
        info->range = parseContentRange(packageHeader(request, L"Content-Range"));
    }
    if (headersReady) headersReady();

    const auto deadline = Clock::now() + (download ? std::chrono::minutes(15) : std::chrono::seconds(25));
    std::uint64_t total = 0;
    for (;;) {
        DWORD count = 0;
        const auto result = wait(WinHttpReadData(request, buffer.data(), static_cast<DWORD>(buffer.size()),
                                                async ? nullptr : &count));
        if (async) count = result;
        if (!count) break;
        total += count;
        if (total > limit) throw UserError(L"响应大小超出限制。");
        if (Clock::now() > deadline) throw NetworkError(L"接收响应超时。");
        if (!receive(std::string_view(buffer.data(), count))) break;
    }
    return status;
}

std::uint64_t transferPackage(std::wstring_view url, std::ofstream& output, std::uint64_t limit, DownloadInfo& package,
                              const DownloadOptions& download) {
    constexpr std::uint64_t block = 16 * 1024 * 1024;
    const auto deadline = Clock::now() + std::chrono::minutes(20);
    std::uint64_t total = 0, size = 0;
    do {
        const auto start = total;
        const auto end = std::min(start + block, size == 0 ? limit : size) - 1;
        const auto range = L"Range: bytes=" + std::to_wstring(start) + L"-" + std::to_wstring(end) + L"\r\n";
        DownloadHeaders headers;
        const auto reportProgress = [&] {
            if (download.report) download.report({total, packageSize(headers, start, end, limit)});
        };
        DWORD status = 0;
        for (unsigned attempt = 0;; ++attempt) {
            try {
                status = transfer(L"GET", url, range, {}, true, limit - start, [&](std::string_view chunk) {
                    output.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                    if (!output) throw UserError(L"写入安装包失败，请检查磁盘空间。");
                    total += chunk.size();
                    if (Clock::now() > deadline) throw DownloadError(L"普通网络不能下载。接收响应超时。");
                    reportProgress();
                    return true;
                }, false, &headers, download.stop, reportProgress);
                break;
            } catch (const NetworkError&) {
                if (attempt == 1 || Clock::now() >= deadline) throw;
                total = start;
                output.seekp(static_cast<std::streamoff>(start));
                if (!output) throw UserError(L"无法重新写入安装包文件。");
                if (download.report) download.report({start, size ? std::optional(size) : std::nullopt});
            }
        }
        if (status == 200 && start == 0 && total > 0) {
            package = std::move(headers.package);
            return total;
        }
        if (status != 206) throw DownloadError(L"普通网络不能下载（HTTP " + std::to_wstring(status) + L"）。");
        const auto fullSize = packageSize(headers, start, end, limit);
        if (!fullSize || total != headers.range->last + 1 ||
            (size != 0 && (*fullSize != size || headers.package.sha256 != package.sha256 ||
                           headers.package.version != package.version))) {
            throw DownloadError(L"普通网络不能下载。ToolHub 的安装包在下载过程中变化或分段响应不完整。");
        }
        if (!size) {
            size = *fullSize;
            package = std::move(headers.package);
        }
    } while (total < size);
    return total;
}

} // namespace

bool validHttpsUrl(std::wstring_view url, bool allowQuery) { return parseUrl(url, allowQuery).has_value(); }

Response httpsRequest(std::wstring_view method, std::wstring_view url, std::wstring_view headers,
                      std::string_view body, std::size_t limit, bool direct) {
    Response result{};
    result.status = transfer(method, url, headers, body, false, limit, [&](std::string_view chunk) {
        result.body.append(chunk);
        return true;
    }, direct);
    return result;
}

void downloadFile(std::wstring_view url, const fs::path& file, std::uint64_t limit, const DownloadOptions& download,
                  DownloadInfo* info) {
    if (download.stop.stop_requested()) throw DownloadCancelled();
    if (download.report) download.report({});
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    if (!output) throw UserError(L"无法创建安装包下载文件。");
    DWORD status = 0;
    std::optional<std::uint64_t> completedSize;
    try {
        if (info) {
            completedSize = transferPackage(url, output, limit, *info, download);
            status = 200;
        } else {
            std::uint64_t received = 0;
            DownloadHeaders headers;
            const auto reportProgress = [&] {
                if (download.report) download.report({received, packageSize(headers, 0, limit, limit)});
            };
            status = transfer(L"GET", url, {}, {}, true, limit, [&](std::string_view chunk) {
                output.write(chunk.data(), static_cast<std::streamsize>(chunk.size()));
                if (!output) throw UserError(L"写入安装包失败，请检查磁盘空间。");
                received += chunk.size();
                reportProgress();
                return true;
            }, false, &headers, download.stop, reportProgress);
        }
    } catch (const NetworkError& error) {
        throw DownloadError(L"普通网络不能下载。 " + error.message());
    }
    output.close();
    if (!output) throw UserError(L"保存安装包失败。");
    if (status != 200) throw DownloadError(L"普通网络不能下载（HTTP " + std::to_wstring(status) + L"）。");
    if (completedSize && fs::file_size(file) != *completedSize) fs::resize_file(file, *completedSize);
}

bool directEndpointReachable(std::wstring_view url, std::stop_token stop) {
    try {
        const auto status = transfer(L"GET", url, L"Range: bytes=0-4095\r\n", {}, true, 65536,
                                     [](std::string_view) { return false; }, false, nullptr, stop);
        return status == 200 || status == 206;
    } catch (const DownloadCancelled&) {
        throw;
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
