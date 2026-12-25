#include "configuration.hpp"

#include <nlohmann/json.hpp>

#include <iostream>

namespace {

using namespace ai;
using Json = nlohmann::json;

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

void rejects(const auto& action, const char* message) {
    try {
        action();
    } catch (const UserError&) {
        return;
    }
    throw std::runtime_error(message);
}

struct TestFolder {
    fs::path path = uniqueChild(fs::temp_directory_path(), L"AiAccessTests-");
    TestFolder() {
        if (!fs::create_directory(path)) throw std::runtime_error("Could not create test directory");
    }
    ~TestFolder() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
};

constexpr auto mockKey = "test-key+test&value=?";

std::string payload(std::string_view protocol, std::string_view address, std::string_view model,
                    std::string_view key = mockKey) {
    return Json{{"base_url", address}, {"api_key", key}, {"model", model}, {"protocol", protocol}}.dump();
}

void testGatewayContract() {
    const auto codex = parseGatewayConfig(Tool::Codex, payload("openai_responses", "https://example.invalid/", "gpt-test"));
    require(codex.baseUrl == "https://example.invalid/v1", "Responses base was not normalized");
    require(inferenceUrl(codex) == "https://example.invalid/v1/responses", "Responses path differs");
    require(codex.apiAddress() == "https://example.invalid/v1" && codex.key == mockKey,
            "Gateway configuration did not preserve the address and Key");

    const auto claude = parseGatewayConfig(Tool::Claude,
        payload("anthropic", "https://example.invalid/anthropic/v1/messages", "claude-sonnet-test"));
    require(claude.baseUrl == "https://example.invalid/anthropic", "Anthropic base was not normalized");
    require(inferenceUrl(claude) == "https://example.invalid/anthropic/v1/messages", "Messages path differs");
    const auto url = utf8(importLink(Tool::Claude, claude, false));
    require(url.find("app=claude-desktop&name=AIgnition&") != url.npos, "Claude Desktop target or provider name differs");
    require(url.find("apiKey=test-key%2Btest%26value%3D%3F") != url.npos, "Deep link escaping differs");
    require(url.ends_with("&enabled=false"), "Deep link must preserve the user choice");

    rejects([&] { parseGatewayConfig(Tool::Codex, payload("openai_chat", "https://example.invalid", "m")); },
            "Unsupported desktop protocol was accepted");
    rejects([&] { parseGatewayConfig(Tool::Codex, payload("openai_responses", "http://example.invalid", "m")); },
            "Plain HTTP endpoint was accepted");
    rejects([&] { parseGatewayConfig(Tool::Codex, payload("openai_responses", "https://a:b@example.invalid", "m")); },
            "URL credentials were accepted");
    rejects([&] { parseGatewayConfig(Tool::Codex, payload("openai_responses", "https://example.invalid", "m", "bad\r\nX: value")); },
            "Header control characters were accepted");
    const auto expired = parseGatewayConfig(Tool::DeepSeek,
        R"({"base_url":"https://example.invalid","api_key":"fake","protocol":"openai_chat","model":"m","expires_at":1})");
    require(expired.expired(), "Past expiry was not detected");
}

void testVault(const fs::path& folder) {
    const auto config = parseGatewayConfig(Tool::CodeBuddy,
        payload("openai_chat", "https://example.invalid/v1/chat/completions", "desk-model"));
    saveConfiguration(Tool::CodeBuddy, config, folder);
    const auto raw = readFile(folder / L"codebuddy-ide.json", 1024 * 1024);
    require(raw.find(mockKey) == raw.npos, "The assistant cache contains a plaintext API Key");
    require(raw.find("https://example.invalid/v1") != raw.npos, "The API address is not readable");
    require(loadConfiguration(Tool::CodeBuddy, folder)->key == mockKey, "DPAPI round trip failed");
    require(!loadConfiguration(Tool::Claude, folder), "Credentials were shared across desktop tools");
    rejects([] { unprotect("deadbeef"); }, "Damaged credential unexpectedly decrypted");

    require(!loadRememberedActivation(folder), "An activation was restored before it was saved");
    RememberedActivation remembered{L"test-activation-激活-123"};
    remembered.acquiredForTool[static_cast<unsigned>(Tool::Codex)] = true;
    remembered.acquiredForTool[static_cast<unsigned>(Tool::Claude)] = true;
    saveRememberedActivation(remembered, folder);
    const auto activationFile = folder / L"activation-code.dat";
    const auto encrypted = readFile(activationFile, 65536);
    require(encrypted.find("test-activation") == encrypted.npos, "Activation code was stored in plaintext");
    const auto loaded = loadRememberedActivation(folder);
    require(loaded && loaded->code == remembered.code && loaded->acquiredForTool == remembered.acquiredForTool,
            "Activation code and associated tools did not survive DPAPI storage");
    writeFileAtomic(activationFile, "deadbeef");
    rejects([&] { loadRememberedActivation(folder); }, "Damaged activation record was accepted");
    saveRememberedActivation(remembered, folder);
    require(loadRememberedActivation(folder)->code == remembered.code, "Could not replace a damaged activation record");
}

void testDesktopConfigurationDetection(const fs::path& folder) {
    const auto previousCodex = environment(L"CODEX_HOME");
    const auto previousDeepSeek = environment(L"DSH_HOME");
    const auto codex = folder / L"Codex";
    const auto dsh = folder / L"DeepSeek";
    struct RestoreEnvironment {
        std::wstring codex;
        std::wstring deepSeek;
        ~RestoreEnvironment() {
            SetEnvironmentVariableW(L"CODEX_HOME", codex.empty() ? nullptr : codex.c_str());
            SetEnvironmentVariableW(L"DSH_HOME", deepSeek.empty() ? nullptr : deepSeek.c_str());
        }
    } restore{previousCodex, previousDeepSeek};
    require(SetEnvironmentVariableW(L"CODEX_HOME", codex.c_str()) &&
            SetEnvironmentVariableW(L"DSH_HOME", dsh.c_str()), "Could not isolate desktop profiles");

    const auto codexConfig = parseGatewayConfig(Tool::Codex,
        payload("openai_responses", "https://example.invalid/v1", "desk-model"));
    const std::string before =
        "model_provider = \"custom\"\nmodel = 'desk-model'\n[model_providers.custom]\n"
        "base_url = \"https://example.invalid/v1\"\nexperimental_bearer_token = \"";
    writeFileAtomic(codex / L"config.toml", before + mockKey + "\" # token\n");
    require(configurationMatches(Tool::Codex, codexConfig), "Active Codex provider could not be detected");
    auto codexSelection = codexConfig;
    codexSelection.chosenModels = {"desk-model", "second", "third", "fourth", "fifth", "sixth"};
    require(finalizeGatewayConfiguration(Tool::Codex, codexSelection) && configurationMatches(Tool::Codex, codexSelection),
            "Codex did not apply the complete model list");
    const auto catalog = Json::parse(readFile(codex / L"ai-access-model-catalog.json", 65536));
    require(catalog["models"].size() == 6 && catalog["models"][5]["slug"] == "sixth",
            "Codex catalog dropped a checked model");
    writeFileAtomic(codex / L"config.toml", before + "replacement\"\n");
    require(!configurationMatches(Tool::Codex, codexConfig), "Old Codex credentials appeared configured");
    const auto accounts = R"({"OPENAI_API_KEY":"other-key","tokens":{"account_id":"local-account"}})";
    writeFileAtomic(codex / L"auth.json", accounts);
    writeFileAtomic(codex / L"config.toml", before + mockKey + "\"\nname = 'AI 接入助手'\n"
                    "[model_providers.another]\nbase_url = 'https://another.invalid/v1'\n"
                    "[projects.'other-project']\ntrust_level = 'trusted'\n");
    require(finalizeGatewayConfiguration(Tool::Codex, codexSelection), "Could not prepare Codex uninstall fixture");
    const auto vault = folder / L"uninstall-vault";
    saveConfiguration(Tool::Codex, codexSelection, vault);

    const auto deepSeekConfig = parseGatewayConfig(Tool::DeepSeek,
        payload("openai_chat", "https://example.invalid/v1", "desk-model"));
    const auto patch = dsh / L"profiles" / L"desktop" / L"cordis.patch.yml";
    const std::string profiles =
        "- id: llm-pi-ai\n  config:\n    providers:\n      gateway:\n"
        "        displayName: AI 接入助手\n        baseURL: https://example.invalid/v1\n        apiKeyEnv: CC_SWITCH_DSH_GATEWAY\n"
        "        models:\n        - id: desk-model\n      unrelated:\n        baseURL: https://untouched.invalid/v1\n";
    writeFileAtomic(patch, profiles);
    writeFileAtomic(dsh / L".credentials.yaml", std::string("refs:\n  CC_SWITCH_DSH_GATEWAY: '") + mockKey + "'\n");
    require(configurationMatches(Tool::DeepSeek, deepSeekConfig), "Desktop DeepSeek provider could not be detected");
    auto deepSeekSelection = deepSeekConfig;
    deepSeekSelection.chosenModels = codexSelection.chosenModels;
    require(finalizeGatewayConfiguration(Tool::DeepSeek, deepSeekSelection) && configurationMatches(Tool::DeepSeek, deepSeekSelection),
            "DeepSeek did not apply the complete model list");
    require(readFile(patch, 16384).find("      unrelated:\n        baseURL: https://untouched.invalid/v1\n") != std::string::npos,
            "Applying the DeepSeek model list altered another provider");
    writeFileAtomic(dsh / L".credentials.yaml", std::string("refs:\n  CC_SWITCH_DSH_OTHER: '") + mockKey + "'\n");
    require(!configurationMatches(Tool::DeepSeek, deepSeekConfig), "Credential from another provider was accepted");
    const auto credentials = dsh / L".credentials.yaml";
    const auto credentialPrefix = std::string("refs:\n  CC_SWITCH_DSH_GATEWAY: '") + mockKey + "'\n";
    writeFileAtomic(credentials, credentialPrefix + "  UNRELATED_KEY: 'other-key'\n");
    const auto web = dsh / L"profiles" / L"web" / L"cordis.patch.yml";
    writeFileAtomic(web, profiles.substr(0, profiles.find("      unrelated:")));
    saveConfiguration(Tool::DeepSeek, deepSeekSelection, vault);

    removeUninstalledConfiguration(Tool::Codex, vault);
    const auto codexAfter = readFile(codex / L"config.toml", 8192);
    require(codexAfter.find("model_providers.custom") == codexAfter.npos && codexAfter.find(mockKey) == codexAfter.npos &&
            codexAfter.find("model_providers.another") != codexAfter.npos && codexAfter.find("other-project") != codexAfter.npos &&
            readFile(codex / L"auth.json", 4096) == accounts &&
            !fs::exists(codex / L"ai-access-model-catalog.json"), "Codex uninstall removed unrelated configuration or left its gateway");
    require(!loadConfiguration(Tool::Codex, vault) && loadConfiguration(Tool::DeepSeek, vault).has_value(),
            "Uninstall affected the wrong saved configuration");

    removeUninstalledConfiguration(Tool::DeepSeek, vault);
    removeUninstalledConfiguration(Tool::DeepSeek, vault);
    const auto dshAfter = readFile(patch, 16384);
    require(dshAfter.find("gateway:") == dshAfter.npos && dshAfter.find("unrelated:") != dshAfter.npos &&
            readFile(web, 16384).find("providers: {}") != std::string::npos &&
            readFile(credentials, 16384) == "refs:\n  UNRELATED_KEY: 'other-key'\n" &&
            !loadConfiguration(Tool::DeepSeek, vault), "DeepSeek uninstall left its gateway or removed unrelated configuration");
}

void testCodeBuddyRestore(const fs::path& folder) {
    const auto models = folder / L"CodeBuddy" / L"models.json";
    const auto backup = folder / L"Backups";
    const auto load = [&] { return Json::parse(readFile(models, 1024 * 1024)); };
    const Json original = Json::parse(R"({
      "theme": "original",
      "models": [{"id":"other","url":"https://old.invalid/v1/chat/completions"}],
      "availableModels": ["other"]
    })");
    writeFileAtomic(models, original.dump());
    auto config = parseGatewayConfig(Tool::CodeBuddy, payload("openai_chat", "https://example.invalid/v1", "desk-model"));
    applyLocalModels(Tool::CodeBuddy, config, models, backup);
    auto applied = load();
    require(applied.at("models").size() == 2 && applied.at("models")[0] == original.at("models")[0],
            "Applying configuration changed an unrelated model");
    require(applied.at("availableModels") == Json::array({"other", "desk-model"}), "Model was not added to the picker");
    const auto restoreData = readFile(backup / L"codebuddy-models.backup", 1024 * 1024);
    require(restoreData.find(mockKey) == restoreData.npos, "Restore record was not encrypted");

    config.key = "replacement-test-key";
    applyLocalModels(Tool::CodeBuddy, config, models, backup);
    applied = load();
    require(applied.at("models").size() == 2 && applied.at("models")[1].at("apiKey") == config.key,
            "Reconfiguration created a duplicate model");
    applied["unrelated-edit"] = true;
    writeFileAtomic(models, applied.dump());
    restoreLocalModels(Tool::CodeBuddy, models, backup);
    auto expected = original;
    expected["unrelated-edit"] = true;
    require(load() == expected, "Restore discarded unrelated settings");
    require(!hasLocalModelsBackup(Tool::CodeBuddy, backup), "Restore record persisted after restoring");

    config.chosenModels = {config.model, "two", "three", "four", "five", "six"};
    applyLocalModels(Tool::CodeBuddy, config, models, backup);
    require(load()["availableModels"].size() == 7 && load()["availableModels"][6] == "six",
            "CodeBuddy did not add all six models");
    config.chosenModels = {config.model, "six"};
    applyLocalModels(Tool::CodeBuddy, config, models, backup);
    require(load()["availableModels"] == Json::array({"other", "desk-model", "six"}),
            "CodeBuddy kept a previously selected model after it was deselected");
    restoreLocalModels(Tool::CodeBuddy, models, backup);
    require(load() == expected, "CodeBuddy did not restore all model changes");
    config.chosenModels.clear();

    applyLocalModels(Tool::CodeBuddy, config, models, backup);
    applied = load();
    applied.at("models")[1]["url"] = "https://changed.invalid/v1/chat/completions";
    writeFileAtomic(models, applied.dump());
    rejects([&] { restoreLocalModels(Tool::CodeBuddy, models, backup); }, "Restore overwrote a model edited outside the assistant");
    require(load() == applied, "A conflicted restore changed the file");
}

void testClaudeDeployment(const fs::path& folder) {
    const auto local = folder / L"ClaudeAppData";
    const auto standard = local / L"Claude" / L"claude_desktop_config.json";
    const auto thirdParty = local / L"Claude-3p" / L"claude_desktop_config.json";
    const auto profile = thirdParty.parent_path() / L"configLibrary" / L"_meta.json";
    const std::string original = R"({"deploymentMode":"1p","preferences":{"language":"zh-CN"}})";
    const std::string activeProfile = R"({"appliedId":"existing-profile"})";
    writeFileAtomic(standard, original);
    writeFileAtomic(profile, activeProfile);
    const auto read = [](const fs::path& path) { return readFile(path, 4096); };

    const auto lock = CreateFileW(standard.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    require(lock != INVALID_HANDLE_VALUE, "Could not lock the Claude settings fixture");
    bool blocked = false;
    try {
        prepareClaudeDeployment(local);
    } catch (const UserError&) {
        blocked = true;
    } catch (...) {
        CloseHandle(lock);
        throw;
    }
    CloseHandle(lock);
    require(blocked && !fs::exists(thirdParty) && read(standard) == original,
            "A failed Claude settings write left a partial mode change");

    prepareClaudeDeployment(local);
    auto expected = Json::parse(original);
    expected["deploymentMode"] = "3p";
    require(Json::parse(read(standard)) == expected, "Claude setup discarded existing settings");
    require(Json::parse(read(thirdParty)) == Json{{"deploymentMode", "3p"}},
            "Claude setup did not create the 3P mode file");
    require(read(profile) == activeProfile, "Claude setup changed the selected gateway profile");

    const std::string alreadySet = R"({"deploymentMode":"3p","other":42})";
    writeFileAtomic(thirdParty, alreadySet);
    prepareClaudeDeployment(local);
    require(read(thirdParty) == alreadySet, "Claude setup rewrote a file already set to 3P");

    writeFileAtomic(standard, "[]");
    rejects([&] { prepareClaudeDeployment(local); }, "Claude setup accepted a malformed configuration");
    require(read(standard) == "[]" && read(thirdParty) == alreadySet,
            "Claude setup changed files after finding invalid settings");
}

void testClaudeDesktopGateway(const fs::path& folder) {
    const auto local = folder / L"DesktopGateway";
    const auto library = local / L"Claude-3p" / L"configLibrary";
    const auto meta = library / L"_meta.json";
    const auto path = library / L"target.json";
    const auto gateway = parseGatewayConfig(Tool::Claude,
        payload("anthropic", "https://gateway.invalid", "claude-sonnet-test"));
    Json profile{{"inferenceProvider", "gateway"}, {"inferenceGatewayBaseUrl", gateway.baseUrl},
                 {"inferenceGatewayApiKey", gateway.key}, {"inferenceModels", {gateway.model}},
                 {"disableDeploymentModeChooser", false}, {"managedMcpServers", Json::array()}};
    writeFileAtomic(path, profile.dump());
    require(!finalizeClaudeDesktopGateway(local, gateway), "A profile without an active selection was edited");
    writeFileAtomic(meta, R"({"appliedId":"other"})");
    require(!finalizeClaudeDesktopGateway(local, gateway), "An inactive gateway profile was edited");
    writeFileAtomic(meta, R"({"appliedId":"target"})");
    auto differentKey = gateway;
    differentKey.key = "different";
    require(!finalizeClaudeDesktopGateway(local, differentKey), "A different active gateway was edited");
    require(readFile(path, 4096) == profile.dump(), "A nonmatching profile was changed");

    require(finalizeClaudeDesktopGateway(local, gateway), "The matching gateway was not finalized");
    profile["disableDeploymentModeChooser"] = true;
    require(Json::parse(readFile(path, 4096)) == profile, "Finalizing did not preserve other profile settings");
    writeFileAtomic(path, profile.dump());
    require(finalizeClaudeDesktopGateway(local, gateway) && readFile(path, 4096) == profile.dump(),
            "An already finalized profile was rewritten");
    auto selection = gateway;
    selection.chosenModels = {gateway.model, "claude-opus-two", "claude-sonnet-three", "claude-haiku-four",
                              "claude-sonnet-five", "claude-opus-six"};
    require(finalizeClaudeDesktopGateway(local, selection) &&
            Json::parse(readFile(path, 4096))["inferenceModels"] == selection.chosenModels,
            "Claude Desktop limited the selected models");
    require(!fs::exists(local / L"Claude") && !fs::exists(library.parent_path() / L"claude_desktop_config.json"),
            "Finalizing the gateway unexpectedly modified install-time settings");
}

void testClaudeCodeGateway(const fs::path& folder) {
    const auto home = folder / L"CliHome";
    const auto settings = home / L".claude" / L"settings.json";
    const auto global = home / L".claude.json";
    const auto config = parseGatewayConfig(Tool::ClaudeCode,
        payload("anthropic", "https://gateway.invalid", "cli-model"));
    require(toolInfo(Tool::ClaudeCode).id == "claude-code", "Claude Code uses the wrong activation ID");
    require(utf8(importLink(Tool::ClaudeCode, config)).find("&app=claude&") != std::string::npos,
            "Claude Code import was not routed to the CLI");

    const Json env{{"ANTHROPIC_BASE_URL", config.baseUrl}, {"ANTHROPIC_AUTH_TOKEN", config.key},
                   {"ANTHROPIC_MODEL", config.model}};
    const auto body = Json{{"env", env}, {"language", "zh-CN"}}.dump();
    require(!finalizeClaudeCodeGateway(settings, global, config) && !fs::exists(global),
            "CLI onboarding changed before the gateway was applied");
    writeFileAtomic(settings, body);
    Json prior{{"hasCompletedOnboarding", false}, {"projects", {{"my-project", Json::object()}}}};
    writeFileAtomic(global, prior.dump());
    auto differentModel = config;
    differentModel.model = "other";
    require(!finalizeClaudeCodeGateway(settings, global, differentModel) && readFile(global, 4096) == prior.dump(),
            "CLI onboarding changed after a different gateway was applied");
    require(finalizeClaudeCodeGateway(settings, global, config), "CLI onboarding was not completed");
    prior["hasCompletedOnboarding"] = true;
    require(Json::parse(readFile(global, 4096)) == prior && readFile(settings, 4096) == body,
            "CLI onboarding discarded unrelated settings");
    writeFileAtomic(global, prior.dump());
    require(finalizeClaudeCodeGateway(settings, global, config) && readFile(global, 4096) == prior.dump(),
            "An already completed onboarding file was rewritten");
    auto selection = config;
    selection.chosenModels = {config.model, "two", "three", "four", "five", "six"};
    auto withLegacyPicker = Json::parse(body);
    withLegacyPicker["modelPicker"]["options"] = {{{"model", "old-model"}, {"description", "AI 接入助手"}}};
    writeFileAtomic(settings, withLegacyPicker.dump());
    require(finalizeClaudeCodeGateway(settings, global, selection), "Claude Code did not apply a model list");
    const auto updated = Json::parse(readFile(settings, 4096));
    require(updated["modelPicker"]["options"].size() == 6 && updated["modelPicker"]["options"][5]["model"] == "six" &&
            updated["modelPicker"]["options"][5]["description"] == "AIgnition" && updated["language"] == "zh-CN",
            "Claude Code lost a model or setting, or kept an outdated provider entry");
}

void testUninstallRoutes(const fs::path& folder) {
    const auto portable = folder / L"uninstall-routing";
    const auto switchExe = portable / L"cc-switch.exe";
    const auto marker = portable / L"portable.ini";
    const auto claudeExe = portable / L"claude.exe";
    writeFileAtomic(switchExe, "test executable");
    writeFileAtomic(claudeExe, "test executable");
    const Installation switchApp{portable, switchExe, {}, L"4.0.60"};
    const Installation cli{portable, claudeExe, {}, {}};
    const Installation store{portable, {}, L"Test.Package_123!App", {}};
    require(uninstallRoute(Tool::Codex, store, {}) == UninstallRoute::Windows,
            "Store apps must use Windows uninstall settings");
    require(uninstallRoute(Tool::Switch, switchApp, {}) == UninstallRoute::Windows,
            "CC Switch without a portable marker must use Windows uninstall settings");
    writeFileAtomic(marker, "portable marker");
    require(uninstallRoute(Tool::Switch, switchApp, {}) == UninstallRoute::PortableFile,
            "Portable CC Switch must offer to recycle its executable");
    require(uninstallRoute(Tool::ClaudeCode, cli, {}) == UninstallRoute::ExternalClaudeCode,
            "An external CLI must remain managed by its original installation method");
    require(uninstallRoute(Tool::ClaudeCode, cli, claudeExe) == UninstallRoute::PortableFile,
            "The assistant-managed CLI must offer to recycle its executable");
    require(readFile(marker, 64) == "portable marker" && fs::exists(switchExe) && fs::exists(claudeExe),
            "Checking an uninstall route changed a program file");
}

void testCodeBuddyInstallation(const fs::path& folder) {
    const auto directory = folder / L"workbuddy-installation";
    const auto current = directory / L"WorkBuddy Code CN.exe";
    const auto legacy = directory / L"CodeBuddy CN.exe";
    writeFileAtomic(legacy, "test executable");
    require(detectInstallation(Tool::CodeBuddy, directory).executable == legacy,
            "A previous CodeBuddy installation was not detected");
    writeFileAtomic(current, "test executable");
    require(detectInstallation(Tool::CodeBuddy, directory).executable == current &&
                detectExecutable(Tool::CodeBuddy, current).executable == current,
            "The official WorkBuddy Code CN executable was not detected");
}

void testWorkBuddy(const fs::path& folder) {
    const auto directory = folder / L"WorkBuddy";
    const auto launcher = directory / L"WorkBuddy.exe";
    const auto versioned = directory / L"versions" / L"5.1.7" / L"WorkBuddy-app.exe";
    const auto ide = directory / L"WorkBuddy Code CN.exe";
    for (const auto& executable : {launcher, versioned, ide}) writeFileAtomic(executable, "test executable");
    require(detectInstallation(Tool::WorkBuddy, directory).executable == launcher &&
            detectExecutable(Tool::WorkBuddy, versioned).path == directory,
            "WorkBuddy launcher or versioned installation root was not detected");
    require(!detectExecutable(Tool::CodeBuddy, launcher) && !detectExecutable(Tool::WorkBuddy, ide),
            "WorkBuddy and CodeBuddy IDE executables were confused");

    struct RestoreEnvironment {
        std::wstring previous = environment(L"WORKBUDDY_CONFIG_DIR");
        ~RestoreEnvironment() {
            SetEnvironmentVariableW(L"WORKBUDDY_CONFIG_DIR", previous.empty() ? nullptr : previous.c_str());
        }
    } restore;
    const auto international = folder / L".workbuddy-ai";
    require(SetEnvironmentVariableW(L"WORKBUDDY_CONFIG_DIR", international.c_str()) &&
            localModelsFile(Tool::WorkBuddy) == userHome() / L".workbuddy" / L"models.json",
            "The international profile replaced the domestic WorkBuddy profile");
    const auto profile = folder / L"workbuddy-profile";
    require(SetEnvironmentVariableW(L"WORKBUDDY_CONFIG_DIR", profile.c_str()), "Could not isolate the WorkBuddy profile");
    const auto models = localModelsFile(Tool::WorkBuddy);
    require(models == profile / L"models.json", "WorkBuddy profile override was ignored");
    const auto vault = folder / L"workbuddy-vault";
    const auto readModels = [&] { return Json::parse(readFile(models, 65536)); };
    const Json original = Json::parse(R"({"models":[{"id":"native","unchanged":true}],"availableModels":[]})");
    writeFileAtomic(models, original.dump());
    auto config = parseToolHubConfig(Tool::WorkBuddy,
        R"({"api":"https://gateway.invalid/v1","key":"test-credential","expires_at":"2030-01-01T00:00:00Z"})");
    config.chosenModels = listToolHubModels(Tool::WorkBuddy,
        R"({"data":[{"id":"a"},{"id":"b"},{"id":"c"},{"id":"d"},{"id":"e"}]})");
    require(config.protocol == "openai_chat" && config.chosenModels.size() == 5, "WorkBuddy filtered the ToolHub model list");
    config.model = config.chosenModels.front();
    applyLocalModels(Tool::WorkBuddy, config, models, vault);
    const auto configured = readModels();
    require(configurationMatches(Tool::WorkBuddy, config) && configured["models"].size() == 6 &&
            configured["models"][0] == original["models"][0] && configured["availableModels"].empty() &&
            configured["models"][5]["url"] == "https://gateway.invalid/v1/chat/completions",
            "WorkBuddy did not merge the full selection while preserving its native model and visibility settings");
    require(hasLocalModelsBackup(Tool::WorkBuddy, vault) && !hasLocalModelsBackup(Tool::CodeBuddy, vault),
            "WorkBuddy reused the CodeBuddy backup");
    saveConfiguration(Tool::WorkBuddy, config, vault);
    removeUninstalledConfiguration(Tool::WorkBuddy, vault);
    require(readModels() == original && !loadConfiguration(Tool::WorkBuddy, vault) && !hasLocalModelsBackup(Tool::WorkBuddy, vault),
            "WorkBuddy uninstall did not clear its saved gateway and owned model entries");

    auto conflict = original;
    conflict["models"].push_back(Json{{"id", "e"}, {"url", "https://native.invalid/v1/chat/completions"}});
    writeFileAtomic(models, conflict.dump());
    rejects([&] { applyLocalModels(Tool::WorkBuddy, config, models, vault); }, "An existing WorkBuddy model was overwritten");
    require(readModels() == conflict && !hasLocalModelsBackup(Tool::WorkBuddy, vault), "WorkBuddy wrote a partial configuration");
}

void testToolHubContract(const fs::path& folder) {
    const auto response = R"({"api":"https://gateway.invalid/v1","key":"example-key","expires_at":"2030-01-01T02:30:00.125+02:30"})";
    const auto codex = parseToolHubConfig(Tool::Codex, response);
    const auto claude = parseToolHubConfig(Tool::Claude, response);
    require(codex.protocol == "openai_responses" && codex.expiresAt == 1893456000 && codex.model.empty(),
            "ToolHub response should provide credentials without assuming a model");
    require(claude.baseUrl == "https://gateway.invalid" && claude.apiAddress() == "https://gateway.invalid/v1",
            "Claude should normalize its request base while preserving the issued API address");
    require(claude.key == "example-key", "ToolHub configuration did not preserve the issued Key");
    saveConfiguration(Tool::Claude, claude, folder);
    const auto stored = loadConfiguration(Tool::Claude, folder);
    require(stored && stored->model.empty() && stored->issuedApi == claude.issuedApi && stored->key == claude.key,
            "ToolHub credentials without a model should survive DPAPI storage");
    writeFileAtomic(folder / L"claude-desktop.json", R"({"base_url":"http://127.0.0.1:17487","protected_api_key":"old"})");
    require(!loadConfiguration(Tool::Claude, folder), "The assistant loaded the retired loopback gateway");

    const auto models = R"({"data":[{"id":"bad model"},{"id":"hy3"},{"id":"claude-sonnet-test"}]})";
    require(listToolHubModels(Tool::Codex, models) == std::vector<std::string>{"hy3", "claude-sonnet-test"},
            "ToolHub should keep every valid listed model in order");
    require(listToolHubModels(Tool::Claude, models) == std::vector<std::string>{"claude-sonnet-test"} &&
            listToolHubModels(Tool::Claude, R"({"data":[{"id":"hy3"}]})").empty(),
            "Claude Desktop should select a recognized model name");
    require(listToolHubModels(Tool::Codex, R"({"error":"unavailable"})").empty(), "Missing model list was accepted");
    rejects([] { parseToolHubConfig(Tool::Codex,
                   R"({"api":"https://gateway.invalid","key":"example-key","expires_at":"2030-02-30T00:00:00Z"})"); },
            "Invalid RFC 3339 date was accepted");
    rejects([] { parseToolHubConfig(Tool::Codex,
                   R"({"api":"http://gateway.invalid","key":"example-key","expires_at":"2030-01-01T00:00:00Z"})"); },
            "ToolHub returned an insecure API address");
}

} // namespace

int main() {
    try {
        const TestFolder folder;
        testGatewayContract();
        testVault(folder.path);
        testDesktopConfigurationDetection(folder.path);
        testCodeBuddyRestore(folder.path);
        testClaudeDeployment(folder.path);
        testClaudeDesktopGateway(folder.path);
        testClaudeCodeGateway(folder.path);
        testUninstallRoutes(folder.path);
        testCodeBuddyInstallation(folder.path);
        testWorkBuddy(folder.path);
        testToolHubContract(folder.path / L"toolhub-credentials");
        std::cout << "Activation contract, DPAPI, desktop detection, local model configuration, and Claude 3P setup passed\n";
        return 0;
    } catch (const UserError& error) {
        std::cerr << utf8(error.message()) << '\n';
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
    }
    return 1;
}
