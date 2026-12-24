#include "configuration.hpp"
#include "installer.hpp"

#include <commctrl.h>
#include <objbase.h>

#include <array>
#include <atomic>
#include <chrono>
#include <cwchar>
#include <future>
#include <utility>

namespace ai {
namespace {

constexpr wchar_t title[] = L"AI 接入助手";
constexpr wchar_t className[] = L"AiAccessAssistant.MainWindow";
constexpr wchar_t claudeSetupPending[] = L"ClaudeSetupPending";
constexpr int windowWidth = 880;
constexpr int windowHeight = 458;
constexpr COLORREF background = RGB(255, 255, 255);
constexpr COLORREF textColor = RGB(25, 29, 36);
constexpr COLORREF muted = RGB(87, 94, 104);
constexpr COLORREF success = RGB(26, 113, 47);
constexpr COLORREF accent = RGB(0, 96, 204);
constexpr COLORREF amber = RGB(167, 96, 0);

enum class Job { Acquire, Install, Test, Launch };

struct WorkResult {
    std::optional<GatewayConfig> configuration;
    std::optional<InstallResult> install;
    std::optional<LaunchResult> launch{};
};

enum Control : int {
    ToolLabel = 100, ToolSelector, ToolStatus, ToolPath, ChooseToolPath, LocateTool, InstallTool,
    ManagerLabel, ManagerName, ManagerStatus, ImportStatus, ManagerPath, ChooseManagerPath,
    LocateManager, InstallManager, OpenManager,
    ActivationLabel, ActivationCode, ToggleMask, Acquire, Configure, ApiAddress,
    LaunchLabel, ConfigurationStatus, Test, Launch, Notice, Refresh, Restore, ToolPathNote, EndControls
};

std::wstring preferenceKey(std::wstring_view prefix, Tool tool) {
    return std::wstring(prefix) + wide(toolInfo(tool).id);
}

std::wstring versionLabel(const Installation& installation) {
    if (!installation) return L"未检测到";
    if (installation.version.empty()) return L"已安装";
    return L"已安装 · " + installation.version;
}

class Application {
public:
    explicit Application(HINSTANCE instance) : instance_(instance) {}
    bool create();

private:
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM w, LPARAM l);
    LRESULT message(UINT message, WPARAM w, LPARAM l);
    void createControls();
    void layout();
    void setFonts();
    void refresh();
    void redraw();
    void command(Control control, unsigned notification);
    void locate(Tool tool);
    void selectPath(Tool tool);
    void launch(Tool tool, const Installation& installation, std::wstring guidance = {});
    void install(Tool tool);
    void finishClaudeSetup();
    void acquire();
    void configure();
    void test();
    void restore();
    void synchronizeConfig();
    void onTimer();
    void finishJob();
    void startJob(Job job, Tool tool, const std::wstring& status, std::function<WorkResult()> run);
    void notice(const std::wstring& value);
    void place(Control control, int x, int y, int width, int height);
    void set(Control control, const std::wstring& value) const;
    void show(Control control, bool visible) const;
    void enable(Control control, bool enabled) const;
    int px(int value) const { return MulDiv(value, dpi_, 96); }
    HWND get(Control control) const { return controls_[control - ToolLabel]; }
    Tool selected() const;
    fs::path preferred(Tool tool) const;
    fs::path destination(Tool tool) const;
    std::wstring activationCode() const;
    HFONT font(int size, int weight) const;
    void drawButton(const DRAWITEMSTRUCT& item) const;

    HINSTANCE instance_ = nullptr;
    HWND window_ = nullptr;
    std::array<HWND, EndControls - ToolLabel> controls_{};
    HFONT bodyFont_ = nullptr;
    HFONT labelFont_ = nullptr;
    HFONT secondaryFont_ = nullptr;
    UINT dpi_ = 96;
    Installation installed_;
    Installation manager_;
    std::optional<GatewayConfig> config_;
    std::array<bool, 4> pending_{};
    std::array<bool, 4> verified_{};
    std::atomic<InstallStage> installStage_ = InstallStage::Downloading;
    std::future<WorkResult> work_;
    InstallStage shownInstallStage_ = InstallStage::Downloading;
    std::wstring launchGuidance_;
    std::optional<LaunchState> managerLaunch_;
    Job job_ = Job::Acquire;
    Tool jobTool_ = Tool::Codex;
    std::array<bool, 4> storePending_{};
    bool applied_ = false;
    bool visibleCode_ = false;
};

LRESULT CALLBACK Application::dispatch(HWND window, UINT message, WPARAM w, LPARAM l) {
    auto self = reinterpret_cast<Application*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<Application*>(reinterpret_cast<LPCREATESTRUCTW>(l)->lpCreateParams);
        self->window_ = window;
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    return self ? self->message(message, w, l) : DefWindowProcW(window, message, w, l);
}

bool Application::create() {
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = dispatch;
    cls.hInstance = instance_;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    cls.lpszClassName = className;
    if (!RegisterClassExW(&cls)) return false;

    constexpr DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    dpi_ = GetDpiForSystem();
    RECT dimensions{0, 0, px(windowWidth), px(windowHeight)};
    AdjustWindowRectExForDpi(&dimensions, style, FALSE, 0, dpi_);
    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    const auto width = dimensions.right - dimensions.left;
    const auto height = dimensions.bottom - dimensions.top;
    window_ = CreateWindowExW(0, className, title, style,
                              workArea.left + (workArea.right - workArea.left - width) / 2,
                              workArea.top + (workArea.bottom - workArea.top - height) / 2,
                              width, height, nullptr, nullptr, instance_, this);
    if (!window_) return false;
    ShowWindow(window_, SW_SHOWNORMAL);
    UpdateWindow(window_);
    return true;
}

LRESULT Application::message(UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_CREATE:
        dpi_ = GetDpiForWindow(window_);
        storePending_[static_cast<unsigned>(Tool::Claude)] = readPreference(claudeSetupPending) == L"1";
        createControls();
        setFonts();
        layout();
        SetTimer(window_, 1, 450, nullptr);
        refresh();
        return 0;
    case WM_COMMAND:
        command(static_cast<Control>(LOWORD(w)), HIWORD(w));
        return 0;
    case WM_TIMER:
        onTimer();
        return 0;
    case WM_CLOSE:
        if (work_.valid()) {
            notice(L"当前操作正在运行。安装窗口可以用自己的取消按钮关闭。");
            return 0;
        }
        break;
    case WM_DPICHANGED: {
        dpi_ = HIWORD(w);
        const auto* rect = reinterpret_cast<const RECT*>(l);
        SetWindowPos(window_, nullptr, rect->left, rect->top, rect->right - rect->left,
                     rect->bottom - rect->top, SWP_NOZORDER | SWP_NOACTIVATE);
        setFonts();
        layout();
        InvalidateRect(window_, nullptr, TRUE);
        return 0;
    }
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(w);
        const int control = GetDlgCtrlID(reinterpret_cast<HWND>(l));
        auto color = textColor;
        if (control == ToolPath || control == ToolPathNote || control == ManagerPath || control == ApiAddress || control == Notice) color = muted;
        if ((control == ToolStatus && installed_) || (control == ManagerStatus && manager_) ||
            (control == ImportStatus && supportsImport(manager_, selected()) &&
             (!managerLaunch_ || *managerLaunch_ == LaunchState::Opened))) color = success;
        if (control == ConfigurationStatus && applied_) color = verified_[static_cast<unsigned>(selected())] ? success : amber;
        SetTextColor(dc, color);
        SetBkMode(dc, TRANSPARENT);
        return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
    }
    case WM_DRAWITEM:
        if (w == Launch) {
            drawButton(*reinterpret_cast<const DRAWITEMSTRUCT*>(l));
            return TRUE;
        }
        break;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window_, &paint);
        const HPEN pen = CreatePen(PS_SOLID, 1, RGB(218, 223, 230));
        const auto oldPen = SelectObject(dc, pen);
        for (const auto y : {107, 203, 301}) {
            MoveToEx(dc, px(28), px(y), nullptr);
            LineTo(dc, px(windowWidth - 28), px(y));
        }
        SelectObject(dc, oldPen);
        DeleteObject(pen);
        EndPaint(window_, &paint);
        return 0;
    }
    case WM_DESTROY:
        KillTimer(window_, 1);
        DeleteObject(bodyFont_);
        DeleteObject(labelFont_);
        DeleteObject(secondaryFont_);
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(window_, message, w, l);
}

void Application::createControls() {
    const auto create = [&](Control id, const wchar_t* type, const wchar_t* caption,
                            DWORD style = 0, DWORD extended = 0) {
        controls_[id - ToolLabel] = CreateWindowExW(
            extended, type, caption, WS_CHILD | WS_VISIBLE | style, 0, 0, 0, 0, window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    };
    const auto label = [&](Control id, const wchar_t* caption) {
        create(id, L"STATIC", caption, SS_CENTERIMAGE | SS_NOPREFIX);
    };
    const auto path = [&](Control id) {
        create(id, L"STATIC", L"", SS_CENTERIMAGE | SS_NOPREFIX | SS_PATHELLIPSIS);
    };
    const auto button = [&](Control id, const wchar_t* caption) {
        create(id, L"BUTTON", caption, WS_TABSTOP | BS_PUSHBUTTON);
    };

    label(ToolLabel, L"桌面工具");
    create(ToolSelector, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST);
    for (unsigned value = 0; value < static_cast<unsigned>(Tool::Switch); ++value) {
        SendMessageW(get(ToolSelector), CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(toolInfo(static_cast<Tool>(value)).name.data()));
    }
    SendMessageW(get(ToolSelector), CB_SETCURSEL, 0, 0);
    label(ToolStatus, L"");
    path(ToolPath);
    label(ToolPathNote, L"不支持配置安装路径");
    button(ChooseToolPath, L"更改目录");
    button(LocateTool, L"手动定位");
    button(InstallTool, L"安装");

    label(ManagerLabel, L"管理工具");
    label(ManagerName, L"CC Switch");
    label(ManagerStatus, L"");
    label(ImportStatus, L"");
    path(ManagerPath);
    button(ChooseManagerPath, L"更改目录");
    button(LocateManager, L"手动定位");
    button(InstallManager, L"安装");
    button(OpenManager, L"打开");

    label(ActivationLabel, L"激活码");
    create(ActivationCode, L"EDIT", L"", ES_AUTOHSCROLL | ES_PASSWORD | WS_TABSTOP, WS_EX_CLIENTEDGE);
    SendMessageW(get(ActivationCode), EM_SETLIMITTEXT, 2048, 0);
    SendMessageW(get(ActivationCode), EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"输入激活码"));
    button(ToggleMask, L"显示");
    button(Acquire, L"获取 API 配置");
    button(Configure, L"配置");
    path(ApiAddress);

    label(LaunchLabel, L"启动");
    label(ConfigurationStatus, L"待配置");
    button(Test, L"测试连接");
    create(Launch, L"BUTTON", L"启动 Codex", WS_TABSTOP | BS_OWNERDRAW);
    create(Notice, L"STATIC", L"", SS_LEFT | SS_NOPREFIX);
    button(Refresh, L"刷新检测");
    button(Restore, L"恢复配置");
}

HFONT Application::font(int size, int weight) const {
    return CreateFontW(-px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

void Application::setFonts() {
    const auto previous = std::array{bodyFont_, labelFont_, secondaryFont_};
    bodyFont_ = font(16, FW_NORMAL);
    labelFont_ = font(18, FW_SEMIBOLD);
    secondaryFont_ = font(13, FW_NORMAL);
    for (int id = ToolLabel; id < EndControls; ++id) {
        const auto control = static_cast<Control>(id);
        auto face = bodyFont_;
        if (control == ToolLabel || control == ManagerLabel || control == ActivationLabel || control == LaunchLabel) face = labelFont_;
        if (control == ToolPath || control == ToolPathNote || control == ManagerPath || control == ApiAddress || control == Notice ||
            control == Refresh || control == Restore) face = secondaryFont_;
        SendMessageW(get(control), WM_SETFONT, reinterpret_cast<WPARAM>(face), TRUE);
    }
    SendMessageW(get(ToolSelector), CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), px(27));
    SendMessageW(get(ActivationCode), EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(px(8), px(8)));
    for (const auto value : previous) if (value) DeleteObject(value);
}

void Application::place(Control control, int x, int y, int width, int height) {
    SetWindowPos(get(control), nullptr, px(x), px(y), px(width), px(height),
                 SWP_NOACTIVATE | SWP_NOZORDER);
}

void Application::layout() {
    constexpr int left = 32, center = 158, right = 546;
    place(ToolLabel, left, 27, 110, 34);
    place(ToolSelector, center, 27, 365, 182);
    place(ToolStatus, right, 27, 220, 34);
    place(InstallTool, 770, 27, 78, 34);
    place(ToolPath, center, 64, 450, 22);
    place(ToolPathNote, center, 85, 450, 17);
    place(ChooseToolPath, 622, 66, 98, 28);
    place(LocateTool, 734, 66, 114, 28);

    place(ManagerLabel, left, 126, 110, 34);
    place(ManagerName, center, 126, 365, 34);
    place(ManagerStatus, right, 126, 188, 34);
    place(ImportStatus, 728, 126, 120, 34);
    place(ManagerPath, center, 165, 364, 26);
    place(ChooseManagerPath, 526, 164, 98, 28);
    place(LocateManager, 635, 164, 101, 28);
    place(InstallManager, 746, 164, 102, 28);
    place(OpenManager, 746, 164, 102, 28);

    place(ActivationLabel, left, 223, 110, 34);
    place(ActivationCode, center, 224, 294, 32);
    place(ToggleMask, 461, 223, 62, 34);
    place(Acquire, right, 223, 170, 34);
    place(Configure, 728, 223, 120, 34);
    place(ApiAddress, center, 263, 690, 26);

    place(LaunchLabel, left, 325, 110, 40);
    place(ConfigurationStatus, center, 325, 340, 40);
    place(Test, 510, 325, 126, 40);
    place(Launch, 648, 325, 200, 40);
    place(Notice, left, 395, 585, 53);
    place(Refresh, 634, 401, 101, 29);
    place(Restore, 746, 401, 102, 29);
}

void Application::drawButton(const DRAWITEMSTRUCT& item) const {
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const auto fill = disabled ? RGB(238, 240, 244) : item.itemState & ODS_SELECTED ? RGB(0, 74, 156) : accent;
    FillRect(item.hDC, &item.rcItem, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    const auto brush = CreateSolidBrush(fill);
    const auto oldBrush = SelectObject(item.hDC, brush);
    const auto oldPen = SelectObject(item.hDC, GetStockObject(NULL_PEN));
    const auto& r = item.rcItem;
    RoundRect(item.hDC, r.left, r.top, r.right, r.bottom, px(9), px(9));
    SelectObject(item.hDC, oldPen);
    SelectObject(item.hDC, oldBrush);
    DeleteObject(brush);
    SetBkMode(item.hDC, TRANSPARENT);
    SetTextColor(item.hDC, disabled ? muted : background);
    SelectObject(item.hDC, bodyFont_);
    wchar_t text[160]{};
    GetWindowTextW(item.hwndItem, text, std::size(text));
    RECT content = r;
    DrawTextW(item.hDC, text, -1, &content, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (item.itemState & ODS_FOCUS) {
        InflateRect(&content, -px(4), -px(4));
        DrawFocusRect(item.hDC, &content);
    }
}

void Application::set(Control control, const std::wstring& value) const {
    SetWindowTextW(get(control), value.c_str());
}

void Application::show(Control control, bool visible) const {
    ShowWindow(get(control), visible ? SW_SHOW : SW_HIDE);
}

void Application::enable(Control control, bool enabled) const {
    EnableWindow(get(control), enabled);
}

Tool Application::selected() const {
    const auto index = SendMessageW(get(ToolSelector), CB_GETCURSEL, 0, 0);
    return index < 0 ? Tool::Codex : static_cast<Tool>(index);
}

fs::path Application::preferred(Tool tool) const {
    auto path = readPreference(preferenceKey(L"Location.", tool));
    if (path.empty() && toolInfo(tool).configurablePath) {
        path = readPreference(preferenceKey(L"Destination.", tool));
    }
    return path;
}

fs::path Application::destination(Tool tool) const {
    const auto path = readPreference(preferenceKey(L"Destination.", tool));
    return path.empty() ? defaultInstallPath(tool) : fs::path(path);
}

void Application::refresh() {
    installed_ = detectInstallation(selected(), preferred(selected()));
    auto manager = detectInstallation(Tool::Switch, preferred(Tool::Switch));
    if (manager.executable != manager_.executable || manager.version != manager_.version) managerLaunch_.reset();
    manager_ = std::move(manager);
    try {
        config_ = loadConfiguration(selected(), appDataDirectory());
    } catch (const UserError& error) {
        config_.reset();
        notice(error.message());
    } catch (const std::exception&) {
        config_.reset();
        notice(L"无法读取本地配置，请重新获取。");
    }
    synchronizeConfig();
    redraw();
}

void Application::redraw() {
    const auto tool = selected();
    const auto index = static_cast<unsigned>(tool);
    const auto& info = toolInfo(tool);
    const bool busy = work_.valid();
    const bool canImport = supportsImport(manager_, tool);
    const bool canUse = config_ && !config_->expired();
    set(ToolStatus, versionLabel(installed_));
    std::wstring toolPath;
    if (installed_) toolPath = installed_.path.wstring();
    else if (info.configurablePath) toolPath = destination(tool).wstring();
    set(ToolPath, toolPath);
    show(ToolPathNote, !info.configurablePath);
    if (installed_ && !info.configurablePath) {
        SetWindowTextW(get(ChooseToolPath), L"查看路径");
    } else {
        SetWindowTextW(get(ChooseToolPath), L"更改目录");
    }
    show(ChooseToolPath, (!installed_ && info.configurablePath) || (installed_ && !info.configurablePath));
    show(InstallTool, !installed_);
    set(InstallTool, storePending_[index] ? L"打开商店" : L"安装");
    show(LocateTool, true);

    set(ManagerStatus, versionLabel(manager_));
    set(ImportStatus, tool == Tool::CodeBuddy ? L"IDE 直配" :
        managerLaunch_ == LaunchState::Failed ? L"启动失败" :
        managerLaunch_ == LaunchState::Requested ? L"待启动验证" :
        canImport ? L"可导入" : L"未就绪");
    set(ManagerPath, manager_ ? manager_.path.wstring() : destination(Tool::Switch).wstring());
    show(ChooseManagerPath, !manager_);
    show(InstallManager, !manager_);
    show(OpenManager, static_cast<bool>(manager_));
    if (manager_ && tool != Tool::CodeBuddy && !canImport) {
        show(InstallManager, true);
        show(OpenManager, false);
        set(InstallManager, L"获取新版");
    } else {
        set(InstallManager, L"安装");
    }

    set(Launch, L"启动 " + std::wstring(info.name));
    set(ApiAddress, config_ ? L"API 地址  " + wide(config_->baseUrl) : L"");
    const bool hasCode = GetWindowTextLengthW(get(ActivationCode)) > 0;
    set(Acquire, busy && job_ == Job::Acquire ? L"获取中…" : canUse ? (hasCode ? L"重新获取" : L"已获取") : L"获取 API 配置");
    set(ConfigurationStatus, config_ && config_->expired() ? L"Key 已到期" :
        applied_ && verified_[index] ? L"连接正常" :
        applied_ ? L"已配置 · 待测试" : pending_[index] ? L"待确认" : L"待配置");
    for (const auto control : {ToolSelector, ChooseToolPath, LocateTool, InstallTool, ChooseManagerPath, LocateManager,
                              InstallManager, OpenManager, ActivationCode, ToggleMask, Refresh}) enable(control, !busy);
    enable(Launch, !busy && static_cast<bool>(installed_));
    enable(Acquire, !busy && hasCode);
    enable(Configure, !busy && canUse && (tool == Tool::CodeBuddy || static_cast<bool>(manager_)));
    enable(Test, !busy && canUse && applied_);
    enable(Restore, !busy && (tool == Tool::CodeBuddy ? hasCodeBuddyBackup(appDataDirectory()) : manager_ && (applied_ || pending_[index])));
    InvalidateRect(get(Launch), nullptr, TRUE);
}

void Application::notice(const std::wstring& value) { set(Notice, value); }

void Application::launch(Tool tool, const Installation& installation, std::wstring guidance) {
    launchGuidance_ = std::move(guidance);
    startJob(Job::Launch, tool, L"正在启动 " + std::wstring(toolInfo(tool).name) + L"…",
             [tool, installation] { return WorkResult{{}, {}, launchApplication(installation, tool == Tool::Codex)}; });
}

void Application::locate(Tool tool) {
    const auto path = chooseExecutable(window_, tool);
    if (path.empty()) return;
    if (!detectExecutable(tool, path)) {
        notice(L"请选择对应桌面应用的可执行文件。");
        return;
    }
    if (!writePreference(preferenceKey(L"Location.", tool), path.wstring())) {
        notice(L"无法保存应用位置。");
        return;
    }
    refresh();
    notice(L"已定位桌面应用。");
}

void Application::selectPath(Tool tool) {
    if (tool == selected() && installed_ && !toolInfo(tool).configurablePath) {
        MessageBoxW(window_, (std::wstring(L"已安装位置\n") + installed_.path.wstring() +
                              L"\n\n不支持配置安装路径").c_str(), title, MB_OK | MB_ICONINFORMATION);
        return;
    }
    const auto path = chooseDirectory(window_, destination(tool));
    if (path.empty()) return;
    if (!usableInstallPath(path, toolInfo(tool).requiredSpace)) {
        notice(L"请选择有足够空间且可写的本地目录。");
        return;
    }
    if (!writePreference(preferenceKey(L"Destination.", tool), path.wstring())) {
        notice(L"无法保存安装目录。");
        return;
    }
    redraw();
    notice(L"已选择安装目录。");
}

std::wstring Application::activationCode() const {
    const auto length = GetWindowTextLengthW(get(ActivationCode));
    std::wstring result(static_cast<std::size_t>(length) + 1, L'\0');
    result.resize(GetWindowTextW(get(ActivationCode), result.data(), length + 1));
    return result;
}

void Application::synchronizeConfig() {
    const auto index = static_cast<unsigned>(selected());
    applied_ = config_ && configurationMatches(selected(), *config_);
    if (applied_) pending_[index] = false;
    else verified_[index] = false;
}

void Application::startJob(Job job, Tool tool, const std::wstring& status, std::function<WorkResult()> run) {
    if (work_.valid()) return;
    job_ = job;
    jobTool_ = tool;
    work_ = std::async(std::launch::async, [run = std::move(run)] {
        const auto initialized = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        try {
            auto result = run();
            if (SUCCEEDED(initialized)) CoUninitialize();
            return result;
        } catch (...) {
            if (SUCCEEDED(initialized)) CoUninitialize();
            throw;
        }
    });
    notice(status);
    redraw();
}

void Application::onTimer() {
    if (work_.valid()) {
        if (work_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            finishJob();
        } else if (job_ == Job::Install) {
            const auto stage = installStage_.load();
            if (stage != shownInstallStage_) {
                shownInstallStage_ = stage;
                switch (stage) {
                case InstallStage::Downloading: notice(L"正在下载官方安装包…"); break;
                case InstallStage::Checking: notice(L"正在校验官方安装包…"); break;
                case InstallStage::Unpacking: notice(L"正在解压 CC Switch 便携版…"); break;
                case InstallStage::Running: notice(L"安装包已下载。请在官方安装向导中完成安装。"); break;
                }
            }
        }
        return;
    }
    const auto tool = selected();
    const auto index = static_cast<unsigned>(tool);
    for (const auto installing : {Tool::Claude, Tool::Codex}) {
        auto& pending = storePending_[static_cast<unsigned>(installing)];
        if (!pending) continue;
        if (!(installing == tool && installed_) && !detectInstallation(installing, preferred(installing))) continue;
        pending = false;
        if (installing == tool) refresh();
        if (installing == Tool::Claude) finishClaudeSetup();
        else if (installing == tool) notice(L"已检测到桌面应用安装完成。");
    }
    if (config_ && pending_[index]) {
        synchronizeConfig();
        if (applied_) {
            redraw();
            notice(L"配置已生效。需要时请完全退出桌面应用后再启动。");
        }
    }
    if (config_ && config_->expired() && IsWindowEnabled(get(Test))) redraw();
}

void Application::finishJob() {
    try {
        const auto result = work_.get();
        switch (job_) {
        case Job::Acquire:
            config_ = result.configuration;
            verified_[static_cast<unsigned>(jobTool_)] = false;
            pending_[static_cast<unsigned>(jobTool_)] = false;
            set(ActivationCode, L"");
            if (visibleCode_) {
                visibleCode_ = false;
                set(ToggleMask, L"显示");
                SendMessageW(get(ActivationCode), EM_SETPASSWORDCHAR, 0x25cf, 0);
            }
            synchronizeConfig();
            notice(L"已获取 API 配置，Key 已加密保存。");
            break;
        case Job::Install:
            if (result.install && result.install->external) {
                storePending_[static_cast<unsigned>(jobTool_)] = true;
                if (jobTool_ == Tool::Claude) writePreference(claudeSetupPending, L"1");
                notice(result.install->guidance);
                break;
            }
            if (result.install && result.install->installation && !result.install->installation.executable.empty()) {
                if (!writePreference(preferenceKey(L"Location.", jobTool_), result.install->installation.executable.wstring())) {
                    refresh();
                    if (jobTool_ == Tool::Claude) finishClaudeSetup();
                    else notice(L"已安装，无法记住安装位置。");
                    break;
                }
            }
            refresh();
            if (jobTool_ == Tool::Switch ? static_cast<bool>(manager_) : static_cast<bool>(installed_)) {
                if (jobTool_ == Tool::Claude) finishClaudeSetup();
                else notice(L"安装完成，已检测到桌面应用。");
            } else {
                notice(L"安装程序已退出，尚未检测到应用。可以刷新检测或手动定位。");
            }
            break;
        case Job::Test:
            synchronizeConfig();
            verified_[static_cast<unsigned>(jobTool_)] = applied_;
            notice(applied_ ? L"API 地址、协议和模型已通过连接测试。" : L"网关已响应，本地配置有变动，请重新配置。");
            break;
        case Job::Launch: {
            const auto outcome = *result.launch;
            if (jobTool_ == Tool::Switch) managerLaunch_ = outcome.state;
            if (outcome.state == LaunchState::Failed) {
                wchar_t message[96]{};
                std::swprintf(message, std::size(message), L"启动失败（Windows 错误 0x%08lX）。",
                              static_cast<unsigned long>(outcome.code));
                notice(message);
            } else if (outcome.state == LaunchState::Requested) {
                notice(L"已发起启动，尚未检测到应用窗口。请查看 Windows 提示。");
            } else {
                notice(launchGuidance_.empty() ? L"已打开 " + std::wstring(toolInfo(jobTool_).name) : launchGuidance_);
            }
            break;
        }
        }
    } catch (const UserError& error) {
        notice(error.message());
    } catch (const std::exception&) {
        notice(L"操作失败，请检查网络、文件权限或配置格式后重试。");
    }
    redraw();
}

void Application::finishClaudeSetup() {
    try {
        prepareClaudeDeployment(localAppData());
        writePreference(claudeSetupPending, L"");
        notice(L"Claude Desktop 已安装，已写入第三方推理模式。请获取并应用网关配置。");
    } catch (const UserError& error) {
        writePreference(claudeSetupPending, L"1");
        notice(L"Claude Desktop 已安装，3P 设置写入失败。" + error.message());
    } catch (const std::exception&) {
        writePreference(claudeSetupPending, L"1");
        notice(L"Claude Desktop 已安装，3P 设置写入失败。请检查配置文件的权限后刷新检测。");
    }
}

void Application::install(Tool tool) {
    fs::path path;
    if (toolInfo(tool).configurablePath) {
        path = destination(tool);
        if (tool == Tool::Switch && manager_ && path.lexically_normal() == manager_.path.lexically_normal()) {
            path = path.parent_path() / L"CC Switch 4.0.60";
        }
    }
    shownInstallStage_ = InstallStage::Downloading;
    installStage_.store(shownInstallStage_);
    startJob(Job::Install, tool, tool == Tool::Codex ? L"正在打开 Microsoft Store…" : L"正在下载官方安装包…",
             [this, tool, path] {
                 return WorkResult{{}, installDesktopTool(tool, path, [this](InstallStage stage) {
                     installStage_.store(stage);
                 })};
             });
}

void Application::acquire() {
    const auto tool = selected();
    const auto folder = appDataDirectory();
    startJob(Job::Acquire, tool, L"正在获取 API 配置…", [tool, folder, code = activationCode()] {
        auto result = acquireConfiguration(tool, code);
        saveConfiguration(tool, result, folder);
        return WorkResult{std::move(result), {}};
    });
}

void Application::configure() {
    if (!config_ || config_->expired()) {
        notice(L"请先获取有效的 API 配置。");
        return;
    }
    const auto tool = selected();
    if (tool == Tool::CodeBuddy) {
        if (!applied_) applyCodeBuddy(*config_, codeBuddyModels(), appDataDirectory());
        synchronizeConfig();
        notice(L"配置已应用。在 CodeBuddy IDE 中选择所配置的模型。");
    } else if (applied_) {
        notice(L"当前配置已应用。");
    } else if (!supportsImport(manager_, tool)) {
        notice(L"请安装支持当前桌面工具的 CC Switch 版本，或手动定位便携版。");
    } else {
        const auto index = static_cast<unsigned>(tool);
        if (pending_[index] && MessageBoxW(window_, L"上一条导入还在等待确认。重新发起可能创建重复供应商。继续吗？",
                                           title, MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
        const bool preserveLogin = tool == Tool::Codex && codexImportNeedsLoginProtection();
        if (!launchImport(manager_, tool, importLink(tool, *config_, !preserveLogin))) {
            throw UserError(L"CC Switch 无法打开导入窗口。");
        }
        pending_[index] = true;
        notice(preserveLogin ? L"请先导入供应商，再到 CC Switch 设置开启「保留官方登录」，然后切换。" :
                              L"请在 CC Switch 中确认导入并启用配置。");
    }
    redraw();
}

void Application::test() {
    synchronizeConfig();
    if (!config_ || !applied_) {
        redraw();
        notice(L"请先应用当前 API 配置。");
        return;
    }
    const auto tool = selected();
    verified_[static_cast<unsigned>(tool)] = false;
    startJob(Job::Test, tool, L"正在测试 API 连接…", [config = *config_] {
        testConnection(config);
        return WorkResult{};
    });
}

void Application::restore() {
    const auto tool = selected();
    if (tool == Tool::CodeBuddy) {
        if (MessageBoxW(window_, L"恢复本助手应用配置前的 CodeBuddy 模型条目？", title,
                         MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
        restoreCodeBuddy(codeBuddyModels(), appDataDirectory());
        synchronizeConfig();
        notice(L"已恢复先前的模型条目。");
        redraw();
        return;
    }
    launch(Tool::Switch, manager_, tool == Tool::DeepSeek ? L"请在 CC Switch 的 DeepSeek Harness 页移除此供应商。" :
                                                          L"请在 CC Switch 切回原供应商，并重新启动桌面应用。");
}

void Application::command(Control control, unsigned notification) {
    if (work_.valid()) return;
    if (control == ToolSelector && notification == CBN_SELCHANGE) {
        notice(L"");
        refresh();
        return;
    }
    if (control == ActivationCode && notification == EN_CHANGE) {
        redraw();
        return;
    }
    if (notification != BN_CLICKED) return;
    try {
        switch (control) {
    case Launch: launch(selected(), installed_); break;
    case OpenManager: launch(Tool::Switch, manager_); break;
    case LocateTool: locate(selected()); break;
    case LocateManager: locate(Tool::Switch); break;
    case ChooseToolPath: selectPath(selected()); break;
    case ChooseManagerPath: selectPath(Tool::Switch); break;
    case InstallTool: install(selected()); break;
    case InstallManager: install(Tool::Switch); break;
    case Acquire: acquire(); break;
    case Configure: configure(); break;
    case Test: test(); break;
    case Restore: restore(); break;
    case ToggleMask:
        visibleCode_ = !visibleCode_;
        SendMessageW(get(ActivationCode), EM_SETPASSWORDCHAR, visibleCode_ ? 0 : 0x25cf, 0);
        set(ToggleMask, visibleCode_ ? L"隐藏" : L"显示");
        InvalidateRect(get(ActivationCode), nullptr, TRUE);
        break;
    case Refresh:
        refresh();
        if (selected() == Tool::Claude && installed_ && readPreference(claudeSetupPending) == L"1") {
            storePending_[static_cast<unsigned>(Tool::Claude)] = false;
            finishClaudeSetup();
        } else {
            notice(L"检测已刷新。");
        }
        break;
    default: break;
        }
    } catch (const UserError& error) {
        notice(error.message());
    } catch (const std::exception&) {
        notice(L"操作失败，请检查文件权限或应用配置。");
    }
}

} // namespace
} // namespace ai

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(com)) return 1;
    INITCOMMONCONTROLSEX common{sizeof(common), ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&common);
    ai::Application app(instance);
    if (!app.create()) {
        CoUninitialize();
        return 1;
    }
    MSG message{};
    while (GetMessageW(&message, nullptr, 0, 0) > 0) {
        const auto root = GetAncestor(message.hwnd, GA_ROOT);
        if (!root || !IsDialogMessageW(root, &message)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }
    CoUninitialize();
    return static_cast<int>(message.wParam);
}
