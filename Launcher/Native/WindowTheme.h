#pragma once
#include <windows.h>
#include <commctrl.h>
#include <array>
#include <vector>

namespace qb {
enum class ThemeColor { Canvas, Panel, Field, Border, Text, Muted, Accent, Error, Selection, Timing, Count };
enum class ThemeRole { Label, Muted, Heading, Accent, Button, Primary, Check, Combo, Input, Tree, Description, Log };

class WindowTheme {
public:
    WindowTheme() = default;
    WindowTheme(const WindowTheme&) = delete;
    WindowTheme& operator=(const WindowTheme&) = delete;
    ~WindowTheme();
    void Attach(HWND window);
    void Bind(HWND child, ThemeRole role, ThemeColor surface = ThemeColor::Panel);
    bool Handle(UINT message, WPARAM wp, LPARAM lp, LRESULT& result);
    bool Dark() const { return dark; }
    COLORREF Color(ThemeColor tone) const;
    HBRUSH Brush(ThemeColor tone) const;

private:
    struct Control {
        HWND hwnd;
        ThemeRole role;
        ThemeColor surface;
        bool clientEdge;
        bool hot = false;
        HIMAGELIST nativeChecks = nullptr, darkChecks = nullptr;
        UINT checkDpi = 0;
    };
    HWND owner = nullptr;
    bool dark = true;
    std::array<HBRUSH, static_cast<size_t>(ThemeColor::Count)> brushes{};
    std::vector<Control> controls;
    Control* Find(HWND hwnd);
    void Refresh();
    void Style(Control& control);
    void Button(const Control& control, const NMCUSTOMDRAW& draw);
    void Combo(const Control& control, HDC dc);
    void EditFrame(HWND edit);
    void UpdateTreeChecks(Control& control);
    void RestoreTreeChecks(Control& control);
    static LRESULT CALLBACK Subclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR data);
};
}
