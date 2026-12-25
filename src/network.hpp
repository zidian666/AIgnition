#pragma once

#include "platform.hpp"

#include <functional>
#include <optional>
#include <stdexcept>
#include <stop_token>

namespace ai {

class UserError : public std::exception {
public:
    explicit UserError(std::wstring message) : message_(std::move(message)) {}
    const std::wstring& message() const { return message_; }
private:
    std::wstring message_;
};

class DownloadError : public UserError {
public:
    using UserError::UserError;
};

class DownloadCancelled : public UserError {
public:
    DownloadCancelled() : UserError(L"已取消下载安装包。") {}
};

struct Response {
    DWORD status;
    std::string body;
};

struct DownloadInfo {
    std::string sha256;
    std::wstring version;
};

struct DownloadProgress {
    std::uint64_t received = 0;
    std::optional<std::uint64_t> total;
};

struct DownloadOptions {
    std::stop_token stop;
    std::function<void(DownloadProgress)> report;
};

bool validHttpsUrl(std::wstring_view url, bool allowQuery = false);
Response httpsRequest(std::wstring_view method, std::wstring_view url,
                      std::wstring_view headers, std::string_view body, std::size_t limit, bool direct = false);
void downloadFile(std::wstring_view url, const fs::path& file, std::uint64_t limit, const DownloadOptions& download,
                  DownloadInfo* info = nullptr);
bool directEndpointReachable(std::wstring_view url, std::stop_token stop = {});
std::string readFile(const fs::path& path, std::size_t limit);
void writeFileAtomic(const fs::path& path, std::string_view contents);
fs::path uniqueChild(const fs::path& directory, std::wstring_view prefix);

} // namespace ai
