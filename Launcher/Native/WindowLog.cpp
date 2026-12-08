#include "WindowLog.h"
#include <richedit.h>
#include <uxtheme.h>
#include <commctrl.h>
#include <windowsx.h>
#include <algorithm>
#include <stdexcept>
#include <string_view>
#pragma comment(lib, "UxTheme.lib")

namespace qb {
namespace {
// 系统提供滑块的屏幕位置，包含完整的滚动范围、DPI 和当前拖动位置。
bool ThumbBounds(HWND edit, LONG object, RECT& rect) {
    SCROLLBARINFO bar{sizeof(bar)};
    if (!GetScrollBarInfo(edit,object,&bar) || (bar.rgstate[0]&STATE_SYSTEM_INVISIBLE) || bar.xyThumbBottom<=bar.xyThumbTop) return false;
    rect=bar.rcScrollBar;
    if (object==OBJID_VSCROLL) {
        rect.bottom=rect.top+bar.xyThumbBottom; rect.top+=bar.xyThumbTop;
    } else {
        rect.right=rect.left+bar.xyThumbBottom; rect.left+=bar.xyThumbTop;
    }
    return true;
}
}

void WindowLog::PaintHotThumb(HDC dc) const {
    RECT thumb{}, window{};
    if (!ThumbBounds(edit,hotScroll,thumb)) return;
    GetWindowRect(edit,&window);
    OffsetRect(&thumb,-window.left,-window.top);
    const int margin=MulDiv(2,GetDpiForWindow(edit),96);
    if (hotScroll==OBJID_VSCROLL) InflateRect(&thumb,-(thumb.right-thumb.left)/4,-margin);
    else InflateRect(&thumb,-margin,-(thumb.bottom-thumb.top)/4);
    if (IsRectEmpty(&thumb)) return;
    const int saved=SaveDC(dc);
    SelectObject(dc,GetStockObject(DC_BRUSH)); SelectObject(dc,GetStockObject(NULL_PEN));
    SetDCBrushColor(dc,RGB(189,200,205));
    RoundRect(dc,thumb.left,thumb.top,thumb.right,thumb.bottom,margin*2,margin*2);
    RestoreDC(dc,saved);
}
LRESULT CALLBACK WindowLog::ScrollProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data) {
    auto& log=*reinterpret_cast<WindowLog*>(data);
    if (msg==WM_NCDESTROY) RemoveWindowSubclass(hwnd,ScrollProc,id);
    auto result=DefSubclassProc(hwnd,msg,wp,lp);
    if (log.contrast) return result;
    if (msg==WM_NCMOUSEMOVE || msg==WM_NCMOUSELEAVE) {
        LONG axis=0;
        if (msg==WM_NCMOUSEMOVE && (wp==HTVSCROLL || wp==HTHSCROLL)) {
            const LONG hit=wp==HTVSCROLL ? OBJID_VSCROLL : OBJID_HSCROLL;
            RECT thumb{};
            if (ThumbBounds(hwnd,hit,thumb) && PtInRect(&thumb,{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)})) axis=hit;
        }
        if (axis!=log.hotScroll) {
            log.hotScroll=axis;
            if (axis) {
                TRACKMOUSEEVENT tracking{sizeof(tracking),TME_NONCLIENT|TME_LEAVE,hwnd,0};
                TrackMouseEvent(&tracking);
            }
            RedrawWindow(hwnd,nullptr,nullptr,RDW_FRAME|RDW_INVALIDATE);
        }
    }
    if (log.hotScroll && (msg==WM_NCPAINT || msg==WM_NCMOUSEMOVE || (msg==WM_PRINT && (lp&PRF_NONCLIENT)))) {
        HDC dc=msg==WM_PRINT ? reinterpret_cast<HDC>(wp) : GetWindowDC(hwnd);
        log.PaintHotThumb(dc);
        if (msg!=WM_PRINT) ReleaseDC(hwnd,dc);
    }
    return result;
}
WindowLog::~WindowLog() {
    if (library) FreeLibrary(library);
}
HWND WindowLog::Create(HWND parent, int id, HINSTANCE instance) {
    library = LoadLibraryExW(L"Msftedit.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) throw std::runtime_error(u8"无法加载系统 RichEdit 日志控件。");
    edit = CreateWindowExW(0, MSFTEDIT_CLASS, L"", WS_CHILD | WS_TABSTOP | ES_READONLY | ES_MULTILINE | ES_AUTOVSCROLL | ES_AUTOHSCROLL |
        WS_VSCROLL | WS_HSCROLL | ES_NOHIDESEL, 0, 0, 1, 1, parent, reinterpret_cast<HMENU>(INT_PTR(id)), instance, nullptr);
    if (!edit) throw std::runtime_error(u8"无法创建运行日志控件。");
    SetWindowSubclass(edit,ScrollProc,1,reinterpret_cast<DWORD_PTR>(this));
    SendMessageW(edit, EM_SETUNDOLIMIT, 0, 0);
    SendMessageW(edit, EM_EXLIMITTEXT, 0, 1048576);
    CHARFORMAT2W font{};
    font.cbSize = sizeof(font);
    font.dwMask = CFM_FACE | CFM_SIZE;
    font.yHeight = 200;
    wcscpy_s(font.szFaceName, L"Consolas");
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_DEFAULT, reinterpret_cast<LPARAM>(&font));
    HIGHCONTRASTW systemContrast{sizeof(systemContrast)};
    SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(systemContrast), &systemContrast, 0);
    ApplyTheme((systemContrast.dwFlags & HCF_HIGHCONTRASTON) != 0);
    SetDpi(GetDpiForWindow(parent));
    return edit;
}
void WindowLog::SetDpi(UINT dpi) {
    const int inset = MulDiv(9, static_cast<int>(dpi), 96);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(inset, inset));
}
void WindowLog::Format(LONG start, LONG end, Level level) {
    CHARRANGE range{start, end};
    SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&range));
    CHARFORMAT2W style{};
    style.cbSize = sizeof(style);
    style.dwMask = CFM_COLOR | CFM_BOLD | CFM_UNDERLINE;
    if (contrast) {
        style.crTextColor = GetSysColor(COLOR_WINDOWTEXT);
        if (level == Level::Error) style.dwEffects = CFE_BOLD;
        if (level == Level::Warning) style.dwEffects = CFE_UNDERLINE;
    } else {
        style.crTextColor = level == Level::Error ? RGB(255,144,145) : level == Level::Warning ? RGB(242,200,128) : RGB(213,222,227);
    }
    SendMessageW(edit, EM_SETCHARFORMAT, SCF_SELECTION, reinterpret_cast<LPARAM>(&style));
}
void WindowLog::ApplyTheme(bool highContrast) {
    contrast = highContrast;
    hotScroll = 0;
    // RichEdit 的横纵滚动条位于非客户区，需单独应用与插件目录一致的系统主题。
    SetWindowTheme(edit,highContrast ? nullptr : L"DarkMode_Explorer",nullptr);
    CHARRANGE selection{};
    POINT scroll{};
    SendMessageW(edit, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    SendMessageW(edit, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    SendMessageW(edit, EM_SETBKGNDCOLOR, highContrast, RGB(20,24,27));
    Format(0, length, Level::Normal);
    for (const auto& span : highlights) Format(span.start, span.end, span.level);
    SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    SendMessageW(edit, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
}
WindowLog::Level WindowLog::Classify(const std::wstring& folded, size_t begin, size_t end) {
    const std::wstring_view line(folded.data() + begin, end - begin);
    auto diagnostic = [&](std::wstring_view word) {
        for (size_t i = line.find(word); i != line.npos; i = line.find(word, i + word.size())) {
            if (i && line[i-1] != L' ' && line[i-1] != L'\t' && line[i-1] != L':' && line[i-1] != L']') continue;
            auto next = i + word.size();
            if (next < line.size() && (line[next] == L':' || line[next] == L'：')) return true;
            // MSVC、MSBuild 和链接器的诊断号形如 C1083、MSB3073 和 LNK2019。
            if (next == line.size() || line[next++] != L' ') continue;
            const size_t prefix = next;
            while (next < line.size() && line[next] >= L'a' && line[next] <= L'z') ++next;
            if (prefix == next) continue;
            const size_t digits = next;
            while (next < line.size() && line[next] >= L'0' && line[next] <= L'9') ++next;
            if (digits != next && next < line.size() && line[next] == L':') return true;
        }
        return false;
    };
    if (diagnostic(L"error") || diagnostic(L"fatal") || line.find(L"fatal error") != line.npos ||
        line.find(L"unhandled exception") != line.npos || line.find(L"result: failed") != line.npos ||
        line.find(L"编译失败") != line.npos || diagnostic(L"错误") || line.find(L"致命错误") != line.npos) return Level::Error;
    if (diagnostic(L"warning") || diagnostic(L"警告")) return Level::Warning;
    return Level::Normal;
}
void WindowLog::Clear() {
    SetWindowTextW(edit, L"");
    highlights.clear(); partial.clear(); length = 0; endedCR = false; partialError = false;
}
void WindowLog::ScrollToEnd() {
    SendMessageW(edit, WM_VSCROLL, SB_BOTTOM, 0);
}
void WindowLog::Append(const std::wstring& value, bool follow, bool forceError) {
    if (value.empty()) return;
    // RichEdit 以单个 CR 计一个段落。统一换行后，格式、选择区和保留位置全部使用 UTF-16 文档偏移。
    std::wstring incoming;
    incoming.reserve(value.size());
    for (wchar_t ch : value) {
        if (ch != L'\n' || !endedCR) incoming.push_back(ch == L'\n' ? L'\r' : ch);
        endedCR = ch == L'\r';
    }
    if (incoming.empty()) return;
    CHARRANGE selection{};
    POINT scroll{};
    SendMessageW(edit, EM_EXGETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    SendMessageW(edit, EM_GETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
    const LONG firstLine = static_cast<LONG>(SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0));
    const bool visible = (GetWindowLongPtrW(edit, GWL_STYLE) & WS_VISIBLE) != 0;
    if (visible) SendMessageW(edit, WM_SETREDRAW, FALSE, 0);
    constexpr size_t limit = 524288, retain = 393216;
    const size_t total = size_t(length) + incoming.size();
    LONG removed = 0, removedLines = 0;
    if (total > limit) {
        const size_t excess = total - retain;
        if (excess >= size_t(length)) {
            size_t cut = excess - length;
            if (cut) {
                const auto newline = incoming.find(L'\r', cut - 1);
                if (newline != incoming.npos && newline + 1 < incoming.size()) cut = newline + 1;
                if (IS_LOW_SURROGATE(incoming[cut])) ++cut;
                incoming.erase(0, cut);
            }
            removed = length;
        } else {
            removed = static_cast<LONG>(excess);
            const auto line = SendMessageW(edit, EM_EXLINEFROMCHAR, 0, removed);
            const auto next = SendMessageW(edit, EM_LINEINDEX, line + 1, 0);
            if (next > 0) removed = static_cast<LONG>(next);
            else {
                const auto offset = static_cast<size_t>(removed - (length - static_cast<LONG>(partial.size())));
                if (offset < partial.size() && IS_LOW_SURROGATE(partial[offset])) ++removed;
            }
        }
        removedLines = static_cast<LONG>(SendMessageW(edit, EM_EXLINEFROMCHAR, 0, removed));
        CHARRANGE discard{0, removed};
        SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&discard));
        SendMessageW(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(L""));
        highlights.erase(highlights.begin(), std::find_if(highlights.begin(), highlights.end(), [&](const Span& span){ return span.end > removed; }));
        for (auto& span : highlights) { span.start = std::max<LONG>(0, span.start - removed); span.end -= removed; }
        const LONG openCut = removed - (length - static_cast<LONG>(partial.size()));
        if (openCut > 0) partial.erase(0, static_cast<size_t>(openCut));
        if (partial.empty()) partialError = false;
        length -= removed;
    }
    const LONG start = length - static_cast<LONG>(partial.size());
    const bool openForced = partialError;
    const bool oldHighlight = !highlights.empty() && highlights.back().end > start;
    if (oldHighlight) {
        if (highlights.back().start < start) highlights.back().end = start;
        else highlights.pop_back();
    }
    Format(length, length, Level::Normal);
    SendMessageW(edit, EM_REPLACESEL, FALSE, reinterpret_cast<LPARAM>(incoming.c_str()));
    length += static_cast<LONG>(incoming.size());
    std::wstring lines = std::move(partial);
    lines += incoming;
    auto folded = lines;
    for (auto& ch : folded) if (ch >= L'A' && ch <= L'Z') ch += L'a' - L'A';
    size_t position = 0;
    partialError = false;
    Level previous = Level::Normal;
    LONG runStart = start;
    auto paintRun = [&](LONG end) {
        if (previous == Level::Normal || runStart == end) return;
        Format(runStart, end, previous);
        if (!highlights.empty() && highlights.back().end == runStart && highlights.back().level == previous) highlights.back().end = end;
        else highlights.push_back({runStart, end, previous});
    };
    while (position < lines.size()) {
        const auto newline = lines.find(L'\r', position);
        const size_t end = newline == lines.npos ? lines.size() : newline;
        const bool forced = forceError || (position == 0 && openForced);
        const auto level = forced ? Level::Error : Classify(folded, position, end);
        if (!position && oldHighlight && level == Level::Normal) Format(start, start + static_cast<LONG>(end), Level::Normal);
        if (previous != level) { paintRun(start + static_cast<LONG>(position)); runStart = start + static_cast<LONG>(position); previous = level; }
        if (newline == lines.npos) { partialError = forced; break; }
        position = newline + 1;
    }
    paintRun(length);
    partial.assign(lines, position, std::wstring::npos);
    selection.cpMin = std::max<LONG>(0, selection.cpMin - removed);
    selection.cpMax = std::max<LONG>(0, selection.cpMax - removed);
    if (follow && selection.cpMin == selection.cpMax) selection.cpMin = selection.cpMax = length;
    SendMessageW(edit, EM_EXSETSEL, 0, reinterpret_cast<LPARAM>(&selection));
    if (follow) ScrollToEnd();
    else {
        SendMessageW(edit, EM_SETSCROLLPOS, 0, reinterpret_cast<LPARAM>(&scroll));
        if (removed) {
            const auto first = SendMessageW(edit, EM_GETFIRSTVISIBLELINE, 0, 0);
            SendMessageW(edit, EM_LINESCROLL, 0, std::max<LONG>(0, firstLine - removedLines) - first);
        }
    }
    if (visible) { SendMessageW(edit, WM_SETREDRAW, TRUE, 0); InvalidateRect(edit, nullptr, FALSE); }
}
}
