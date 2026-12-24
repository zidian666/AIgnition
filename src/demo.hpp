#pragma once

#include "network.hpp"

namespace ai {

struct GatewayConfig;

bool isDemoGateway(const GatewayConfig& config);
void startDemoServer();
Response demoRequest(std::wstring_view path, std::wstring_view headers, std::string_view body);
Response demoInferenceRequest(std::wstring_view url, std::wstring_view headers, std::string_view body);

} // namespace ai
