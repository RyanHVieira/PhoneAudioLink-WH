// ==WindhawkMod==
// @id              phone-audio-link
// @name            Phone Audio Link
// @description     Taskbar button that links your phone audio with your Windows
// @version         0.6.0
// @author          Ryan
// @include         explorer.exe
// @architecture    x86-64
// @compilerOptions -lshell32 -luser32 -lole32 -loleaut32 -lruntimeobject -lcomctl32
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
    Adds a Audio Link button into your taskbar, so now you can listen to your phone through Windows

    1 - Pair your phone with bluetooth into your PC
    2 - Press the Audio Link button
    3 - if it shows you your device name its done

    some customizations are now avaiable on windhawk settings section
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- placement: batteryArea
  $name: Button pos
  $options:
  - batteryArea: after battery icon
  - beforeClock: before the clock
  - beforeIcons: before icons
- deviceName: ""
  $name: phone name (optional)
  $description: uses your phone name
- idleIconColor: ""
  $name: "Not linked: icon color"
  $description: "#RRGGBB, #AARRGGBB, #RGB or transparent. Empty = automatic"
- idleTextColor: ""
  $name: "Not linked: text color"
  $description: "#RRGGBB, #AARRGGBB, #RGB or transparent. Empty = automatic"
- idleBackgroundColor: ""
  $name: "Not linked: button background"
  $description: "Empty = transparent"
- idleHoverColor: ""
  $name: "Not linked: background on hover/click"
  $description: "Empty = automatic"
- idleBorderColor: ""
  $name: "Not linked: border color"
  $description: "Empty = no border"
- linkedIconColor: ""
  $name: "Linked: icon color"
  $description: "Empty = automatic (accent blue)"
- linkedTextColor: ""
  $name: "Linked: text color"
  $description: "Empty = automatic (accent blue)"
- linkedBackgroundColor: ""
  $name: "Linked: button background"
  $description: "Empty = transparent"
- linkedHoverColor: ""
  $name: "Linked: background on hover/click"
  $description: "Empty = automatic"
- linkedBorderColor: ""
  $name: "Linked: border color"
  $description: "Empty = no border"
*/
// ==/WindhawkModSettings==

#undef GetCurrentTime

#include <windows.h>
#include <shellapi.h>
#include <commctrl.h>
#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Media.Audio.h>
#include <winrt/Windows.UI.h>
#include <winrt/Windows.UI.Xaml.h>
#include <winrt/Windows.UI.Xaml.Automation.h>
#include <winrt/Windows.UI.Xaml.Controls.h>
#include <winrt/Windows.UI.Xaml.Controls.Primitives.h>
#include <winrt/Windows.UI.Xaml.Input.h>
#include <winrt/Windows.UI.Xaml.Media.h>
#include <windhawk_utils.h>
#include <algorithm>
#include <atomic>
#include <cwctype>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

using winrt::Windows::Devices::Enumeration::DeviceInformation;
using winrt::Windows::Media::Audio::AudioPlaybackConnection;
using winrt::Windows::Media::Audio::AudioPlaybackConnectionState;
using winrt::Windows::Media::Audio::AudioPlaybackConnectionOpenResultStatus;

using namespace winrt::Windows::UI;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml::Media;

#define WM_TRAYICON   (WM_APP + 1)
#define WM_REFRESH_UI (WM_APP + 3)
#define TIMER_MAIN    1

enum DevState{DEV_IDLE = 0, DEV_CONNECTING = 1, DEV_CONNECTED = 2, DEV_ERROR = 3 };

struct Dev {
    std::wstring id;
    std::wstring name;
    int state = DEV_IDLE;
};

struct ConnEntry {
    AudioPlaybackConnection conn{nullptr};
    winrt::event_token token{};
};

static HWND g_mainWindow = nullptr;
static HANDLE g_thread = nullptr;
static HANDLE g_readyEvent = nullptr;
static UINT g_taskbarCreated = 0;
static const UINT g_iconId = 1;
static bool g_trayShown = false;
static ULONGLONG g_startTick = 0;
static volatile LONG g_activeWorkers = 0;
static std::atomic<bool> g_unloading{false};
static std::atomic<bool> g_modernAttached{false};
static std::atomic<bool> g_busy{false};
static std::atomic<HWND> g_taskbar{nullptr};
static HMODULE g_taskbarModule = nullptr;
static UINT_PTR g_timerId = 0;
static const UINT g_uiMessage = RegisterWindowMessageW(L"Windhawk_BluetoothAudioReceiver_UI_" WH_MOD_ID);
static std::wstring g_placement = L"batteryArea";
static std::wstring g_deviceNameSetting;
static SRWLOCK g_lock = SRWLOCK_INIT;
static std::vector<Dev> g_devices;
static std::map<std::wstring, ConnEntry> g_conns;
static std::set<std::wstring> g_primed;
static std::wstring g_lastId;
static std::wstring g_msg;

struct Lock {
    Lock(){AcquireSRWLockExclusive(&g_lock);}
    ~Lock(){ReleaseSRWLockExclusive(&g_lock);}
};

static std::wstring Lower(std::wstring s){
    std::transform(
        s.begin(), s.end(), s.begin(),[](wchar_t c){ 
             return (wchar_t)std::towlower(c); 
        }
    );
    return s;
}

static std::wstring ShortName(const std::wstring& name){
    if(name.size() <= 14) return name;
    return name.substr(0, 13) + L"…";
}

struct StyleColors {
    std::optional<Color> icon, text, background, hover, border;
};
static StyleColors g_idleColors, g_linkedColors;

static std::optional<Color> ParseColor(const std::wstring& raw){
    std::wstring s;
    for (wchar_t ch : raw) if(!std::iswspace(ch)) s += (wchar_t)std::towlower(ch);
    if(s.empty()) return std::nullopt;
    if(s == L"transparent") return Color{0, 0, 0, 0};
    if(s[0] == L'#') s.erase(0, 1);
    for (wchar_t ch : s) if(!std::iswxdigit(ch)) return std::nullopt;
    auto hex = [&](size_t pos, size_t len){
        return (BYTE)std::stoul(s.substr(pos, len), nullptr, 16);
    };
    if(s.size() == 3) return Color{255, (BYTE)(hex(0, 1) * 17), (BYTE)(hex(1, 1) * 17), (BYTE)(hex(2, 1) * 17)};
    if(s.size() == 6) return Color{255, hex(0, 2), hex(2, 2), hex(4, 2)};
    if(s.size() == 8) return Color{hex(0, 2), hex(2, 2), hex(4, 2), hex(6, 2)};
    return std::nullopt;
}

static std::optional<Color> ReadColor(PCWSTR name){
    auto value = WindhawkUtils::StringSetting::make(name);
    return ParseColor(value.get() ? value.get() : L"");
}

static void LoadSettings(){
    auto placement = WindhawkUtils::StringSetting::make(L"placement");
    g_placement = *placement.get() ? placement.get() : L"batteryArea";
    if(g_placement != L"beforeClock" && g_placement != L"beforeIcons") g_placement = L"batteryArea";
    auto name = WindhawkUtils::StringSetting::make(L"deviceName");
    g_deviceNameSetting = name.get();
    g_idleColors = {
        ReadColor(L"idleIconColor"), ReadColor(L"idleTextColor"),
        ReadColor(L"idleBackgroundColor"), ReadColor(L"idleHoverColor"),
        ReadColor(L"idleBorderColor")
    };
    g_linkedColors = {
        ReadColor(L"linkedIconColor"), ReadColor(L"linkedTextColor"),
        ReadColor(L"linkedBackgroundColor"), ReadColor(L"linkedHoverColor"),
        ReadColor(L"linkedBorderColor")
    };
}

static DWORD WINAPI WorkerProc(LPVOID param){
    auto* job = (std::function<void()>*)param;
    try {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        (*job)();
    }catch (...){}
    delete job;
    InterlockedDecrement(&g_activeWorkers);
    return 0;
}

static bool RunAsync(std::function<void()> fn){
    if(g_unloading) return false;
    InterlockedIncrement(&g_activeWorkers);
    HANDLE h = CreateThread(nullptr, 0, WorkerProc, new std::function<void()>(std::move(fn)), 0, nullptr);
    if(!h){
        InterlockedDecrement(&g_activeWorkers);
        return false;
    }
    CloseHandle(h);
    return true;
}

static void NotifyUi(){
    if(g_unloading) return;
    if(g_mainWindow) PostMessageW(g_mainWindow, WM_REFRESH_UI, 0, 0);
    if(HWND tb = g_taskbar.load()) PostMessageW(tb, g_uiMessage, 3, 0);
}

static void SetState(const std::wstring& id, int state){
    Lock l;
    for (auto& d : g_devices) if(d.id == id) d.state = state;
}

static void RefreshDevicesSync(){
    auto infos = DeviceInformation::FindAllAsync(AudioPlaybackConnection::GetDeviceSelector()).get();
    std::vector<Dev> list;
    for (auto const& info : infos){
        Dev d;
        d.id = info.Id().c_str();
        d.name = info.Name().c_str();
        list.push_back(std::move(d));
    }
    Lock l;
    for (auto& d : list){
        for (auto& old : g_devices){
            if(old.id == d.id) d.state = old.state;
        }
        if(g_conns.count(d.id)) d.state = DEV_CONNECTED;
    }
    g_devices = std::move(list);
}

static std::wstring PickDevice(){
    Lock l;
    if(!g_deviceNameSetting.empty()){
        auto wanted = Lower(g_deviceNameSetting);
        for (auto& d : g_devices){
            if(Lower(d.name).find(wanted) != std::wstring::npos) return d.id;
        }
        return L"";
    }
    if(!g_lastId.empty()){
        for (auto& d : g_devices) if(d.id == g_lastId) return d.id;
    }
    if(!g_devices.empty()) return g_devices[0].id;
    return L"";
}


static bool TryOpenOnce(const std::wstring& id, bool keep){
    AudioPlaybackConnection conn{nullptr};
    winrt::event_token token{};
    bool ok = false;
    try {
        conn = AudioPlaybackConnection::TryCreateFromId(id.c_str());
        if(conn){
            token = conn.StateChanged(
                [id](AudioPlaybackConnection const& c,
                     winrt::Windows::Foundation::IInspectable const&){
                    if(g_unloading) return;
                    if(c.State() == AudioPlaybackConnectionState::Closed){
                        {
                            Lock l;
                            g_conns.erase(id);
                            for (auto& d : g_devices)
                                if(d.id == id) d.state = DEV_IDLE;
                        }
                        NotifyUi();
                    }
                }
            );
            conn.StartAsync().get();
            auto result = conn.OpenAsync().get();
            if(result.Status() == AudioPlaybackConnectionOpenResultStatus::Success){
                ok = true;
                if(keep){
                    Lock l;
                    g_conns.insert_or_assign(id, ConnEntry{conn, token});
                }
            } else {
                Wh_Log(L"OpenAsync failed, status=%d", (int)result.Status());
            }
        }
    } catch (winrt::hresult_error const& e){
        Wh_Log(L"Erro on connecting: 0x%08X", (unsigned)e.code());
    } catch (...){
        Wh_Log(L"Unknown error on connecting");
    }
    if(!ok || !keep){
        try {
            if(conn){
                if(token.value) conn.StateChanged(token);
                conn.Close();
            }
        }catch(...){}
    }
    return ok;
}

static bool ConnectFlow(const std::wstring& id){
    SetState(id, DEV_CONNECTING);
    NotifyUi();
    bool success = false;
    for (int attempt = 1; attempt <= 3 && !success && !g_unloading; ++attempt){
        success = TryOpenOnce(id, true);
        if(!success && attempt < 3) Sleep(1500);
    }
    SetState(id, success ? DEV_CONNECTED : DEV_ERROR);
    return success;
}

static void DisconnectDevice(std::wstring id){
    RunAsync([id] {
        ConnEntry entry;
        bool found = false;
        {
            Lock l;
            auto it = g_conns.find(id);
            if(it != g_conns.end()){
                entry = it->second;
                g_conns.erase(it);
                found = true;
            }
        }
        SetState(id, DEV_IDLE);
        NotifyUi();
        try {
            if(found && entry.conn){
                entry.conn.StateChanged(entry.token);
                entry.conn.Close();
            }
        }catch(...){}
    });
}

static void ToggleConnection(){
    if(g_unloading) return;
    std::wstring connectedId;
    {
        Lock l;
        for (auto& d : g_devices)
            if(d.state == DEV_CONNECTED) connectedId = d.id;
    }
    if(!connectedId.empty()){
        {
            Lock l;
            g_msg.clear();
        }
        DisconnectDevice(connectedId);
        return;
    }
    bool expected = false;
    if(!g_busy.compare_exchange_strong(expected, true)) return;
    {
        Lock l;
        g_msg.clear();
    }
    NotifyUi();
    bool started = RunAsync([]{
        try{
            RefreshDevicesSync();
        }catch(...){}

        auto id = PickDevice();
        if(id.empty()){
            Lock l;
            g_msg = L"Pareie o celular";
        }else{
            bool ok = ConnectFlow(id);
            if(ok){
                {
                    Lock l;
                    g_lastId = id;
                }
                Wh_SetStringValue(L"lastDevice", id.c_str());
            }else{
                Lock l;
                g_msg = L"Falhou";
            }
        }
        g_busy = false;
        NotifyUi();
    });
    if(!started) g_busy = false;
}

static void CloseAllConnections(){
    std::map<std::wstring, ConnEntry> copy;
    {
        Lock l;
        copy.swap(g_conns);
    }
    for (auto& kv : copy){
        try{
            kv.second.conn.StateChanged(kv.second.token);
            kv.second.conn.Close();
        }catch(...){
        }
    }
}

struct Status {
    std::wstring label;
    std::wstring tip;
    bool connected = false;
};

static Status GetStatus(){
    Status s;
    Lock l;
    std::vector<std::wstring> names;
    for (auto& d : g_devices) if(d.state == DEV_CONNECTED) names.push_back(d.name);
    if(!names.empty()){
        s.connected = true;
        s.label = ShortName(names[0]);
        if(names.size() > 1) s.label += L" +" + std::to_wstring(names.size() - 1);
        s.tip = L"Connect into " + names[0] + L"\nClick here to disconnect.";
    } else if(g_busy){
        s.label = L"Connecting…";
        s.tip = L"Connecting…";
    } else if(!g_msg.empty()){
        s.label = g_msg;
        s.tip = g_msg + L"\nClick here to try again.\nCheck if your phone is paired.";
    } else {
        s.label = L"Audio Link";
        s.tip = L"Audio Link\nClick here to use your Pc as your phone speaker.";
    }
    return s;
}

using GetTaskbarHost_t = void* (WINAPI*)(void*, void*);
using FrameHeight_t = int (WINAPI*)(void*);
using Decref_t = void (WINAPI*)(void*);
static GetTaskbarHost_t g_getTaskbarHost = nullptr;
static FrameHeight_t g_frameHeight = nullptr;
static Decref_t g_decref = nullptr;
static void* g_taskBandSiteVtable = nullptr;

static bool DecodeHostOffset(const BYTE* code, size_t length, size_t& offset){
    if(length < 8 || code[0] != 0x48 || code[1] != 0x83 || code[2] != 0xEC || code[4] != 0x48 || code[5] != 0x83 || code[6] != 0xC1 || code[7] > 0x7F){
        return false;
    }
    offset = code[7];
    return true;
}

static bool ReadableRange(const void* address, size_t length){
    MEMORY_BASIC_INFORMATION info{};
    if(!address || !VirtualQuery(address, &info, sizeof(info)) ||info.State != MEM_COMMIT || (info.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    auto start = reinterpret_cast<uintptr_t>(address);
    auto base = reinterpret_cast<uintptr_t>(info.BaseAddress);
    return start >= base && start - base <= info.RegionSize && length <= info.RegionSize - (start - base);
}

static XamlRoot GetTaskbarXamlRoot(HWND window){
    auto taskBandWindow = reinterpret_cast<HWND>(GetPropW(window, L"TaskbandHWND"));
    if(!taskBandWindow) return nullptr;
    void* taskBand = reinterpret_cast<void*>(GetWindowLongPtrW(taskBandWindow, 0));
    if(!taskBand) return nullptr;
    void* site = taskBand;
    for (int i = 0;; ++i){
        if(!ReadableRange(site, sizeof(void*))) return nullptr;
        if(*static_cast<void**>(site) == g_taskBandSiteVtable) break;
        if(i == 20) return nullptr;
        site = static_cast<void**>(site) + 1;
    }
    void* host[2]{};
    g_getTaskbarHost(site, host);
    struct HostRelease {
        void* control;
        ~HostRelease(){ 
            if(control) g_decref(control);
        }
    }
    release{host[1]};
    if(!host[0] || !host[1]) return nullptr;
    auto* code = reinterpret_cast<const BYTE*>(g_frameHeight);
    size_t offset = 0;
    if(!ReadableRange(code, 8) || !DecodeHostOffset(code, 8, offset)) return nullptr;
    auto field = static_cast<BYTE*>(host[0]) + offset;
    if(!ReadableRange(field, sizeof(IUnknown*))) return nullptr;
    auto* unknown = *reinterpret_cast<IUnknown**>(field);
    FrameworkElement element{nullptr};
    if(unknown) unknown->QueryInterface(winrt::guid_of<FrameworkElement>(), winrt::put_abi(element));
    if(!element) return nullptr;
    return element.XamlRoot();  
}

static FrameworkElement FindChild(const FrameworkElement& parent,const std::function<bool(const FrameworkElement&)>& match,int depth = 24){
    if(!parent || depth <= 0) return nullptr;
    int count = VisualTreeHelper::GetChildrenCount(parent);
    for (int i = 0; i < count; ++i){
        auto child = VisualTreeHelper::GetChild(parent, i).try_as<FrameworkElement>();
        if(!child) continue;
        if(match(child)) return child;
        if(auto found = FindChild(child, match, depth - 1)) return found;
    }
    return nullptr;
}

static HWND FindTaskbar(){
    auto window = FindWindowW(L"Shell_TrayWnd", nullptr);
    DWORD owner = 0;
    if(window) GetWindowThreadProcessId(window, &owner);
    return owner == GetCurrentProcessId() ? window : nullptr;
}

static Brush BrushFromColor(BYTE alpha, BYTE red, BYTE green, BYTE blue){
    return SolidColorBrush(Color{alpha, red, green, blue});
}

static Brush NativeForeground(const Panel& parent, const StackPanel& ours){
    for (auto child : parent.Children()){
        auto element = child.try_as<FrameworkElement>();
        if(!element || element == ours) continue;
        auto label = FindChild(element, [](auto& candidate){
            return !!candidate.template try_as<TextBlock>();
        });
        if(label){
            auto brush = label.as<TextBlock>().Foreground();
            if(brush) return brush;
        }
    }
    return parent.ActualTheme() == ElementTheme::Light ? BrushFromColor(255, 26, 26, 26) : BrushFromColor(255, 245, 245, 245);
}

static void PutBrush(Button button, PCWSTR key, Brush brush){
    button.Resources().Insert(winrt::box_value(winrt::hstring(key)), brush);
}

static int TrayCell(const FrameworkElement& element, bool vertical){
    return vertical ? Grid::GetRow(element) : Grid::GetColumn(element);
}
static int TraySpan(const FrameworkElement& element, bool vertical){
    return vertical ? Grid::GetRowSpan(element) : Grid::GetColumnSpan(element);
}
static void SetTrayCell(const FrameworkElement& element, bool vertical, int cell){
    if(vertical){
        Grid::SetRow(element, cell);
    } else Grid::SetColumn(element, cell);
}
static void SetTraySpan(const FrameworkElement& element, bool vertical, int span){
    if(vertical){
     Grid::SetRowSpan(element, span);
    } else Grid::SetColumnSpan(element, span);
}

struct BtView {
    Button button{nullptr};
    FontIcon icon{nullptr};
    TextBlock text{nullptr};
    TextBlock tooltipText{nullptr};
    ToolTip tooltip{nullptr};
    winrt::event_token click{};
};

[[clang::no_destroy]] static std::optional<BtView> g_view;
[[clang::no_destroy]] static StackPanel g_group{nullptr};
[[clang::no_destroy]] static Panel g_parent{nullptr};
[[clang::no_destroy]] static RowDefinition g_insertedRow{nullptr};
[[clang::no_destroy]] static ColumnDefinition g_insertedColumn{nullptr};
static bool g_verticalLayout = false;
static winrt::event_token g_unloadedToken{}, g_sizeToken{}, g_themeToken{};

static void SetModernAttached(bool attached){ g_modernAttached = attached; }

static void ClearView(){
    if(g_view){
        try {
            g_view->button.Click(g_view->click);
            ToolTipService::SetToolTip(g_view->button, nullptr);
            g_view->tooltip.IsOpen(false);
            g_view->tooltip.Content(nullptr);
            g_view->button.Content(nullptr);
        }catch(...){}
    }
    g_view.reset();
    if(g_group) g_group.Children().Clear();
}

static void RemoveGroup(){
    SetModernAttached(false);
    if(g_unloadedToken.value && g_group) g_group.Unloaded(g_unloadedToken);
    if(g_sizeToken.value && g_parent) g_parent.SizeChanged(g_sizeToken);
    if(g_themeToken.value && g_parent) g_parent.ActualThemeChanged(g_themeToken);
    g_unloadedToken = g_sizeToken = g_themeToken = {};
    ClearView();
    if(g_parent){
        uint32_t index = 0;
        if(g_group && g_parent.Children().IndexOf(g_group, index)) g_parent.Children().RemoveAt(index);
        if(auto grid = g_parent.try_as<Grid>()){
            uint32_t track = 0;
            bool vertical = !!g_insertedRow;
            bool owned = vertical ? grid.RowDefinitions().IndexOf(g_insertedRow, track) : g_insertedColumn && grid.ColumnDefinitions().IndexOf(g_insertedColumn, track);
            if(owned){
                if(vertical) grid.RowDefinitions().RemoveAt(track);
                else grid.ColumnDefinitions().RemoveAt(track);
                for (auto child : grid.Children()){
                    auto element = child.try_as<FrameworkElement>();
                    if(!element) continue;
                    int cell = TrayCell(element, vertical), span = TraySpan(element, vertical);
                    if(cell > static_cast<int>(track)) SetTrayCell(element, vertical, cell - 1);
                    else if(cell < static_cast<int>(track) && cell + span > static_cast<int>(track)) SetTraySpan(element, vertical, span - 1);
                }
            }
        }
    }
    g_group = nullptr;
    g_parent = nullptr;
    g_insertedRow = nullptr;
    g_insertedColumn = nullptr;
}

static BtView MakeView(){
    BtView v;
    v.button = Button();
    v.button.MinWidth(0);
    v.button.MinHeight(0);
    v.button.Padding({8, 0, 8, 0});
    v.button.BorderThickness({0, 0, 0, 0});
    v.button.CornerRadius({4, 4, 4, 4});
    v.button.VerticalAlignment(VerticalAlignment::Center);
    v.button.HorizontalContentAlignment(HorizontalAlignment::Center);
    v.button.VerticalContentAlignment(VerticalAlignment::Center);
    v.button.RequestedTheme(g_parent.ActualTheme());

    StackPanel content;
    content.Orientation(Orientation::Horizontal);
    content.Spacing(6);
    content.VerticalAlignment(VerticalAlignment::Center);
    content.HorizontalAlignment(HorizontalAlignment::Center);

    v.icon = FontIcon();
    v.icon.FontFamily(FontFamily(L"Segoe Fluent Icons"));
    v.icon.Glyph(L"\uE702");  // Bluetooth
    v.icon.FontSize(16);
    v.icon.VerticalAlignment(VerticalAlignment::Center);
    content.Children().Append(v.icon);

    v.text = TextBlock();
    v.text.FontFamily(FontFamily(L"Segoe UI"));
    v.text.FontSize(12);
    v.text.VerticalAlignment(VerticalAlignment::Center);
    content.Children().Append(v.text);

    v.button.Content(content);

    v.tooltipText = TextBlock();
    v.tooltipText.FontFamily(FontFamily(L"Segoe UI"));
    v.tooltipText.FontSize(12);
    v.tooltipText.TextWrapping(TextWrapping::Wrap);
    v.tooltipText.MaxWidth(360);
    v.tooltip = ToolTip();
    v.tooltip.Content(v.tooltipText);
    v.tooltip.Placement(Primitives::PlacementMode::Top);
    ToolTipService::SetToolTip(v.button, v.tooltip);

    v.click = v.button.Click([](auto&, auto&){ ToggleConnection(); });
    return v;
}

static void UpdateUI(){
    if(g_unloading) return;
    try {
        HWND window = g_taskbar.load();
        if(!window) return;
        auto root = g_parent ? g_parent.XamlRoot() : GetTaskbarXamlRoot(window);
        if(!root){
            SetModernAttached(false);
            return;
        }
        auto parent = g_parent ? g_parent : FindChild(root.Content().try_as<FrameworkElement>(),[](auto& element){
            return element.Name() == L"SystemTrayFrameGrid";
            }).try_as<Panel>();
        if(!parent){
            SetModernAttached(false);
            return;
        }
        auto parentGrid = parent.try_as<Grid>();
        auto parentStack = parent.try_as<StackPanel>();
        if(!parentGrid && !parentStack){
            SetModernAttached(false);
            return;
        }
        if(parent.ActualHeight() < 1 || parent.ActualWidth() < 1){
            SetModernAttached(false);
            return;
        }

        RECT taskbarRect{};
        if(!GetWindowRect(window, &taskbarRect)) return;
        bool vertical = taskbarRect.bottom - taskbarRect.top > taskbarRect.right - taskbarRect.left;
        if(g_group && g_verticalLayout != vertical) RemoveGroup();
        if(g_parent && g_parent != parent) RemoveGroup();
        uint32_t index = 0;
        if(g_group && !parent.Children().IndexOf(g_group, index)) RemoveGroup();
        if(!g_group){
            g_verticalLayout = vertical;
            int insertCell = 0;
            uint32_t insertIndex = 0;
            PCWSTR anchorName = g_placement == L"batteryArea" ? L"ControlCenterButton" : g_placement == L"beforeClock" ? L"NotificationCenterButton" : nullptr;
            PCWSTR findAnchor = anchorName ? anchorName : (parentStack ? L"NotifyIconStack" : nullptr);
            if(findAnchor){
                bool found = false;
                for(uint32_t i = 0; i < parent.Children().Size(); ++i){
                    auto element = parent.Children().GetAt(i).try_as<FrameworkElement>();
                    if(element && element.Name() == findAnchor){
                        if(parentGrid) insertCell = TrayCell(element, vertical);
                        insertIndex = i;
                        if(g_placement == L"batteryArea"){
                            ++insertIndex;
                            if(parentGrid) insertCell += TraySpan(element, vertical);
                        }
                        found = true;
                        break;
                    }
                }
                if(!found && anchorName){
                    SetModernAttached(false);
                    return;
                }
            }

            if(parentGrid){
                if(vertical){
                    if(static_cast<uint32_t>(insertCell) > parentGrid.RowDefinitions().Size()) return;
                    g_insertedRow = RowDefinition();
                    g_insertedRow.Height({1, GridUnitType::Auto});
                    parentGrid.RowDefinitions().InsertAt(insertCell, g_insertedRow);
                }else{
                    if(static_cast<uint32_t>(insertCell) > parentGrid.ColumnDefinitions().Size()) return;
                    g_insertedColumn = ColumnDefinition();
                    g_insertedColumn.Width({1, GridUnitType::Auto});
                    parentGrid.ColumnDefinitions().InsertAt(insertCell, g_insertedColumn);
                }
                g_parent = parent;
                for (auto child : parent.Children()){
                    auto element = child.try_as<FrameworkElement>();
                    if(!element) continue;
                    int cell = TrayCell(element, vertical), span = TraySpan(element, vertical);
                    if(cell >= insertCell) SetTrayCell(element, vertical, cell + 1);
                    else if(cell + span > insertCell) SetTraySpan(element, vertical, span + 1);
                }
            }
            g_parent = parent;
            g_group = StackPanel();
            g_group.Name(L"BluetoothAudioReceiverButton");
            g_group.Orientation(vertical ? Orientation::Vertical : Orientation::Horizontal);
            g_group.Spacing(0);
            g_group.Margin(vertical ? Thickness{0, 2, 0, 2} : Thickness{2, 0, 2, 0});
            g_group.VerticalAlignment(VerticalAlignment::Center);
            g_group.HorizontalAlignment(HorizontalAlignment::Center);
            if(parentGrid){
                SetTrayCell(g_group, vertical, insertCell);
                parent.Children().Append(g_group);
            }else{
                parent.Children().InsertAt(insertIndex, g_group);
            }
            g_unloadedToken = g_group.Unloaded([](auto&, auto&){
                if(g_unloading) return;
                SetModernAttached(false);
                if(auto hwnd = g_taskbar.load()) PostMessageW(hwnd, g_uiMessage, 2, 0);
            });
            g_sizeToken = g_parent.SizeChanged([](auto&, auto&){
                if(g_unloading) return;
                if(auto hwnd = g_taskbar.load()) PostMessageW(hwnd, g_uiMessage, 3, 0);
            });
            g_themeToken = g_parent.ActualThemeChanged([](auto&, auto&){
                if(g_unloading) return;
                if(auto hwnd = g_taskbar.load()) PostMessageW(hwnd, g_uiMessage, 3, 0);
            });
        }
        if(!g_view){
            g_view.emplace(MakeView());
            g_group.Children().Append(g_view->button);
        }
        auto& view = *g_view;
        auto status = GetStatus();
        auto foreground = NativeForeground(parent, g_group);
        auto solid = foreground.try_as<SolidColorBrush>();
        Color c = solid ? solid.Color() : Color{255, 245, 245, 245};
        bool dark = int(c.R) + c.G + c.B > 384;
        auto transparent = BrushFromColor(0, 0, 0, 0);
        auto hover = dark ? BrushFromColor(18, 255, 255, 255) : BrushFromColor(12, 0, 0, 0);
        auto pressed = dark ? BrushFromColor(12, 255, 255, 255) : BrushFromColor(8, 0, 0, 0);
        auto accent = dark ? BrushFromColor(255, 96, 205, 255) : BrushFromColor(0xFF, 0, 103, 192);
        Brush autoTint = status.connected ? accent : foreground;
        const StyleColors& colors = status.connected ? g_linkedColors : g_idleColors;
        auto pick = [](const std::optional<Color>& custom, Brush fallback) -> Brush {
            return custom ? Brush(SolidColorBrush(*custom)) : fallback;
        };
        Brush iconBrush = pick(colors.icon, autoTint);
        Brush textBrush = pick(colors.text, autoTint);
        Brush backgroundBrush = pick(colors.background, transparent);
        Brush hoverBrush = pick(colors.hover, hover);
        Brush pressedBrush = colors.hover ? hoverBrush : pressed;
        Brush borderBrush = pick(colors.border, transparent);
        if(vertical){
            double trayWidth = std::min(
            parent.ActualWidth(),(taskbarRect.right - taskbarRect.left) / std::max(0.1, root.RasterizationScale()));
            view.button.Width(std::max(1.0, trayWidth - 4));
            view.button.Height(32);
            view.button.Padding({4, 4, 4, 4});
        }else{
            view.button.Height(std::clamp(parent.ActualHeight() - 8, 24.0, 36.0));
            view.button.Padding({8, 0, 8, 0});
        }
        view.button.Foreground(foreground);
        view.button.Background(backgroundBrush);
        if(colors.border){
            view.button.BorderBrush(borderBrush);
            view.button.BorderThickness({1, 1, 1, 1});
        }else{
            view.button.BorderThickness({0, 0, 0, 0});
        }
        PutBrush(view.button, L"ButtonBackground", backgroundBrush);
        PutBrush(view.button, L"ButtonBackgroundPointerOver", hoverBrush);
        PutBrush(view.button, L"ButtonBackgroundPressed", pressedBrush);
        PutBrush(view.button, L"ButtonBorderBrush", borderBrush);
        PutBrush(view.button, L"ButtonBorderBrushPointerOver", borderBrush);
        PutBrush(view.button, L"ButtonBorderBrushPressed", borderBrush);
        PutBrush(view.button, L"ButtonForeground", foreground);
        PutBrush(view.button, L"ButtonForegroundPointerOver", foreground);
        PutBrush(view.button, L"ButtonForegroundPressed", foreground);
        view.button.RequestedTheme(parent.ActualTheme());
        view.icon.Foreground(iconBrush);
        view.text.Foreground(textBrush);
        view.text.Text(status.label);
        view.text.Visibility(vertical ? Visibility::Collapsed : Visibility::Visible);
        view.tooltipText.Text(status.tip);
        Automation::AutomationProperties::SetName(view.button, status.tip);
        auto placement = Primitives::PlacementMode::Top;
        if(vertical){
            MONITORINFO monitor{sizeof(monitor)};
            if(GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor))
                placement = taskbarRect.left < (monitor.rcMonitor.left + monitor.rcMonitor.right) / 2 ? Primitives::PlacementMode::Right : Primitives::PlacementMode::Left;
        }
        view.tooltip.Placement(placement);
        SetModernAttached(true);
    }catch(const winrt::hresult_error& error){
        try{
            RemoveGroup();
        }catch(...){}
        SetModernAttached(false);
        Wh_Log(L"Task bar is not finished yet: 0x%08X %s",static_cast<unsigned>(error.code()), error.message().c_str());
    }catch (...){
        try{RemoveGroup(); } catch (...){}
        SetModernAttached(false);
    }
}

static void UpdateUIAndRetry(HWND window){
    UpdateUI();
    if(g_timerId) KillTimer(window, g_timerId);
    g_timerId = 0;
    if(!g_modernAttached && !g_unloading){
        g_timerId = SetTimer(window, reinterpret_cast<UINT_PTR>(&g_timerId), 5000, nullptr);
    }
}

static LRESULT CALLBACK TaskbarSubclass(HWND window, UINT message, WPARAM wParam,LPARAM lParam, DWORD_PTR){
    if(message == g_uiMessage){
        if(wParam == 1){
            if(g_timerId) KillTimer(window, g_timerId);
            g_timerId = 0;
            RemoveGroup();
        }else if(!g_unloading){
            if(wParam == 2) RemoveGroup();
            UpdateUIAndRetry(window);
        }
        return 0;
    }
    if(message == WM_TIMER && g_timerId && wParam == g_timerId){
        UpdateUIAndRetry(window);
        return 0;
    }
    if(!g_unloading &&
        (message == WM_SIZE || message == WM_DPICHANGED || message == WM_THEMECHANGED)){
        PostMessageW(window, g_uiMessage, 3, 0);
    }
    if(message == WM_NCDESTROY){
        if(g_timerId) KillTimer(window, g_timerId);
        g_timerId = 0;
        RemoveGroup();
        g_taskbar = nullptr;
    }
    return DefSubclassProc(window, message, wParam, lParam);
}

static void TryAttachTaskbar(){
    HWND window = FindTaskbar();
    if(window && WindhawkUtils::SetWindowSubclassFromAnyThread(window, TaskbarSubclass, 0)){
        g_taskbar = window;
        PostMessageW(window, g_uiMessage, 0, 0);
    }
}

static void UpdateTrayTip(HWND hwnd){
    if(!g_trayShown) return;
    auto status = GetStatus();
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = g_iconId;
    nid.uFlags = NIF_TIP;
    wcsncpy_s(nid.szTip, status.tip.c_str(), _TRUNCATE);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void SetTrayIconVisible(HWND hwnd, bool show){
    if(show == g_trayShown) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd;
    nid.uID = g_iconId;
    if(show){
        nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_TRAYICON;
        nid.hIcon = LoadIconW(nullptr, IDI_INFORMATION);
        auto status = GetStatus();
        wcsncpy_s(nid.szTip, status.tip.c_str(), _TRUNCATE);
        g_trayShown = Shell_NotifyIconW(NIM_ADD, &nid) != FALSE;
    }else{
        Shell_NotifyIconW(NIM_DELETE, &nid);
        g_trayShown = false;
    }
}

static void CheckState(HWND hwnd){
    if(g_unloading) return;
    if(g_taskbarModule && !g_taskbar.load()) TryAttachTaskbar();
    bool wantTray = !g_modernAttached.load() && (!g_taskbarModule || GetTickCount64() - g_startTick > 30000);
    SetTrayIconVisible(hwnd, wantTray);
}

static LRESULT CALLBACK MainProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam){
    if(msg == g_taskbarCreated){
        g_trayShown = false;
        CheckState(hwnd);
        return 0;
    }

    switch (msg){
    case WM_TIMER:
        if(wParam == TIMER_MAIN) CheckState(hwnd);
        return 0;
    case WM_TRAYICON:
        if(lParam == WM_LBUTTONUP) ToggleConnection();
        return 0;
    case WM_REFRESH_UI:
        UpdateTrayTip(hwnd);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, TIMER_MAIN);
        SetTrayIconVisible(hwnd, false);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

static DWORD WINAPI MainThread(LPVOID){
    try{
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
    }catch(...){}
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"BluetoothAudioReceiverMain";
    RegisterClassExW(&wc);
    g_mainWindow = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName,L"Bluetooth Audio Receiver", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, wc.hInstance, nullptr);
    if(g_mainWindow){
        SetTimer(g_mainWindow, TIMER_MAIN, 3000, nullptr);
        CheckState(g_mainWindow);
    }
    SetEvent(g_readyEvent);
    if(!g_mainWindow) return 1;
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0){
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CloseAllConnections();
    g_mainWindow = nullptr;
    UnregisterClassW(L"BluetoothAudioReceiverMain", GetModuleHandleW(nullptr));
    return 0;
}

BOOL Wh_ModInit(){
    Wh_Log(L"Bluetooth Audio Receiver " WH_MOD_VERSION);
    LoadSettings();
    WCHAR last[512]{};
    Wh_GetStringValue(L"lastDevice", last, ARRAYSIZE(last));
    g_lastId = last;
    if(HWND existing = FindWindowW(L"Shell_TrayWnd", nullptr)){
        DWORD owner = 0;
        GetWindowThreadProcessId(existing, &owner);
        if(owner != GetCurrentProcessId()) return FALSE;
    }
    g_unloading = false;
    g_startTick = GetTickCount64();
    g_taskbarModule = LoadLibraryExW(L"taskbar.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if(g_taskbarModule){
        WindhawkUtils::SYMBOL_HOOK taskbarDllHooks[] = {
            {{LR"(const CTaskBand::`vftable'{for `ITaskListWndSite'})"}, &g_taskBandSiteVtable},
            {{LR"(public: virtual class std::shared_ptr<class TaskbarHost> __cdecl CTaskBand::GetTaskbarHost(void)const )"}, &g_getTaskbarHost},
            {{LR"(public: int __cdecl TaskbarHost::FrameHeight(void)const )"}, &g_frameHeight},
            {{LR"(public: void __cdecl std::_Ref_count_base::_Decref(void))"}, &g_decref},
        };
        if(!WindhawkUtils::HookSymbols(g_taskbarModule, taskbarDllHooks, ARRAYSIZE(taskbarDllHooks))){
            Wh_Log(L"Taskbar not supported; using the icon tab instead");
            FreeLibrary(g_taskbarModule);
            g_taskbarModule = nullptr;
        }
    }

    g_readyEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if(!g_readyEvent) return FALSE;
    g_thread = CreateThread(nullptr, 0, MainThread, nullptr, 0, nullptr);
    if(!g_thread){
        CloseHandle(g_readyEvent);
        g_readyEvent = nullptr;
        return FALSE;
    }
    WaitForSingleObject(g_readyEvent, 5000);
    CloseHandle(g_readyEvent);
    g_readyEvent = nullptr;
    return g_mainWindow != nullptr;
}

void Wh_ModUninit(){
    g_unloading = true;
    for (int i = 0; i < 80 && g_activeWorkers > 0; i++) Sleep(100);
    if(g_mainWindow) PostMessageW(g_mainWindow, WM_CLOSE, 0, 0);
    if(g_thread){
        WaitForSingleObject(g_thread, 5000);
        CloseHandle(g_thread);
        g_thread = nullptr;
    }
    if(auto window = g_taskbar.exchange(nullptr)){
        SendMessageW(window, g_uiMessage, 1, 0);
        WindhawkUtils::RemoveWindowSubclassFromAnyThread(window, TaskbarSubclass);
    }
    if(g_taskbarModule){
        FreeLibrary(g_taskbarModule);
        g_taskbarModule = nullptr;
    }
    Wh_Log(L"Bluetooth Audio Receiver stopped");
}

BOOL Wh_ModSettingsChanged(BOOL* bReload){
    *bReload = TRUE;
    return TRUE;
}