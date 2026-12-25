# AIgnition

Windows x64 免安装配置助手。固定大小的主窗口有工具、管理工具、激活码和启动四行，支持 ChatGPT 桌面应用中的 Codex、Claude Desktop、Claude Code CLI、DeepSeek Harness 桌面版、CodeBuddy IDE 和腾讯 WorkBuddy。升级到 AIgnition 后，可以继续使用已保存的激活码、路径和网关配置。

## 构建与运行

需要 Windows 10 1809 或更新版本、CMake 3.24+、支持 C++20 的 MinGW-w64 或 MSVC，以及 Ninja。使用 MSVC 时，从 x64 开发者命令提示符运行。

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
.\build\AIgnition-v0.1.0.exe
```

构建产物的文件名带有版本号，当前为 `build/AIgnition-v0.1.0.exe`。C++ 运行时静态链接，运行助手使用 Windows 自带的组件。解析 JSON 的构建依赖已随源码提供，构建时可以离线。下载桌面应用以及访问网关需要网络。

## 使用流程

1. 选择工具。已安装的应用会显示版本和路径，并提供「查看路径」。未检测到且支持选目录时，可用「更改路径」选择安装目录。不支持选目录的工具会将该按钮置灰并在悬停时说明原因。支持选目录的安装器默认使用盘符最大的可写本地固定盘，空间不足时回退到当前用户的本地应用数据目录。
2. 需要 CC Switch 的工具会显示该管理工具的安装状态和导入能力。助手可以从项目官方发布页下载已校验的便携版。点击 Codex 或 Claude Desktop 的「安装」后，助手会直接从 ToolHub 下载安装包。Codex 同时下载许可证，并使用 Windows 管理员权限预配。下载或部署失败时，可点击状态栏中的「打开商店」。DeepSeek 和 CodeBuddy 会打开各自的安装向导并传入所选目录。WorkBuddy 从 ToolHub 下载，安装向导会收到所选目录。
3. 输入激活码并点击「获取 API 配置」。获取成功后，助手会记住激活码，下次打开时自动填入。点击眼睛可查看激活码，点击眼睛左侧的图标可复制激活码。API 地址旁的图标复制地址，「复制KEY」复制 API Key。工具安装后，点击「配置到」开头的按钮，在旁边的悬浮列表中勾选模型，随后点击「确认配置」。工具未安装时，点击该按钮会提示先安装。列表中首个选中的模型作为默认模型。Claude Code 和 Claude Desktop 每次新勾选后总数超过四个，列表下方会显示「建议最多配置4个模型」，所有勾选项仍可保存。Codex、Claude Desktop、Claude Code 和 DeepSeek 通过 CC Switch 确认启用网关。CodeBuddy IDE 和 WorkBuddy 分别在 `.codebuddy/models.json` 和 `.workbuddy/models.json` 保存模型。
4. 「测试连接」使用当前协议、默认模型和 Key 发出一次最小推理请求，可能产生少量用量。重启已运行的工具后，可在应用内使用本次配置的模型列表。

「查看路径」直接打开已安装程序的目录。已经安装但未被检测到的桌面工具，可以右键工具下拉框选择「手动定位已安装程序」。CC Switch 的定位入口在管理工具行的「查看路径」。「重新检测」更新工具和管理工具的安装状态。「卸载」会先显示当前应用的确认框，再运行桌面应用注册的卸载程序，或通过 Windows 卸载当前用户的商店应用。助手会在操作完成后自动重新检测。便携版 CC Switch 和助手安装的 Claude Code 在确认后将可执行文件移入回收站，保留项目。没有注册卸载程序的外部安装可通过原安装渠道卸载。

下载期间可点状态文字右侧的「取消」。下载完成后，状态会切换为校验、解压或安装。已打开的官方安装向导中可按向导操作。

助手确认某个工具已卸载且没有其他安装副本后，会移除为该工具保存的 API 配置，并清理能确认属于助手的本地网关配置。再次安装后，需要重新获取 API 配置并选择模型。CodeBuddy 和 WorkBuddy 会还原助手改动的模型条目。若条目已被修改，界面会提示检查冲突。CC Switch 自己保存的供应商卡片可在 CC Switch 中管理。Codex 检测到现有登录时会提示先在 CC Switch 开启保留官方登录。

助手确认 Claude Desktop 安装完成后，会在当前用户的 Claude 本地配置中合并 `"deploymentMode": "3p"`。官方安装器和 Microsoft Store 安装都适用。通过 CC Switch 启用网关后，助手会核对当前选中的网关地址、Key 和模型，再把 `"disableDeploymentModeChooser": true` 合并到该网关配置里。Claude 已运行时，完全退出后再打开。

Claude Code 使用 Anthropic 签名的 Windows x64 可执行文件，支持选择安装目录。通过 CC Switch 应用网关后，助手核对 CLI 用户设置，再在 `~/.claude.json` 中合并 `"hasCompletedOnboarding": true`。启动时选择项目目录，助手会在新终端打开 Claude Code。

安装包下载和商店入口检测使用 WinHTTP 直连。ToolHub 下载接口按工具和 x64 架构返回安装包，Codex 许可证使用 `arch=all`。助手核对 ToolHub 返回的 SHA-256，并验证发布者、Windows 包标识或已知发布哈希。镜像不可用时，助手尝试原有官方渠道。Claude Code 官方直链不可达时也会尝试 npm 官方仓库和 npmmirror。所有下载渠道不可达时，界面显示「普通网络不能下载」。选择离线预配 Codex 时，Windows 可能要在重新登录后才注册应用。「卸载」移除当前 Windows 用户的应用。

## 激活接口

默认使用 [ToolHub 的激活查询与下载接口](https://zidian6666.xyz:8090/api-docs.html)。助手向 `https://mail.zidian6666.xyz:8090/api/v1/activate` 发起 HTTPS `POST`，JSON 请求体使用 `code` 字段。接口返回 `api`、`key` 和 RFC 3339 格式的 `expires_at`。助手保留原始 API 地址供显示和复制，并从网关查询模型列表。模型列表不可用或未列出当前工具可用的模型时，仍可获取并分别复制 API 地址和 Key。「测试连接」可以验证所用协议和模型是否实际可用。

### 自定义激活接口

如需接入原有定制接口，可把完整 HTTPS 接口地址写入 EXE 同目录的 UTF-8 `activation-endpoint.txt`，或通过优先级更高的环境变量 `AI_ACCESS_ACTIVATION_URL` 提供。接口地址应是最终地址，激活和推理请求都会校验 TLS 证书。

助手发送 `POST` 请求，使用 `Content-Type: application/json`。

```json
{
  "activation_code": "example-activation-code",
  "tool": "codex",
  "client_version": "0.1.0"
}
```

成功时返回 HTTP 200 和下列字段。 `expires_at` 是可选的 Unix 时间秒数。激活码失效或无权领取时，服务端可返回 401、403 或 410。重复请求可按激活码和工具查询同一有效授权，避免因网络重试重复发放。

```json
{
  "base_url": "https://api.example.com/v1",
  "protocol": "openai_responses",
  "api_key": "example-gateway-key",
  "model": "your-model-id",
  "auth": "bearer",
  "expires_at": 1893456000
}
```

| 工具 ID | 协议 |
| --- | --- |
| `codex` | `openai_responses`，使用该版本桌面应用可识别的模型 ID |
| `claude-desktop` | `anthropic` 和 `bearer`，提供 Claude Desktop 直连支持的模型 ID |
| `claude-code` | `anthropic` 和 `bearer` |
| `dsh` | `openai_chat`、`openai_responses` 或 `anthropic` |
| `codebuddy-ide` | `openai_chat` |
| `workbuddy` | `openai_chat` |

助手在 `%LOCALAPPDATA%\AI Access Assistant` 内以明文保存 API 地址、协议和模型，以当前用户的 Windows DPAPI 加密激活码、API Key 和本地模型恢复记录。导入后，CC Switch 和对应软件按自己的格式保存供应商凭证，部分应用配置文件会包含明文 Key。请选择可单独撤销、有权限和额度限制的中转站 Key。

## 上游安装与配置文档

- [ChatGPT 桌面应用部署](https://learn.chatgpt.com/docs/enterprise/windows-deployment) · [Windows 网关配置](https://learn.chatgpt.com/docs/enterprise/connect-to-a-gateway#configure-the-windows-app)
- [Claude Desktop 安装与第三方推理](https://claude.com/docs/third-party/claude-desktop/installation) · [LLM 网关](https://claude.com/docs/third-party/claude-desktop/gateway)
- [Claude Code Windows 安装与签名](https://code.claude.com/docs/en/setup)
- [DeepSeek Harness Windows 安装](https://github.com/deepseek-ai/deepseek-harness/blob/master/apps/desktop/README.zh.md)
- [CodeBuddy IDE 模型配置](https://www.codebuddy.cn/docs/ide/Features/models) · [CodeBuddy CN 发布清单](https://github.com/microsoft/winget-pkgs/tree/master/manifests/t/Tencent/CodeBuddy/CN/1.106.1)
- [WorkBuddy Windows 安装](https://wb.tencentbuddy.com/docs/workbuddy/From-Beginner-to-Expert-Guide/Installation-Win-Guide) · [WorkBuddy 本地模型配置](https://github.com/farion1231/cc-switch/blob/v4.0.60/src-tauri/src/workbuddy_config.rs)
- [CC Switch 安装](https://github.com/farion1231/cc-switch#download--installation) · [深链接协议](https://github.com/farion1231/cc-switch/blob/main/docs/user-manual/zh/5-faq/5.3-deeplink.md)
- [nlohmann/json v3.12.0](https://github.com/nlohmann/json/releases/tag/v3.12.0)，MIT 许可随归档提供
