#include "configuration.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <sstream>

namespace ai {
namespace {

using Json = nlohmann::json;
constexpr auto configLimit = 4 * 1024 * 1024;

Json readJson(const fs::path& path) {
    auto data = Json::parse(readFile(path, configLimit), nullptr, false);
    if (!data.is_object()) throw UserError(L"现有配置格式有误，请先修复应用的配置文件。");
    return data;
}

std::string_view trim(std::string_view value) {
    const auto start = value.find_first_not_of(" \t\r\n");
    if (start == value.npos) return {};
    return value.substr(start, value.find_last_not_of(" \t\r\n") - start + 1);
}

std::string urlencode(std::string_view text) {
    static constexpr char digits[] = "0123456789ABCDEF";
    std::string result;
    for (const unsigned char c : text) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '.' || c == '_' || c == '~') {
            result.push_back(static_cast<char>(c));
        } else {
            result.push_back('%');
            result.push_back(digits[c >> 4]);
            result.push_back(digits[c & 15]);
        }
    }
    return result;
}

fs::path backupPath(const fs::path& storage) { return storage / L"codebuddy-models.backup"; }

Json loadBackup(const fs::path& storage) {
    const auto parsed = Json::parse(unprotect(readFile(backupPath(storage), configLimit)), nullptr, false);
    if (!parsed.is_object() || !parsed.contains("after") || !parsed.at("after").is_object() ||
        !parsed.contains("before") || !parsed.contains("id") || !parsed.at("id").is_string()) {
        throw UserError(L"CodeBuddy 的恢复记录不可用。");
    }
    return parsed;
}

auto findModel(Json& models, const std::string& id) {
    return std::find_if(models.begin(), models.end(), [&](const Json& model) {
        const auto found = model.find("id");
        return found != model.end() && *found == id;
    });
}

auto findModel(const Json& models, const std::string& id) {
    return std::find_if(models.begin(), models.end(), [&](const Json& model) {
        const auto found = model.find("id");
        return found != model.end() && *found == id;
    });
}

void writeRecord(const fs::path& storage, const Json& record) {
    writeFileAtomic(backupPath(storage), protect(record.dump()));
}

void restoreRecord(Json& config, const Json& record) {
    auto& models = config.at("models");
    if (!models.is_array()) throw UserError(L"现有 CodeBuddy 模型列表格式有误。");
    const auto id = record.at("id").get<std::string>();
    const auto current = findModel(models, id);
    if (current == models.end() || *current != record.at("after")) {
        throw UserError(L"该模型已在 CodeBuddy 中改动，请在 IDE 中检查现有配置。");
    }
    if (record.at("before").is_null()) models.erase(current);
    else *current = record.at("before");
    if (models.empty() && !record.value("had_models", true)) config.erase("models");
    if (record.value("added_available", false)) {
        const auto visible = config.find("availableModels");
        if (visible != config.end() && visible->is_array()) {
            const auto item = std::find(visible->begin(), visible->end(), Json(id));
            if (item != visible->end()) visible->erase(item);
        }
    }
}

std::string tomlString(std::string_view input) {
    input = trim(input);
    if (input.starts_with('"')) {
        bool escaped = false;
        for (std::size_t index = 1; index < input.size(); ++index) {
            const auto c = input[index];
            if (!escaped && c == '"') {
                const auto result = Json::parse(input.substr(0, index + 1), nullptr, false);
                return result.is_string() ? result.get<std::string>() : std::string{};
            }
            escaped = c == '\\' && !escaped;
        }
    }
    if (input.starts_with('\'')) {
        const auto end = input.find('\'', 1);
        if (end != input.npos) return std::string(input.substr(1, end - 1));
    }
    return {};
}

bool codexMatches(const fs::path& path, const GatewayConfig& config) {
    if (!fs::exists(path)) return false;
    std::istringstream input(readFile(path, configLimit));
    std::string provider, model, base, token, section, line;
    while (std::getline(input, line)) {
        const auto clean = trim(line);
        if (clean.starts_with('[')) {
            const auto end = clean.find(']');
            section = end == clean.npos ? std::string(clean) : std::string(clean.substr(1, end - 1));
            continue;
        }
        const auto separator = clean.find('=');
        if (separator == clean.npos) continue;
        const auto field = trim(clean.substr(0, separator));
        const auto value = clean.substr(separator + 1);
        if (section.empty() && field == "model_provider") provider = tomlString(value);
        if (section.empty() && field == "model") model = tomlString(value);
        if (!provider.empty() && section == "model_providers." + provider) {
            if (field == "base_url") base = tomlString(value);
            if (field == "experimental_bearer_token") token = tomlString(value);
        }
    }
    return model == config.model && base == config.baseUrl && token == config.key;
}

bool claudeMatches(const fs::path& local, const GatewayConfig& config) {
    const auto library = local / L"Claude-3p" / L"configLibrary";
    const auto meta = library / L"_meta.json";
    if (!fs::exists(meta)) return false;
    const auto active = readJson(meta).value("appliedId", std::string{});
    if (active.empty() || active.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != active.npos) {
        return false;
    }
    const auto profile = readJson(library / wide(active + ".json"));
    return profile.value("inferenceProvider", std::string{}) == "gateway" &&
           profile.value("inferenceGatewayBaseUrl", std::string{}) == config.baseUrl &&
           profile.value("inferenceGatewayApiKey", std::string{}) == config.key;
}

fs::path homeWithOverride(const wchar_t* variable, const wchar_t* folder) {
    const auto override = environment(variable);
    if (!override.empty() && fs::path(override).is_absolute()) return override;
    return userHome() / folder;
}

bool deepSeekMatches(const fs::path& home, const GatewayConfig& config) {
    const auto patch = home / L"profiles" / L"desktop" / L"cordis.patch.yml";
    if (!fs::exists(patch)) return false;
    const auto contents = readFile(patch, configLimit);
    const auto endpoint = contents.find(config.baseUrl);
    if (endpoint == contents.npos || contents.find(config.model, endpoint) == contents.npos) return false;
    if (contents.find(config.key, endpoint) != contents.npos) return true;
    const auto credentials = home / L".credentials.yaml";
    return fs::exists(credentials) && readFile(credentials, configLimit).find(config.key) != std::string::npos;
}

} // namespace

std::wstring importLink(Tool tool, const GatewayConfig& config) {
    if (tool == Tool::CodeBuddy || tool == Tool::Switch) throw UserError(L"当前应用使用独立配置方式。");
    if (tool == Tool::Claude) {
        std::string_view model = config.model;
        if (model.starts_with("anthropic/")) model.remove_prefix(10);
        if (!model.starts_with("claude-sonnet-") && !model.starts_with("claude-opus-") &&
            !model.starts_with("claude-haiku-")) {
            throw UserError(L"Claude Desktop 直连需要网关提供受支持的 Claude 模型 ID。");
        }
    }
    const auto link = "ccswitch://v1/import?resource=provider&app=" + std::string(toolInfo(tool).id) +
        "&name=" + urlencode(utf8(L"AI 接入助手")) + "&endpoint=" + urlencode(config.baseUrl) +
        "&apiKey=" + urlencode(config.key) + "&model=" + urlencode(config.model) +
        "&apiFormat=" + urlencode(config.protocol) + "&enabled=true";
    if (link.size() > 16000) throw UserError(L"所获配置太长，无法交给 CC Switch。");
    return wide(link);
}

bool configurationMatches(Tool tool, const GatewayConfig& config) {
    try {
        switch (tool) {
        case Tool::Codex: return codexMatches(homeWithOverride(L"CODEX_HOME", L".codex") / L"config.toml", config);
        case Tool::Claude: return claudeMatches(localAppData(), config);
        case Tool::DeepSeek: return deepSeekMatches(homeWithOverride(L"DSH_HOME", L".dsh"), config);
        case Tool::CodeBuddy: {
            const auto path = codeBuddyModels();
            if (!fs::exists(path)) return false;
            const auto json = readJson(path);
            const auto models = json.find("models");
            if (models == json.end() || !models->is_array()) return false;
            const auto found = findModel(*models, config.model);
            return found != models->end() && found->value("url", std::string{}) == inferenceUrl(config) &&
                   found->value("apiKey", std::string{}) == config.key;
        }
        case Tool::Switch: return false;
        }
    } catch (const std::exception&) {
        return false;
    }
    return false;
}

fs::path codeBuddyModels() { return userHome() / L".codebuddy" / L"models.json"; }

bool hasCodeBuddyBackup(const fs::path& storage) {
    std::error_code ignored;
    return fs::is_regular_file(backupPath(storage), ignored);
}

void applyCodeBuddy(const GatewayConfig& config, const fs::path& models, const fs::path& storage) {
    auto data = fs::exists(models) ? readJson(models) : Json::object();
    const auto previous = hasCodeBuddyBackup(storage) ? loadBackup(storage) : Json{};
    if (!previous.is_null()) restoreRecord(data, previous);

    const bool hadList = data.contains("models");
    auto& list = data["models"];
    if (list.is_null()) list = Json::array();
    if (!list.is_array()) throw UserError(L"现有 CodeBuddy 模型列表格式有误。");
    const auto position = findModel(list, config.model);
    if (position != list.end() && std::find_if(std::next(position), list.end(), [&](const Json& model) {
        const auto id = model.find("id");
        return id != model.end() && *id == config.model;
    }) != list.end()) {
        throw UserError(L"CodeBuddy 已有多个同名模型，请先在 IDE 配置中处理。");
    }
    const auto before = position == list.end() ? Json{} : *position;
    auto newModel = before.is_object() ? before : Json::object();
    newModel.update(Json{{"id", config.model}, {"name", config.model}, {"vendor", "OpenAI"},
                         {"url", inferenceUrl(config)}, {"apiKey", config.key}, {"supportsToolCall", true}});
    if (position == list.end()) list.push_back(newModel);
    else *position = newModel;

    bool added = false;
    if (auto visible = data.find("availableModels"); visible != data.end()) {
        if (!visible->is_array()) throw UserError(L"现有 CodeBuddy 模型筛选格式有误。");
        if (std::find(visible->begin(), visible->end(), Json(config.model)) == visible->end()) {
            visible->push_back(config.model);
            added = true;
        }
    }
    const Json record{{"id", config.model}, {"before", before}, {"after", newModel},
                      {"had_models", hadList}, {"added_available", added}};
    writeRecord(storage, record);
    try {
        writeFileAtomic(models, data.dump(2) + "\n");
    } catch (...) {
        if (!previous.is_null()) writeRecord(storage, previous);
        else {
            std::error_code ignored;
            fs::remove(backupPath(storage), ignored);
        }
        throw;
    }
}

void restoreCodeBuddy(const fs::path& models, const fs::path& storage) {
    if (!hasCodeBuddyBackup(storage)) throw UserError(L"没有可恢复的 CodeBuddy 配置。");
    auto data = readJson(models);
    restoreRecord(data, loadBackup(storage));
    writeFileAtomic(models, data.dump(2) + "\n");
    std::error_code ignored;
    fs::remove(backupPath(storage), ignored);
}

} // namespace ai
