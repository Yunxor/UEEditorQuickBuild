#pragma once
#include <windows.h>
#include <string>
#include "ThirdParty/nlohmann/json.hpp"

namespace qb {
using Json = nlohmann::json;
struct BackendResult {
    std::wstring action, error;
    Json data;
};
struct LogUpdate {
    unsigned generation;
    std::wstring text;
};
bool IsCurrentLog(unsigned generation);
// 工作线程把消息所有权交给窗口。结果、日志文本和当前日志路径分别使用 WM_APP + 1、2、3；+4 通知重新读取采样。
void RunBackend(HWND window, const std::wstring& action, Json request = Json::object());
std::wstring Wide(const std::string& text);
std::string Utf8(const std::wstring& text);
int RunQuickBuildWindow(HINSTANCE instance, const std::wstring& projectPath);
}
