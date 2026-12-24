#pragma once

#include "platform.hpp"

#include <functional>
#include <stdexcept>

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

struct Response {
    DWORD status;
    std::string body;
};

struct DownloadInfo {
    std::string sha256;
    std::wstring version;
};

bool validHttpsUrl(std::wstring_view url, bool allowQuery = false);
Response httpsRequest(std::wstring_view method, std::wstring_view url,
                      std::wstring_view headers, std::string_view body, std::size_t limit);
Response loopbackPost(unsigned short port, std::wstring_view path, std::wstring_view headers,
                      std::string_view body, std::size_t limit);
void downloadFile(std::wstring_view url, const fs::path& file, std::uint64_t limit, DownloadInfo* info = nullptr);
bool directEndpointReachable(std::wstring_view url);
std::string readFile(const fs::path& path, std::size_t limit);
void writeFileAtomic(const fs::path& path, std::string_view contents);
fs::path uniqueChild(const fs::path& directory, std::wstring_view prefix);

} // namespace ai
