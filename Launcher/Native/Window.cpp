#include "PluginModel.h"
#include "WindowResource.h"
#include "WindowTheme.h"
#include "WindowLog.h"
#include <commctrl.h>
#include <windowsx.h>
#include <shellapi.h>
#include <algorithm>
#include <filesystem>
#include <memory>
#include <optional>
#include <sstream>
#include <iomanip>

namespace qb {
namespace {
enum Id {
    TargetLabel=200, Target, ConfigLabel, Config, PlatformLabel, Platform, ProfileLabel, Profile, Save, SaveAs, Search, Engine, Count,
    Plugins, DetailTitle, Description, Relations, LogLabel, Follow, OpenLog, Log, Status, Apply, Sync, Copy, Reload, Build, Launch, BuildLaunch,
    CatalogTitle, DetailMeta, TimingLabel, TimingValue, TimingSample, ProjectScope, AllScope
};
enum class Scope { Project, Engine, All };
enum class Kind { None, Group, Plugin, Module, StaleGroup, OldPlugin, OldModule };
struct Row { Kind kind; int plugin = -1, module = -1; std::wstring text; };
struct Place { Kind kind = Kind::None; std::wstring name, module; };
struct BrowseState {
    Names categories, plugins;
    Place selection, top;
    int horizontal = 0;
    bool visited = false, staleExpanded = true;
};
struct Category {
    HTREEITEM root = nullptr;
    std::vector<int> plugins;
    int enabled = 0, total = 0;

    std::wstring Label(const std::wstring& name) const {
        return name+L"（"+std::to_wstring(enabled)+L" / "+std::to_wstring(total)+L"）";
    }
};
struct Branch { int plugin; bool reverse, root; };

std::wstring ControlText(HWND control) {
    std::wstring result(size_t(GetWindowTextLengthW(control)) + 1, L'\0');
    result.resize(GetWindowTextW(control, result.data(), int(result.size())));
    return result;
}
bool Contains(const std::wstring& text, const std::wstring& query) {
    return query.empty() || FindStringOrdinal(FIND_FROMSTART,text.data(),int(text.size()),query.data(),int(query.size()),TRUE) >= 0;
}
bool Matches(const Plugin& plugin, const std::wstring& query) {
    return Contains(plugin.name,query) || Contains(plugin.friendly,query) || Contains(plugin.category,query) ||
        std::any_of(plugin.modules.begin(),plugin.modules.end(),[&](const Module& module){ return Contains(module.name,query); });
}
int Index(HWND combo) { return int(SendMessageW(combo,CB_GETCURSEL,0,0)); }
void SetCheck(HWND box, bool selected) { SendMessageW(box,BM_SETCHECK,selected ? BST_CHECKED : BST_UNCHECKED,0); }
bool Checked(HWND box) { return SendMessageW(box,BM_GETCHECK,0,0) == BST_CHECKED; }
void AddOption(HWND combo, const std::wstring& text) { SendMessageW(combo,CB_ADDSTRING,0,reinterpret_cast<LPARAM>(text.c_str())); }
void SelectOption(HWND combo, const std::wstring& value, const std::wstring& fallback = {}) {
    auto index = SendMessageW(combo,CB_FINDSTRINGEXACT,WPARAM(-1),reinterpret_cast<LPARAM>(value.c_str()));
    if (index == CB_ERR && !fallback.empty()) index = SendMessageW(combo,CB_FINDSTRINGEXACT,WPARAM(-1),reinterpret_cast<LPARAM>(fallback.c_str()));
    SendMessageW(combo,CB_SETCURSEL,index == CB_ERR ? 0 : index,0);
}
HTREEITEM Insert(HWND tree, HTREEITEM parent, const std::wstring& text, bool children = false, HTREEITEM after = TVI_LAST) {
    TVINSERTSTRUCTW node{};
    node.hParent = parent;
    node.hInsertAfter = after;
    node.item.mask = TVIF_TEXT | TVIF_CHILDREN;
    node.item.pszText = const_cast<wchar_t*>(text.c_str());
    node.item.cChildren = children;
    return TreeView_InsertItem(tree,&node);
}
void SetItemText(HWND tree, HTREEITEM node, const std::wstring& text) {
    TVITEMW item{};
    item.mask=TVIF_TEXT;
    item.hItem=node;
    item.pszText=const_cast<wchar_t*>(text.c_str());
    TreeView_SetItem(tree,&item);
}
void Mark(HWND tree, HTREEITEM handle, int image) { TreeView_SetItemState(tree,handle,INDEXTOSTATEIMAGEMASK(image),TVIS_STATEIMAGEMASK); }
struct Prompt {
    std::wstring intro, text;
    WindowTheme theme;
    static INT_PTR CALLBACK Proc(HWND dialog, UINT msg, WPARAM wp, LPARAM lp) {
        auto* self = reinterpret_cast<Prompt*>(GetWindowLongPtrW(dialog,DWLP_USER));
        if (msg == WM_INITDIALOG) {
            self = reinterpret_cast<Prompt*>(lp);
            SetWindowLongPtrW(dialog,DWLP_USER,lp);
            self->theme.Attach(dialog);
            for (auto child=GetWindow(dialog,GW_CHILD); child; child=GetWindow(child,GW_HWNDNEXT)) {
                wchar_t kind[32]{};
                GetClassNameW(child,kind,32);
                ThemeRole role=ThemeRole::Label;
                int id=GetDlgCtrlID(child);
                if (lstrcmpiW(kind,L"BUTTON")==0) role=(id==IDOK || id==IDC_QB_ALL) ? ThemeRole::Primary : ThemeRole::Button;
                if (lstrcmpiW(kind,L"EDIT")==0) role=ThemeRole::Input;
                self->theme.Bind(child,role);
            }
            if (!self->intro.empty()) SetDlgItemTextW(dialog,IDC_QB_INTRO,self->intro.c_str());
            auto edit = GetDlgItem(dialog,IDC_QB_TEXT);
            SetWindowTextW(edit,self->text.c_str());
            if (GetDlgItem(dialog,IDC_QB_ALL)) { SetFocus(GetDlgItem(dialog,IDC_QB_ALL)); return FALSE; }
            return TRUE;
        }
        LRESULT themed=0;
        if (self && self->theme.Handle(msg,wp,lp,themed)) {
            if (msg==WM_NOTIFY) { SetWindowLongPtrW(dialog,DWLP_MSGRESULT,themed); return TRUE; }
            return themed;
        }
        if (msg == WM_COMMAND && (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL || LOWORD(wp) == IDC_QB_ALL || LOWORD(wp) == IDC_QB_ONE)) {
            if (LOWORD(wp) == IDOK) {
                self->text = ControlText(GetDlgItem(dialog,IDC_QB_TEXT));
                auto begin = self->text.find_first_not_of(L" \r\n\t");
                if (begin == std::wstring::npos) { SetFocus(GetDlgItem(dialog,IDC_QB_TEXT)); return TRUE; }
                self->text = self->text.substr(begin,self->text.find_last_not_of(L" \r\n\t") - begin + 1);
            }
            EndDialog(dialog,LOWORD(wp)); return TRUE;
        }
        return FALSE;
    }
};

class Window {
public:
    HINSTANCE instance;
    std::wstring project;
    HWND hwnd = nullptr;
    explicit Window(HINSTANCE value, const std::wstring& file) : instance(value), project(file) {}
    ~Window() {
        for (auto font : fonts) if (font) DeleteObject(font);
        if (largeIcon) DestroyIcon(largeIcon);
        if (smallIcon) DestroyIcon(smallIcon);
    }
    static LRESULT CALLBACK Dispatch(HWND h, UINT msg, WPARAM wp, LPARAM lp);
private:
    HWND bar[AllScope - TargetLabel + 1]{};
    HWND C(Id id) const { return bar[id - TargetLabel]; }
    WindowTheme theme;
    WindowLog logView;
    HFONT fonts[5]{};
    RECT catalogPanel{}, detailPanel{}, timingPanel{}, headerBand{}, logBand{};
    HTREEITEM moduleTimesRoot = nullptr;
    HICON largeIcon = nullptr, smallIcon = nullptr;
    UINT dpi = 96;
    int D(int logical) const { return MulDiv(logical,int(dpi),96); }
    Catalog catalog;
    Json targets = Json::array(), profiles = Json::array(), timings = Json::object();
    Names disabled, disabledModules, sampledDisabled;
    std::map<std::wstring,double,NameLess> sampledModules;
    std::vector<std::optional<double>> pluginTimes;
    bool latestTimingComplete = false;
    std::map<HTREEITEM,Row> rows;
    std::map<HTREEITEM,Branch> branches;
    std::map<int,HTREEITEM> handles;
    std::map<std::wstring,Category,NameLess> groups;
    Scope scope = Scope::Project;
    BrowseState browsing[3];
    HTREEITEM stale = nullptr;
    std::wstring profile, copyArguments, logFile, busy, graphWarning, nextName, query;
    bool dirty = false, loaded = false, suppress = false, wantLaunch = false, timingPending = false, timingAgain = false;
    int selected = -1;
    bool logExpanded = false;
    void Init();
    void UpdateIcons();
    void Fonts();
    void Layout();
    void FitDescription();
    void Paint(HDC dc);
    void EnsureLog();
    void SetLogExpanded(bool open);
    void StatusText(const std::wstring& text) { SetWindowTextW(C(Status),text.c_str()); }
    void Actions();
    bool InScope(const Plugin& plugin) const { return scope==Scope::All || plugin.engine==(scope==Scope::Engine); }
    bool PluginEnabled(const Plugin& plugin) const { return plugin.enabled && !disabled.count(plugin.name); }
    Place ReadPlace(HTREEITEM node) const;
    HTREEITEM FindPlace(const Place& place) const;
    void RememberBrowse();
    void Filter(Scope next, const std::wstring& text);
    void RenderList(bool reset = false);
    void RefreshChecks();
    void Detail(int id);
    void UpdateDetailMeta();
    void UpdatePluginTimes(bool refreshRows);
    std::wstring PluginLabel(int id) const;
    void RefreshTiming();
    void ExpandRelations(HTREEITEM parent);
    void Toggle(HTREEITEM handle);
    void Jump(int id);
    void TargetOptions(const std::wstring& platform, const std::wstring& config);
    void ConfigOptions(const std::wstring& config);
    void UseProfile(int index);
    void SaveProfile(bool asCopy);
    void Request(const std::wstring& action, bool saveAs = false);
    void FetchTimings();
    void Finish(BackendResult& result);
    void AddLog(const std::wstring& value, bool error = false) { EnsureLog(); logView.Append(value,Checked(C(Follow)),error); }
    void Command(int id, int code);
    LRESULT Notify(NMHDR* note);
    LRESULT Message(UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK TreeKeys(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR ref);
};

void Window::Init() {
    dpi = GetDpiForWindow(hwnd);
    theme.Attach(hwnd);
    using Role = ThemeRole;
    using Surface = ThemeColor;
    auto add = [&](Id id, const wchar_t* type, const wchar_t* text, DWORD style, Role role, Surface surface = Surface::Panel) {
        auto control = CreateWindowExW(0,type,text,WS_CHILD|WS_VISIBLE|style,0,0,1,1,hwnd,reinterpret_cast<HMENU>(INT_PTR(id)),instance,nullptr);
        bar[id-TargetLabel] = control;
        theme.Bind(control,role,surface);
    };
    const DWORD label = SS_CENTERIMAGE | SS_NOPREFIX | SS_ENDELLIPSIS;
    const DWORD button = WS_TABSTOP | BS_PUSHBUTTON;
    const DWORD combo = WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST;
    add(TargetLabel,L"STATIC",L"编译目标",label,Role::Muted);
    add(ConfigLabel,L"STATIC",L"构建配置",label,Role::Muted);
    add(PlatformLabel,L"STATIC",L"平台",label,Role::Muted);
    for (Id id : {Target,Config,Platform}) add(id,L"COMBOBOX",L"",combo,Role::Combo);
    add(Build,L"BUTTON",L"仅编译",button,Role::Button);
    add(Launch,L"BUTTON",L"仅启动",button,Role::Button);
    add(BuildLaunch,L"BUTTON",L"编译并启动",button,Role::Primary);

    add(ProfileLabel,L"STATIC",L"岗位配置",label,Role::Muted,Surface::Canvas);
    add(Profile,L"COMBOBOX",L"",combo,Role::Combo,Surface::Canvas);
    for (const auto& entry : std::initializer_list<std::pair<Id,const wchar_t*>>{
        {Save,L"保存"},{SaveAs,L"另存为…"},{Apply,L"应用岗位"},{Sync,L"写入 IDE"},{Copy,L"复制 IDE 参数"}})
        add(entry.first,L"BUTTON",entry.second,button,Role::Button,Surface::Canvas);

    add(CatalogTitle,L"STATIC",L"插件目录",label,Role::Heading);
    add(Count,L"STATIC",L"",label,Role::Muted);
    add(Reload,L"BUTTON",L"重新读取",button,Role::Button);
    add(Search,L"EDIT",L"",WS_TABSTOP|ES_AUTOHSCROLL,Role::Input);
    SendMessageW(C(Search),EM_SETCUEBANNER,TRUE,reinterpret_cast<LPARAM>(L"搜索插件、模块或分类"));
    const DWORD segment = BS_PUSHLIKE | BS_AUTORADIOBUTTON;
    add(ProjectScope,L"BUTTON",L"项目",WS_GROUP|WS_TABSTOP|segment,Role::Button);
    add(Engine,L"BUTTON",L"引擎",segment,Role::Button);
    add(AllScope,L"BUTTON",L"全部",segment,Role::Button);
    SetCheck(C(ProjectScope),true);
    const DWORD tree = WS_TABSTOP | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS | TVS_DISABLEDRAGDROP | TVS_FULLROWSELECT;
    add(Plugins,WC_TREEVIEWW,L"",WS_GROUP|tree|TVS_CHECKBOXES,Role::Tree);
    add(DetailMeta,L"STATIC",L"",label,Role::Muted);
    add(DetailTitle,L"STATIC",L"插件详情",label,Role::Heading);
    add(Description,L"EDIT",L"选择左侧插件可查看描述和启动耗时。",WS_TABSTOP|ES_READONLY|ES_MULTILINE|ES_AUTOVSCROLL|WS_VSCROLL,Role::Description);
    add(TimingLabel,L"STATIC",L"上次启动 · 模块加载耗时",label,Role::Muted,Surface::Field);
    add(TimingValue,L"STATIC",L"—",label,Role::Accent,Surface::Field);
    add(TimingSample,L"STATIC",L"",label|SS_RIGHT,Role::Muted,Surface::Field);
    add(Relations,WC_TREEVIEWW,L"",tree,Role::Tree);

    add(LogLabel,L"BUTTON",L"运行日志 ▴",button,Role::Button);
    add(Status,L"STATIC",L"正在读取工程…",label,Role::Label);
    add(Follow,L"BUTTON",L"自动滚动",WS_TABSTOP|BS_AUTOCHECKBOX,Role::Check);
    add(OpenLog,L"BUTTON",L"打开日志",button,Role::Button);
    SetWindowSubclass(C(Plugins),TreeKeys,1,reinterpret_cast<DWORD_PTR>(this));
    SetCheck(C(Follow),true);
    UpdateIcons(); Fonts(); Layout(); Actions();
    PostMessageW(hwnd,WM_APP+5,0,0);
}
void Window::UpdateIcons() {
    auto update = [&](WPARAM type, int widthMetric, int heightMetric, HICON& current) {
        HICON next = nullptr;
        if (SUCCEEDED(LoadIconWithScaleDown(instance,MAKEINTRESOURCEW(IDI_QB_APP),
            GetSystemMetricsForDpi(widthMetric,dpi),GetSystemMetricsForDpi(heightMetric,dpi),&next))) {
            SendMessageW(hwnd,WM_SETICON,type,reinterpret_cast<LPARAM>(next));
            if (current) DestroyIcon(current);
            current = next;
        }
    };
    update(ICON_BIG,SM_CXICON,SM_CYICON,largeIcon);
    update(ICON_SMALL,SM_CXSMICON,SM_CYSMICON,smallIcon);
}
void Window::Fonts() {
    const int sizes[] = {14,12,17,21,24};
    const int weights[] = {FW_NORMAL,FW_NORMAL,FW_SEMIBOLD,FW_SEMIBOLD,FW_SEMIBOLD};
    HFONT old[5];
    for (int i=0; i<5; ++i) {
        old[i]=fonts[i];
        fonts[i]=CreateFontW(-D(sizes[i]),0,0,0,weights[i],FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY,DEFAULT_PITCH,L"Microsoft YaHei UI");
    }
    for (int id=TargetLabel; id<=AllScope; ++id) {
        if (id==Log) continue;
        int face = 0;
        if (id==TargetLabel || id==ConfigLabel || id==PlatformLabel || id==Count || id==DetailMeta || id==TimingLabel || id==TimingSample) face=1;
        if (id==CatalogTitle) face=2;
        if (id==DetailTitle) face=3;
        if (id==TimingValue) face=4;
        SendMessageW(C(Id(id)),WM_SETFONT,reinterpret_cast<WPARAM>(fonts[face]),TRUE);
    }
    for (auto font : old) if (font) DeleteObject(font);
    for (Id id : {Target,Config,Platform,Profile}) SendMessageW(C(id),CB_SETITEMHEIGHT,WPARAM(-1),D(26));
    for (Id id : {Plugins,Relations}) {
        TreeView_SetItemHeight(C(id),D(26)); TreeView_SetIndent(C(id),D(17));
        TreeView_SetExtendedStyle(C(id),TVS_EX_DOUBLEBUFFER,TVS_EX_DOUBLEBUFFER);
    }
    if (C(Log)) logView.SetDpi(dpi);
}
void Window::Layout() {
    RECT client{};
    GetClientRect(hwnd,&client);
    const int w=MulDiv(client.right,96,int(dpi)), h=MulDiv(client.bottom,96,int(dpi));
    const int margin=w<850 ? 12 : 20, gap=10, pad=w<850 ? 12 : 16, top=126;
    auto box = [&](int x,int y,int width,int height) { return RECT{D(x),D(y),D(x+width),D(y+height)}; };
    auto pos = [&](Id id,int x,int y,int width,int height) {
        const RECT r=box(x,y,std::max(1,width),std::max(1,height));
        SetWindowPos(C(id),nullptr,r.left,r.top,r.right-r.left,r.bottom-r.top,SWP_NOZORDER|SWP_NOACTIVATE);
    };
    const int toolbarEnd=w-margin, primaryW=w<850 ? 100 : 130, minorW=w<850 ? 64 : 78;
    const int firstButton=toolbarEnd-primaryW-2*minorW-2*gap, fieldsW=firstButton-margin-22-2*gap;
    const int platformW=std::clamp(fieldsW/5,78,132), configW=std::clamp(fieldsW*28/100,94,176), targetW=fieldsW-platformW-configW;
    const int configX=margin+targetW+gap, platformX=configX+configW+gap;
    headerBand=box(0,0,w,72);
    pos(TargetLabel,margin,8,targetW,19); pos(Target,margin,31,targetW,240);
    pos(ConfigLabel,configX,8,configW,19); pos(Config,configX,31,configW,220);
    pos(PlatformLabel,platformX,8,platformW,19); pos(Platform,platformX,31,platformW,220);
    pos(Build,firstButton,28,minorW,32); pos(Launch,firstButton+minorW+gap,28,minorW,32); pos(BuildLaunch,toolbarEnd-primaryW,28,primaryW,32);

    const int copyW=107, syncW=84, applyW=78, saveW=54, asW=73;
    const int profileX=margin+70, applyX=toolbarEnd-copyW-syncW-applyW-12;
    const int profileW=std::min(335,applyX-profileX-saveW-asW-36);
    pos(ProfileLabel,margin,84,65,28); pos(Profile,profileX,84,profileW,230);
    pos(Save,profileX+profileW+8,84,saveW,29); pos(SaveAs,profileX+profileW+saveW+14,84,asW,29);
    pos(Apply,applyX,84,applyW,29); pos(Sync,applyX+applyW+6,84,syncW,29); pos(Copy,toolbarEnd-copyW,84,copyW,29);

    const int trayHeight=logExpanded ? std::clamp(h/4,96,190) : 0;
    const int trayY=h-42-trayHeight, bottom=trayY-12, paneH=bottom-top;
    const int leftW=(w-2*margin-gap)*44/100, rightX=margin+leftW+gap, rightW=toolbarEnd-rightX;
    catalogPanel=box(margin,top,leftW,paneH); detailPanel=box(rightX,top,rightW,paneH);
    const int lx=margin+pad, leftInner=leftW-2*pad, rx=rightX+pad, rightInner=rightW-2*pad;
    pos(CatalogTitle,lx,top+10,82,29); pos(Count,lx+82,top+12,leftInner-163,25);
    pos(Reload,lx+leftInner-75,top+10,75,27);
    const int segmentW=leftInner<355 ? 40 : 48, segmentX=lx+leftInner-3*segmentW-4;
    pos(Search,lx,top+49,segmentX-lx-8,30);
    pos(ProjectScope,segmentX,top+49,segmentW,30); pos(Engine,segmentX+segmentW+2,top+49,segmentW,30); pos(AllScope,segmentX+2*segmentW+4,top+49,segmentW,30);
    pos(Plugins,lx,top+90,leftInner,bottom-top-90-pad);

    const bool compact=paneH<320;
    const int titleY=top+(compact ? 21 : 32), descY=titleY+32;
    const int descH=compact ? std::clamp(paneH/7,29,43) : std::clamp(paneH/7,50,82);
    const int metricY=descY+descH+(compact ? 4 : 12), metricH=compact ? 57 : 66, relY=metricY+metricH+8;
    pos(DetailMeta,rx,top+(compact ? 3 : 10),rightInner,19);
    pos(DetailTitle,rx,titleY,rightInner,30); pos(Description,rx,descY,rightInner,descH);
    timingPanel=box(rx,metricY,rightInner,metricH);
    const int inset=12, metricInner=rightInner-2*inset, labelW=135;
    pos(TimingLabel,rx+inset,metricY+(compact ? 2 : 5),labelW,20);
    pos(TimingSample,rx+inset+labelW,metricY+(compact ? 2 : 5),metricInner-labelW,20);
    pos(TimingValue,rx+inset,metricY+(compact ? 23 : 26),metricInner,30);
    pos(Relations,rx,relY,rightInner,bottom-relY-pad);

    logBand=box(0,trayY,w,h-trayY);
    pos(LogLabel,margin,trayY+6,107,29);
    const int statusX=margin+118, toolsW=logExpanded ? 185 : 0;
    pos(Status,statusX,trayY+7,toolbarEnd-statusX-toolsW,27);
    pos(Follow,toolbarEnd-173,trayY+7,83,27); pos(OpenLog,toolbarEnd-84,trayY+6,84,29);
    for (Id id : {Follow,OpenLog,Log}) if (C(id)) ShowWindow(C(id),logExpanded ? SW_SHOWNA : SW_HIDE);
    // RichEdit 仅在可见时按新尺寸更新滚动范围，收起面板时保留上次的阅读位置和控件尺寸。
    if (logExpanded && C(Log)) pos(Log,margin,trayY+41,w-2*margin,trayHeight-10);
    FitDescription();
    InvalidateRect(hwnd,nullptr,FALSE);
}
void Window::FitDescription() {
    auto edit=C(Description);
    RECT area{};
    SendMessageW(edit,EM_GETRECT,0,reinterpret_cast<LPARAM>(&area));
    auto dc=GetDC(edit);
    auto old=SelectObject(dc,fonts[0]);
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc,&metrics);
    SelectObject(dc,old); ReleaseDC(edit,dc);
    bool scroll=SendMessageW(edit,EM_GETLINECOUNT,0,0)*metrics.tmHeight>area.bottom-area.top;
    if (scroll!=bool(GetWindowLongPtrW(edit,GWL_STYLE)&WS_VSCROLL)) ShowScrollBar(edit,SB_VERT,scroll);
}
void Window::Paint(HDC dc) {
    RECT client{};
    GetClientRect(hwnd,&client);
    FillRect(dc,&client,theme.Brush(ThemeColor::Canvas));
    FillRect(dc,&headerBand,theme.Brush(ThemeColor::Panel));
    FillRect(dc,&logBand,theme.Brush(ThemeColor::Panel));
    auto oldPen=SelectObject(dc,GetStockObject(DC_PEN));
    auto oldBrush=SelectObject(dc,theme.Brush(ThemeColor::Panel));
    SetDCPenColor(dc,theme.Color(ThemeColor::Border));
    for (const RECT& r : {catalogPanel,detailPanel}) RoundRect(dc,r.left,r.top,r.right,r.bottom,D(10),D(10));
    SelectObject(dc,theme.Brush(ThemeColor::Field));
    RoundRect(dc,timingPanel.left,timingPanel.top,timingPanel.right,timingPanel.bottom,D(8),D(8));
    MoveToEx(dc,0,headerBand.bottom,nullptr); LineTo(dc,client.right,headerBand.bottom);
    MoveToEx(dc,0,logBand.top,nullptr); LineTo(dc,client.right,logBand.top);
    SelectObject(dc,oldBrush); SelectObject(dc,oldPen);
}
void Window::EnsureLog() {
    if (!C(Log)) bar[Log-TargetLabel]=logView.Create(hwnd,Log,instance);
}
void Window::SetLogExpanded(bool open) {
    if (logExpanded==open) return;
    if (open) EnsureLog();
    if (!open && (GetFocus()==C(Log) || GetFocus()==C(Follow) || GetFocus()==C(OpenLog))) SetFocus(C(LogLabel));
    logExpanded=open;
    SetWindowTextW(C(LogLabel),open ? L"收起日志 ▾" : L"运行日志 ▴");
    Layout();
    if (open && Checked(C(Follow))) logView.ScrollToEnd();
}
void Window::Actions() {
    bool edit = loaded && busy.empty();
    int ti = Index(C(Target));
    bool build = edit && ti >= 0 && Index(C(Config)) >= 0 && Index(C(Platform)) >= 0;
    bool editor = build && Field(targets[ti],"Type")==L"Editor" && ControlText(C(Platform))==L"Win64";
    for (Id id : {Target,Config,Platform,Profile,SaveAs,Search,ProjectScope,Engine,AllScope,Plugins}) EnableWindow(C(id),edit);
    EnableWindow(C(Save),edit && dirty); EnableWindow(C(Reload),busy.empty());
    EnableWindow(C(Sync),editor || (edit && targets.empty())); EnableWindow(C(Apply),editor);
    EnableWindow(C(Build),build); EnableWindow(C(Launch),editor); EnableWindow(C(BuildLaunch),editor);
    EnableWindow(C(Copy),!copyArguments.empty()); EnableWindow(C(OpenLog),!logFile.empty());
}

Place Window::ReadPlace(HTREEITEM node) const {
    auto found=rows.find(node);
    if (found==rows.end()) return {};
    const auto& row=found->second;
    if (row.plugin<0) return {row.kind,row.text};
    const auto& p=catalog.items[row.plugin];
    return {row.kind,p.name,row.kind==Kind::Module ? p.modules[row.module].name : L""};
}
HTREEITEM Window::FindPlace(const Place& place) const {
    if (place.kind==Kind::Group) {
        auto group=groups.find(place.name);
        return group==groups.end() ? nullptr : group->second.root;
    }
    if (place.kind==Kind::StaleGroup) return stale;
    auto tree=C(Plugins);
    if (place.kind==Kind::OldPlugin || place.kind==Kind::OldModule) {
        if (stale) for (auto item=TreeView_GetChild(tree,stale); item; item=TreeView_GetNextSibling(tree,item)) {
            const auto& row=rows.at(item);
            if (row.kind==place.kind && row.text==place.name) return item;
        }
        return nullptr;
    }
    if (place.kind!=Kind::Plugin && place.kind!=Kind::Module) return nullptr;
    auto plugin=catalog.ids.find(place.name);
    if (plugin==catalog.ids.end()) return nullptr;
    auto item=handles.find(plugin->second);
    if (item==handles.end()) return nullptr;
    if (place.kind==Kind::Plugin) return item->second;
    for (auto child=TreeView_GetChild(tree,item->second); child; child=TreeView_GetNextSibling(tree,child))
        if (catalog.items[plugin->second].modules[rows.at(child).module].name==place.module) return child;
    return nullptr;
}
void Window::RememberBrowse() {
    if (!loaded || !query.empty()) return;
    auto tree=C(Plugins);
    auto& view=browsing[int(scope)];
    view.visited=true;
    view.categories.clear(); view.plugins.clear();
    auto expanded=[&](HTREEITEM node) { return (TreeView_GetItemState(tree,node,TVIS_EXPANDED)&TVIS_EXPANDED)!=0; };
    for (const auto& entry : groups)
        if (expanded(entry.second.root)) view.categories.insert(entry.first);
    for (const auto& entry : handles)
        if (expanded(entry.second)) view.plugins.insert(catalog.items[entry.first].name);
    if (stale) view.staleExpanded=expanded(stale);
    view.selection=ReadPlace(TreeView_GetSelection(tree));
    view.top=ReadPlace(TreeView_GetFirstVisible(tree));
    view.horizontal=GetScrollPos(tree,SB_HORZ);
}
void Window::Filter(Scope next, const std::wstring& text) {
    if (next==scope && query==text) return;
    RememberBrowse();
    scope=next; query=text;
    SetCheck(C(ProjectScope),scope==Scope::Project); SetCheck(C(Engine),scope==Scope::Engine); SetCheck(C(AllScope),scope==Scope::All);
    RenderList();
}
void Window::RenderList(bool reset) {
    auto tree=C(Plugins);
    const auto& view=browsing[int(scope)];
    bool oldSuppress=suppress;
    suppress=true;
    SendMessageW(tree,WM_SETREDRAW,FALSE,0);
    TreeView_DeleteAllItems(tree);
    rows.clear(); groups.clear(); handles.clear(); stale=nullptr;
    size_t matches=0;
    for (size_t i=0; i<catalog.items.size(); ++i) {
        const auto& p=catalog.items[i];
        if (!InScope(p)) continue;
        auto& group=groups[p.category];
        ++group.total;
        if (PluginEnabled(p)) ++group.enabled;
        if (!Matches(p,query)) continue;
        group.plugins.push_back(int(i));
        ++matches;
    }
    for (auto& entry : groups) {
        auto& group=entry.second;
        if (group.plugins.empty()) continue;
        group.root=Insert(tree,TVI_ROOT,group.Label(entry.first),true);
        rows[group.root]={Kind::Group,-1,-1,entry.first}; Mark(tree,group.root,0);
        TreeView_SetItemState(tree,group.root,TVIS_BOLD,TVIS_BOLD);
        if (!query.empty() || (view.visited ? view.categories.count(entry.first)!=0 : scope==Scope::Project))
            TreeView_Expand(tree,group.root,TVE_EXPAND);
    }
    auto oldEntries = [&](const Names& off,Kind kind) {
        for (const auto& name : off) {
            if ((kind==Kind::OldPlugin ? catalog.ids.count(name) : catalog.moduleNames.count(name)) || !Contains(name,query)) continue;
            if (!stale) {
                stale=Insert(tree,TVI_ROOT,L"岗位中已找不到的条目 · 勾选以移除",true,TVI_FIRST);
                rows[stale]={Kind::StaleGroup}; Mark(tree,stale,0);
            }
            auto handle=Insert(tree,stale,name); rows[handle]={kind,-1,-1,name}; Mark(tree,handle,1);
        }
    };
    if (scope!=Scope::Engine) { oldEntries(disabled,Kind::OldPlugin); oldEntries(disabledModules,Kind::OldModule); }
    if (stale && (view.staleExpanded || !query.empty())) TreeView_Expand(tree,stale,TVE_EXPAND);
    HTREEITEM choice=query.empty() ? FindPlace(view.selection) : nullptr;
    if (!query.empty() && handles.count(selected)) choice=handles.at(selected);
    if (!choice && !handles.empty() && (!query.empty() || (!view.visited && scope==Scope::Project))) {
        auto first=std::find_if(handles.begin(),handles.end(),[&](const auto& row){ return catalog.items[row.first].enabled; });
        choice=(first==handles.end() ? handles.begin() : first)->second;
    }
    TreeView_SelectItem(tree,choice);
    SendMessageW(tree,WM_SETREDRAW,TRUE,0);
    if (query.empty()) {
        if (auto top=FindPlace(view.top)) TreeView_SelectSetFirstVisible(tree,top);
        if (view.visited) SendMessageW(tree,WM_HSCROLL,MAKEWPARAM(SB_THUMBPOSITION,view.horizontal),0);
    }
    const int current=choice ? rows.at(choice).plugin : -1;
    suppress=oldSuppress;
    if (reset || current!=selected) Detail(current);
    InvalidateRect(tree,nullptr,TRUE);
    SetWindowTextW(C(Count),(std::to_wstring(matches)+L" 个插件").c_str());
}

void Window::RefreshChecks() {
    for (const auto& entry : rows) {
        const auto& row = entry.second;
        if (row.plugin < 0) continue;
        const auto& p = catalog.items[row.plugin];
        bool on = PluginEnabled(p);
        if (row.kind==Kind::Module) on = on && p.modules[row.module].phase!=L"None" && !disabledModules.count(p.modules[row.module].name);
        Mark(C(Plugins),entry.first,on ? 2 : 1);
    }
    InvalidateRect(C(Plugins),nullptr,FALSE);
    if (selected>=0) UpdateDetailMeta();
}
std::wstring FormatMilliseconds(double ms) {
    std::wostringstream text;
    text<<std::fixed<<std::setprecision(ms<0.1 ? 3 : 2)<<ms<<L" ms";
    return text.str();
}
std::wstring Window::PluginLabel(int id) const {
    const auto& name=catalog.items[id].name;
    return latestTimingComplete && pluginTimes[id] ? name+L"  · "+FormatMilliseconds(*pluginTimes[id]) : name;
}
void Window::UpdatePluginTimes(bool refreshRows) {
    const bool wasComplete=latestTimingComplete;
    latestTimingComplete=Field(timings,"Status")==L"Complete";
    const auto values=timings.find(latestTimingComplete ? "Modules" : "PreviousModules");
    sampledDisabled=latestTimingComplete ? ReadNames(timings,"DisabledPlugins") : Names{};
    sampledModules.clear();
    if (values!=timings.end() && values->is_object()) {
        for (auto it=values->begin(); it!=values->end(); ++it)
            if (it->is_number()) sampledModules.emplace(Wide(it.key()),it->get<double>());
    }
    pluginTimes.resize(catalog.items.size());
    for (size_t i=0; i<catalog.items.size(); ++i) {
        const auto& plugin=catalog.items[i];
        std::optional<double> total;
        if (!sampledModules.empty() && !sampledDisabled.count(plugin.name)) {
            for (const auto& module : plugin.modules) {
                auto it=sampledModules.find(module.name);
                if (it!=sampledModules.end()) total=total.value_or(0.0)+it->second;
            }
        }
        const auto oldDisplay=wasComplete ? pluginTimes[i] : std::nullopt;
        pluginTimes[i]=total;
        if (refreshRows && oldDisplay!=(latestTimingComplete ? total : std::nullopt)) {
            auto row=handles.find(int(i));
            if (row!=handles.end()) {
                auto& label=rows.at(row->second).text;
                label=PluginLabel(int(i));
                SetItemText(C(Plugins),row->second,label);
            }
        }
    }
}
void Window::RefreshTiming() {
    if (selected<0) {
        SetWindowTextW(C(TimingValue),L"—"); SetWindowTextW(C(TimingSample),L"");
        return;
    }
    const auto& plugin=catalog.items[selected];
    const auto status=Field(timings,"Status");
    auto stamp = [&](const char* timeKey,const char* configKey) {
        auto time=Field(timings,timeKey), config=Field(timings,configKey);
        return time.empty() || config.empty() ? time+config : time+L" · "+config;
    };
    std::wstring sample=stamp("SampleTime","Configuration"), summary;
    const auto previous=stamp("PreviousSampleTime","PreviousConfiguration");
    bool historical=status!=L"Complete" && !previous.empty();
    const bool wasDisabled=sampledDisabled.count(plugin.name)!=0;
    if (plugin.modules.empty()) summary=L"无代码模块";
    else if (status==L"Running") summary=L"正在采集";
    else if (status==L"Incomplete") summary=L"启动或采样未完成";
    else if (status==L"Unavailable") summary=L"采样不可用";
    else if (status!=L"Complete") summary=L"尚无启动采样";
    else if (wasDisabled) summary=L"该次启动已禁用";

    auto tree=C(Relations);
    bool expanded=(TreeView_GetItemState(tree,moduleTimesRoot,TVIS_EXPANDED)&TVIS_EXPANDED)!=0;
    while (auto child=TreeView_GetChild(tree,moduleTimesRoot)) TreeView_DeleteItem(tree,child);
    if ((!plugin.modules.empty() && historical) || summary.empty()) {
        if (historical) Insert(tree,moduleTimesRoot,L"上次成功采样 · "+previous);
        for (const auto& module : plugin.modules) {
            auto it=sampledModules.find(module.name);
            auto duration=!wasDisabled && it!=sampledModules.end() ? FormatMilliseconds(it->second) : L"未加载";
            Insert(tree,moduleTimesRoot,module.name+L" · "+duration);
        }
        const auto& total=pluginTimes[selected];
        std::wstring measurement=total ? FormatMilliseconds(*total) : L"启动阶段未测到模块加载";
        if (historical) Insert(tree,moduleTimesRoot,L"上次成功采样合计 · "+measurement,false,TVI_FIRST);
        else summary=measurement;
    }
    bool hasRows=TreeView_GetChild(tree,moduleTimesRoot)!=nullptr;
    TVITEMW item{}; item.mask=TVIF_HANDLE|TVIF_CHILDREN; item.hItem=moduleTimesRoot; item.cChildren=hasRows ? 1 : 0;
    TreeView_SetItem(tree,&item);
    if (expanded && hasRows) TreeView_Expand(tree,moduleTimesRoot,TVE_EXPAND);
    SetWindowTextW(C(TimingValue),summary.c_str()); SetWindowTextW(C(TimingSample),sample.c_str());
}
void Window::UpdateDetailMeta() {
    std::wstring meta;
    if (selected>=0) {
        const auto& plugin=catalog.items[selected];
        meta=std::wstring(plugin.engine ? L"引擎插件" : L"项目插件")+L"  /  "+plugin.category;
        meta+=!plugin.enabled ? L"  /  工程未启用" : disabled.count(plugin.name) ? L"  /  当前岗位已禁用" : L"  /  已启用";
        if (!plugin.friendly.empty() && plugin.friendly!=plugin.name) meta+=L"  /  "+plugin.name;
    }
    SetWindowTextW(C(DetailMeta),meta.c_str());
}
void Window::Detail(int id) {
    selected=id;
    auto tree=C(Relations);
    SendMessageW(tree,WM_SETREDRAW,FALSE,0);
    TreeView_DeleteAllItems(tree); branches.clear(); moduleTimesRoot=nullptr;
    std::wstring description, caption;
    if (id<0) {
        caption=L"插件详情";
        description=L"选择左侧插件可查看描述和启动耗时。";
    } else {
        const auto& p=catalog.items[id];
        caption=p.friendly.empty() ? p.name : p.friendly;
        description=p.description.empty() ? L"作者未填写描述" : p.description;
        if (!p.lock.empty()) description+=L"\r\n\r\n工程依赖："+p.lock;
        moduleTimesRoot=Insert(tree,TVI_ROOT,L"各模块耗时（扣除嵌套加载）");
        for (bool reverse : {false,true}) {
            const auto& links=reverse ? p.users : p.uses;
            std::wstring label=reverse ? L"被哪些插件依赖" : L"依赖哪些插件";
            auto root=Insert(tree,TVI_ROOT,label+L"（"+std::to_wstring(links.size())+L"）",!links.empty());
            branches[root]={id,reverse,true};
            if (!links.empty()) TreeView_Expand(tree,root,TVE_EXPAND);
        }
        TreeView_SelectSetFirstVisible(tree,moduleTimesRoot);
    }
    RefreshTiming();
    UpdateDetailMeta(); SetWindowTextW(C(DetailTitle),caption.c_str()); SetWindowTextW(C(Description),description.c_str());
    FitDescription();
    SendMessageW(tree,WM_SETREDRAW,TRUE,0); InvalidateRect(tree,nullptr,TRUE);
}
void Window::ExpandRelations(HTREEITEM parent) {
    auto tree = C(Relations);
    auto it = branches.find(parent);
    if (it==branches.end() || TreeView_GetChild(tree,parent)) return;
    bool reverse = it->second.reverse;
    const auto& p = catalog.items[it->second.plugin];
    std::set<int> visited;
    for (auto node=parent; node; node=TreeView_GetParent(tree,node)) {
        auto found=branches.find(node);
        if (found!=branches.end()) visited.insert(found->second.plugin);
    }
    for (const auto& link : reverse ? p.users : p.uses) {
        std::wstring label = link.name;
        if (link.kind == L"Optional") label += L" · 可选";
        if (link.kind == L"Module") label += L" · 模块硬依赖";
        if (!link.active) label += L" · 当前目标未使用";
        if (link.id < 0) label += L" · 未发现插件";
        bool cycle = visited.count(link.id)>0;
        if (cycle) label += L" · 循环引用";
        bool children = link.id>=0 && !cycle && !(reverse ? catalog.items[link.id].users : catalog.items[link.id].uses).empty();
        auto node=Insert(tree,parent,label,children);
        if (link.id>=0) branches[node]={link.id,reverse,false};
    }
}
void Window::Toggle(HTREEITEM handle) {
    auto it = rows.find(handle);
    if (it==rows.end() || !busy.empty()) return;
    Row row=it->second;
    if (row.kind==Kind::Group || row.kind==Kind::StaleGroup) return;
    if (row.kind==Kind::OldPlugin || row.kind==Kind::OldModule) {
        RememberBrowse();
        (row.kind==Kind::OldPlugin ? disabled : disabledModules).erase(row.text);
        RenderList();
    } else {
        const auto& p=catalog.items[row.plugin];
        if (!p.enabled) { StatusText(L"该插件未在当前工程启用。"); return; }
        if (row.kind==Kind::Module) {
            const auto& m=p.modules[row.module];
            if (disabled.count(p.name)) { StatusText(L"请先启用所属插件。"); return; }
            if (m.phase==L"None" || p.name.find(L'_')!=std::wstring::npos) {
                StatusText(m.phase==L"None" ? L"此模块由代码显式加载。" : L"插件名称含下划线，UE 仅支持整体控制此插件。"); return;
            }
            if (!disabledModules.count(m.name) && !m.lock.empty()) { MessageBoxW(hwnd,m.lock.c_str(),L"当前目标需要这个模块",MB_OK|MB_ICONINFORMATION); return; }
            if (!disabledModules.erase(m.name)) disabledModules.insert(m.name);
        } else {
            bool enable=disabled.count(p.name)>0;
            auto plan=catalog.Plan(row.plugin,enable,disabled);
            if (!plan.blocked.empty()) { MessageBoxW(hwnd,plan.blocked.c_str(),L"工程需要这条插件引用链",MB_OK|MB_ICONINFORMATION); return; }
            size_t count=plan.changes.size();
            if (count>1) {
                Prompt prompt;
                prompt.intro = std::wstring(enable ? L"启用 " : L"禁用 ")+p.name+L" 会影响另外 "+std::to_wstring(count-1)+
                    L" 个插件。仅修改当前项会留下未满足的引用，需在应用或启动前处理。";
                for (size_t i=1;i<count;++i) prompt.text += plan.changes[i].path + L"\r\n";
                auto choice=DialogBoxParamW(instance,MAKEINTRESOURCEW(IDD_QB_CHAIN),hwnd,Prompt::Proc,reinterpret_cast<LPARAM>(&prompt));
                if (choice!=IDC_QB_ALL && choice!=IDC_QB_ONE) return;
                if (choice==IDC_QB_ONE) count=1;
            }
            std::map<std::wstring,int,NameLess> categoryChanges;
            for (size_t i=0;i<count;++i) {
                const auto& plugin=catalog.items[plan.changes[i].id];
                if (enable) disabled.erase(plugin.name); else disabled.insert(plugin.name);
                if (InScope(plugin)) ++categoryChanges[plugin.category];
            }
            for (const auto& [name, changes] : categoryChanges) {
                auto& group=groups.at(name);
                group.enabled+=enable ? changes : -changes;
                if (group.root) SetItemText(C(Plugins),group.root,group.Label(name));
            }
        }
        RefreshChecks();
    }
    dirty=true; Actions();
    StatusText(L"岗位选择已修改，可以直接应用、启动或保存。");
}
void Window::Jump(int id) {
    if (id<0 || id>=int(catalog.items.size()) || !busy.empty()) return;
    const auto& p=catalog.items[id];
    auto text=ControlText(C(Search));
    if (!Matches(p,text)) { text.clear(); SetWindowTextW(C(Search),L""); }
    KillTimer(hwnd,1);
    Filter(scope==Scope::All ? scope : (p.engine ? Scope::Engine : Scope::Project),text);
    auto group=groups.find(p.category);
    if (group!=groups.end()) TreeView_Expand(C(Plugins),group->second.root,TVE_EXPAND);
    auto it=handles.find(id);
    if (it!=handles.end()) { TreeView_SelectItem(C(Plugins),it->second); TreeView_EnsureVisible(C(Plugins),it->second); SetFocus(C(Plugins)); }
}

void Window::ConfigOptions(const std::wstring& preferred) {
    auto combo=C(Config);
    SendMessageW(combo,CB_RESETCONTENT,0,0);
    int index=Index(C(Target));
    if (index<0) return;
    const auto& options=targets[index].at("ConfigurationsByPlatform");
    auto values=options.find(Utf8(ControlText(C(Platform))));
    if (values!=options.end()) for (const auto& value : *values) if (value.is_string()) AddOption(combo,Wide(value.get<std::string>()));
    SelectOption(combo,preferred,L"DebugGame");
}
void Window::TargetOptions(const std::wstring& platform, const std::wstring& config) {
    auto combo=C(Platform);
    SendMessageW(combo,CB_RESETCONTENT,0,0);
    int index=Index(C(Target));
    if (index>=0) for (const auto& value : targets[index].at("Platforms")) if (value.is_string()) AddOption(combo,Wide(value.get<std::string>()));
    SelectOption(combo,platform,L"Win64");
    ConfigOptions(config);
}
void Window::UseProfile(int index) {
    if (index<0 || index>=int(profiles.size())) return;
    const auto& p=profiles[index];
    profile=Field(p,"Name");
    disabled=ReadNames(p,"DisabledPlugins");
    disabledModules=ReadNames(p,"DisabledModules");
    dirty=false;
    RememberBrowse();
    RenderList(); RefreshChecks();
}
void Window::SaveProfile(bool asCopy) {
    bool create=asCopy || profile==L"项目默认";
    nextName=profile;
    if (create) {
        Prompt prompt;
        if (DialogBoxParamW(instance,MAKEINTRESOURCEW(IDD_QB_NAME),hwnd,Prompt::Proc,reinterpret_cast<LPARAM>(&prompt))!=IDOK) return;
        nextName=prompt.text;
        if (SendMessageW(C(Profile),CB_FINDSTRINGEXACT,WPARAM(-1),reinterpret_cast<LPARAM>(nextName.c_str()))!=CB_ERR) {
            MessageBoxW(hwnd,L"岗位名称已存在。请使用其他名称，或切换到已有岗位后保存。",L"另存岗位",MB_OK|MB_ICONINFORMATION); return;
        }
    }
    Request(L"Save",create);
}
void Window::Request(const std::wstring& action, bool saveAs) {
    if (!busy.empty()) return;
    busy=action;
    Actions();
    int ti=Index(C(Target));
    Json request={{"Profile",Utf8(action==L"Save" ? nextName : profile)},{"Target",ti<0 ? "" : Utf8(Field(targets[ti],"Name"))},
        {"TargetType",ti<0 ? "" : Utf8(Field(targets[ti],"Type"))},{"Configuration",Utf8(ControlText(C(Config)))},
        {"Platform",Utf8(ControlText(C(Platform)))},{"DisabledPlugins",SaveNames(disabled)},{"DisabledModules",SaveNames(disabledModules)}};
    if (action==L"Save") request["AsCopy"]=saveAs;
    const std::map<std::wstring,std::wstring> messages={{L"Load",L"正在读取 UBT 编译目标和插件目录…"},{L"Catalog",L"正在读取当前目标的插件依赖…"},
        {L"Build",L"正在编译，请查看本次运行日志…"},{L"Launch",L"正在应用岗位并启动编辑器…"},{L"Sync",L"正在应用岗位并写入已有 IDE 运行项…"},
        {L"Apply",L"正在校验并应用岗位…"},{L"Save",L"正在保存岗位…"},{L"Preferences",L"正在保存窗口选择…"}};
    StatusText(messages.at(action));
    RunBackend(hwnd,action,std::move(request));
}
void Window::FetchTimings() {
    if (!loaded) return;
    if (timingPending) { timingAgain=true; return; }
    timingPending=true;
    RunBackend(hwnd,L"Timing",Json::object());
}
void Window::Finish(BackendResult& result) {
    const auto& action=result.action;
    const auto& data=result.data;
    if (action==L"Timing") {
        timingPending=false;
        if (result.error.empty() && data.contains("Timing") && timings!=data.at("Timing")) {
            timings=data.at("Timing"); UpdatePluginTimes(true); RefreshTiming();
        }
        if (timingAgain) { timingAgain=false; FetchTimings(); }
        return;
    }
    busy.clear();
    if (!result.error.empty() || !data.value("Ok",true)) {
        wantLaunch=false;
        auto error=result.error.empty() ? Field(data,"Message") : result.error;
        if (action==L"Catalog" || action==L"Load") loaded=false;
        StatusText(error); AddLog(error+L"\r\n",true); Actions(); return;
    }
    std::wstring message=Field(data,"Message");
    if (action==L"Load") {
        RememberBrowse();
        suppress=true;
        if (data.contains("Timing")) timings=data.at("Timing");
        targets=data.at("Targets"); profiles=data.at("Profiles");
        const auto& prefs=data.at("Selection");
        auto chosenTarget=Field(prefs,"Target");
        SendMessageW(C(Target),CB_RESETCONTENT,0,0);
        int selectedTarget=-1, editor=-1;
        for (size_t i=0;i<targets.size();++i) {
            auto name=Field(targets[i],"Name"), type=Field(targets[i],"Type");
            AddOption(C(Target),name+L" · "+type);
            if (name==chosenTarget) selectedTarget=int(i);
            if (type==L"Editor" && editor<0) editor=int(i);
        }
        SendMessageW(C(Target),CB_SETCURSEL,selectedTarget>=0 ? selectedTarget : std::max(editor,0),0);
        TargetOptions(Field(prefs,"Platform"),Field(prefs,"Configuration"));
        SendMessageW(C(Profile),CB_RESETCONTENT,0,0);
        for (const auto& p : profiles) AddOption(C(Profile),Field(p,"Name"));
        SelectOption(C(Profile),Field(prefs,"Profile"),L"项目默认");
        selected=-1;
        catalog.Load(data.at("Catalog"));
        UpdatePluginTimes(false);
        auto pi=Index(C(Profile));
        if (pi>=0) {
            profile=Field(profiles[pi],"Name"); disabled=ReadNames(profiles[pi],"DisabledPlugins"); disabledModules=ReadNames(profiles[pi],"DisabledModules");
        }
        dirty=false; loaded=true; suppress=false;
        RenderList(true);
        if (!Field(data,"TargetError").empty()) { message=Field(data,"TargetError"); AddLog(message+L"\r\n"); }
    } else if (action==L"Catalog") {
        RememberBrowse();
        auto previous=selected>=0 ? catalog.items[selected].name : std::wstring();
        catalog.Load(data.at("Catalog"));
        UpdatePluginTimes(false);
        auto match=catalog.ids.find(previous);
        selected=match==catalog.ids.end() ? -1 : match->second;
        RenderList(true);
    } else if (action==L"Save") {
        profiles=data.at("Profiles");
        SendMessageW(C(Profile),CB_RESETCONTENT,0,0);
        for (const auto& p : profiles) AddOption(C(Profile),Field(p,"Name"));
        SelectOption(C(Profile),nextName);
        UseProfile(Index(C(Profile)));
        if (message.empty()) message=L"已保存岗位「"+profile+L"」。";
    }
    if (action==L"Load" || action==L"Catalog") {
        copyArguments=Field(data,"CopyArguments"); graphWarning=Field(data,"GraphError");
        if (!graphWarning.empty()) { message=graphWarning; AddLog(graphWarning+L"\r\n"); }
    }
    if (action==L"Build" && wantLaunch) { wantLaunch=false; Request(L"Launch"); return; }
    if (action==L"Catalog" || action==L"Save") { Request(L"Preferences"); return; }
    if (message.empty()) message= action==L"Preferences" && !graphWarning.empty() ? graphWarning : L"就绪";
    StatusText(message);
    if (action==L"Sync" || action==L"Apply" || action==L"Build" || action==L"Launch") AddLog(message+L"\r\n");
    Actions();
}

void Window::Command(int id, int code) {
    if (suppress) return;
    if (id==LogLabel && code==BN_CLICKED) { SetLogExpanded(!logExpanded); return; }
    if (id==Follow && code==BN_CLICKED) { if (Checked(C(Follow))) logView.ScrollToEnd(); return; }
    if (id==Search && code==EN_CHANGE) { SetTimer(hwnd,1,100,nullptr); return; }
    if (id==OpenLog && !logFile.empty()) {
        auto result=ShellExecuteW(hwnd,L"open",logFile.c_str(),nullptr,nullptr,SW_SHOWNORMAL);
        if (INT_PTR(result)<=32) StatusText(L"暂时无法打开本次日志文件。");
        return;
    }
    if (!busy.empty()) return;
    if (id==Reload) {
        if (dirty && MessageBoxW(hwnd,L"重新读取工程会放弃未保存的岗位选择。继续吗？",L"重新读取",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES) return;
        Request(L"Load"); return;
    }
    if (!loaded) return;
    if (code==CBN_SELCHANGE && (id==Target || id==Config || id==Platform)) {
        auto config=ControlText(C(Config));
        if (id==Target) TargetOptions(ControlText(C(Platform)),config);
        if (id==Platform) ConfigOptions(config);
        Request(L"Catalog"); return;
    }
    if (code==CBN_SELCHANGE && id==Profile) {
        if (dirty && MessageBoxW(hwnd,L"放弃未保存的岗位选择并切换岗位？",L"切换岗位",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES) {
            SelectOption(C(Profile),profile); return;
        }
        UseProfile(Index(C(Profile))); Request(L"Preferences"); return;
    }
    if ((id==ProjectScope || id==Engine || id==AllScope) && code==BN_CLICKED) {
        KillTimer(hwnd,1);
        Filter(id==ProjectScope ? Scope::Project : id==Engine ? Scope::Engine : Scope::All,ControlText(C(Search)));
    }
    else if (id==Save || id==SaveAs) SaveProfile(id==SaveAs);
    else if (id==Apply) Request(L"Apply");
    else if (id==Sync) Request(L"Sync");
    else if (id==Copy) {
        size_t bytes=(copyArguments.size()+1)*sizeof(wchar_t);
        HGLOBAL memory=GlobalAlloc(GMEM_MOVEABLE,bytes);
        void* dest=memory ? GlobalLock(memory) : nullptr;
        if (!dest) { if (memory) GlobalFree(memory); StatusText(L"无法分配剪贴板文本。"); return; }
        memcpy(dest,copyArguments.c_str(),bytes); GlobalUnlock(memory);
        if (OpenClipboard(hwnd)) { EmptyClipboard(); if (SetClipboardData(CF_UNICODETEXT,memory)) memory=nullptr; CloseClipboard(); }
        if (memory) { GlobalFree(memory); StatusText(L"剪贴板当前不可用。"); } else StatusText(L"已复制 IDE 编辑器启动参数。");
    } else if (id==Build || id==Launch || id==BuildLaunch) {
        wantLaunch=id==BuildLaunch; logFile.clear(); SetLogExpanded(true); logView.Clear();
        Request(id==Launch ? L"Launch" : L"Build");
    }
}

LRESULT Window::Notify(NMHDR* note) {
    auto tree=C(Plugins);
    if (note->code==NM_CUSTOMDRAW && (note->hwndFrom==tree || note->hwndFrom==C(Relations))) {
        auto* paint=reinterpret_cast<NMTVCUSTOMDRAW*>(note);
        if (paint->nmcd.dwDrawStage==CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
        const auto node=reinterpret_cast<HTREEITEM>(paint->nmcd.dwItemSpec);
        auto found=note->hwndFrom==tree ? rows.find(node) : rows.end();
        if (paint->nmcd.dwDrawStage==CDDS_ITEMPREPAINT) {
            const bool selectedRow=(paint->nmcd.uItemState&CDIS_SELECTED)!=0;
            if (selectedRow && theme.Dark()) {
                paint->nmcd.uItemState &= ~CDIS_SELECTED;
                paint->clrText=theme.Color(ThemeColor::Accent);
                paint->clrTextBk=theme.Color(ThemeColor::Selection);
            }
            if (found!=rows.end() && found->second.plugin>=0) {
                const auto& row=found->second;
                const auto& plugin=catalog.items[row.plugin];
                if (!selectedRow && (!plugin.enabled || (row.kind==Kind::Module && (disabled.count(plugin.name) ||
                    plugin.modules[row.module].phase==L"None" || plugin.name.find(L'_')!=std::wstring::npos))))
                    paint->clrText=theme.Color(ThemeColor::Muted);
                if (row.kind==Kind::Plugin && row.text.size()>plugin.name.size() && theme.Dark() && IsWindowEnabled(tree)) return CDRF_NOTIFYPOSTPAINT;
            }
        } else if (paint->nmcd.dwDrawStage==CDDS_ITEMPOSTPAINT && found!=rows.end()) {
            // 保留原生节点的测宽、命中和焦点框，只在文字区域内重绘耗时后缀。
            const auto& row=found->second;
            const auto& name=catalog.items[row.plugin].name;
            RECT label{};
            if (TreeView_GetItemRect(tree,node,&label,TRUE)) {
                auto dc=paint->nmcd.hdc;
                const int saved=SaveDC(dc);
                SelectObject(dc,fonts[0]);
                SIZE prefix{};
                GetTextExtentPoint32W(dc,name.c_str(),int(name.size()),&prefix);
                const int x=label.left+D(2)+prefix.cx, y=label.top+(label.bottom-label.top-prefix.cy)/2;
                RECT suffix{x,label.top+1,label.right-1,label.bottom-1};
                SetTextColor(dc,theme.Color(ThemeColor::Timing));
                SetBkColor(dc,theme.Color(TreeView_GetSelection(tree)==node ? ThemeColor::Selection : ThemeColor::Panel));
                ExtTextOutW(dc,x,y,ETO_OPAQUE|ETO_CLIPPED,&suffix,row.text.c_str()+name.size(),UINT(row.text.size()-name.size()),nullptr);
                RestoreDC(dc,saved);
            }
        }
        return CDRF_DODEFAULT;
    }
    if (note->hwndFrom==tree) {
        auto* change=reinterpret_cast<NMTREEVIEWW*>(note);
        if (note->code==TVN_DELETEITEMW) { rows.erase(change->itemOld.hItem); return 0; }
        if (note->code==TVN_ITEMEXPANDINGW && (change->action & TVE_EXPAND)) {
            auto node=change->itemNew.hItem;
            auto it=rows.find(node);
            if (it==rows.end() || TreeView_GetChild(tree,node)) return 0;
            if (it->second.kind==Kind::Group) {
                const auto& view=browsing[int(scope)];
                for (int id : groups.at(it->second.text).plugins) {
                    const auto& p=catalog.items[id];
                    auto label=PluginLabel(id);
                    auto handle=Insert(tree,node,label,!p.modules.empty());
                    rows[handle]={Kind::Plugin,id,-1,std::move(label)}; handles[id]=handle;
                    Mark(tree,handle,PluginEnabled(p) ? 2 : 1);
                    if (query.empty() && view.plugins.count(p.name)) TreeView_Expand(tree,handle,TVE_EXPAND);
                }
            } else if (it->second.kind==Kind::Plugin) {
                const int id=it->second.plugin;
                const auto& plugin=catalog.items[id];
                for (size_t i=0;i<plugin.modules.size();++i) {
                    const auto& m=plugin.modules[i];
                    auto child=Insert(tree,node,m.name+L" · "+m.type+L" / "+m.phase);
                    rows[child]={Kind::Module,id,int(i)};
                    Mark(tree,child,PluginEnabled(plugin) && m.phase!=L"None" && !disabledModules.count(m.name) ? 2 : 1);
                }
            }
        } else if (note->code==TVN_SELCHANGEDW && !suppress) {
            auto found=rows.find(change->itemNew.hItem);
            Detail(found==rows.end() ? -1 : found->second.plugin);
        }
    } else if (note->hwndFrom==C(Relations)) {
        if (note->code==TVN_ITEMEXPANDINGW) {
            auto* change=reinterpret_cast<NMTREEVIEWW*>(note);
            if (change->action & TVE_EXPAND) ExpandRelations(change->itemNew.hItem);
        } else if (note->code==NM_CLICK || (note->code==TVN_KEYDOWN && reinterpret_cast<NMTVKEYDOWN*>(note)->wVKey==VK_RETURN)) {
            auto node=TreeView_GetSelection(C(Relations));
            if (note->code==NM_CLICK) {
                TVHITTESTINFO hit{};
                auto where=GetMessagePos();
                hit.pt={GET_X_LPARAM(where),GET_Y_LPARAM(where)};
                ScreenToClient(C(Relations),&hit.pt); node=TreeView_HitTest(C(Relations),&hit);
                if (!(hit.flags&TVHT_ONITEMLABEL)) return 0;
            }
            auto it=branches.find(node);
            if (it!=branches.end() && !it->second.root) { PostMessageW(hwnd,WM_APP+6,it->second.plugin,0); return TRUE; }
        }
    }
    return 0;
}
LRESULT CALLBACK Window::TreeKeys(HWND control,UINT msg,WPARAM wp,LPARAM lp,UINT_PTR,DWORD_PTR ref) {
    auto* self=reinterpret_cast<Window*>(ref);
    if (msg==WM_LBUTTONDOWN || msg==WM_LBUTTONDBLCLK) {
        TVHITTESTINFO hit{}; hit.pt={GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        auto node=TreeView_HitTest(control,&hit);
        if (node && (hit.flags & TVHT_ONITEMSTATEICON)) {
            if (msg==WM_LBUTTONDOWN) { SetFocus(control); TreeView_SelectItem(control,node); self->Toggle(node); }
            return 0;
        }
    }
    if (msg==WM_KEYDOWN && wp==VK_SPACE) {
        if (!(lp & (1L<<30))) self->Toggle(TreeView_GetSelection(control));
        return 0;
    }
    if (msg==WM_CHAR && wp==L' ') return 0;
    return DefSubclassProc(control,msg,wp,lp);
}
LRESULT Window::Message(UINT msg,WPARAM wp,LPARAM lp) {
    LRESULT themed=0;
    if (theme.Handle(msg,wp,lp,themed)) return themed;
    switch (msg) {
    case WM_CREATE: Init(); return 0;
    case WM_ERASEBKGND: return TRUE;
    case WM_PAINT: {
        PAINTSTRUCT paint{};
        HDC dc=BeginPaint(hwnd,&paint); Paint(dc); EndPaint(hwnd,&paint); return 0;
    }
    case WM_PRINTCLIENT: Paint(reinterpret_cast<HDC>(wp)); return 0;
    case WM_SETTINGCHANGE: case WM_THEMECHANGED: case WM_SYSCOLORCHANGE:
        if (C(Log)) logView.ApplyTheme(!theme.Dark());
        break;
    case WM_SIZE: if (wp!=SIZE_MINIMIZED && C(Status)) Layout(); return 0;
    case WM_DPICHANGED: {
        dpi=HIWORD(wp); UpdateIcons(); Fonts();
        auto* r=reinterpret_cast<RECT*>(lp);
        SetWindowPos(hwnd,nullptr,r->left,r->top,r->right-r->left,r->bottom-r->top,SWP_NOZORDER|SWP_NOACTIVATE); Layout(); return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* info=reinterpret_cast<MINMAXINFO*>(lp);
        info->ptMinTrackSize={D(730),D(550)}; return 0;
    }
    case WM_COMMAND: Command(LOWORD(wp),HIWORD(wp)); return 0;
    case WM_NOTIFY: return Notify(reinterpret_cast<NMHDR*>(lp));
    case WM_TIMER:
        if (wp==1) { KillTimer(hwnd,1); Filter(scope,ControlText(C(Search))); }
        return 0;
    case WM_APP+1: {
        std::unique_ptr<BackendResult> result(reinterpret_cast<BackendResult*>(lp)); Finish(*result); return 0;
    }
    case WM_APP+2: {
        std::unique_ptr<LogUpdate> value(reinterpret_cast<LogUpdate*>(lp));
        if (IsCurrentLog(value->generation)) AddLog(value->text);
        return 0;
    }
    case WM_APP+3: {
        std::unique_ptr<LogUpdate> value(reinterpret_cast<LogUpdate*>(lp));
        if (IsCurrentLog(value->generation)) { logFile=value->text; EnableWindow(C(OpenLog),TRUE); }
        return 0;
    }
    case WM_APP+4: FetchTimings(); return 0;
    case WM_APP+5: Request(L"Load"); return 0;
    case WM_APP+6: Jump(int(wp)); return 0;
    case WM_CLOSE:
        if ((dirty || wantLaunch) && MessageBoxW(hwnd,wantLaunch ? L"关闭窗口会取消编译成功后的自动启动。继续关闭吗？" :
            L"还有未保存的岗位选择。确定关闭？",L"UEEditorQuickBuild",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES) return 0;
        DestroyWindow(hwnd); return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd,msg,wp,lp);
}
LRESULT CALLBACK Window::Dispatch(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    Window* self=reinterpret_cast<Window*>(GetWindowLongPtrW(h,GWLP_USERDATA));
    if (msg==WM_NCCREATE) {
        self=reinterpret_cast<Window*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        self->hwnd=h; SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(self));
    }
    if (!self) return DefWindowProcW(h,msg,wp,lp);
    try { return self->Message(msg,wp,lp); }
    catch (const std::exception& e) {
        self->busy.clear(); self->wantLaunch=false; self->suppress=false; self->Actions();
        const auto text=Wide(e.what()); self->StatusText(text); self->AddLog(text+L"\r\n",true); return 0;
    }
}
}
int RunQuickBuildWindow(HINSTANCE instance,const std::wstring& projectPath) {
    INITCOMMONCONTROLSEX controls{sizeof(controls),ICC_TREEVIEW_CLASSES|ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&controls);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc=Window::Dispatch; wc.hInstance=instance; wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    wc.hIcon=LoadIconW(instance,MAKEINTRESOURCEW(IDI_QB_APP)); wc.lpszClassName=L"UEEditorQuickBuild.Window";
    if (!RegisterClassExW(&wc)) throw std::runtime_error(Utf8(L"无法注册启动器窗口。"));
    Window window(instance,projectPath);
    std::wstring title=L"UEEditorQuickBuild · "+std::filesystem::path(projectPath).stem().wstring();
    UINT dpi=GetDpiForSystem();
    RECT screen{}; SystemParametersInfoW(SPI_GETWORKAREA,0,&screen,0);
    auto h=CreateWindowExW(WS_EX_CONTROLPARENT,wc.lpszClassName,title.c_str(),WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,CW_USEDEFAULT,CW_USEDEFAULT,
        std::min(int(screen.right-screen.left),MulDiv(1090,dpi,96)),std::min(int(screen.bottom-screen.top),MulDiv(800,dpi,96)),nullptr,nullptr,instance,&window);
    if (!h) throw std::runtime_error(Utf8(L"无法创建启动器窗口。"));
    ShowWindow(h,SW_SHOWNORMAL); UpdateWindow(h);
    MSG message{};
    while (GetMessageW(&message,nullptr,0,0)>0) {
        if (!IsDialogMessageW(h,&message)) { TranslateMessage(&message); DispatchMessageW(&message); }
    }
    return int(message.wParam);
}
}



