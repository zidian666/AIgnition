#include "platform.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <objbase.h>

#include <array>
#include <memory>

namespace ai {
namespace {

constexpr wchar_t title[] = L"AI 接入助手";
constexpr wchar_t className[] = L"AiAccessAssistant.MainWindow";
constexpr int windowWidth = 880;
constexpr int windowHeight = 458;
constexpr COLORREF background = RGB(255, 255, 255);
constexpr COLORREF textColor = RGB(25, 29, 36);
constexpr COLORREF muted = RGB(87, 94, 104);
constexpr COLORREF success = RGB(26, 113, 47);
constexpr COLORREF accent = RGB(0, 96, 204);

enum Control : int {
    ToolLabel = 100, ToolSelector, ToolStatus, ToolPath, ChooseToolPath, LocateTool, InstallTool,
    ManagerLabel, ManagerName, ManagerStatus, ImportStatus, ManagerPath, ChooseManagerPath,
    LocateManager, InstallManager, OpenManager,
    ActivationLabel, ActivationCode, ToggleMask, Acquire, Configure, ApiAddress,
    LaunchLabel, ConfigurationStatus, Test, Launch, Notice, Refresh, Restore, EndControls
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
    void launch(Tool tool, const Installation& installation);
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
        createControls();
        setFonts();
        layout();
        refresh();
        return 0;
    case WM_COMMAND:
        command(static_cast<Control>(LOWORD(w)), HIWORD(w));
        return 0;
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
        if (control == ToolPath || control == ManagerPath || control == ApiAddress || control == Notice) color = muted;
        if ((control == ToolStatus && installed_) || (control == ManagerStatus && manager_) ||
            (control == ImportStatus && supportsImport(manager_, selected()))) color = success;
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
    path(Notice);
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
        if (control == ToolPath || control == ManagerPath || control == ApiAddress || control == Notice ||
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
    place(ToolPath, center, 67, 450, 26);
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
    place(ConfigurationStatus, center, 325, 365, 40);
    place(Test, right, 325, 126, 40);
    place(Launch, 686, 325, 162, 40);
    place(Notice, left, 401, 585, 29);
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
    manager_ = detectInstallation(Tool::Switch, preferred(Tool::Switch));
    redraw();
}

void Application::redraw() {
    const auto tool = selected();
    const auto& info = toolInfo(tool);
    set(ToolStatus, versionLabel(installed_));
    std::wstring toolPath = L"不支持配置安装路径";
    if (installed_) toolPath = installed_.path.wstring() + (info.configurablePath ? L"" : L"  ·  不支持配置安装路径");
    else if (info.configurablePath) toolPath = destination(tool).wstring();
    set(ToolPath, toolPath);
    show(ChooseToolPath, !installed_ && info.configurablePath);
    show(InstallTool, !installed_);
    show(LocateTool, true);

    set(ManagerStatus, versionLabel(manager_));
    set(ImportStatus, tool == Tool::CodeBuddy ? L"IDE 直配" :
                      supportsImport(manager_, tool) ? L"可导入" : L"未就绪");
    set(ManagerPath, manager_ ? manager_.path.wstring() : destination(Tool::Switch).wstring());
    show(ChooseManagerPath, !manager_);
    show(InstallManager, !manager_);
    show(OpenManager, static_cast<bool>(manager_));

    set(Launch, L"启动 " + std::wstring(info.name));
    enable(Launch, static_cast<bool>(installed_));
    enable(Acquire, false);
    enable(Configure, false);
    enable(Test, false);
    enable(Restore, false);
    InvalidateRect(get(Launch), nullptr, TRUE);
}

void Application::notice(const std::wstring& value) { set(Notice, value); }

void Application::launch(Tool tool, const Installation& installation) {
    if (!installation || !launchApplication(installation)) {
        notice(L"启动失败，请刷新检测或手动定位应用。");
        return;
    }
    notice(L"已打开 " + std::wstring(toolInfo(tool).name));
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

void Application::command(Control control, unsigned notification) {
    if (control == ToolSelector && notification == CBN_SELCHANGE) {
        notice(L"");
        refresh();
        return;
    }
    if (notification != BN_CLICKED) return;
    switch (control) {
    case Launch: launch(selected(), installed_); break;
    case OpenManager: launch(Tool::Switch, manager_); break;
    case LocateTool: locate(selected()); break;
    case LocateManager: locate(Tool::Switch); break;
    case ChooseToolPath: selectPath(selected()); break;
    case ChooseManagerPath: selectPath(Tool::Switch); break;
    case ToggleMask:
        visibleCode_ = !visibleCode_;
        SendMessageW(get(ActivationCode), EM_SETPASSWORDCHAR, visibleCode_ ? 0 : 0x25cf, 0);
        set(ToggleMask, visibleCode_ ? L"隐藏" : L"显示");
        InvalidateRect(get(ActivationCode), nullptr, TRUE);
        break;
    case Refresh: refresh(); notice(L"检测已刷新。"); break;
    default: break;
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
