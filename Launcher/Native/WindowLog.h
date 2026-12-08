#pragma once
#include <windows.h>
#include <string>
#include <vector>

namespace qb {
class WindowLog {
public:
    WindowLog() = default;
    WindowLog(const WindowLog&) = delete;
    WindowLog& operator=(const WindowLog&) = delete;
    ~WindowLog();
    HWND Create(HWND parent, int id, HINSTANCE instance);
    void SetDpi(UINT dpi);
    void ApplyTheme(bool highContrast);
    void Append(const std::wstring& value, bool follow, bool forceError = false);
    void Clear();
    void ScrollToEnd();

private:
    enum class Level { Normal, Warning, Error };
    struct Span { LONG start, end; Level level; };
    static Level Classify(const std::wstring& folded, size_t begin, size_t end);
    static LRESULT CALLBACK ScrollProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data);
    void PaintHotThumb(HDC dc) const;
    void Format(LONG start, LONG end, Level level);
    HWND edit = nullptr;
    HMODULE library = nullptr;
    LONG length = 0;
    bool contrast = false, endedCR = false, partialError = false;
    LONG hotScroll = 0;
    std::wstring partial;
    std::vector<Span> highlights;
};
}
