#include "app_version.h"
#include "configuration.hpp"
#include "installer.hpp"

#include <commctrl.h>
#include <dwmapi.h>
#include <objbase.h>
#include <windowsx.h>
#include <gdiplus.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cwchar>
#include <future>
#include <mutex>
#include <utility>

namespace ai {
namespace {

constexpr wchar_t className[] = L"AIgnition.MainWindow";
constexpr wchar_t modelWindowClass[] = L"AIgnition.ModelPicker";
constexpr wchar_t captionVersion[] = L"v" AIGNITION_VERSION_WIDE;
constexpr wchar_t claudeSetupPending[] = L"ClaudeSetupPending";
constexpr wchar_t configuredUntestedCaption[] = L"已配置 · 待测试";
constexpr int windowWidth = 860;
constexpr int windowHeight = 408;
constexpr wchar_t installPathUnsupported[] = L"此harness不支持配置安装目录";
constexpr DWORD windowStyle = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
constexpr COLORREF captionBackground = RGB(246, 247, 249);
constexpr COLORREF captionBlue = RGB(37, 99, 235);
constexpr COLORREF captionOrange = RGB(175, 99, 0);
constexpr COLORREF captionVersionColor = RGB(98, 105, 114);
constexpr int captionButtonWidth = 46;
constexpr COLORREF background = RGB(255, 255, 255);
constexpr COLORREF textColor = RGB(23, 24, 26);
constexpr COLORREF muted = RGB(96, 101, 108);
constexpr COLORREF disabledText = RGB(111, 117, 125);
constexpr COLORREF border = RGB(173, 179, 187);
constexpr COLORREF modelBorder = RGB(129, 184, 190);
constexpr COLORREF divider = RGB(216, 220, 226);
constexpr COLORREF accent = RGB(0, 99, 216);
constexpr COLORREF green = RGB(28, 168, 43);
constexpr COLORREF amber = RGB(245, 161, 0);
constexpr COLORREF gray = RGB(155, 163, 174);
constexpr COLORREF red = RGB(207, 53, 53);
constexpr int buttonCornerRadius = 5;
constexpr int modelCornerRadius = 12;
constexpr int modelCornerOverlap = 9;
constexpr int modelInset = 12;
constexpr int modelButtonGap = 10;
constexpr int confirmModelWidth = 102;
constexpr int cancelModelWidth = 66;
constexpr int modelWarningWidth = 168;
constexpr int modelSummaryWidth = 107;

enum class Job { Acquire, Install, OpenStore, Uninstall, Import, Test, Launch };

struct UninstallResult {
    DWORD code;
    bool stillInstalled;
    Installation target;
};

struct PendingUninstall {
    Installation target;
    std::chrono::steady_clock::time_point deadline;
};

struct WorkResult {
    std::optional<GatewayConfig> configuration;
    std::optional<InstallResult> install;
    std::optional<LaunchResult> launch{};
    std::optional<UninstallResult> uninstall{};
};

enum Control : int {
    ToolLabel = 100, ToolSelector, ToolStatus, ToolPath, ToolPathAction, InstallTool, UninstallTool,
    ManagerLabel, ManagerName, ManagerStatus, ImportStatus, ManagerPath, ChooseManagerPath,
    ViewManagerPath, InstallManager, OpenManager, UninstallManager,
    ActivationLabel, ActivationCode, CopyActivation, ToggleMask, Acquire, CopyKey, Configure, ApiAddress, CopyApiAddress,
    LaunchLabel, ConfigurationStatus, Test, Launch, Notice, CancelDownload, OpenStoreLink, Refresh,
    MinimizeWindow, CloseWindowButton, ModelList, ModelSummary, ModelWarning, ConfirmModels, CancelModels, EndControls, LocateTool
};

std::wstring preferenceKey(std::wstring_view prefix, Tool tool) {
    return std::wstring(prefix) + wide(toolInfo(tool).id);
}

std::wstring versionLabel(const Installation& installation) {
    if (!installation) return L"未检测到";
    if (installation.version.empty()) return L"已安装";
    return (installation.version.starts_with(L'v') ? L"已安装 · " : L"已安装 · v") + installation.version;
}

std::wstring configureCaption(Tool tool) {
    return L"配置到" + std::wstring(toolInfo(tool).name);
}

std::wstring downloadCaption(const DownloadProgress& progress, double bytesPerSecond) {
    constexpr double bytesPerMb = 1'000'000.0;
    const auto received = static_cast<double>(progress.received) / bytesPerMb;
    const auto rate = bytesPerSecond / bytesPerMb;
    wchar_t text[128]{};
    if (progress.total) {
        std::swprintf(text, std::size(text), L"正在下载安装包…  已下载 %.2f / %.2f MB · %.2f MB/s",
                      received, static_cast<double>(*progress.total) / bytesPerMb, rate);
    } else {
        std::swprintf(text, std::size(text), L"正在下载安装包…  已下载 %.2f MB · 总大小未知 · %.2f MB/s", received, rate);
    }
    return text;
}

bool sameInstallation(const Installation& left, const Installation& right) {
    return left && right && left.executable == right.executable && left.appId == right.appId &&
           left.packageFullName == right.packageFullName;
}

struct ModelChoice {
    Tool tool;
    std::vector<std::string> available;
    int columnWidth = 0;
    bool retryImport = false;
};

std::wstring launchError(DWORD code) {
    wchar_t value[16]{};
    std::swprintf(value, std::size(value), L"0x%08lX", static_cast<unsigned long>(code));
    return value;
}

Gdiplus::Color paintColor(COLORREF value) {
    return {GetRValue(value), GetGValue(value), GetBValue(value)};
}

void roundedBox(HDC dc, RECT rect, int radius, COLORREF fill, COLORREF outline) {
    const auto brush = CreateSolidBrush(fill);
    const auto pen = CreatePen(PS_INSIDEFRAME, std::max(2, radius / 3), outline);
    const auto oldBrush = SelectObject(dc, brush);
    const auto oldPen = SelectObject(dc, pen);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius * 2, radius * 2);
    SelectObject(dc, oldPen);
    SelectObject(dc, oldBrush);
    DeleteObject(pen);
    DeleteObject(brush);
}

HRGN roundedRegion(const RECT& bounds, int radius) {
    // GDI trims the last row and column of a rounded region.
    return CreateRoundRectRgn(bounds.left, bounds.top, bounds.right + 1, bounds.bottom + 1, 2 * radius, 2 * radius);
}

void paintText(HDC dc, RECT rect, HFONT font, COLORREF color, const wchar_t* text, UINT flags) {
    const auto previous = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    DrawTextW(dc, text, -1, &rect, flags | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
    SelectObject(dc, previous);
}

bool copyText(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return false;
    const auto memory = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    bool copied = false;
    if (memory) {
        if (auto* target = static_cast<wchar_t*>(GlobalLock(memory))) {
            std::copy_n(text.c_str(), text.size() + 1, target);
            GlobalUnlock(memory);
            copied = EmptyClipboard() && SetClipboardData(CF_UNICODETEXT, memory);
        }
        if (!copied) GlobalFree(memory);
    }
    CloseClipboard();
    return copied;
}

class Application {
public:
    explicit Application(HINSTANCE instance) : instance_(instance) {}
    bool create();

private:
    static LRESULT CALLBACK dispatch(HWND window, UINT message, WPARAM w, LPARAM l);
    static LRESULT CALLBACK modelDispatch(HWND window, UINT message, WPARAM w, LPARAM l);
    LRESULT message(UINT message, WPARAM w, LPARAM l);
    void createControls();
    void attachPathTooltip();
    void layout();
    void setFonts();
    int captionHeight() const;
    void updateCaptionFrame();
    void drawCaption(HDC dc) const;
    void drawCaptionButton(const DRAWITEMSTRUCT& item) const;
    void refresh();
    void redraw();
    void command(Control control, unsigned notification);
    void locate(Tool tool);
    void viewPath(Tool tool);
    void selectPath(Tool tool);
    void launch(Tool tool, const Installation& installation, std::wstring guidance = {});
    void install(Tool tool);
    void openStore();
    void uninstall(Tool tool);
    void finishClaudeSetup();
    void finishGatewayConfiguration();
    void acquire();
    void restoreActivationCode();
    void reportDownload(DownloadProgress progress);
    void updateDownloadNotice();
    void cancelDownload();
    void copyCredential(Control control);
    void configure();
    void confirmModels();
    void closeModelPicker();
    void positionModelPicker();
    void layoutModelPicker();
    void measureModelColumn();
    bool modelStatusFits(int width) const;
    void modelListChanged(const NMLISTVIEW& change);
    void updateModelSummary(bool added = false);
    std::vector<std::string> checkedModels() const;
    void test();
    void synchronizeConfig();
    void onTimer();
    void checkUninstalls();
    void trackUninstall(Tool tool, const Installation& target);
    void completeUninstall(Tool tool);
    void finishJob();
    void startJob(Job job, Tool tool, const std::wstring& status, std::function<WorkResult()> run);
    void notice(const std::wstring& value, bool offerStore = false);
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
    bool activationAcquired() const;
    std::wstring apiAddressCaption() const;
    HFONT font(int size, int weight) const;
    static LRESULT CALLBACK selectorProcedure(HWND window, UINT message, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR context);
    void drawSelector(HDC dc) const;
    void drawButton(const DRAWITEMSTRUCT& item) const;
    void drawModelPicker(HDC dc, const RECT& frame) const;
    void blendModelCorner(HDC dc, const RECT& frame) const;
    int modelFooterTop(int height) const;
    void drawStatus(const DRAWITEMSTRUCT& item) const;
    void drawChoice(const DRAWITEMSTRUCT& item) const;

    HINSTANCE instance_ = nullptr;
    HWND window_ = nullptr;
    HWND modelWindow_ = nullptr;
    HWND pathTooltip_ = nullptr;
    std::array<HWND, EndControls - ToolLabel> controls_{};
    HFONT bodyFont_ = nullptr;
    HFONT labelFont_ = nullptr;
    HFONT secondaryFont_ = nullptr;
    RECT activationFrame_{};
    RECT content_{};
    UINT dpi_ = 96;
    bool customCaption_ = true;
    Installation installed_;
    Installation manager_;
    std::optional<GatewayConfig> config_;
    std::optional<ModelChoice> modelChoice_;
    std::array<bool, harnessCount> pending_{};
    std::array<bool, harnessCount> verified_{};
    std::array<bool, harnessCount> acquiredForCode_{};
    std::atomic<InstallStage> installStage_ = InstallStage::Downloading;
    std::stop_source downloadStop_;
    std::mutex downloadMutex_;
    DownloadProgress downloadProgress_;
    std::uint64_t downloadTransferred_ = 0;
    std::uint64_t lastDownloadBytes_ = 0;
    std::chrono::steady_clock::time_point lastDownloadSample_{};
    std::future<WorkResult> work_;
    InstallStage shownInstallStage_ = InstallStage::Downloading;
    std::wstring launchGuidance_;
    std::optional<LaunchState> managerLaunch_;
    Job job_ = Job::Acquire;
    Tool jobTool_ = Tool::Codex;
    std::array<bool, harnessCount> storePending_{};
    std::array<std::optional<PendingUninstall>, harnessCount + 1> pendingUninstalls_{};
    std::chrono::steady_clock::time_point nextUninstallCheck_{};
    bool applied_ = false;
    bool visibleCode_ = false;
    bool storeLinkOffered_ = false;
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

LRESULT CALLBACK Application::modelDispatch(HWND window, UINT message, WPARAM w, LPARAM l) {
    auto* self = reinterpret_cast<Application*>(GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        self = static_cast<Application*>(reinterpret_cast<const CREATESTRUCTW*>(l)->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    if (self) {
        switch (message) {
        case WM_COMMAND:
        case WM_NOTIFY:
        case WM_DRAWITEM:
        case WM_CTLCOLORSTATIC:
            return SendMessageW(self->window_, message, w, l);
        case WM_SIZE: {
            RECT client{};
            GetClientRect(window, &client);
            if (client.right > 0 && client.bottom > 0) {
                const auto shape = roundedRegion(client, self->px(modelCornerRadius));
                if (shape && !SetWindowRgn(window, shape, TRUE)) DeleteObject(shape);
            }
            self->layoutModelPicker();
            return 0;
        }
        case WM_PAINT:
        case WM_PRINTCLIENT: {
            PAINTSTRUCT paint{};
            const auto dc = message == WM_PAINT ? BeginPaint(window, &paint) : reinterpret_cast<HDC>(w);
            RECT frame{};
            GetClientRect(window, &frame);
            self->drawModelPicker(dc, frame);
            if (message == WM_PAINT) EndPaint(window, &paint);
            return 0;
        }
        case WM_CLOSE:
            self->closeModelPicker();
            self->redraw();
            SetFocus(self->get(Configure));
            return 0;
        default:
            break;
        }
    }
    return DefWindowProcW(window, message, w, l);
}

bool Application::create() {
    WNDCLASSEXW cls{};
    cls.cbSize = sizeof(cls);
    cls.lpfnWndProc = dispatch;
    cls.hInstance = instance_;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.hIcon = LoadIconW(instance_, MAKEINTRESOURCEW(101));
    cls.hIconSm = static_cast<HICON>(LoadImageW(instance_, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                              GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_SHARED));
    cls.hbrBackground = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    cls.lpszClassName = className;
    if (!RegisterClassExW(&cls)) return false;
    cls.lpszClassName = modelWindowClass;
    cls.lpfnWndProc = modelDispatch;
    cls.style = CS_DROPSHADOW;
    cls.hIcon = cls.hIconSm = nullptr;
    if (!RegisterClassExW(&cls)) return false;

    dpi_ = GetDpiForSystem();
    RECT workArea{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &workArea, 0);
    RECT dimensions{0, 0, px(windowWidth), px(windowHeight)};
    AdjustWindowRectExForDpi(&dimensions, windowStyle, FALSE, 0, dpi_);
    const auto width = std::min(dimensions.right - dimensions.left, workArea.right - workArea.left);
    const auto height = std::min(dimensions.bottom - dimensions.top, workArea.bottom - workArea.top);
    const auto title = std::wstring(productName) + L" " + captionVersion;
    window_ = CreateWindowExW(0, className, title.c_str(), windowStyle,
                              workArea.left + (workArea.right - workArea.left - width) / 2,
                              workArea.top + (workArea.bottom - workArea.top - height) / 2,
                              width, height, nullptr, nullptr, instance_, this);
    if (!window_) return false;
    if (const auto menu = GetSystemMenu(window_, FALSE)) {
        DeleteMenu(menu, SC_SIZE, MF_BYCOMMAND);
        DeleteMenu(menu, SC_MAXIMIZE, MF_BYCOMMAND);
    }
    const auto rounded = DWMWCP_ROUND;
    DwmSetWindowAttribute(window_, DWMWA_WINDOW_CORNER_PREFERENCE, &rounded, sizeof(rounded));
    updateCaptionFrame();
    ShowWindow(window_, SW_SHOWNORMAL);
    UpdateWindow(window_);
    return true;
}

LRESULT Application::message(UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_NCCALCSIZE: {
        const auto result = DefWindowProcW(window_, message, w, l);
        if (customCaption_) {
            auto* client = w ? &reinterpret_cast<NCCALCSIZE_PARAMS*>(l)->rgrc[0] : reinterpret_cast<RECT*>(l);
            client->top -= captionHeight();
        }
        return result;
    }
    case WM_NCHITTEST: {
        const auto hit = DefWindowProcW(window_, message, w, l);
        if (customCaption_ && hit == HTCLIENT) {
            POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
            ScreenToClient(window_, &point);
            RECT client{};
            GetClientRect(window_, &client);
            if (point.y < captionHeight() && point.x < client.right - 2 * px(captionButtonWidth)) {
                return point.x < px(28) ? HTSYSMENU : HTCAPTION;
            }
        }
        return hit;
    }
    case WM_CREATE:
        dpi_ = GetDpiForWindow(window_);
        storePending_[static_cast<unsigned>(Tool::Claude)] = readPreference(claudeSetupPending) == L"1";
        createControls();
        setFonts();
        layout();
        SetTimer(window_, 1, 450, nullptr);
        refresh();
        restoreActivationCode();
        return 0;
    case WM_COMMAND:
        if (HIWORD(w) == BN_CLICKED && LOWORD(w) == MinimizeWindow) {
            return SendMessageW(window_, WM_SYSCOMMAND, SC_MINIMIZE, 0);
        }
        if (HIWORD(w) == BN_CLICKED && LOWORD(w) == CloseWindowButton) {
            return SendMessageW(window_, WM_SYSCOMMAND, SC_CLOSE, 0);
        }
        if (LOWORD(w) == IDCANCEL && !l && modelChoice_ && !work_.valid()) {
            command(CancelModels, BN_CLICKED);
            return 0;
        }
        command(static_cast<Control>(LOWORD(w)), HIWORD(w));
        return 0;
    case WM_NOTIFY: {
        const auto* notification = reinterpret_cast<const NMHDR*>(l);
        if (notification->code == NM_CLICK || notification->code == NM_RETURN) {
            if (notification->idFrom == CancelDownload) {
                cancelDownload();
                return 0;
            }
            if (notification->idFrom == OpenStoreLink) {
                command(OpenStoreLink, BN_CLICKED);
                return 0;
            }
        }
        if (notification->idFrom == ModelList && notification->code == LVN_ITEMCHANGED) {
            modelListChanged(*reinterpret_cast<const NMLISTVIEW*>(l));
            return 0;
        }
        break;
    }
    case WM_CONTEXTMENU: {
        if (reinterpret_cast<HWND>(w) != get(ToolSelector) || work_.valid()) break;
        POINT point{GET_X_LPARAM(l), GET_Y_LPARAM(l)};
        if (l == -1) {
            RECT selector{};
            GetWindowRect(get(ToolSelector), &selector);
            point = {selector.left, selector.bottom};
        }
        if (const auto menu = CreatePopupMenu()) {
            AppendMenuW(menu, MF_STRING, LocateTool, L"手动定位已安装程序");
            const auto selectedAction = TrackPopupMenuEx(menu, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON,
                                                         point.x, point.y, window_, nullptr);
            DestroyMenu(menu);
            if (selectedAction == LocateTool) command(LocateTool, BN_CLICKED);
        }
        return 0;
    }
    case WM_TIMER:
        onTimer();
        return 0;
    case WM_MOVE:
        positionModelPicker();
        return 0;
    case WM_SIZE:
        if (w == SIZE_MINIMIZED) {
            closeModelPicker();
            set(Configure, configureCaption(selected()));
        } else if (get(Launch)) {
            layout();
            InvalidateRect(window_, nullptr, TRUE);
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((w & 0xfff0) == SC_SIZE || (w & 0xfff0) == SC_MAXIMIZE) return 0;
        break;
    case WM_CLOSE:
        if (work_.valid()) {
            if (job_ != Job::Install) notice(L"当前操作正在运行，请等待完成。");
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
    case WM_SETTINGCHANGE:
        updateCaptionFrame();
        break;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        const auto dc = reinterpret_cast<HDC>(w);
        const int control = GetDlgCtrlID(reinterpret_cast<HWND>(l));
        auto color = textColor;
        if (control == ToolPath || control == ManagerPath || control == ApiAddress || control == Notice ||
            control == ModelSummary) color = muted;
        if (control == ModelWarning) color = RGB(151, 86, 0);
        SetTextColor(dc, color);
        SetBkColor(dc, background);
        SetBkMode(dc, TRANSPARENT);
        return reinterpret_cast<LRESULT>(GetStockObject(WHITE_BRUSH));
    }
    case WM_MEASUREITEM: {
        if (w == ToolSelector) {
            reinterpret_cast<MEASUREITEMSTRUCT*>(l)->itemHeight = px(30);
            return TRUE;
        }
        break;
    }
    case WM_DRAWITEM: {
        const auto& item = *reinterpret_cast<const DRAWITEMSTRUCT*>(l);
        switch (item.CtlType) {
        case ODT_BUTTON:
            if (item.CtlID == MinimizeWindow || item.CtlID == CloseWindowButton) {
                drawCaptionButton(item);
                return TRUE;
            }
            drawButton(item);
            if (item.CtlID == Configure && modelChoice_) InvalidateRect(modelWindow_, nullptr, FALSE);
            return TRUE;
        case ODT_STATIC: drawStatus(item); return TRUE;
        case ODT_COMBOBOX: drawChoice(item); return TRUE;
        default: break;
        }
        break;
    }
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        const HDC dc = BeginPaint(window_, &paint);
        if (customCaption_) drawCaption(dc);
        const HPEN pen = CreatePen(PS_SOLID, px(1), divider);
        const auto oldPen = SelectObject(dc, pen);
        for (const auto y : {px(113), px(205), px(310)}) {
            MoveToEx(dc, content_.left + px(18), content_.top + y, nullptr);
            LineTo(dc, content_.right - px(18), content_.top + y);
        }
        SelectObject(dc, oldPen);
        DeleteObject(pen);
        if (activationFrame_.right > activationFrame_.left) {
            roundedBox(dc, activationFrame_, px(5), background,
                       GetFocus() == get(ActivationCode) ? accent : border);
        }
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

int Application::captionHeight() const {
    return GetSystemMetricsForDpi(SM_CYCAPTION, dpi_);
}

void Application::updateCaptionFrame() {
    HIGHCONTRASTW contrast{};
    contrast.cbSize = sizeof(contrast);
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0);
    const bool custom = !(contrast.dwFlags & HCF_HIGHCONTRASTON);
    const COLORREF frameColor = custom ? captionBackground : DWMWA_COLOR_DEFAULT;
    DwmSetWindowAttribute(window_, DWMWA_CAPTION_COLOR, &frameColor, sizeof(frameColor));
    DwmSetWindowAttribute(window_, DWMWA_BORDER_COLOR, &frameColor, sizeof(frameColor));
    if (custom != customCaption_) {
        customCaption_ = custom;
        SetWindowPos(window_, nullptr, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    show(MinimizeWindow, custom);
    show(CloseWindowButton, custom);
    InvalidateRect(window_, nullptr, TRUE);
}

void Application::drawCaption(HDC dc) const {
    RECT caption{};
    GetClientRect(window_, &caption);
    caption.bottom = captionHeight();
    SetDCBrushColor(dc, captionBackground);
    FillRect(dc, &caption, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    if (const auto icon = reinterpret_cast<HICON>(GetClassLongPtrW(window_, GCLP_HICONSM))) {
        const int side = px(16);
        DrawIconEx(dc, px(7), (caption.bottom - side) / 2, icon, side, side, 0, nullptr, DI_NORMAL);
    }

    const auto face = CreateFontW(-px(20), 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                  OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                                  DEFAULT_PITCH | FF_DONTCARE, L"Arial");
    const auto oldFont = SelectObject(dc, face);
    const auto oldMode = SetBkMode(dc, TRANSPARENT);
    SIZE leading{}, stem{}, nameSize{};
    GetTextExtentPoint32W(dc, productName, 2, &leading);
    GetTextExtentPoint32W(dc, L"I", 1, &stem);
    GetTextExtentPoint32W(dc, productName, std::size(productName) - 1, &nameSize);
    const int x = px(31);
    const int y = (caption.bottom - leading.cy) / 2;
    const int split = x + leading.cx - stem.cx / 2;
    const RECT blue{caption.left, caption.top, split, caption.bottom};
    const RECT orange{split, caption.top, caption.right, caption.bottom};
    const auto oldColor = SetTextColor(dc, captionBlue);
    ExtTextOutW(dc, x, y, ETO_CLIPPED, &blue, productName, std::size(productName) - 1, nullptr);
    SetTextColor(dc, captionOrange);
    ExtTextOutW(dc, x, y, ETO_CLIPPED, &orange, productName, std::size(productName) - 1, nullptr);
    SelectObject(dc, secondaryFont_);
    SetTextColor(dc, captionVersionColor);
    RECT versionBounds{x + nameSize.cx + px(8), caption.top, caption.right - 2 * px(captionButtonWidth), caption.bottom};
    DrawTextW(dc, captionVersion, -1, &versionBounds, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SetTextColor(dc, oldColor);
    SetBkMode(dc, oldMode);
    SelectObject(dc, oldFont);
    DeleteObject(face);
}

void Application::drawCaptionButton(const DRAWITEMSTRUCT& item) const {
    const bool close = item.CtlID == CloseWindowButton;
    const bool active = (item.itemState & (ODS_HOTLIGHT | ODS_SELECTED)) != 0;
    const auto fill = !active ? captionBackground : close ? RGB(196, 43, 28) : RGB(222, 226, 231);
    SetDCBrushColor(item.hDC, fill);
    FillRect(item.hDC, &item.rcItem, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));

    Gdiplus::Graphics graphics(item.hDC);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    const float x = (item.rcItem.left + item.rcItem.right) / 2.f;
    const float y = (item.rcItem.top + item.rcItem.bottom) / 2.f;
    const float scale = static_cast<float>(dpi_) / 96;
    graphics.TranslateTransform(x, y);
    graphics.ScaleTransform(scale, scale);
    const auto ink = paintColor(active && close ? background : textColor);
    Gdiplus::Pen pen(ink, 1.15f);
    if (close) {
        graphics.DrawLine(&pen, -4.5f, -4.5f, 4.5f, 4.5f);
        graphics.DrawLine(&pen, 4.5f, -4.5f, -4.5f, 4.5f);
    } else {
        graphics.DrawLine(&pen, -4.5f, 0.f, 4.5f, 0.f);
    }
    if (item.itemState & ODS_FOCUS) {
        Gdiplus::Pen outline(ink, 1.f);
        graphics.DrawRectangle(&outline, -19.f, -8.f, 38.f, 16.f);
    }
}

void Application::createControls() {
    const auto create = [&](Control id, const wchar_t* type, const wchar_t* caption,
                            DWORD style = 0, DWORD extended = 0, HWND parent = nullptr) {
        controls_[id - ToolLabel] = CreateWindowExW(
            extended, type, caption, WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | style, 0, 0, 0, 0,
            parent ? parent : window_,
            reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), instance_, nullptr);
    };
    const auto label = [&](Control id, const wchar_t* caption) {
        create(id, L"STATIC", caption, SS_CENTERIMAGE | SS_NOPREFIX);
    };
    const auto path = [&](Control id) {
        create(id, L"STATIC", L"", SS_CENTERIMAGE | SS_NOPREFIX | SS_PATHELLIPSIS);
    };
    const auto button = [&](Control id, const wchar_t* caption) {
        create(id, L"BUTTON", caption, WS_TABSTOP | BS_OWNERDRAW);
    };
    const auto status = [&](Control id, const wchar_t* caption = L"") {
        create(id, L"STATIC", caption, SS_OWNERDRAW);
    };

    label(ToolLabel, L"桌面工具");
    create(ToolSelector, WC_COMBOBOXW, L"", WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS);
    SetWindowSubclass(get(ToolSelector), selectorProcedure, 1, reinterpret_cast<DWORD_PTR>(this));
    for (unsigned value = 0; value < harnessCount; ++value) {
        SendMessageW(get(ToolSelector), CB_ADDSTRING, 0,
                     reinterpret_cast<LPARAM>(toolInfo(static_cast<Tool>(value)).name.data()));
    }
    SendMessageW(get(ToolSelector), CB_SETCURSEL, 0, 0);
    status(ToolStatus);
    path(ToolPath);
    button(ToolPathAction, L"更改路径");
    attachPathTooltip();
    button(InstallTool, L"安装");
    button(UninstallTool, L"卸载");

    label(ManagerLabel, L"管理工具");
    label(ManagerName, L"CC Switch");
    status(ManagerStatus);
    status(ImportStatus);
    path(ManagerPath);
    button(ChooseManagerPath, L"更改目录");
    button(ViewManagerPath, L"查看路径");
    button(InstallManager, L"安装");
    button(OpenManager, L"打开");
    button(UninstallManager, L"卸载");

    label(ActivationLabel, L"激活码");
    create(ActivationCode, L"EDIT", L"", ES_AUTOHSCROLL | ES_PASSWORD | WS_TABSTOP);
    SendMessageW(get(ActivationCode), EM_SETLIMITTEXT, 2048, 0);
    SendMessageW(get(ActivationCode), EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"输入激活码"));
    button(CopyActivation, L"复制激活码");
    button(ToggleMask, L"显示激活码");
    button(Acquire, L"获取 API 配置");
    button(CopyKey, L"复制KEY");
    button(Configure, configureCaption(Tool::Codex).c_str());
    path(ApiAddress);
    button(CopyApiAddress, L"复制 API 地址");

    label(LaunchLabel, L"启动");
    status(ConfigurationStatus, L"待配置");
    button(Test, L"测试连接");
    button(Launch, L"启动 Codex");
    create(Notice, L"STATIC", L"", SS_LEFT | SS_NOPREFIX);
    create(CancelDownload, WC_LINK, L"<a>取消</a>", WS_TABSTOP);
    create(OpenStoreLink, WC_LINK, L"<a>打开商店</a>", WS_TABSTOP);
    button(Refresh, L"重新检测");
    button(MinimizeWindow, L"最小化");
    button(CloseWindowButton, L"关闭");

    modelWindow_ = CreateWindowExW(WS_EX_TOOLWINDOW, modelWindowClass, L"选择模型", WS_POPUP | WS_CLIPCHILDREN,
                                   0, 0, 0, 0, window_, nullptr, instance_, this);
    if (modelWindow_) {
        create(ModelList, WC_LISTVIEWW, L"模型列表", WS_TABSTOP | LVS_REPORT | LVS_NOCOLUMNHEADER, 0, modelWindow_);
        ListView_SetExtendedListViewStyle(get(ModelList), LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        LVCOLUMNW modelColumn{};
        modelColumn.mask = LVCF_WIDTH;
        ListView_InsertColumn(get(ModelList), 0, &modelColumn);
        create(ModelSummary, L"STATIC", L"", SS_CENTERIMAGE | SS_NOPREFIX, 0, modelWindow_);
        create(ModelWarning, L"STATIC", L"", SS_RIGHT | SS_CENTERIMAGE | SS_NOPREFIX, 0, modelWindow_);
        create(ConfirmModels, L"BUTTON", L"确认配置", WS_TABSTOP | BS_OWNERDRAW, 0, modelWindow_);
        create(CancelModels, L"BUTTON", L"取消", WS_TABSTOP | BS_OWNERDRAW, 0, modelWindow_);
    }
}

void Application::attachPathTooltip() {
    pathTooltip_ = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr, WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                                   0, 0, 0, 0, window_, nullptr, instance_, nullptr);
    if (!pathTooltip_) return;
    // The parent owns the hit rectangle so it still tracks a disabled button.
    TOOLINFOW tip{};
    tip.cbSize = sizeof(tip);
    tip.uFlags = TTF_SUBCLASS;
    tip.hwnd = window_;
    tip.uId = ToolPathAction;
    tip.lpszText = const_cast<wchar_t*>(installPathUnsupported);
    SendMessageW(pathTooltip_, TTM_ADDTOOLW, 0, reinterpret_cast<LPARAM>(&tip));
    SendMessageW(pathTooltip_, TTM_ACTIVATE, FALSE, 0);
}

HFONT Application::font(int size, int weight) const {
    return CreateFontW(-px(size), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

void Application::setFonts() {
    const auto previous = std::array{bodyFont_, labelFont_, secondaryFont_};
    bodyFont_ = font(17, FW_NORMAL);
    labelFont_ = font(19, FW_SEMIBOLD);
    secondaryFont_ = font(15, FW_NORMAL);
    for (int id = ToolLabel; id < EndControls; ++id) {
        const auto control = static_cast<Control>(id);
        auto face = bodyFont_;
        if (control == ToolLabel || control == ManagerLabel || control == ManagerName ||
            control == ActivationLabel || control == LaunchLabel || control == Launch) face = labelFont_;
        if (control == ToolPath || control == ManagerPath || control == ApiAddress || control == Notice ||
            control == CancelDownload || control == OpenStoreLink ||
            control == ToolPathAction ||
            control == ChooseManagerPath || control == ViewManagerPath || control == OpenManager ||
            control == UninstallTool || control == UninstallManager || control == ModelSummary || control == ModelWarning ||
            control == ModelList || control == ConfirmModels || control == CancelModels) face = secondaryFont_;
        SendMessageW(get(control), WM_SETFONT, reinterpret_cast<WPARAM>(face), TRUE);
    }
    SendMessageW(get(ToolSelector), CB_SETITEMHEIGHT, static_cast<WPARAM>(-1), px(30));
    SendMessageW(get(ToolSelector), CB_SETITEMHEIGHT, 0, px(30));
    SendMessageW(get(ActivationCode), EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, px(4)));
    for (const auto value : previous) if (value) DeleteObject(value);
    if (modelChoice_) measureModelColumn();
}

void Application::place(Control control, int x, int y, int width, int height) {
    SetWindowPos(get(control), nullptr, content_.left + px(x), content_.top + px(y), px(width), px(height),
                 SWP_NOACTIVATE | SWP_NOZORDER);
}

void Application::layout() {
    RECT client{};
    GetClientRect(window_, &client);
    const int width = std::min(980, MulDiv(client.right, 96, dpi_));
    const int origin = (client.right - px(width)) / 2;
    const int caption = customCaption_ ? captionHeight() : 0;
    const int captionButton = px(captionButtonWidth);
    const auto placeCaptionButton = [&](Control control, int rightOffset) {
        SetWindowPos(get(control), nullptr, client.right - rightOffset, 0, captionButton, caption,
                     SWP_NOACTIVATE | SWP_NOZORDER);
    };
    placeCaptionButton(MinimizeWindow, 2 * captionButton);
    placeCaptionButton(CloseWindowButton, captionButton);
    const int top = caption + std::max(0L, (client.bottom - caption - px(windowHeight)) / 2);
    content_ = {origin, top, origin + px(width), top + px(windowHeight)};

    constexpr int left = 32, field = 162, actionsInset = 17, gap = 12;
    const int edge = width - 18;
    int launchWidth = 164;
    int widestLaunch = launchWidth;
    int configureWidth = 0;
    int apiTextWidth = 0;
    int minimumStatusWidth = 142;
    const bool downloading = work_.valid() && job_ == Job::Install && installStage_.load() == InstallStage::Downloading;
    const bool offerStore = storeLinkOffered_ && !work_.valid() && !installed_ && hasStoreInstaller(selected());
    int noticeWidth = edge - left;
    int noticeLinkWidth = 0;
    if (const auto dc = GetDC(window_)) {
        const auto measure = [&](std::wstring_view text, HFONT font) {
            const auto oldFont = SelectObject(dc, font);
            SIZE size{};
            GetTextExtentPoint32W(dc, text.data(), static_cast<int>(text.size()), &size);
            SelectObject(dc, oldFont);
            return MulDiv(size.cx, 96, dpi_);
        };
        for (unsigned index = 0; index < harnessCount; ++index) {
            const auto tool = static_cast<Tool>(index);
            const auto caption = L"启动 " + std::wstring(toolInfo(tool).name);
            const int buttonWidth = std::max(164, measure(caption, labelFont_) + 26);
            widestLaunch = std::max(widestLaunch, buttonWidth);
            if (tool == selected()) launchWidth = buttonWidth;
        }
        configureWidth = measure(configureCaption(selected()), bodyFont_) + 24;
        minimumStatusWidth = measure(configuredUntestedCaption, bodyFont_) + 23;
        if (config_) apiTextWidth = measure(apiAddressCaption(), secondaryFont_) + 4;
        if (downloading || offerStore) {
            wchar_t status[128]{};
            GetWindowTextW(get(Notice), status, static_cast<int>(std::size(status)));
            noticeLinkWidth = measure(downloading ? L"取消" : L"打开商店", secondaryFont_) + 4;
            noticeWidth = std::min(noticeWidth - noticeLinkWidth, measure(status, secondaryFont_) + 10);
        }
        ReleaseDC(window_, dc);
    }
    const int requiredActionsWidth = widestLaunch + gap + 84;
    const int fieldWidth = std::min(368 + (width - windowWidth) / 2,
                                    edge - field - actionsInset - requiredActionsWidth);
    const int fieldEnd = field + fieldWidth;
    const int right = fieldEnd + actionsInset;
    const int actionsWidth = edge - right;
    const int halfWidth = (actionsWidth - gap) / 2;
    const int secondAction = right + halfWidth + gap;
    const int smallAction = (actionsWidth - 2 * gap) / 3;
    const int middleAction = right + smallAction + gap;
    const int lastAction = edge - smallAction;
    constexpr int toolActionsY = 74, managerActionsY = 164, actionHeight = 30;

    place(ToolLabel, left, 34, 120, 36);
    place(ToolSelector, field, 34, fieldWidth, 42 + 30 * harnessCount);
    place(ToolStatus, right, 34, actionsWidth, 36);
    place(ToolPath, field, 76, fieldWidth, 22);
    place(ToolPathAction, right, toolActionsY, smallAction, actionHeight);
    if (pathTooltip_) {
        TOOLINFOW tip{};
        tip.cbSize = sizeof(tip);
        tip.hwnd = window_;
        tip.uId = ToolPathAction;
        GetWindowRect(get(ToolPathAction), &tip.rect);
        MapWindowPoints(nullptr, window_, reinterpret_cast<POINT*>(&tip.rect), 2);
        SendMessageW(pathTooltip_, TTM_NEWTOOLRECTW, 0, reinterpret_cast<LPARAM>(&tip));
    }
    place(UninstallTool, middleAction, toolActionsY, smallAction, actionHeight);
    place(InstallTool, lastAction, toolActionsY, smallAction, actionHeight);

    place(ManagerLabel, left, 129, 120, 36);
    place(ManagerName, field, 129, fieldWidth, 36);
    place(ManagerStatus, right, 129, edge - right - 103, 32);
    place(ImportStatus, edge - 96, 129, 96, 32);
    place(ManagerPath, field, 165, fieldWidth, 24);
    place(ViewManagerPath, right, managerActionsY, smallAction, actionHeight);
    place(ChooseManagerPath, middleAction, managerActionsY, smallAction, actionHeight);
    place(InstallManager, lastAction, managerActionsY, smallAction, actionHeight);
    place(OpenManager, lastAction, managerActionsY, smallAction, actionHeight);
    place(UninstallManager, middleAction, managerActionsY, smallAction, actionHeight);

    place(ActivationLabel, left, 226, 120, 36);
    activationFrame_ = {origin + px(field), top + px(226), origin + px(fieldEnd), top + px(262)};
    place(ActivationCode, field + 14, 234, fieldWidth - 88, 23);
    place(CopyActivation, fieldEnd - 70, 229, 33, 30);
    place(ToggleMask, fieldEnd - 37, 229, 33, 30);
    place(Acquire, right, 226, halfWidth, 32);
    place(CopyKey, secondAction, 226, edge - secondAction, 32);
    place(Configure, right, 269, std::clamp(configureWidth, halfWidth, actionsWidth), 36);
    const auto addressWidth = std::min(apiTextWidth, fieldWidth - 32);
    place(ApiAddress, field, 269, addressWidth, 32);
    place(CopyApiAddress, field + addressWidth, 270, 32, 30);

    constexpr int launchY = 332, checkWidth = 78, checkGap = 7;
    const int checksRight = std::clamp(field + minimumStatusWidth + 2 * (checkWidth + checkGap),
                                       fieldEnd, edge - widestLaunch - gap);
    const int testLeft = checksRight - checkWidth;
    const int refreshLeft = testLeft - checkGap - checkWidth;
    const int statusRight = refreshLeft - checkGap;
    place(LaunchLabel, left, launchY, 120, 40);
    place(ConfigurationStatus, field, launchY, statusRight - field, 40);
    place(Refresh, refreshLeft, launchY, checkWidth, 40);
    place(Test, testLeft, launchY, checkWidth, 40);
    place(Launch, edge - launchWidth, launchY, launchWidth, 40);
    place(Notice, left, 377, noticeWidth, 29);
    place(CancelDownload, left + noticeWidth, 377, noticeLinkWidth, 29);
    place(OpenStoreLink, left + noticeWidth, 377, noticeLinkWidth, 29);
    show(CancelDownload, downloading);
    show(OpenStoreLink, offerStore);
    positionModelPicker();
}

LRESULT CALLBACK Application::selectorProcedure(HWND window, UINT message, WPARAM w, LPARAM l,
                                                UINT_PTR, DWORD_PTR context) {
    const auto* app = reinterpret_cast<Application*>(context);
    if (message == WM_CONTEXTMENU) return SendMessageW(app->window_, message, reinterpret_cast<WPARAM>(window), l);
    if (message == WM_PAINT) {
        PAINTSTRUCT paint{};
        const auto dc = BeginPaint(window, &paint);
        app->drawSelector(dc);
        EndPaint(window, &paint);
        return 0;
    }
    if (message == WM_PRINTCLIENT) {
        app->drawSelector(reinterpret_cast<HDC>(w));
        return 0;
    }
    const auto result = DefSubclassProc(window, message, w, l);
    if (message == WM_ENABLE || message == WM_SETFOCUS || message == WM_KILLFOCUS || message == CB_SETCURSEL) {
        InvalidateRect(window, nullptr, FALSE);
    }
    return result;
}

void Application::drawSelector(HDC dc) const {
    const auto selector = get(ToolSelector);
    RECT rect{};
    GetClientRect(selector, &rect);
    const bool enabled = IsWindowEnabled(selector);
    const bool expanded = SendMessageW(selector, CB_GETDROPPEDSTATE, 0, 0) != 0;
    const auto edge = enabled && (expanded || GetFocus() == selector) ? accent : border;
    FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    roundedBox(dc, rect, px(5), background, edge);
    RECT content = rect;
    content.left += px(15);
    content.right -= px(37);
    paintText(dc, content, bodyFont_, enabled ? textColor : disabledText,
              toolInfo(selected()).name.data(), DT_LEFT | DT_END_ELLIPSIS);

    const float x = static_cast<float>(rect.right - px(20));
    const float y = static_cast<float>((rect.top + rect.bottom) / 2);
    const float dx = static_cast<float>(px(5)), dy = static_cast<float>(px(3));
    Gdiplus::Graphics graphics(dc);
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    Gdiplus::Pen pen(paintColor(enabled ? textColor : disabledText), 1.6f * dpi_ / 96);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const auto direction = expanded ? -dy : dy;
    const Gdiplus::PointF points[]{{x - dx, y - direction}, {x, y + direction}, {x + dx, y - direction}};
    graphics.DrawLines(&pen, points, std::size(points));
}

void Application::drawChoice(const DRAWITEMSTRUCT& item) const {
    if (item.itemID >= harnessCount) return;
    const auto fill = CreateSolidBrush(item.itemState & ODS_SELECTED ? RGB(232, 242, 255) : background);
    FillRect(item.hDC, &item.rcItem, fill);
    DeleteObject(fill);
    auto content = item.rcItem;
    content.left += px(15);
    paintText(item.hDC, content, bodyFont_, textColor, toolInfo(static_cast<Tool>(item.itemID)).name.data(), DT_LEFT);
}

void Application::drawStatus(const DRAWITEMSTRUCT& item) const {
    const auto tool = selected();
    const auto index = static_cast<unsigned>(tool);
    COLORREF dot = gray;
    switch (item.CtlID) {
    case ToolStatus: if (installed_) dot = green; break;
    case ManagerStatus: if (manager_) dot = green; break;
    case ImportStatus:
        if (usesLocalModelFile(tool)) dot = green;
        else if (managerLaunch_ == LaunchState::Failed) dot = red;
        else if (managerLaunch_ == LaunchState::Requested) dot = amber;
        else if (supportsImport(manager_, tool)) dot = green;
        break;
    case ConfigurationStatus:
        if (config_ && config_->expired()) dot = red;
        else if (applied_ && verified_[index]) dot = green;
        else if (applied_ || pending_[index]) dot = amber;
        break;
    default: return;
    }
    FillRect(item.hDC, &item.rcItem, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    auto content = item.rcItem;
    const int diameter = px(12);
    const auto y = (content.top + content.bottom - diameter) / 2;
    {
        Gdiplus::Graphics graphics(item.hDC);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::SolidBrush brush(paintColor(dot));
        graphics.FillEllipse(&brush, static_cast<int>(content.left), static_cast<int>(y), diameter, diameter);
    }
    content.left += px(22);
    wchar_t caption[160]{};
    GetWindowTextW(item.hwndItem, caption, std::size(caption));
    paintText(item.hDC, content, bodyFont_, textColor, caption, DT_LEFT | DT_END_ELLIPSIS);
}

void Application::drawButton(const DRAWITEMSTRUCT& item) const {
    const auto id = static_cast<Control>(item.CtlID);
    const bool disabled = (item.itemState & ODS_DISABLED) != 0;
    const bool pressed = (item.itemState & ODS_SELECTED) != 0;
    const bool focused = (item.itemState & ODS_FOCUS) != 0;
    const bool removesProgram = id == UninstallTool || id == UninstallManager;
    const bool secondary = removesProgram || id == ToolPathAction || id == ChooseManagerPath ||
        id == ViewManagerPath || id == OpenManager || id == CancelModels;
    const bool acquired = id == Acquire && !work_.valid() && activationAcquired();
    const bool icon = id == ToggleMask || id == CopyActivation || id == CopyApiAddress;
    const bool primary = id == Launch && !disabled;
    auto fill = background;
    if (disabled) fill = RGB(248, 249, 251);
    else if (pressed) fill = RGB(236, 243, 253);
    auto outline = disabled ? RGB(203, 208, 215) : border;
    auto color = disabled ? disabledText : textColor;
    if (primary) {
        fill = pressed ? RGB(0, 80, 171) : accent;
        outline = fill;
        color = background;
    } else if (acquired) {
        color = RGB(0, 126, 17);
        outline = color;
    } else if (removesProgram && !disabled) {
        color = RGB(164, 35, 35);
    } else if (secondary && !disabled) {
        color = pressed ? RGB(0, 74, 157) : accent;
    }
    FillRect(item.hDC, &item.rcItem, static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
    if (!icon) roundedBox(item.hDC, item.rcItem, px(buttonCornerRadius), fill, outline);

    if (icon) {
        const auto x = static_cast<float>((item.rcItem.left + item.rcItem.right) / 2);
        const auto y = static_cast<float>((item.rcItem.top + item.rcItem.bottom) / 2);
        const auto scale = static_cast<float>(dpi_) / 96;
        Gdiplus::Graphics graphics(item.hDC);
        graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        graphics.TranslateTransform(x, y);
        graphics.ScaleTransform(scale, scale);
        Gdiplus::Pen pen(paintColor(disabled ? gray : pressed ? accent : RGB(72, 76, 81)), 1.45f);
        if (id == ToggleMask) {
            Gdiplus::GraphicsPath eye;
            eye.AddBezier(-9.f, 0.f, -4.f, -8.f, 4.f, -8.f, 9.f, 0.f);
            eye.AddBezier(9.f, 0.f, 4.f, 8.f, -4.f, 8.f, -9.f, 0.f);
            eye.CloseFigure();
            graphics.DrawPath(&pen, &eye);
            graphics.DrawEllipse(&pen, -2.6f, -2.6f, 5.2f, 5.2f);
            if (visibleCode_) {
                Gdiplus::Pen gap(paintColor(background), 3.5f);
                graphics.DrawLine(&gap, -8.f, -7.f, 8.f, 7.f);
                graphics.DrawLine(&pen, -8.f, -7.f, 8.f, 7.f);
            }
        } else {
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            const Gdiplus::PointF back[]{{-3.f, -3.f}, {-3.f, -7.f}, {7.f, -7.f}, {7.f, 3.f}, {3.f, 3.f}};
            graphics.DrawLines(&pen, back, static_cast<int>(std::size(back)));
            graphics.DrawRectangle(&pen, -7.f, -3.f, 10.f, 10.f);
        }
    } else {
        wchar_t caption[160]{};
        GetWindowTextW(item.hwndItem, caption, std::size(caption));
        const auto face = id == Launch ? labelFont_ : secondary ? secondaryFont_ : bodyFont_;
        paintText(item.hDC, item.rcItem, face, color, caption, DT_CENTER | DT_END_ELLIPSIS);
    }
    if (focused && !(item.itemState & ODS_NOFOCUSRECT)) {
        auto rect = item.rcItem;
        InflateRect(&rect, -px(4), -px(4));
        DrawFocusRect(item.hDC, &rect);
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
    if (modelChoice_ && (!installed_ || !canUse || modelChoice_->tool != tool ||
                        modelChoice_->available != config_->availableModels)) {
        closeModelPicker();
    }
    set(ToolLabel, tool == Tool::ClaudeCode ? L"命令行工具" : L"桌面工具");
    set(ToolStatus, versionLabel(installed_));
    std::wstring toolPath;
    if (installed_) toolPath = installed_.path.wstring();
    else if (info.configurablePath) toolPath = destination(tool).wstring();
    set(ToolPath, toolPath);
    show(ToolPath, !toolPath.empty());
    set(ToolPathAction, installed_ ? L"查看路径" : L"更改路径");
    enable(ToolPathAction, !busy && (installed_ ? !installed_.path.empty() : info.configurablePath));
    if (pathTooltip_) SendMessageW(pathTooltip_, TTM_ACTIVATE, !installed_ && !info.configurablePath, 0);
    show(InstallTool, !installed_);
    show(UninstallTool, static_cast<bool>(installed_));

    set(ManagerStatus, versionLabel(manager_));
    set(ImportStatus, usesLocalModelFile(tool) ? (tool == Tool::CodeBuddy ? L"IDE 直配" : L"本地配置") :
        managerLaunch_ == LaunchState::Failed ? L"启动失败" :
        managerLaunch_ == LaunchState::Requested ? L"待启动验证" :
        canImport ? L"可配置" : L"未就绪");
    set(ManagerPath, manager_ ? manager_.path.wstring() : destination(Tool::Switch).wstring());
    show(ChooseManagerPath, !manager_);
    show(InstallManager, !manager_);
    show(OpenManager, static_cast<bool>(manager_));
    show(UninstallManager, static_cast<bool>(manager_));
    if (manager_ && !usesLocalModelFile(tool) && !canImport) {
        show(InstallManager, true);
        show(OpenManager, false);
        set(InstallManager, L"获取新版");
    } else {
        set(InstallManager, L"安装");
    }

    set(Launch, L"启动 " + std::wstring(info.name));
    set(ApiAddress, apiAddressCaption());
    show(CopyApiAddress, config_.has_value());
    const bool hasCode = GetWindowTextLengthW(get(ActivationCode)) > 0;
    const bool acquired = activationAcquired();
    set(Acquire, busy && job_ == Job::Acquire ? L"获取中…" : acquired ? L"已获取" :
                 canUse ? L"重新获取" : L"获取 API 配置");
    set(ConfigurationStatus, config_ && config_->expired() ? L"Key 已到期" :
        canUse && config_->availableModels.empty() ? L"缺少可用模型" :
        applied_ && verified_[index] ? L"连接正常" :
        applied_ ? configuredUntestedCaption : pending_[index] ? L"待确认" : L"待配置");
    for (const auto control : {ToolSelector, InstallTool, UninstallTool, ChooseManagerPath,
                              ViewManagerPath, InstallManager, OpenManager, UninstallManager, ActivationCode, ToggleMask,
                              Refresh}) enable(control, !busy);
    enable(Launch, !busy && static_cast<bool>(installed_));
    enable(Acquire, !busy && hasCode && !acquired);
    enable(CopyActivation, !busy && hasCode);
    enable(CopyApiAddress, !busy && config_.has_value());
    enable(CopyKey, !busy && canUse);
    enable(Configure, !busy && (!installed_ || (canUse && !config_->availableModels.empty())));
    set(Configure, modelChoice_ ? L"收起" : configureCaption(tool));
    enable(ModelList, !busy && modelChoice_.has_value());
    enable(CancelModels, !busy && modelChoice_.has_value());
    if (modelChoice_) updateModelSummary();
    enable(Test, !busy && canUse && applied_);
    layout();
    for (const auto control : {ToolStatus, ManagerStatus, ImportStatus, ConfigurationStatus, Acquire, Launch}) {
        InvalidateRect(get(control), nullptr, FALSE);
    }
}

void Application::notice(const std::wstring& value, bool offerStore) {
    const bool linkChanged = storeLinkOffered_ != offerStore;
    storeLinkOffered_ = offerStore;
    set(Notice, value);
    if (job_ == Job::Install || offerStore || linkChanged) layout();
}

void Application::reportDownload(DownloadProgress progress) {
    const std::lock_guard lock(downloadMutex_);
    if (progress.received > downloadProgress_.received) {
        downloadTransferred_ += progress.received - downloadProgress_.received;
    }
    downloadProgress_ = progress;
}

void Application::updateDownloadNotice() {
    DownloadProgress progress;
    std::uint64_t transferred = 0;
    {
        const std::lock_guard lock(downloadMutex_);
        progress = downloadProgress_;
        transferred = downloadTransferred_;
    }
    const auto now = std::chrono::steady_clock::now();
    const auto seconds = std::chrono::duration<double>(now - lastDownloadSample_).count();
    const auto bytes = transferred - lastDownloadBytes_;
    lastDownloadSample_ = now;
    lastDownloadBytes_ = transferred;

    const auto status = downloadCaption(progress, seconds > 0 ? static_cast<double>(bytes) / seconds : 0);
    wchar_t previous[128]{};
    GetWindowTextW(get(Notice), previous, static_cast<int>(std::size(previous)));
    if (status != previous) notice(status);
}

void Application::launch(Tool tool, const Installation& installation, std::wstring guidance) {
    fs::path project;
    if (tool == Tool::ClaudeCode) {
        project = chooseDirectory(window_, userHome(), L"选择 Claude Code 项目目录");
        if (project.empty()) return;
    }
    launchGuidance_ = std::move(guidance);
    startJob(Job::Launch, tool, L"正在启动 " + std::wstring(toolInfo(tool).name) + L"…",
             [tool, installation, project] {
                 return WorkResult{{}, {}, tool == Tool::ClaudeCode ? launchConsole(installation, project) :
                                   launchApplication(installation, tool == Tool::Codex)};
             });
}

void Application::locate(Tool tool) {
    const auto path = chooseExecutable(window_, tool);
    if (path.empty()) return;
    if (!detectExecutable(tool, path)) {
        notice(L"请选择当前工具对应的可执行文件。");
        return;
    }
    if (!writePreference(preferenceKey(L"Location.", tool), path.wstring())) {
        notice(L"无法保存应用位置。");
        return;
    }
    refresh();
    notice(L"已定位应用程序。");
}

void Application::viewPath(Tool tool) {
    const auto& installation = tool == Tool::Switch ? manager_ : installed_;
    if (!installation) {
        locate(tool);
        return;
    }
    if (!openShell(installation.path.wstring())) notice(L"无法打开安装目录。请检查目录是否可访问。");
}

void Application::selectPath(Tool tool) {
    const auto path = chooseDirectory(window_, destination(tool).parent_path());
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

bool Application::activationAcquired() const {
    return config_ && !config_->expired() &&
        (GetWindowTextLengthW(get(ActivationCode)) == 0 || acquiredForCode_[static_cast<unsigned>(selected())]);
}

std::wstring Application::apiAddressCaption() const {
    return config_ ? L"API 地址  " + wide(config_->apiAddress()) : L"";
}

void Application::synchronizeConfig() {
    const auto index = static_cast<unsigned>(selected());
    applied_ = config_ && !config_->model.empty() && configurationMatches(selected(), *config_);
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
            if (stage == InstallStage::Downloading) updateDownloadNotice();
            if (stage != shownInstallStage_) {
                shownInstallStage_ = stage;
                switch (stage) {
                case InstallStage::Downloading: break;
                case InstallStage::Cancelling: notice(L"正在取消下载…"); break;
                case InstallStage::Checking: notice(L"正在校验官方安装包…"); break;
                case InstallStage::Unpacking:
                    notice(jobTool_ == Tool::ClaudeCode ? L"正在解压 Claude Code 安装包…" : L"正在解压 CC Switch 便携版…");
                    break;
                case InstallStage::Installing: notice(L"正在安装…"); break;
                case InstallStage::Running: notice(L"正在安装…请在安装向导中完成操作。"); break;
                case InstallStage::Deploying: notice(L"Windows 正在部署安装包…"); break;
                }
            }
        }
        return;
    }
    checkUninstalls();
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
        try {
            finishGatewayConfiguration();
            if (applied_) {
                redraw();
                notice(L"配置已生效。请完全退出应用后再启动。");
            }
        } catch (const UserError& error) {
            pending_[index] = false;
            redraw();
            notice(error.message());
        } catch (const std::exception&) {
            pending_[index] = false;
            redraw();
            notice(L"无法完成配置。请检查配置文件权限或格式后重新点击「配置」。");
        }
    }
    if (config_ && config_->expired() && (IsWindowEnabled(get(CopyKey)) || IsWindowEnabled(get(Test)))) redraw();
}

void Application::checkUninstalls() {
    const auto now = std::chrono::steady_clock::now();
    if (now < nextUninstallCheck_) return;
    nextUninstallCheck_ = now + std::chrono::seconds(2);
    for (unsigned index = 0; index < pendingUninstalls_.size(); ++index) {
        auto& pending = pendingUninstalls_[index];
        const auto tool = static_cast<Tool>(index);
        if (pending && now >= pending->deadline) pending.reset();
        if (pending) {
            const auto remaining = pending->target.executable.empty() ? detectInstallation(tool, {}) :
                detectExecutable(tool, pending->target.executable);
            if (sameInstallation(pending->target, remaining)) continue;
        } else {
            if (tool == Tool::Switch || readPreference(preferenceKey(L"UninstallPending.", tool)) != L"1" ||
                detectInstallation(tool, preferred(tool))) continue;
        }
        completeUninstall(tool);
    }
}

void Application::trackUninstall(Tool tool, const Installation& target) {
    pendingUninstalls_[static_cast<unsigned>(tool)] =
        PendingUninstall{target, std::chrono::steady_clock::now() + std::chrono::minutes(10)};
    if (tool != Tool::Switch) writePreference(preferenceKey(L"UninstallPending.", tool), L"1");
}

void Application::completeUninstall(Tool tool) {
    const auto name = std::wstring(toolInfo(tool).name);
    const auto index = static_cast<unsigned>(tool);
    pendingUninstalls_[index].reset();
    const bool anotherCopy = static_cast<bool>(detectInstallation(tool, preferred(tool)));
    const bool relevant = tool == Tool::Switch || tool == selected();
    std::wstring message = L"已卸载 " + name + L"。";
    if (tool != Tool::Switch) {
        writePreference(preferenceKey(L"UninstallPending.", tool), L"");
        if (!anotherCopy) {
            pending_[index] = false;
            verified_[index] = false;
            acquiredForCode_[index] = false;
            storePending_[index] = false;
            if (tool == selected()) closeModelPicker();
            try {
                removeUninstalledConfiguration(tool, appDataDirectory());
                message += L"再次安装后请重新配置。";
            } catch (const UserError& error) {
                message += L"部分配置未能清理。" + error.message();
                notice(message);
            } catch (const std::exception&) {
                message += L"部分配置未能清理，请检查配置文件权限或格式。";
                notice(message);
            }
        }
    }
    if (anotherCopy) message += L"仍检测到另一安装副本。";
    if (relevant) {
        refresh();
        notice(message);
    }
}

void Application::finishJob() {
    const bool offerStore = job_ == Job::OpenStore || (job_ == Job::Install && hasStoreInstaller(jobTool_));
    try {
        const auto result = work_.get();
        switch (job_) {
        case Job::Acquire: {
            closeModelPicker();
            config_ = result.configuration;
            verified_[static_cast<unsigned>(jobTool_)] = false;
            pending_[static_cast<unsigned>(jobTool_)] = false;
            acquiredForCode_[static_cast<unsigned>(jobTool_)] = true;
            if (visibleCode_) {
                visibleCode_ = false;
                set(ToggleMask, L"显示激活码");
                SendMessageW(get(ActivationCode), EM_SETPASSWORDCHAR, 0x25cf, 0);
                InvalidateRect(get(ToggleMask), nullptr, FALSE);
            }
            synchronizeConfig();
            std::wstring status = config_->model.empty() ? L"已获取 API 配置。网关未返回当前工具可用的模型。" :
                                                          L"已获取 API 配置，Key 已加密保存。";
            try {
                saveRememberedActivation({activationCode(), acquiredForCode_}, appDataDirectory());
            } catch (const std::exception&) {
                status += L"激活码未能保存。";
            }
            notice(status);
            break;
        }
        case Job::Install:
            if (result.install && result.install->installation && !result.install->installation.executable.empty()) {
                if (jobTool_ == Tool::ClaudeCode) {
                    writePreference(preferenceKey(L"ManagedPortable.", jobTool_), result.install->installation.executable.wstring());
                }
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
                else notice(L"安装完成，已检测到应用程序。");
            } else if (result.install && !result.install->guidance.empty()) {
                notice(result.install->guidance);
            } else {
                notice(jobTool_ == Tool::Switch ? L"尚未检测到 CC Switch。可重新检测，或通过管理工具的「查看路径」定位。" :
                                                  L"尚未检测到应用。可重新检测，或右键工具下拉框手动定位。", offerStore);
            }
            break;
        case Job::OpenStore:
            storePending_[static_cast<unsigned>(jobTool_)] = true;
            if (jobTool_ == Tool::Claude) writePreference(claudeSetupPending, L"1");
            notice(L"已请求打开 Microsoft Store，请在商店中完成安装。", true);
            break;
        case Job::Uninstall: {
            const auto name = std::wstring(toolInfo(jobTool_).name);
            const auto& [code, stillInstalled, target] = *result.uninstall;
            if (code == ERROR_CANCELLED || code == ERROR_INSTALL_USEREXIT ||
                code == static_cast<DWORD>(HRESULT_FROM_WIN32(ERROR_CANCELLED))) {
                notice(L"已取消卸载 " + name + L"。");
            } else if (code == ERROR_SUCCESS_REBOOT_REQUIRED || code == ERROR_SUCCESS_REBOOT_INITIATED) {
                trackUninstall(jobTool_, target);
                notice(L"请重启 Windows 以完成 " + name + L" 的卸载。");
            } else if (code == ERROR_NOT_FOUND) {
                notice(L"未找到 " + name + L" 注册的卸载程序。请通过原安装渠道卸载。");
            } else if (code != ERROR_SUCCESS) {
                notice(L"卸载 " + name + L" 失败（Windows 错误 " + launchError(code) + L"）。");
            } else if (stillInstalled) {
                // NSIS can launch a temporary copy of the wizard and exit before removal begins.
                trackUninstall(jobTool_, target);
                notice(L"请在 " + name + L" 的卸载向导中完成操作，助手会自动重新检测。");
            } else {
                completeUninstall(jobTool_);
            }
            break;
        }
        case Job::Test:
            synchronizeConfig();
            verified_[static_cast<unsigned>(jobTool_)] = applied_;
            notice(!applied_ ? L"网关已响应，本地配置有变动，请重新配置。" : L"API 地址、协议和模型已通过连接测试。");
            break;
        case Job::Import: {
            const auto outcome = *result.launch;
            managerLaunch_ = outcome.state;
            const auto index = static_cast<unsigned>(jobTool_);
            pending_[index] = outcome.state != LaunchState::Failed;
            synchronizeConfig();
            if (outcome.state == LaunchState::Failed) {
                notice(L"CC Switch 启动失败（Windows 错误 " + launchError(outcome.code) + L"）。");
            } else if (applied_) {
                notice(L"配置已生效。");
            } else if (outcome.state == LaunchState::Requested) {
                notice(L"已发起导入，尚未检测到 CC Switch 窗口。请查看 Windows 提示。");
            } else {
                notice(launchGuidance_);
            }
            break;
        }
        case Job::Launch: {
            const auto outcome = *result.launch;
            if (jobTool_ == Tool::Switch) managerLaunch_ = outcome.state;
            if (outcome.state == LaunchState::Failed) {
                notice(L"启动失败（Windows 错误 " + launchError(outcome.code) + L"）。");
            } else if (outcome.state == LaunchState::Requested) {
                notice(L"已发起启动，尚未检测到应用窗口。请查看 Windows 提示。");
            } else {
                notice(launchGuidance_.empty() ? L"已打开 " + std::wstring(toolInfo(jobTool_).name) : launchGuidance_);
            }
            break;
        }
        }
    } catch (const DownloadCancelled& error) {
        notice(error.message());
    } catch (const InstallCancelled& error) {
        notice(error.message());
    } catch (const UserError& error) {
        notice(error.message(), offerStore);
    } catch (const std::exception&) {
        notice(L"操作失败，请检查网络、文件权限或配置格式后重试。", offerStore);
    }
    redraw();
}

void Application::finishClaudeSetup() {
    storePending_[static_cast<unsigned>(Tool::Claude)] = false;
    try {
        prepareClaudeDeployment(localAppData());
        writePreference(claudeSetupPending, L"");
        notice(L"Claude Desktop 已安装，已写入第三方推理模式。请获取并应用网关配置。");
    } catch (const UserError& error) {
        writePreference(claudeSetupPending, L"1");
        notice(L"Claude Desktop 已安装，3P 设置写入失败。" + error.message());
    } catch (const std::exception&) {
        writePreference(claudeSetupPending, L"1");
        notice(L"Claude Desktop 已安装，3P 设置写入失败。请检查配置文件权限后点击「重新检测」。");
    }
}

void Application::install(Tool tool) {
    if (tool != Tool::Switch && !installed_ && readPreference(preferenceKey(L"UninstallPending.", tool)) == L"1") {
        completeUninstall(tool);
    }
    fs::path path;
    if (toolInfo(tool).configurablePath) {
        path = destination(tool);
        if (tool == Tool::Switch && manager_ && path.lexically_normal() == manager_.path.lexically_normal()) {
            path = path.parent_path() / L"CC Switch 4.0.60";
        }
    }
    shownInstallStage_ = InstallStage::Downloading;
    installStage_.store(shownInstallStage_);
    downloadStop_ = std::stop_source{};
    downloadProgress_ = {};
    downloadTransferred_ = 0;
    lastDownloadBytes_ = 0;
    lastDownloadSample_ = std::chrono::steady_clock::now();
    startJob(Job::Install, tool, downloadCaption({}, 0),
             [this, tool, path, stop = downloadStop_.get_token()] {
                 const DownloadOptions download{stop, [this](DownloadProgress progress) { reportDownload(progress); }};
                 return WorkResult{{}, installDesktopTool(window_, tool, path, download, [this](InstallStage stage) {
                     auto previous = installStage_.load();
                     do {
                         if (previous == InstallStage::Cancelling) throw DownloadCancelled();
                     } while (!installStage_.compare_exchange_weak(previous, stage));
                 })};
             });
}

void Application::openStore() {
    const auto tool = selected();
    if (work_.valid() || !storeLinkOffered_ || installed_ || !hasStoreInstaller(tool)) return;
    startJob(Job::OpenStore, tool, L"正在打开 Microsoft Store…", [tool] {
        openToolStore(tool);
        return WorkResult{};
    });
}

void Application::cancelDownload() {
    if (job_ != Job::Install || !work_.valid()) return;
    auto stage = InstallStage::Downloading;
    if (!installStage_.compare_exchange_strong(stage, InstallStage::Cancelling)) return;
    downloadStop_.request_stop();
    shownInstallStage_ = InstallStage::Cancelling;
    notice(L"正在取消下载…");
}

void Application::uninstall(Tool tool) {
    const auto& shown = tool == Tool::Switch ? manager_ : installed_;
    const auto location = preferred(tool);
    const auto current = detectInstallation(tool, location);
    if (!sameInstallation(current, shown)) {
        refresh();
        notice(L"安装状态已变化。请确认当前程序后再点击「卸载」。");
        return;
    }

    const auto name = std::wstring(toolInfo(tool).name);
    const auto caption = L"卸载 " + name;
    const auto cleanup = tool == Tool::Switch ? L"" : L"\n\n卸载后将清除该工具的 API 配置。再次安装后需要重新配置。";
    fs::path managed;
    if (tool == Tool::ClaudeCode) {
        managed = readPreference(preferenceKey(L"ManagedPortable.", tool));
        if (managed.empty()) managed = destination(tool) / L"claude.exe";
    }
    switch (uninstallRoute(tool, current, managed)) {
    case UninstallRoute::Windows: {
        const auto message = L"确定卸载 " + name + L"？\n\n" + current.path.wstring() +
            (current.packageFullName.empty() ? L"\n\n确认后将运行该应用的卸载程序。" :
             L"\n\nWindows 将从当前用户移除此应用。该应用的本地数据可能会被删除。") + cleanup;
        if (MessageBoxW(window_, message.c_str(), caption.c_str(), MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) != IDOK) return;
        pendingUninstalls_[static_cast<unsigned>(tool)].reset();
        startJob(Job::Uninstall, tool, L"正在卸载 " + name + L"…", [owner = window_, tool, current, location] {
            if (!sameInstallation(current, detectInstallation(tool, location))) {
                return WorkResult{{}, {}, {}, UninstallResult{ERROR_NOT_FOUND, false, {}}};
            }
            const auto code = uninstallWindowsTool(owner, tool, current);
            const auto stillInstalled = sameInstallation(current, detectInstallation(tool, location));
            return WorkResult{{}, {}, {}, UninstallResult{code, stillInstalled, current}};
        });
        return;
    }
    case UninstallRoute::ExternalClaudeCode:
        if (MessageBoxW(window_, (L"请通过原安装方式卸载 Claude Code。\n\n" + current.path.wstring() + cleanup +
                                  L"\n\n要打开程序所在的文件夹吗？").c_str(), L"卸载 Claude Code",
                        MB_YESNO | MB_ICONINFORMATION | MB_DEFBUTTON2) == IDYES) {
            if (!openShell(current.path.wstring())) throw UserError(L"无法打开程序所在的文件夹。");
            trackUninstall(tool, current);
        }
        return;
    case UninstallRoute::PortableFile:
        break;
    }

    const auto message = L"将以下程序文件移入回收站？\n\n" + current.executable.wstring() +
                         L"\n\n项目和同目录的其他文件会保留。" + cleanup;
    if (MessageBoxW(window_, message.c_str(), caption.c_str(), MB_OKCANCEL | MB_ICONQUESTION | MB_DEFBUTTON2) != IDOK) return;
    if (!recycleProgramFile(window_, tool, current, managed)) {
        refresh();
        throw UserError(L"程序文件未移除。请先退出程序，再试一次。");
    }
    completeUninstall(tool);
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

void Application::restoreActivationCode() {
    try {
        if (const auto activation = loadRememberedActivation(appDataDirectory())) {
            set(ActivationCode, activation->code);
            acquiredForCode_ = activation->acquiredForTool;
            redraw();
        }
    } catch (const std::exception&) {
        notice(L"无法读取上次使用的激活码，请重新输入。");
    }
}

void Application::copyCredential(Control control) {
    std::wstring value;
    std::wstring_view name;
    if (control == CopyActivation) {
        value = activationCode();
        name = L"激活码";
    } else if (control == CopyApiAddress && config_) {
        value = wide(config_->apiAddress());
        name = L"API 地址";
    } else if (control == CopyKey && config_ && !config_->expired()) {
        value = wide(config_->key);
        name = L"API Key";
    } else {
        redraw();
        notice(L"请先获取有效的 API 配置。");
        return;
    }
    if (value.empty()) return;
    notice(copyText(window_, value) ? L"已复制" + std::wstring(name) + L"。" :
                                      L"无法写入剪贴板，请稍后重试。");
}

void Application::finishGatewayConfiguration() {
    if (config_) finalizeGatewayConfiguration(selected(), *config_);
    synchronizeConfig();
}

int Application::modelFooterTop(int height) const {
    return std::max(px(modelInset), height - px(72));
}

void Application::drawModelPicker(HDC dc, const RECT& frame) const {
    const int radius = px(modelCornerRadius);
    const int stroke = std::max(1, px(1));
    const int innerRadius = std::max(1, radius - stroke);
    const int dividerY = modelFooterTop(frame.bottom);
    roundedBox(dc, frame, radius, modelBorder, modelBorder);

    // The rounded interiors leave a divider that joins the outer border at both ends.
    const auto fill = static_cast<HBRUSH>(GetStockObject(WHITE_BRUSH));
    const auto paintInterior = [&](int top, int bottom) {
        if (const auto area = roundedRegion({stroke, top, frame.right - stroke, bottom}, innerRadius)) {
            FillRgn(dc, area, fill);
            DeleteObject(area);
        }
    };
    paintInterior(stroke, dividerY);
    paintInterior(dividerY + stroke, frame.bottom - stroke);
    blendModelCorner(dc, frame);
}

void Application::blendModelCorner(HDC dc, const RECT& frame) const {
    if (!modelChoice_) return;
    const auto button = get(Configure);
    RECT buttonBounds{}, overlap{}, clip{};
    if (!GetWindowRect(button, &buttonBounds) || GetClipBox(dc, &clip) == ERROR) return;
    MapWindowPoints(HWND_DESKTOP, modelWindow_, reinterpret_cast<POINT*>(&buttonBounds), 2);
    if (!IntersectRect(&overlap, &frame, &buttonBounds) || !IntersectRect(&overlap, &overlap, &clip)) return;

    const int buttonDiameter = 2 * px(buttonCornerRadius);
    const auto modelShape = roundedRegion(frame, px(modelCornerRadius));
    const auto buttonShape = CreateRoundRectRgn(buttonBounds.left, buttonBounds.top, buttonBounds.right, buttonBounds.bottom,
                                               buttonDiameter, buttonDiameter);
    const auto buffer = CreateCompatibleDC(dc);
    const auto bitmap = CreateCompatibleBitmap(dc, overlap.right - overlap.left, overlap.bottom - overlap.top);
    if (modelShape && buttonShape && buffer && bitmap) {
        const auto previous = SelectObject(buffer, bitmap);
        DRAWITEMSTRUCT item{};
        item.CtlID = Configure;
        item.hwndItem = button;
        item.hDC = buffer;
        item.rcItem = buttonBounds;
        OffsetRect(&item.rcItem, -overlap.left, -overlap.top);
        if (!IsWindowEnabled(button)) item.itemState |= ODS_DISABLED;
        if (SendMessageW(button, BM_GETSTATE, 0, 0) & BST_PUSHED) item.itemState |= ODS_SELECTED;
        if (GetFocus() == button) item.itemState |= ODS_FOCUS;
        if (SendMessageW(button, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS) item.itemState |= ODS_NOFOCUSRECT;
        drawButton(item);

        const auto add = [](int top, int bottom) { return std::min(255, top + bottom); };
        for (LONG y = overlap.top; y < overlap.bottom; ++y) {
            for (LONG x = overlap.left; x < overlap.right; ++x) {
                if (!PtInRegion(modelShape, x, y) || !PtInRegion(buttonShape, x, y)) continue;
                const auto top = GetPixel(dc, x, y);
                const auto bottom = GetPixel(buffer, x - overlap.left, y - overlap.top);
                if (top == CLR_INVALID || bottom == CLR_INVALID) continue;
                SetPixelV(dc, x, y, RGB(add(GetRValue(top), GetRValue(bottom)), add(GetGValue(top), GetGValue(bottom)),
                                         add(GetBValue(top), GetBValue(bottom))));
            }
        }
        SelectObject(buffer, previous);
    }
    DeleteObject(bitmap);
    DeleteDC(buffer);
    DeleteObject(buttonShape);
    DeleteObject(modelShape);
}

void Application::positionModelPicker() {
    if (!modelChoice_ || !modelWindow_ || IsIconic(window_)) return;
    RECT anchor{};
    if (!GetWindowRect(get(Configure), &anchor)) return;
    MONITORINFO monitor{};
    monitor.cbSize = sizeof(monitor);
    if (!GetMonitorInfoW(MonitorFromRect(&anchor, MONITOR_DEFAULTTONEAREST), &monitor)) return;
    const auto& work = monitor.rcWork;
    const int buttons = px(confirmModelWidth) + px(modelButtonGap) + px(cancelModelWidth);
    const int scrollbar = GetSystemMetricsForDpi(SM_CXVSCROLL, dpi_);
    const int preferred = 2 * px(modelInset) + std::max(buttons, modelChoice_->columnWidth + scrollbar);
    const LONG width = std::min<LONG>(preferred, work.right - work.left);
    const int rows = static_cast<int>(std::clamp<std::size_t>(modelChoice_->available.size(), 3, 7));
    const LONG height = std::min<LONG>(px(88 + rows * 24), work.bottom - work.top);
    const LONG overlap = px(modelCornerOverlap);
    const auto fit = [&](LONG nearEdge, LONG farEdge, LONG start, LONG end, LONG length) {
        const LONG forward = farEdge - overlap;
        const LONG back = nearEdge + overlap - length;
        if (forward >= start && forward + length <= end) return forward;
        if (back >= start && back + length <= end) return back;
        return std::clamp(forward, start, end - length);
    };
    const LONG x = fit(anchor.left, anchor.right, work.left, work.right, width);
    const LONG y = fit(anchor.top, anchor.bottom, work.top, work.bottom, height);
    SetWindowPos(modelWindow_, nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    InvalidateRect(modelWindow_, nullptr, FALSE);
}

void Application::measureModelColumn() {
    const auto list = get(ModelList);
    ListView_SetColumnWidth(list, 0, LVSCW_AUTOSIZE);
    modelChoice_->columnWidth = ListView_GetColumnWidth(list, 0);
}

bool Application::modelStatusFits(int width) const {
    return width >= 2 * px(modelInset) + px(modelSummaryWidth) + px(modelButtonGap) + px(modelWarningWidth);
}

void Application::layoutModelPicker() {
    if (!modelChoice_ || !modelWindow_ || !get(ModelList)) return;
    RECT client{};
    GetClientRect(modelWindow_, &client);
    const int inset = px(modelInset), gap = px(modelButtonGap);
    const int edge = client.right - inset, width = std::max(0, edge - inset);
    const int footer = modelFooterTop(client.bottom);
    const bool separateStatus = modelStatusFits(client.right);
    const int warningWidth = separateStatus ? px(modelWarningWidth) : width;
    const auto placeModel = [&](Control id, int x, int y, int w, int h) {
        SetWindowPos(get(id), nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    };
    placeModel(ModelList, inset, inset, width, footer - inset);
    RECT listArea{};
    GetClientRect(get(ModelList), &listArea);
    ListView_SetColumnWidth(get(ModelList), 0, std::max(modelChoice_->columnWidth, static_cast<int>(listArea.right) - 1));
    placeModel(ModelSummary, inset, footer + px(5), separateStatus ? width - warningWidth - gap : width, px(23));
    placeModel(ModelWarning, edge - warningWidth, footer + px(5), warningWidth, px(23));
    const int cancelLeft = edge - px(cancelModelWidth);
    placeModel(ConfirmModels, cancelLeft - gap - px(confirmModelWidth), footer + px(32), px(confirmModelWidth), px(28));
    placeModel(CancelModels, cancelLeft, footer + px(32), px(cancelModelWidth), px(28));
    show(ModelSummary, separateStatus || GetWindowTextLengthW(get(ModelWarning)) == 0);
}

void Application::closeModelPicker() {
    if (!modelChoice_) return;
    modelChoice_.reset();
    ShowWindow(modelWindow_, SW_HIDE);
}

std::vector<std::string> Application::checkedModels() const {
    std::vector<std::string> selectedModels;
    if (!modelChoice_) return selectedModels;
    const auto list = get(ModelList);
    for (std::size_t index = 0; index < modelChoice_->available.size(); ++index) {
        if (ListView_GetCheckState(list, static_cast<int>(index))) selectedModels.push_back(modelChoice_->available[index]);
    }
    return selectedModels;
}

void Application::updateModelSummary(bool added) {
    const auto count = checkedModels().size();
    set(ModelSummary, L"已选 " + std::to_wstring(count) + L" 个模型");
    enable(ConfirmModels, count != 0 && !work_.valid());
    const bool showWarning = count > 4 && (modelChoice_->tool == Tool::Claude || modelChoice_->tool == Tool::ClaudeCode);
    set(ModelWarning, showWarning ? L"建议最多配置4个模型" : L"");
    RECT client{};
    GetClientRect(modelWindow_, &client);
    show(ModelSummary, !showWarning || modelStatusFits(client.right));
    show(ModelWarning, showWarning);
    if (added && showWarning) NotifyWinEvent(EVENT_OBJECT_NAMECHANGE, get(ModelWarning), OBJID_CLIENT, CHILDID_SELF);
}

void Application::modelListChanged(const NMLISTVIEW& change) {
    if (!modelChoice_ || change.iItem < 0 || ((change.uOldState ^ change.uNewState) & LVIS_STATEIMAGEMASK) == 0) return;
    if (std::exchange(modelChoice_->retryImport, false)) {
        set(ConfirmModels, L"确认配置");
        notice(L"");
    }
    updateModelSummary((change.uNewState & LVIS_STATEIMAGEMASK) == INDEXTOSTATEIMAGEMASK(2));
}

void Application::configure() {
    if (!installed_) {
        notice(L"当前工具未安装，请先安装。");
        return;
    }
    if (modelChoice_) {
        closeModelPicker();
        redraw();
        return;
    }
    if (!config_ || config_->expired()) {
        notice(L"请先获取有效的 API 配置。");
        return;
    }
    if (config_->availableModels.empty()) {
        notice(L"当前 API 没有返回可用于该工具的模型。");
        return;
    }
    const auto list = get(ModelList);
    if (!list) throw UserError(L"无法显示模型列表。");
    ListView_DeleteAllItems(list);
    const auto previous = config_->selectedModels();
    for (const auto& model : config_->availableModels) {
        auto name = wide(model);
        LVITEMW entry{};
        entry.mask = LVIF_TEXT;
        entry.iItem = ListView_GetItemCount(list);
        entry.pszText = name.data();
        const auto row = ListView_InsertItem(list, &entry);
        if (row < 0) throw UserError(L"无法显示模型列表。");
        if (std::find(previous.begin(), previous.end(), model) != previous.end()) ListView_SetCheckState(list, row, TRUE);
    }
    set(ConfirmModels, L"确认配置");
    modelChoice_ = ModelChoice{selected(), config_->availableModels};
    measureModelColumn();
    redraw();
    layoutModelPicker();
    ListView_SetItemState(list, 0, LVIS_FOCUSED | LVIS_SELECTED, LVIS_FOCUSED | LVIS_SELECTED);
    ShowWindow(modelWindow_, SW_SHOW);
    SetFocus(list);
}

void Application::confirmModels() {
    if (!modelChoice_) return;
    const auto tool = selected();
    if (!config_ || config_->expired() || modelChoice_->tool != tool || config_->availableModels != modelChoice_->available) {
        closeModelPicker();
        redraw();
        notice(L"API 配置已更新，请重新选择模型。");
        return;
    }
    auto chosen = checkedModels();
    if (chosen.empty()) return;
    const bool choiceChanged = config_->chosenModels != chosen;
    if (choiceChanged) {
        auto updated = *config_;
        updated.model = chosen.front();
        updated.chosenModels = std::move(chosen);
        saveConfiguration(tool, updated, appDataDirectory());
        config_ = std::move(updated);
        verified_[static_cast<unsigned>(tool)] = false;
    }
    finishGatewayConfiguration();
    if (usesLocalModelFile(tool)) {
        if (choiceChanged || !applied_) applyLocalModels(tool, *config_, localModelsFile(tool), appDataDirectory());
        synchronizeConfig();
        notice(L"配置已应用。在 " + std::wstring(toolInfo(tool).name) + L" 中选择所配置的模型。");
    } else if (applied_) {
        notice(L"当前配置已应用。");
    } else if (!supportsImport(manager_, tool)) {
        notice(L"请安装支持当前工具的 CC Switch，或通过管理工具的「查看路径」定位。");
    } else {
        const auto index = static_cast<unsigned>(tool);
        if (pending_[index] && !modelChoice_->retryImport) {
            modelChoice_->retryImport = true;
            set(ConfirmModels, L"继续导入");
            notice(L"上一条导入仍待确认。继续导入可能创建重复供应商。");
            redraw();
            return;
        }
        const bool preserveLogin = tool == Tool::Codex && codexImportNeedsLoginProtection();
        launchGuidance_ = preserveLogin ? L"请先导入供应商，再到 CC Switch 设置开启「保留官方登录」，然后切换。" :
                                          L"请在 CC Switch 中确认导入并启用配置。";
        const auto link = importLink(tool, *config_, !preserveLogin);
        closeModelPicker();
        startJob(Job::Import, tool, L"正在打开 CC Switch 导入窗口…",
                 [manager = manager_, tool, link] {
                     return WorkResult{{}, {}, launchImport(manager, tool, link)};
                 });
        return;
    }
    closeModelPicker();
    redraw();
    SetFocus(get(Configure));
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

void Application::command(Control control, unsigned notification) {
    if (control == ActivationCode && (notification == EN_SETFOCUS || notification == EN_KILLFOCUS)) {
        InvalidateRect(window_, &activationFrame_, FALSE);
    }
    if (control == ToolSelector) InvalidateRect(get(ToolSelector), nullptr, FALSE);
    if (work_.valid()) return;
    if (control == ToolSelector && notification == CBN_SELCHANGE) {
        closeModelPicker();
        notice(L"");
        refresh();
        return;
    }
    if (control == ActivationCode && notification == EN_CHANGE) {
        acquiredForCode_.fill(false);
        redraw();
        return;
    }
    if (notification != BN_CLICKED) return;
    try {
        switch (control) {
    case Launch: launch(selected(), installed_); break;
    case OpenManager: launch(Tool::Switch, manager_); break;
    case ToolPathAction:
        if (installed_) {
            if (!installed_.path.empty()) viewPath(selected());
        } else if (toolInfo(selected()).configurablePath) {
            selectPath(selected());
        }
        break;
    case LocateTool: locate(selected()); break;
    case ViewManagerPath: viewPath(Tool::Switch); break;
    case ChooseManagerPath: selectPath(Tool::Switch); break;
    case InstallTool: install(selected()); break;
    case InstallManager: install(Tool::Switch); break;
    case OpenStoreLink: openStore(); break;
    case UninstallTool: uninstall(selected()); break;
    case UninstallManager: uninstall(Tool::Switch); break;
    case Acquire: acquire(); break;
    case CopyActivation:
    case CopyApiAddress:
    case CopyKey:
        copyCredential(control);
        break;
    case Configure: configure(); break;
    case ConfirmModels: confirmModels(); break;
    case CancelModels:
        closeModelPicker();
        redraw();
        SetFocus(get(Configure));
        break;
    case Test: test(); break;
    case ToggleMask:
        visibleCode_ = !visibleCode_;
        SendMessageW(get(ActivationCode), EM_SETPASSWORDCHAR, visibleCode_ ? 0 : 0x25cf, 0);
        set(ToggleMask, visibleCode_ ? L"隐藏激活码" : L"显示激活码");
        InvalidateRect(get(ToggleMask), nullptr, FALSE);
        InvalidateRect(get(ActivationCode), nullptr, TRUE);
        break;
    case Refresh:
        refresh();
        if (selected() == Tool::Claude && installed_ && readPreference(claudeSetupPending) == L"1") {
            finishClaudeSetup();
        } else {
            notice(L"已重新检测安装状态。");
        }
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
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

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR commandLine, int) {
    const auto com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (FAILED(com)) return 1;
    if (const auto storeResult = ai::runStoreLauncher(commandLine ? commandLine : L"")) {
        CoUninitialize();
        return *storeResult;
    }
    Gdiplus::GdiplusStartupInput graphicsOptions;
    ULONG_PTR graphics = 0;
    if (Gdiplus::GdiplusStartup(&graphics, &graphicsOptions, nullptr) != Gdiplus::Ok) {
        CoUninitialize();
        return 1;
    }
    INITCOMMONCONTROLSEX common{sizeof(common), ICC_STANDARD_CLASSES | ICC_LISTVIEW_CLASSES | ICC_BAR_CLASSES | ICC_LINK_CLASS};
    InitCommonControlsEx(&common);
    ai::Application app(instance);
    if (!app.create()) {
        Gdiplus::GdiplusShutdown(graphics);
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
    Gdiplus::GdiplusShutdown(graphics);
    CoUninitialize();
    return static_cast<int>(message.wParam);
}
