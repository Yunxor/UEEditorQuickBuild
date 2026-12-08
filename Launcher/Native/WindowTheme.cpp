#include "WindowTheme.h"
#include <dwmapi.h>
#include <uxtheme.h>
#include <algorithm>
#include <string>

#pragma comment(lib, "Dwmapi.lib")
#pragma comment(lib, "UxTheme.lib")

namespace qb {
namespace {
constexpr COLORREF palette[] = {
    RGB(21,25,29), RGB(32,38,42), RGB(42,50,56), RGB(61,71,77), RGB(230,236,239),
    RGB(159,172,178), RGB(94,238,228), RGB(255,144,145), RGB(36,72,70), RGB(166,187,201)
};
constexpr int systemColors[] = {
    COLOR_WINDOW, COLOR_WINDOW, COLOR_WINDOW, COLOR_WINDOWFRAME, COLOR_WINDOWTEXT,
    COLOR_GRAYTEXT, COLOR_HIGHLIGHT, COLOR_WINDOWTEXT, COLOR_HIGHLIGHT, COLOR_WINDOWTEXT
};
int Dip(HWND hwnd, int units) { return MulDiv(units, int(GetDpiForWindow(hwnd)), 96); }

void Box(HDC dc, RECT rect, COLORREF fill, COLORREF edge, int radius) {
    SelectObject(dc, GetStockObject(DC_BRUSH));
    SelectObject(dc, GetStockObject(DC_PEN));
    SetDCBrushColor(dc, fill);
    SetDCPenColor(dc, edge);
    RoundRect(dc, rect.left, rect.top, rect.right, rect.bottom, radius * 2, radius * 2);
}
void Line(HDC dc, POINT a, POINT b, POINT c, COLORREF color, int width) {
    HPEN pen = CreatePen(PS_SOLID, width, color);
    auto old = SelectObject(dc, pen);
    POINT points[] = {a, b, c};
    Polyline(dc, points, 3);
    SelectObject(dc, old);
    DeleteObject(pen);
}
bool HighContrast() {
    HIGHCONTRASTW settings{};
    settings.cbSize = sizeof(settings);
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(settings), &settings, 0) && (settings.dwFlags & HCF_HIGHCONTRASTON);
}
std::wstring Caption(HWND window) {
    std::wstring value(size_t(GetWindowTextLengthW(window)) + 1, L'\0');
    value.resize(GetWindowTextW(window, value.data(), int(value.size())));
    return value;
}
}

WindowTheme::~WindowTheme() {
    for (auto brush : brushes) if (brush) DeleteObject(brush);
}
COLORREF WindowTheme::Color(ThemeColor tone) const {
    const auto index = static_cast<size_t>(tone);
    return dark ? palette[index] : GetSysColor(systemColors[index]);
}
HBRUSH WindowTheme::Brush(ThemeColor tone) const {
    const auto index = static_cast<size_t>(tone);
    return dark ? brushes[index] : GetSysColorBrush(systemColors[index]);
}
void WindowTheme::Attach(HWND window) {
    owner = window;
    for (size_t i = 0; i < brushes.size(); ++i) brushes[i] = CreateSolidBrush(palette[i]);
    Refresh();
}
WindowTheme::Control* WindowTheme::Find(HWND hwnd) {
    auto it = std::find_if(controls.begin(), controls.end(), [hwnd](const Control& cell) { return cell.hwnd == hwnd; });
    return it == controls.end() ? nullptr : &*it;
}
void WindowTheme::Refresh() {
    dark = !HighContrast();
    const BOOL immersive = dark;
    // 新系统支持自定义标题栏颜色；旧系统继续使用其原生标题栏。
    DwmSetWindowAttribute(owner, 20, &immersive, sizeof(immersive));
    const COLORREF caption = dark ? Color(ThemeColor::Canvas) : 0xffffffff;
    DwmSetWindowAttribute(owner, 35, &caption, sizeof(caption));
    for (auto& control : controls) Style(control);
    RedrawWindow(owner, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_FRAME | RDW_ALLCHILDREN);
}
void WindowTheme::Bind(HWND hwnd, ThemeRole role, ThemeColor surface) {
    controls.push_back({hwnd, role, surface, (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_CLIENTEDGE) != 0});
    if (role == ThemeRole::Combo || role == ThemeRole::Input || (role == ThemeRole::Tree && (GetWindowLongPtrW(hwnd, GWL_STYLE) & TVS_CHECKBOXES)))
        SetWindowSubclass(hwnd, Subclass, 1, reinterpret_cast<DWORD_PTR>(this));
    Style(controls.back());
}
void WindowTheme::Style(Control& control) {
    const auto role = control.role;
    const HWND hwnd = control.hwnd;
    if (role == ThemeRole::Combo || role == ThemeRole::Tree || role == ThemeRole::Description || role == ThemeRole::Input || role == ThemeRole::Log) {
        SetWindowTheme(hwnd, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
        if (control.clientEdge) {
            auto ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, dark ? (ex & ~WS_EX_CLIENTEDGE) : (ex | WS_EX_CLIENTEDGE));
        }
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    if (role == ThemeRole::Tree) {
        if (!dark) RestoreTreeChecks(control);
        TreeView_SetBkColor(hwnd, Color(control.surface));
        TreeView_SetTextColor(hwnd, Color(ThemeColor::Text));
        TreeView_SetLineColor(hwnd, Color(ThemeColor::Border));
        TreeView_SetExtendedStyle(hwnd, TVS_EX_DOUBLEBUFFER, TVS_EX_DOUBLEBUFFER);
    } else if (role == ThemeRole::Combo) {
        COMBOBOXINFO info{sizeof(info)};
        if (GetComboBoxInfo(hwnd, &info)) SetWindowTheme(info.hwndList, dark ? L"DarkMode_Explorer" : nullptr, nullptr);
    } else if (role == ThemeRole::Input) {
        const int pad = dark ? Dip(hwnd, 8) : 1;
        SendMessageW(hwnd, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(pad, pad));
    }
}

void WindowTheme::RestoreTreeChecks(Control& control) {
    if (!control.darkChecks) return;
    if (TreeView_GetImageList(control.hwnd, TVSIL_STATE) == control.darkChecks)
        TreeView_SetImageList(control.hwnd, control.nativeChecks, TVSIL_STATE);
    ImageList_Destroy(control.darkChecks);
    control.darkChecks = nullptr;
    control.nativeChecks = nullptr;
}
void WindowTheme::UpdateTreeChecks(Control& control) {
    auto current = TreeView_GetImageList(control.hwnd, TVSIL_STATE);
    UINT dpi = GetDpiForWindow(control.hwnd);
    if (!current || (current == control.darkChecks && control.checkDpi == dpi)) return;

    const int size = MulDiv(16, int(dpi), 96);
    const COLORREF transparent = RGB(255,0,255);
    BITMAPINFO info{};
    info.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    info.bmiHeader.biWidth = size * 3;
    info.bmiHeader.biHeight = -size;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = 32;
    info.bmiHeader.biCompression = BI_RGB;
    void* bitmapData = nullptr;
    HBITMAP strip = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, &bitmapData, nullptr, 0);
    if (!strip) return;
    HDC dc = CreateCompatibleDC(nullptr);
    auto original = SelectObject(dc, strip);
    int saved = SaveDC(dc);
    RECT row{0, 0, size*3, size};
    SetDCBrushColor(dc, transparent);
    FillRect(dc, &row, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
    // Win32 用状态索引 0 表示无图像，1 和 2 分别是未勾选、已勾选；树项的状态与命中检测仍由系统维护。
    const int inset = std::max(1, size / 12);
    for (int item = 1; item <= 2; ++item) {
        const int x = item * size;
        bool checked = item == 2;
        Box(dc, {x+inset, inset, x+size-inset, size-inset}, Color(checked ? ThemeColor::Accent : ThemeColor::Field),
            Color(checked ? ThemeColor::Accent : ThemeColor::Muted), Dip(control.hwnd, 3));
        if (checked) Line(dc, {x+size/4,size/2}, {x+size*5/12,size*2/3}, {x+size*3/4,size/3}, RGB(16,44,44), Dip(control.hwnd, 2));
    }
    RestoreDC(dc, saved);
    SelectObject(dc, original);
    DeleteDC(dc);
    GdiFlush();
    auto* pixels = static_cast<DWORD*>(bitmapData);
    for (int i = 0; i < size * size * 3; ++i) pixels[i] = (pixels[i] & 0xffffff) == 0xff00ff ? 0 : pixels[i] | 0xff000000;
    auto list = ImageList_Create(size, size, ILC_COLOR32, 3, 0);
    const int first = ImageList_Add(list, strip, nullptr);
    DeleteObject(strip);
    if (first < 0) { if (list) ImageList_Destroy(list); return; }
    const auto previous = control.darkChecks;
    if (current != previous) control.nativeChecks = current;
    control.darkChecks = list;
    control.checkDpi = dpi;
    TreeView_SetImageList(control.hwnd, list, TVSIL_STATE);
    if (previous) ImageList_Destroy(previous);
}

void WindowTheme::Button(const Control& control, const NMCUSTOMDRAW& draw) {
    const HWND hwnd = control.hwnd;
    const HDC dc = draw.hdc;
    const bool enabled = IsWindowEnabled(hwnd) != FALSE;
    const bool hot = (draw.uItemState & CDIS_HOT) != 0;
    const bool down = (draw.uItemState & CDIS_SELECTED) != 0;
    const bool focus = (draw.uItemState & CDIS_FOCUS) && !(SendMessageW(hwnd, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS);
    const auto accent = Color(ThemeColor::Accent);
    const auto fg = enabled ? Color(ThemeColor::Text) : Color(ThemeColor::Muted);
    const auto text = Caption(hwnd);
    const int saved = SaveDC(dc);
    RECT area = draw.rc;
    FillRect(dc, &area, Brush(control.surface));
    SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0)));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    if (control.role == ThemeRole::Check) {
        const int size = Dip(hwnd, 16), x = area.left + Dip(hwnd, 2), y = (area.top + area.bottom - size) / 2;
        const bool checked = SendMessageW(hwnd, BM_GETCHECK, 0, 0) != BST_UNCHECKED;
        COLORREF fill = checked ? (enabled ? accent : Color(ThemeColor::Muted)) : Color(ThemeColor::Field);
        Box(dc, {x, y, x+size, y+size}, fill, (hot || focus) && enabled ? accent : Color(ThemeColor::Muted), Dip(hwnd, 3));
        if (checked) Line(dc, {x+size/5,y+size/2}, {x+size*2/5,y+size*7/10}, {x+size*4/5,y+size/3}, RGB(16,44,44), Dip(hwnd, 2));
        area.left = x + size + Dip(hwnd, 7);
        DrawTextW(dc, text.c_str(), int(text.size()), &area, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (focus) DrawFocusRect(dc, &area);
    } else {
        const bool primary = control.role == ThemeRole::Primary;
        const bool checked = (GetWindowLongPtrW(hwnd,GWL_STYLE)&BS_PUSHLIKE) && SendMessageW(hwnd,BM_GETCHECK,0,0)==BST_CHECKED;
        COLORREF fill = Color(ThemeColor::Field);
        if (enabled && primary) fill = down ? RGB(71,201,193) : hot ? RGB(126,249,240) : accent;
        else if (checked && enabled) fill = Color(ThemeColor::Selection);
        else if (enabled && hot) fill = down ? RGB(47,60,65) : RGB(57,69,75);
        COLORREF edge = focus || (checked && enabled) ? accent : (enabled && primary ? fill : Color(ThemeColor::Border));
        Box(dc, area, fill, edge, Dip(hwnd, 5));
        if (primary && enabled) SetTextColor(dc, RGB(14,44,44));
        if (checked && enabled) SetTextColor(dc,accent);
        InflateRect(&area, -Dip(hwnd, 3), -Dip(hwnd, 3));
        DrawTextW(dc, text.c_str(), int(text.size()), &area, DT_CENTER | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS | DT_NOPREFIX);
        if (focus) DrawFocusRect(dc, &area);
    }
    RestoreDC(dc, saved);
}
void WindowTheme::Combo(const Control& control, HDC dc) {
    const HWND hwnd = control.hwnd;
    RECT area{};
    GetClientRect(hwnd, &area);
    bool enabled = IsWindowEnabled(hwnd) != FALSE;
    bool focus = GetFocus() == hwnd;
    int saved = SaveDC(dc);
    FillRect(dc, &area, Brush(control.surface));
    Box(dc, area, Color(ThemeColor::Field), Color((focus || control.hot) && enabled ? ThemeColor::Accent : ThemeColor::Border), Dip(hwnd, 4));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, Color(enabled ? ThemeColor::Text : ThemeColor::Muted));
    SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0)));
    auto text = Caption(hwnd);
    const int x = area.right - Dip(hwnd, 14), y = (area.top + area.bottom) / 2, d = Dip(hwnd, 4);
    Line(dc, {x-d,y-d/2}, {x,y+d/2}, {x+d,y-d/2}, Color(ThemeColor::Muted), Dip(hwnd, 1));
    area.left += Dip(hwnd, 9);
    area.right = x - Dip(hwnd, 10);
    DrawTextW(dc, text.c_str(), int(text.size()), &area, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    RestoreDC(dc, saved);
}

void WindowTheme::EditFrame(HWND hwnd) {
    HDC dc = GetWindowDC(hwnd);
    RECT bounds{}, client{};
    GetWindowRect(hwnd, &bounds);
    GetClientRect(hwnd, &client);
    MapWindowPoints(hwnd, nullptr, reinterpret_cast<POINT*>(&client), 2);
    OffsetRect(&client, -bounds.left, -bounds.top);
    OffsetRect(&bounds, -bounds.left, -bounds.top);
    ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
    FillRect(dc, &bounds, Brush(ThemeColor::Field));
    FrameRect(dc, &bounds, Brush(GetFocus() == hwnd ? ThemeColor::Accent : ThemeColor::Border));
    ReleaseDC(hwnd, dc);
}
LRESULT CALLBACK WindowTheme::Subclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto* theme = reinterpret_cast<WindowTheme*>(data);
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, Subclass, id);
        if (auto* control = theme->Find(hwnd)) theme->RestoreTreeChecks(*control);
        return DefSubclassProc(hwnd, msg, wp, lp);
    }
    if (!theme->dark) return DefSubclassProc(hwnd, msg, wp, lp);
    auto* control = theme->Find(hwnd);
    if (!control) return DefSubclassProc(hwnd, msg, wp, lp);
    if (control->role == ThemeRole::Tree) {
        if (msg == WM_PAINT || msg == WM_PRINTCLIENT) theme->UpdateTreeChecks(*control);
    } else if (control->role == ThemeRole::Combo) {
        switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(hwnd, &paint);
            theme->Combo(*control, dc);
            EndPaint(hwnd, &paint);
            return 0;
        }
        case WM_PRINTCLIENT: case WM_PRINT: theme->Combo(*control, reinterpret_cast<HDC>(wp)); return 0;
        case WM_ERASEBKGND: return TRUE;
        case WM_CTLCOLORLISTBOX: {
            auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, theme->Color(ThemeColor::Text)); SetBkColor(dc, theme->Color(ThemeColor::Field));
            return reinterpret_cast<LRESULT>(theme->Brush(ThemeColor::Field));
        }
        case WM_MOUSEMOVE:
            if (!control->hot) {
                TRACKMOUSEEVENT track{sizeof(track), TME_LEAVE, hwnd, 0};
                TrackMouseEvent(&track);
                control->hot = true;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            break;
        case WM_MOUSELEAVE: control->hot = false; InvalidateRect(hwnd, nullptr, FALSE); break;
        case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ENABLE: case CB_SETCURSEL: case CB_RESETCONTENT:
            InvalidateRect(hwnd, nullptr, FALSE); break;
        }
    } else if (!(GetWindowLongPtrW(hwnd, GWL_STYLE) & ES_MULTILINE)) {
        if ((msg == WM_PAINT || msg == WM_PRINTCLIENT) && !GetWindowTextLengthW(hwnd) && GetFocus() != hwnd) {
            const auto result = DefSubclassProc(hwnd, msg, wp, lp);
            wchar_t hint[256]{};
            if (SendMessageW(hwnd, EM_GETCUEBANNER, reinterpret_cast<WPARAM>(hint), ARRAYSIZE(hint)) && hint[0]) {
                HDC dc = msg == WM_PRINTCLIENT ? reinterpret_cast<HDC>(wp) : GetDC(hwnd);
                const int saved = SaveDC(dc);
                RECT rect{};
                GetClientRect(hwnd, &rect);
                FillRect(dc, &rect, theme->Brush(ThemeColor::Field));
                SendMessageW(hwnd, EM_GETRECT, 0, reinterpret_cast<LPARAM>(&rect));
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, theme->Color(ThemeColor::Muted));
                SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0)));
                DrawTextW(dc, hint, -1, &rect, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
                RestoreDC(dc, saved);
                if (msg == WM_PAINT) ReleaseDC(hwnd, dc);
            }
            return result;
        }
        if (msg == WM_NCCALCSIZE) {
            const auto result = DefSubclassProc(hwnd, msg, wp, lp);
            auto& area = *reinterpret_cast<RECT*>(lp);
            const int height = area.bottom - area.top;
            HDC dc = GetDC(hwnd);
            auto old = SelectObject(dc, reinterpret_cast<HFONT>(SendMessageW(hwnd, WM_GETFONT, 0, 0)));
            TEXTMETRICW metrics{};
            GetTextMetricsW(dc, &metrics);
            SelectObject(dc, old);
            ReleaseDC(hwnd, dc);
            int pad = std::max(1, (height - int(metrics.tmHeight)) / 2);
            if (height > 2 * pad) InflateRect(&area, -1, -pad);
            return result;
        }
        if (msg == WM_NCPAINT) { theme->EditFrame(hwnd); return 0; }
        if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS) {
            auto result = DefSubclassProc(hwnd, msg, wp, lp);
            RedrawWindow(hwnd, nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE);
            return result;
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}
bool WindowTheme::Handle(UINT message, WPARAM wp, LPARAM lp, LRESULT& result) {
    if (!owner) return false;
    if (message == WM_SETTINGCHANGE || message == WM_SYSCOLORCHANGE || message == WM_THEMECHANGED) {
        Refresh();
        return false;
    }
    if (message == WM_CTLCOLORDLG) {
        result = reinterpret_cast<LRESULT>(Brush(ThemeColor::Panel));
        return true;
    }
    if (!dark) return false;
    if (message == WM_NOTIFY) {
        auto* header = reinterpret_cast<NMHDR*>(lp);
        if (header->code != NM_CUSTOMDRAW) return false;
        auto* cell = Find(header->hwndFrom);
        if (!cell || (cell->role != ThemeRole::Primary && cell->role != ThemeRole::Button && cell->role != ThemeRole::Check)) return false;
        auto& draw = *reinterpret_cast<NMCUSTOMDRAW*>(header);
        if (draw.dwDrawStage != CDDS_PREPAINT) return false;
        Button(*cell, draw);
        result = CDRF_SKIPDEFAULT;
        return true;
    }
    if (message == WM_CTLCOLORSTATIC || message == WM_CTLCOLOREDIT || message == WM_CTLCOLORBTN || message == WM_CTLCOLORLISTBOX) {
        auto* cell = Find(reinterpret_cast<HWND>(lp));
        if (!cell && message != WM_CTLCOLORLISTBOX) return false;
        if (cell && cell->role == ThemeRole::Log) return false;
        const auto role = cell ? cell->role : ThemeRole::Combo;
        auto bg = cell ? cell->surface : ThemeColor::Field;
        if (role == ThemeRole::Input || role == ThemeRole::Combo) bg = ThemeColor::Field;
        const auto color = role == ThemeRole::Accent ? ThemeColor::Accent : role == ThemeRole::Muted || (cell && !IsWindowEnabled(cell->hwnd)) ? ThemeColor::Muted : ThemeColor::Text;
        HDC dc = reinterpret_cast<HDC>(wp);
        SetTextColor(dc, Color(color));
        SetBkColor(dc, Color(bg));
        result = reinterpret_cast<LRESULT>(Brush(bg));
        return true;
    }
    return false;
}
}
