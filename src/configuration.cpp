#include "configuration.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <exception>
#include <sstream>
#include <vector>

namespace ai {
namespace {

using Json = nlohmann::json;
constexpr auto configLimit = 4 * 1024 * 1024;
constexpr std::string_view previousProviderName = "AI 接入助手";
enum class GatewayAction { Inspect, Apply, Remove };

bool isManagedProviderName(std::string_view name) {
    static const auto current = utf8(productName);
    return name == current || name == previousProviderName;
}

bool isManagedModelOption(const Json& option) {
    const auto description = option.find("description");
    return description != option.end() && description->is_string() &&
           isManagedProviderName(description->get_ref<const std::string&>());
}

Json parseObject(std::string_view contents) {
    auto data = Json::parse(contents, nullptr, false);
    if (!data.is_object()) throw UserError(L"现有配置格式有误，请先修复应用的配置文件。");
    return data;
}

Json readJson(const fs::path& path) {
    return parseObject(readFile(path, configLimit));
}

void updateConfiguration(const fs::path& path, const std::string& before, const std::string& after) {
    if (readFile(path, configLimit) != before) throw UserError(L"配置文件已被其他程序修改，请重新检测。");
    writeFileAtomic(path, after);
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

fs::path backupPath(Tool tool, const fs::path& storage) {
    return storage / (tool == Tool::WorkBuddy ? L"workbuddy-models.backup" : L"codebuddy-models.backup");
}

Json loadBackup(const fs::path& backup) {
    auto parsed = Json::parse(unprotect(readFile(backup, configLimit)), nullptr, false);
    if (!parsed.is_object()) throw UserError(L"模型配置的恢复记录不可用。");
    if (!parsed.contains("changes")) {
        parsed = Json{{"had_models", parsed.value("had_models", true)}, {"changes", Json::array({parsed})}};
    }
    if (!parsed.at("changes").is_array()) throw UserError(L"模型配置的恢复记录不可用。");
    for (const auto& change : parsed.at("changes")) {
        if (!change.is_object() || !change.contains("after") || !change.at("after").is_object() ||
            !change.contains("before") || !change.contains("id") || !change.at("id").is_string()) {
            throw UserError(L"模型配置的恢复记录不可用。");
        }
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

void writeRecord(const fs::path& backup, const Json& record) {
    writeFileAtomic(backup, protect(record.dump()));
}

void restoreRecord(Json& config, const Json& record) {
    auto& models = config.at("models");
    if (!models.is_array()) throw UserError(L"现有模型列表格式有误。");
    const auto visible = config.find("availableModels");
    for (const auto& change : record.at("changes")) {
        const auto id = change.at("id").get<std::string>();
        const auto current = findModel(models, id);
        if (current == models.end() || *current != change.at("after")) {
            throw UserError(L"该模型已被改动，请在对应工具中检查现有配置。");
        }
        if (change.at("before").is_null()) models.erase(current);
        else *current = change.at("before");
        if (change.value("added_available", false) && visible != config.end() && visible->is_array()) {
            const auto item = std::find(visible->begin(), visible->end(), Json(id));
            if (item != visible->end()) visible->erase(item);
        }
    }
    if (models.empty() && !record.value("had_models", true)) config.erase("models");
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

Json codexModelCatalog(std::span<const std::string> selection) {
    Json models = Json::array();
    for (const auto& model : selection) {
        models.push_back(Json{{"slug", model}, {"display_name", model}, {"description", model},
            {"base_instructions", "You are a coding assistant working in the user's workspace."},
            {"default_reasoning_level", "high"}, {"supported_reasoning_levels", {
                {{"effort", "none"}, {"description", "Off"}}, {{"effort", "high"}, {"description", "High"}}}},
            {"shell_type", "shell_command"}, {"visibility", "list"}, {"supported_in_api", true},
            {"priority", models.size()}, {"supports_reasoning_summaries", false}, {"support_verbosity", false},
            {"truncation_policy", {{"mode", "bytes"}, {"limit", 10000}}}, {"supports_parallel_tool_calls", false},
            {"context_window", 128000}, {"max_context_window", 128000}, {"effective_context_window_percent", 95},
            {"supports_image_detail_original", false}, {"input_modalities", {"text"}}, {"supports_search_tool", false},
            {"experimental_supported_tools", Json::array()}});
    }
    return Json{{"models", std::move(models)}};
}

bool codexGateway(const fs::path& path, const GatewayConfig& config, GatewayAction action) {
    if (!fs::exists(path)) return false;
    const auto before = readFile(path, configLimit);
    std::istringstream input(before);
    std::string provider, model, base, token, catalog, name, section, line;
    const std::size_t bom = before.starts_with("\xef\xbb\xbf") ? 3 : 0;
    input.seekg(bom);
    std::size_t offset = bom, catalogAt = bom, catalogLength = 0;
    using Range = std::pair<std::size_t, std::size_t>;
    Range providerTable{}, providerField{}, modelField{};
    while (std::getline(input, line)) {
        const auto start = offset;
        offset += line.size() + 1;
        const auto clean = trim(line);
        if (clean.starts_with('[')) {
            if (!provider.empty() && section == "model_providers." + provider) providerTable.second = start;
            const auto end = clean.find(']');
            section = end == clean.npos ? std::string(clean) : std::string(clean.substr(1, end - 1));
            if (!provider.empty() && section == "model_providers." + provider) {
                providerTable = {start, before.size()};
            }
            continue;
        }
        const auto separator = clean.find('=');
        if (separator == clean.npos) continue;
        const auto field = trim(clean.substr(0, separator));
        const auto value = clean.substr(separator + 1);
        if (section.empty() && field == "model_provider") {
            provider = tomlString(value);
            providerField = {start, std::min(offset, before.size())};
        }
        if (section.empty() && field == "model") {
            model = tomlString(value);
            modelField = {start, std::min(offset, before.size())};
        }
        if (section.empty() && field == "model_catalog_json") {
            catalog = tomlString(value);
            catalogAt = start;
            catalogLength = std::min(offset, before.size()) - start;
        }
        if (!provider.empty() && section == "model_providers." + provider) {
            if (field == "name") name = tomlString(value);
            if (field == "base_url") base = tomlString(value);
            if (field == "experimental_bearer_token") token = tomlString(value);
        }
    }
    if (base != config.baseUrl || (action != GatewayAction::Remove && model != config.model)) return false;
    const auto auth = path.parent_path() / L"auth.json";
    std::string authText;
    Json savedAuth;
    if ((token.empty() || action == GatewayAction::Remove) && fs::exists(auth)) {
        authText = readFile(auth, configLimit);
        savedAuth = parseObject(authText);
    }
    if (token.empty()) {
        const auto key = savedAuth.find("OPENAI_API_KEY");
        if (key != savedAuth.end() && key->is_string()) {
            token = key->get<std::string>();
        }
    }
    if (token != config.key) return false;
    const auto ownCatalog = path.parent_path() / L"ai-access-model-catalog.json";
    if (action == GatewayAction::Remove) {
        if (!isManagedProviderName(name) && catalog != utf8(ownCatalog.wstring())) return false;
        const bool ownCatalogActive = catalog == utf8(ownCatalog.wstring());
        std::vector<Range> owned{providerField, providerTable};
        if (model == config.model) owned.push_back(modelField);
        if (ownCatalogActive) owned.emplace_back(catalogAt, catalogAt + catalogLength);
        std::sort(owned.rbegin(), owned.rend());
        auto after = before;
        for (const auto& [first, last] : owned) after.erase(first, last - first);
        updateConfiguration(path, before, after);
        if (savedAuth.contains("OPENAI_API_KEY") && savedAuth.at("OPENAI_API_KEY") == config.key) {
            savedAuth.erase("OPENAI_API_KEY");
            updateConfiguration(auth, authText, savedAuth.dump(2) + "\n");
        }
        if (ownCatalogActive && after.find(utf8(ownCatalog.filename().wstring())) == after.npos) fs::remove(ownCatalog);
        return true;
    }
    if (config.chosenModels.empty()) return true;
    const auto selection = codexModelCatalog(config.chosenModels);
    const bool existing = fs::exists(ownCatalog) && readJson(ownCatalog) == selection;
    if (catalog == utf8(ownCatalog.wstring()) && existing) return true;
    if (action != GatewayAction::Apply || readFile(path, configLimit) != before) return false;
    if (!existing) writeFileAtomic(ownCatalog, selection.dump(2) + "\n");
    if (catalog != utf8(ownCatalog.wstring())) {
        if (readFile(path, configLimit) != before) return false;
        auto updated = before;
        const auto eol = before.find("\r\n") == before.npos ? "\n" : "\r\n";
        updated.replace(catalogAt, catalogLength, "model_catalog_json = " + Json(utf8(ownCatalog.wstring())).dump() + eol);
        writeFileAtomic(path, updated);
    }
    return true;
}

bool claudeDesktopGateway(const fs::path& local, const GatewayConfig& config, GatewayAction action) {
    if (local.empty() || (action != GatewayAction::Remove && config.expired())) return false;
    const auto library = local / L"Claude-3p" / L"configLibrary";
    const auto meta = library / L"_meta.json";
    if (!fs::exists(meta)) return false;
    const auto active = readJson(meta).value("appliedId", std::string{});
    if (active.empty() || active.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-_") != active.npos) {
        return false;
    }
    const auto path = library / wide(active + ".json");
    if (!fs::exists(path)) return false;
    const auto before = readFile(path, configLimit);
    auto profile = parseObject(before);
    if (profile.value("inferenceProvider", std::string{}) != "gateway" ||
        profile.value("inferenceGatewayAuthScheme", std::string("bearer")) != config.auth ||
        profile.value("inferenceGatewayBaseUrl", std::string{}) != config.baseUrl ||
        profile.value("inferenceGatewayApiKey", std::string{}) != config.key) return false;
    if (action == GatewayAction::Remove) {
        for (const auto field : {"inferenceProvider", "inferenceGatewayAuthScheme", "inferenceGatewayBaseUrl",
                                 "inferenceGatewayApiKey", "inferenceModels", "disableDeploymentModeChooser"}) {
            profile.erase(field);
        }
        if (readJson(meta).value("appliedId", std::string{}) != active) {
            throw UserError(L"Claude Desktop 已切换配置，请重新检测。");
        }
        updateConfiguration(path, before, profile.dump(2) + "\n");
        return true;
    }
    const auto models = profile.find("inferenceModels");
    if (models == profile.end() || !models->is_array()) return false;
    const auto find = [&](std::string_view id) {
        return std::find_if(models->begin(), models->end(), [&](const Json& model) {
            const auto name = model.is_string() ? model.get<std::string>() :
                              model.is_object() ? model.value("name", std::string{}) : std::string{};
            return name == id || "anthropic/" + name == id;
        });
    };
    if (find(config.model) == models->end()) return false;
    auto updated = profile;
    if (!config.chosenModels.empty()) {
        Json selection = Json::array();
        for (const auto& model : config.chosenModels) {
            const auto found = find(model);
            selection.push_back(found == models->end() ? Json(model) : *found);
        }
        updated["inferenceModels"] = std::move(selection);
    }
    updated["disableDeploymentModeChooser"] = true;
    if (updated == profile) return true;
    if (action != GatewayAction::Apply || readJson(meta).value("appliedId", std::string{}) != active ||
        readJson(path) != profile) return false;
    writeFileAtomic(path, updated.dump(2) + "\n");
    return true;
}

fs::path homeWithOverride(const wchar_t* variable, const wchar_t* folder) {
    const auto override = environment(variable);
    if (!override.empty() && fs::path(override).is_absolute()) return override;
    return userHome() / folder;
}

fs::path claudeCodeGlobalConfig() {
    const fs::path override(environment(L"CLAUDE_CONFIG_DIR"));
    return (override.is_absolute() ? override : userHome()) / L".claude.json";
}

fs::path claudeCodeSettings() {
    return homeWithOverride(L"CLAUDE_CONFIG_DIR", L".claude") / L"settings.json";
}

bool claudeCodeGateway(const fs::path& settings, const fs::path& global, const GatewayConfig& config, GatewayAction action) {
    if (!settings.is_absolute() || !global.is_absolute() || !fs::exists(settings) ||
        (action != GatewayAction::Remove && config.expired())) return false;
    const auto settingsText = readFile(settings, configLimit);
    const auto loaded = parseObject(settingsText);
    const auto env = loaded.find("env");
    if (env == loaded.end() || !env->is_object() ||
        env->value("ANTHROPIC_BASE_URL", std::string{}) != config.baseUrl ||
        env->value("ANTHROPIC_AUTH_TOKEN", std::string{}) != config.key) return false;

    auto updated = loaded;
    if (action == GatewayAction::Remove) {
        auto& gatewayEnv = updated.at("env");
        gatewayEnv.erase("ANTHROPIC_BASE_URL");
        gatewayEnv.erase("ANTHROPIC_AUTH_TOKEN");
        if (gatewayEnv.value("ANTHROPIC_MODEL", std::string{}) == config.model) gatewayEnv.erase("ANTHROPIC_MODEL");
        if (gatewayEnv.empty()) updated.erase("env");
        auto picker = updated.find("modelPicker");
        if (picker != updated.end() && picker->is_object()) {
            auto options = picker->find("options");
            if (options != picker->end() && options->is_array()) {
                options->erase(std::remove_if(options->begin(), options->end(), isManagedModelOption), options->end());
            }
        }
        updateConfiguration(settings, settingsText, updated.dump(2) + "\n");
        return true;
    }
    if (env->value("ANTHROPIC_MODEL", std::string{}) != config.model) return false;
    if (!config.chosenModels.empty()) {
        auto& picker = updated["modelPicker"];
        if (picker.is_null()) picker = Json::object();
        if (!picker.is_object()) throw UserError(L"Claude Code 的模型菜单设置格式有误。");
        auto& options = picker["options"];
        if (options.is_null()) options = Json::array();
        if (!options.is_array()) throw UserError(L"Claude Code 的模型菜单设置格式有误。");
        options.erase(std::remove_if(options.begin(), options.end(), isManagedModelOption), options.end());
        const auto source = utf8(productName);
        for (const auto& model : config.chosenModels) {
            const auto found = std::find_if(options.begin(), options.end(), [&](const Json& option) {
                return option.is_object() && option.contains("model") && option.at("model") == model;
            });
            if (found == options.end()) options.push_back(Json{{"model", model}, {"description", source}});
        }
    }
    const auto before = fs::exists(global) ? std::optional(readFile(global, configLimit)) : std::nullopt;
    auto data = before && !trim(*before).empty() ? parseObject(*before) : Json::object();
    const bool onboarded = data.contains("hasCompletedOnboarding") && data.at("hasCompletedOnboarding") == true;
    if (onboarded && updated == loaded) return true;
    if (action != GatewayAction::Apply || readJson(settings) != loaded ||
        (before ? !fs::exists(global) || readFile(global, configLimit) != *before : fs::exists(global))) return false;
    if (!onboarded) {
        data["hasCompletedOnboarding"] = true;
        writeFileAtomic(global, data.dump(2) + "\n");
    }
    if (updated != loaded) writeFileAtomic(settings, updated.dump(2) + "\n");
    return true;
}

std::string yamlScalar(std::string_view value) {
    value = trim(value);
    if (value.starts_with('"') || value.starts_with('\'')) return tomlString(value);
    if (const auto comment = value.find(" #"); comment != value.npos) value = trim(value.substr(0, comment));
    return std::string(value);
}

bool deepSeekGateway(const fs::path& home, const fs::path& patch, const GatewayConfig& config, GatewayAction action,
                     std::vector<std::string>* removedCredentials = nullptr) {
    if (!fs::exists(patch)) return false;
    const auto credentialMatches = [&](std::string_view reference) {
        if (!reference.starts_with("CC_SWITCH_DSH_")) return false;
        const auto file = home / L".credentials.yaml";
        if (!fs::exists(file)) return false;
        std::istringstream input(readFile(file, configLimit));
        std::string line;
        while (std::getline(input, line)) {
            const auto split = line.find(':');
            if (split != line.npos && yamlScalar(std::string_view(line).substr(0, split)) == reference &&
                yamlScalar(std::string_view(line).substr(split + 1)) == config.key) return true;
        }
        return false;
    };

    // CC Switch emits block-style YAML for the provider and its model sequence.
    const auto before = readFile(patch, configLimit);
    std::istringstream input(before);
    std::vector<std::string> lines;
    for (std::string line; std::getline(input, line);) lines.push_back(std::move(line));
    const auto ignored = [&](std::size_t row) { return trim(lines[row]).empty() || trim(lines[row]).starts_with('#'); };
    const auto indentation = [&](std::size_t row) { return lines[row].find_first_not_of(' '); };
    for (std::size_t index = 0; index < lines.size(); ++index) {
        const auto base = trim(lines[index]);
        if (!base.starts_with("baseURL:") || yamlScalar(base.substr(8)) != config.baseUrl) continue;
        const auto indent = indentation(index);
        auto start = index;
        while (start && (ignored(start - 1) || indentation(start - 1) >= indent)) --start;
        auto end = index + 1;
        while (end < lines.size() && (ignored(end) || indentation(end) >= indent)) ++end;
        bool key = false, owned = false;
        std::string credential;
        std::size_t modelsAt = end;
        for (auto row = start; row < end; ++row) {
            if (indentation(row) != indent) continue;
            const auto field = trim(lines[row]);
            if (field == "models:") modelsAt = row;
            if (field.starts_with("displayName:") && isManagedProviderName(yamlScalar(field.substr(12)))) owned = true;
            if (field.starts_with("apiKey:") && yamlScalar(field.substr(7)) == config.key) key = true;
            if (field.starts_with("apiKeyEnv:")) {
                const auto reference = yamlScalar(field.substr(10));
                if (credentialMatches(reference)) {
                    key = true;
                    credential = reference;
                }
            }
        }
        if (action == GatewayAction::Remove) {
            if (!key || !owned || !start) continue;
            const auto header = start - 1;
            const auto headerText = trim(lines[header]);
            if (!headerText.ends_with(':') || headerText.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789-:") !=
                headerText.npos) continue;
            auto parent = header;
            while (parent && (ignored(parent - 1) || indentation(parent - 1) >= indentation(header))) --parent;
            if (!parent || trim(lines[parent - 1]) != "providers:") continue;
            const auto firstProvider = std::all_of(lines.begin() + parent, lines.begin() + header, [](const auto& line) {
                return trim(line).empty() || trim(line).starts_with('#');
            });
            const auto lastProvider = end == lines.size() || indentation(end) < indentation(header);
            while (end > start && ignored(end - 1)) --end;
            std::string after;
            for (std::size_t row = 0; row < lines.size(); ++row) {
                if (row == parent - 1 && firstProvider && lastProvider) {
                    after += lines[row].substr(0, indentation(row)) + "providers: {}";
                    if (lines[row].ends_with('\r')) after += '\r';
                    after += '\n';
                } else if (row < header || row >= end) {
                    after += lines[row] + '\n';
                }
            }
            updateConfiguration(patch, before, after);
            if (removedCredentials && !credential.empty()) removedCredentials->push_back(credential);
            return true;
        }
        if (!key || modelsAt == end) continue;
        auto first = modelsAt + 1;
        while (first < end && ignored(first)) ++first;
        if (first == end || !trim(lines[first]).starts_with("- id:")) continue;
        const auto listIndent = indentation(first);
        std::vector<std::pair<std::string, std::size_t>> models;
        auto last = first;
        for (; last < end; ++last) {
            if (ignored(last)) continue;
            const auto field = trim(lines[last]);
            if (indentation(last) == listIndent && field.starts_with("- id:")) {
                models.emplace_back(yamlScalar(field.substr(5)), last);
            } else if (indentation(last) <= listIndent) {
                break;
            }
        }
        while (last > first && ignored(last - 1)) --last;
        const auto find = [&](std::string_view name) {
            return std::find_if(models.begin(), models.end(), [&](const auto& entry) { return entry.first == name; });
        };
        if (find(config.model) == models.end()) continue;
        if (config.chosenModels.empty() || std::equal(config.chosenModels.begin(), config.chosenModels.end(),
                models.begin(), models.end(), [](const auto& model, const auto& entry) { return model == entry.first; })) return true;
        if (action != GatewayAction::Apply || !owned || readFile(patch, configLimit) != before) continue;

        const bool crlf = before.find("\r\n") != before.npos;
        const std::string spaces(listIndent, ' '), carriage = crlf ? "\r" : "";
        std::string after;
        for (std::size_t row = 0; row < first; ++row) after += lines[row] + '\n';
        for (const auto& model : config.chosenModels) {
            const auto existing = find(model);
            if (existing == models.end()) {
                const auto name = Json(model).dump();
                after += spaces + "- id: " + name + carriage + '\n' + spaces + "  name: " + name + carriage + '\n';
            } else {
                const auto next = std::next(existing) == models.end() ? last : std::next(existing)->second;
                for (auto row = existing->second; row < next; ++row) after += lines[row] + '\n';
            }
        }
        for (auto row = last; row < lines.size(); ++row) after += lines[row] + '\n';
        writeFileAtomic(patch, after);
        return true;
    }
    return false;
}

fs::path deepSeekPatch(const fs::path& home, const wchar_t* profile = L"desktop") {
    return home / L"profiles" / profile / L"cordis.patch.yml";
}

void removeDeepSeekGateway(const fs::path& home, const GatewayConfig& config) {
    std::vector<std::string> references;
    for (const auto profile : {L"desktop", L"web", L"headless", L"acp"}) {
        const auto patch = deepSeekPatch(home, profile);
        while (deepSeekGateway(home, patch, config, GatewayAction::Remove, &references)) {}
    }
    if (references.empty()) return;
    for (const auto& profile : fs::directory_iterator(home / L"profiles")) {
        const auto patch = profile.path() / L"cordis.patch.yml";
        if (!fs::exists(patch)) continue;
        const auto contents = readFile(patch, configLimit);
        std::erase_if(references, [&](const auto& key) { return contents.find(key) != contents.npos; });
    }
    const auto file = home / L".credentials.yaml";
    if (references.empty() || !fs::exists(file)) return;
    const auto before = readFile(file, configLimit);
    std::istringstream input(before);
    std::string after, line;
    std::size_t refsAt = std::string::npos;
    bool inRefs = false, refsHasEntries = false, removed = false;
    while (std::getline(input, line)) {
        const auto clean = trim(line);
        if (clean == "refs:" && line.front() == 'r') {
            refsAt = after.size() + clean.size();
            inRefs = true;
        } else if (!clean.empty() && !clean.starts_with('#') && line.front() != ' ') {
            inRefs = false;
        }
        const auto split = line.find(':');
        if (split != line.npos && yamlScalar(std::string_view(line).substr(split + 1)) == config.key &&
            std::find(references.begin(), references.end(), yamlScalar(std::string_view(line).substr(0, split))) !=
                references.end()) {
            removed = true;
        } else {
            if (inRefs && !clean.empty() && !clean.starts_with('#') && line.front() == ' ') refsHasEntries = true;
            after += line + '\n';
        }
    }
    if (removed && refsAt != std::string::npos && !refsHasEntries) after.insert(refsAt, " {}");
    if (removed) updateConfiguration(file, before, after);
}

} // namespace

std::wstring importLink(Tool tool, const GatewayConfig& config, bool enableAfterImport) {
    if (usesLocalModelFile(tool) || tool == Tool::Switch) throw UserError(L"当前应用使用独立配置方式。");
    if (tool == Tool::Claude && !isClaudeDesktopModel(config.model)) {
        throw UserError(L"Claude Desktop 直连需要网关提供受支持的 Claude 模型 ID。");
    }
    const auto app = tool == Tool::ClaudeCode ? "claude" : toolInfo(tool).id;
    const auto link = "ccswitch://v1/import?resource=provider&app=" + std::string(app) +
        "&name=" + urlencode(utf8(productName)) + "&endpoint=" + urlencode(config.baseUrl) +
        "&apiKey=" + urlencode(config.key) + "&model=" + urlencode(config.model) +
        "&apiFormat=" + urlencode(config.protocol) + (enableAfterImport ? "&enabled=true" : "&enabled=false");
    if (link.size() > 16000) throw UserError(L"所获配置太长，无法交给 CC Switch。");
    return wide(link);
}

bool codexImportNeedsLoginProtection() {
    if (!fs::exists(homeWithOverride(L"CODEX_HOME", L".codex") / L"auth.json")) return false;
    const auto settings = userHome() / L".cc-switch" / L"settings.json";
    if (fs::exists(settings)) {
        try {
            return !readJson(settings).value("preserve_codex_official_auth_on_switch", false);
        } catch (const std::exception&) {
            return true;
        }
    }
    return true;
}

bool configurationMatches(Tool tool, const GatewayConfig& config) {
    try {
        switch (tool) {
        case Tool::Codex:
            return codexGateway(homeWithOverride(L"CODEX_HOME", L".codex") / L"config.toml", config, GatewayAction::Inspect);
        case Tool::Claude:
            return claudeDesktopGateway(localAppData(), config, GatewayAction::Inspect);
        case Tool::ClaudeCode:
            return claudeCodeGateway(claudeCodeSettings(), claudeCodeGlobalConfig(), config, GatewayAction::Inspect);
        case Tool::DeepSeek: {
            const auto home = homeWithOverride(L"DSH_HOME", L".dsh");
            return deepSeekGateway(home, deepSeekPatch(home), config, GatewayAction::Inspect);
        }
        case Tool::CodeBuddy:
        case Tool::WorkBuddy: {
            const auto path = localModelsFile(tool);
            if (!fs::exists(path)) return false;
            const auto json = readJson(path);
            const auto models = json.find("models");
            if (models == json.end() || !models->is_array()) return false;
            const auto selection = config.selectedModels();
            const auto url = inferenceUrl(config);
            return !selection.empty() && std::all_of(selection.begin(), selection.end(), [&](const std::string& model) {
                const auto found = findModel(*models, model);
                return found != models->end() && found->value("url", std::string{}) == url &&
                       found->value("apiKey", std::string{}) == config.key;
            });
        }
        case Tool::Switch: return false;
        }
    } catch (const std::exception&) {
        return false;
    }
    return false;
}

bool finalizeClaudeDesktopGateway(const fs::path& local, const GatewayConfig& config) {
    return claudeDesktopGateway(local, config, GatewayAction::Apply);
}

bool finalizeClaudeCodeGateway(const fs::path& settings, const fs::path& global, const GatewayConfig& config) {
    return claudeCodeGateway(settings, global, config, GatewayAction::Apply);
}

bool finalizeGatewayConfiguration(Tool tool, const GatewayConfig& config) {
    switch (tool) {
    case Tool::Codex:
        return codexGateway(homeWithOverride(L"CODEX_HOME", L".codex") / L"config.toml", config, GatewayAction::Apply);
    case Tool::Claude: return finalizeClaudeDesktopGateway(localAppData(), config);
    case Tool::ClaudeCode: return finalizeClaudeCodeGateway(claudeCodeSettings(), claudeCodeGlobalConfig(), config);
    case Tool::DeepSeek: {
        const auto home = homeWithOverride(L"DSH_HOME", L".dsh");
        return deepSeekGateway(home, deepSeekPatch(home), config, GatewayAction::Apply);
    }
    default: return false;
    }
}

void removeUninstalledConfiguration(Tool tool, const fs::path& storage) {
    if (tool == Tool::Switch) return;
    std::exception_ptr liveConfigError;
    try {
        if (usesLocalModelFile(tool)) {
            if (hasLocalModelsBackup(tool, storage)) restoreLocalModels(tool, localModelsFile(tool), storage);
        } else if (const auto config = loadConfiguration(tool, storage)) {
            switch (tool) {
            case Tool::Codex:
                codexGateway(homeWithOverride(L"CODEX_HOME", L".codex") / L"config.toml", *config, GatewayAction::Remove);
                break;
            case Tool::Claude:
                claudeDesktopGateway(localAppData(), *config, GatewayAction::Remove);
                break;
            case Tool::ClaudeCode:
                claudeCodeGateway(claudeCodeSettings(), claudeCodeGlobalConfig(), *config, GatewayAction::Remove);
                break;
            case Tool::DeepSeek:
                removeDeepSeekGateway(homeWithOverride(L"DSH_HOME", L".dsh"), *config);
                break;
            default: break;
            }
        }
    } catch (...) {
        liveConfigError = std::current_exception();
    }
    removeSavedConfiguration(tool, storage);
    if (liveConfigError) std::rethrow_exception(liveConfigError);
}

void prepareClaudeDeployment(const fs::path& local) {
    if (local.empty()) throw UserError(L"无法定位当前用户的本地配置目录。");
    struct Edit {
        fs::path path;
        std::optional<std::string> before;
        std::string after;
    };
    const auto prepare = [&](const wchar_t* directory) -> std::optional<Edit> {
        Edit edit{local / directory / L"claude_desktop_config.json", {}, {}};
        if (fs::exists(edit.path)) edit.before = readFile(edit.path, configLimit);
        auto config = edit.before ? parseObject(*edit.before) : Json::object();
        if (config.contains("deploymentMode") && config.at("deploymentMode") == "3p") return {};
        config["deploymentMode"] = "3p";
        edit.after = config.dump(2) + "\n";
        return edit;
    };

    // Claude and CC Switch keep the mode in both local settings files.
    const auto thirdParty = prepare(L"Claude-3p");
    const auto standard = prepare(L"Claude");
    if (thirdParty) writeFileAtomic(thirdParty->path, thirdParty->after);
    try {
        if (standard) writeFileAtomic(standard->path, standard->after);
    } catch (...) {
        if (thirdParty) {
            try {
                if (readFile(thirdParty->path, configLimit) == thirdParty->after) {
                    if (thirdParty->before) writeFileAtomic(thirdParty->path, *thirdParty->before);
                    else fs::remove(thirdParty->path);
                }
            } catch (...) {
                // Keep the original error so the user can retry the setup.
            }
        }
        throw;
    }
}

fs::path localModelsFile(Tool tool) {
    if (tool == Tool::WorkBuddy) {
        auto directory = homeWithOverride(L"WORKBUDDY_CONFIG_DIR", L".workbuddy");
        if (directory.filename().empty()) directory = directory.parent_path();
        if (CompareStringOrdinal(directory.filename().c_str(), -1, L".workbuddy-ai", -1, TRUE) == CSTR_EQUAL) {
            directory = userHome() / L".workbuddy";
        }
        return directory / L"models.json";
    }
    return userHome() / L".codebuddy" / L"models.json";
}

bool hasLocalModelsBackup(Tool tool, const fs::path& storage) {
    std::error_code ignored;
    return fs::is_regular_file(backupPath(tool, storage), ignored);
}

void applyLocalModels(Tool tool, const GatewayConfig& config, const fs::path& models, const fs::path& storage) {
    const bool workBuddy = tool == Tool::WorkBuddy;
    const auto beforeEdit = fs::exists(models) ? std::optional(readFile(models, configLimit)) : std::nullopt;
    auto data = beforeEdit && (!workBuddy || !trim(*beforeEdit).empty()) ? parseObject(*beforeEdit) : Json::object();
    const auto backup = backupPath(tool, storage);
    const auto previous = hasLocalModelsBackup(tool, storage) ? loadBackup(backup) : Json{};
    if (!previous.is_null()) restoreRecord(data, previous);

    const bool hadList = data.contains("models");
    auto& list = data["models"];
    if (list.is_null()) list = Json::array();
    if (!list.is_array()) throw UserError(L"现有模型列表格式有误。");
    const auto selection = config.selectedModels();
    if (selection.empty()) throw UserError(L"请至少选择一个模型。");
    const auto visible = data.find("availableModels");
    if (visible != data.end() && !visible->is_array()) throw UserError(L"现有模型筛选格式有误。");
    const bool hasAllowList = visible != data.end() && (!workBuddy || !visible->empty());
    const auto url = inferenceUrl(config);
    auto changes = Json::array();
    for (const auto& model : selection) {
        const auto position = findModel(list, model);
        if (position != list.end() && std::find_if(std::next(position), list.end(), [&](const Json& entry) {
            const auto id = entry.find("id");
            return id != entry.end() && *id == model;
        }) != list.end()) {
            throw UserError(L"当前工具已有多个同名模型，请先检查现有配置。");
        }
        if (workBuddy && position != list.end()) {
            if (position->value("url", std::string{}) != url || position->value("apiKey", std::string{}) != config.key) {
                throw UserError(L"WorkBuddy 已有同名模型，请先在 WorkBuddy 中检查该模型。");
            }
            if (hasAllowList && std::find(visible->begin(), visible->end(), Json(model)) == visible->end()) {
                visible->push_back(model);
                changes.push_back(Json{{"id", model}, {"before", *position}, {"after", *position}, {"added_available", true}});
            }
            continue;
        }
        const auto before = position == list.end() ? Json{} : *position;
        auto newModel = before.is_object() ? before : Json::object();
        newModel.update(Json{{"id", model}, {"name", model}, {"vendor", "OpenAI"},
                             {"url", url}, {"apiKey", config.key}, {"supportsToolCall", true}});
        if (position == list.end()) list.push_back(newModel);
        else *position = newModel;

        const bool added = hasAllowList && std::find(visible->begin(), visible->end(), Json(model)) == visible->end();
        if (added) visible->push_back(model);
        changes.push_back(Json{{"id", model}, {"before", before}, {"after", newModel}, {"added_available", added}});
    }
    if (changes.empty() && previous.is_null()) return;
    const Json record{{"changes", std::move(changes)}, {"had_models", hadList}};
    writeRecord(backup, record);
    try {
        const auto updated = data.dump(2) + "\n";
        if (beforeEdit) updateConfiguration(models, *beforeEdit, updated);
        else {
            if (fs::exists(models)) throw UserError(L"模型配置文件已被其他程序创建，请重新检测。");
            writeFileAtomic(models, updated);
        }
    } catch (...) {
        if (!previous.is_null()) writeRecord(backup, previous);
        else {
            std::error_code ignored;
            fs::remove(backup, ignored);
        }
        throw;
    }
}

void restoreLocalModels(Tool tool, const fs::path& models, const fs::path& storage) {
    if (!hasLocalModelsBackup(tool, storage)) throw UserError(L"没有可恢复的模型配置。");
    const auto backup = backupPath(tool, storage);
    if (fs::exists(models)) {
        const auto before = readFile(models, configLimit);
        auto data = parseObject(before);
        restoreRecord(data, loadBackup(backup));
        updateConfiguration(models, before, data.dump(2) + "\n");
    }
    fs::remove(backup);
}

} // namespace ai
