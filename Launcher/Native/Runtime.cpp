#include "Runtime.h"
#include <shellapi.h>
#include <objbase.h>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace qb {
namespace fs = std::filesystem;
static fs::path project, backend, disabledList;
static std::atomic<unsigned> currentLog{0};
bool IsCurrentLog(unsigned generation) { return generation == currentLog; }

std::wstring Wide(const std::string& text) {
    int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    std::wstring result(size, 0);
    if (size) MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size);
    return result;
}
std::string Utf8(const std::wstring& text) {
    int size = WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
    std::string result(size, 0);
    if (size) WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), result.data(), size, nullptr, nullptr);
    return result;
}
struct Handle {
    HANDLE value = nullptr;
    explicit Handle(HANDLE handle = nullptr) : value(handle) {}
    ~Handle() { if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
};

template<typename T>
static void SendOwned(HWND window, UINT message, T value) {
    auto item = std::make_unique<T>(std::move(value));
    if (PostMessageW(window, message, 0, reinterpret_cast<LPARAM>(item.get()))) item.release();
}
static std::wstring NewId() {
    GUID guid{};
    if (FAILED(CoCreateGuid(&guid))) throw std::runtime_error("Cannot create a request ID.");
    wchar_t value[40];
    StringFromGUID2(guid, value, 40);
    return std::wstring(value + 1, 36);
}

// 每个任务使用独立的请求和结果，运行后的清理仅涉及本次创建的临时文件。
struct Transfer {
    fs::path directory, input, output, diagnostic;
    explicit Transfer(const std::wstring& id) : directory(fs::temp_directory_path() / (L"UEEditorQuickBuild-" + id)),
        input(directory / L"request.json"), output(directory / L"result.json"), diagnostic(directory / L"diagnostic.txt") {
        if (!fs::create_directory(directory)) throw std::runtime_error("Cannot create the request directory.");
    }
    ~Transfer() {
        std::error_code ec;
        for (auto& path : {input, output, diagnostic, directory}) fs::remove(path, ec);
    }
};

static std::string ReadText(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
static std::wstring Argument(const fs::path& path) {
    // 这里的参数均是文件路径；Windows 文件名不含引号，且末尾不是目录分隔符。
    return L"\"" + path.wstring() + L"\"";
}

class LogTail {
    fs::path path;
    unsigned generation;
    Handle file;
    std::string partial;
    bool first = true;
public:
    LogTail(fs::path log, unsigned stream) : path(std::move(log)), generation(stream) {}
    void Read(HWND window, bool finish = false) {
        if (path.empty()) return;
        if (!file.value || file.value == INVALID_HANDLE_VALUE) {
            file.value = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file.value == INVALID_HANDLE_VALUE) return;
        }
        LARGE_INTEGER length{}, position{}, offset{};
        if (!GetFileSizeEx(file.value, &length) || !SetFilePointerEx(file.value, offset, &position, FILE_CURRENT)) return;
        if (length.QuadPart - position.QuadPart > 262144) {
            offset.QuadPart = -131072;
            SetFilePointerEx(file.value, offset, nullptr, FILE_END);
            partial.clear();
            SendOwned(window, WM_APP + 2, LogUpdate{generation, L"… 已跳至最近的日志输出 …\r\n"});
        }
        char buffer[32768];
        DWORD received;
        while (ReadFile(file.value, buffer, sizeof(buffer), &received, nullptr) && received) {
            partial.append(buffer, received);
            if (received < sizeof(buffer)) break;
        }
        // 保留半行以及可能尚未写全的 UTF-8 字符。
        auto end = partial.find_last_of('\n');
        if (end == std::string::npos && !finish && partial.size() < 131072) return;
        size_t size = end == std::string::npos || finish ? partial.size() : end + 1;
        if (!size) return;
        auto data = partial.substr(0, size);
        partial.erase(0, size);
        if (first && data.compare(0, 3, "\xef\xbb\xbf") == 0) data.erase(0, 3);
        first = false;
        SendOwned(window, WM_APP + 2, LogUpdate{generation, Wide(data)});
    }
};

static void DoBackend(HWND window, std::wstring action, Json request, unsigned generation) {
    BackendResult result{action, {}, {}};
    try {
        const auto id = NewId();
        Transfer transfer(id);
        fs::path log;
        request["Action"] = Utf8(action);
        if (!disabledList.empty()) request["DisablePluginsFile"] = Utf8(disabledList.wstring());
        if (generation) {
            log = project.parent_path() / L"Saved" / L"UEEditorQuickBuild" / L"Logs" / id / (action == L"Build" ? L"Build.log" : L"Editor.log");
            fs::create_directories(log.parent_path());
            request["LogFile"] = Utf8(log.wstring());
            SendOwned(window, WM_APP + 3, LogUpdate{generation, log.wstring()});
        }
        {
            std::ofstream input(transfer.input, std::ios::binary);
            input.exceptions(std::ios::badbit | std::ios::failbit);
            input << request.dump();
        }
        wchar_t systemDirectory[MAX_PATH];
        GetSystemDirectoryW(systemDirectory, MAX_PATH);
        auto shell = fs::path(systemDirectory) / L"WindowsPowerShell\\v1.0\\powershell.exe";
        auto command = Argument(shell) + L" -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + Argument(backend) +
            L" -ProjectFile " + Argument(project) + L" -RequestFile " + Argument(transfer.input) + L" -ResultFile " + Argument(transfer.output);
        SECURITY_ATTRIBUTES security{sizeof(security), nullptr, TRUE};
        Handle diagnostic(CreateFileW(transfer.diagnostic.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, &security, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr));
        Handle nullInput(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (diagnostic.value == INVALID_HANDLE_VALUE || nullInput.value == INVALID_HANDLE_VALUE) throw std::runtime_error("Cannot open diagnostic handles.");
        STARTUPINFOW startup{};
        startup.cb = sizeof(startup);
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = startup.hStdError = diagnostic.value;
        startup.hStdInput = nullInput.value;
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(shell.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, project.parent_path().c_str(), &startup, &process))
            throw std::system_error(GetLastError(), std::system_category(), "PowerShell");
        Handle worker(process.hProcess), mainThread(process.hThread);
        LogTail tail(log, generation);
        if (generation) {
            while (WaitForSingleObject(worker.value, 250) == WAIT_TIMEOUT && currentLog == generation) tail.Read(window);
        }
        WaitForSingleObject(worker.value, INFINITE);
        if (generation && currentLog == generation) tail.Read(window, action == L"Build");
        auto raw = ReadText(transfer.output);
        if (raw.empty()) {
            auto diagnosticText = ReadText(transfer.diagnostic);
            throw std::runtime_error(diagnosticText.empty() ? Utf8(L"后台进程未返回结果。") : diagnosticText);
        }
        result.data = Json::parse(raw);
        if (!result.data.value("Ok", false)) result.error = Wide(result.data.value("Message", Utf8(L"后台操作失败。")));
        if (action == L"Launch" && result.error.empty()) {
            Handle editor(OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, FALSE, result.data.value("ProcessId", DWORD{})));
            SendOwned(window, WM_APP + 1, std::move(result));
            while (editor.value && generation == currentLog && WaitForSingleObject(editor.value, 500) == WAIT_TIMEOUT) tail.Read(window);
            if (generation == currentLog) {
                tail.Read(window, true);
                DWORD code;
                if (editor.value && GetExitCodeProcess(editor.value, &code))
                    SendOwned(window, WM_APP + 2, LogUpdate{generation, L"\r\n编辑器已退出，退出码 " + std::to_wstring(code) + L"。\r\n"});
                PostMessageW(window, WM_APP + 4, 0, 0);
            }
            return;
        }
    } catch (const std::exception& error) {
        result.error = Wide(error.what());
    }
    SendOwned(window, WM_APP + 1, std::move(result));
}
void RunBackend(HWND window, const std::wstring& action, Json request) {
    static std::once_flag watchTiming;
    std::call_once(watchTiming, [window] {
        std::thread([window] {
            const auto directory = project.parent_path() / L"Saved\\Profiling\\UEEditorQuickBuild";
            std::error_code error;
            fs::create_directories(directory, error);
            HANDLE changes = FindFirstChangeNotificationW(directory.c_str(), TRUE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_LAST_WRITE);
            if (changes == INVALID_HANDLE_VALUE) return;
            // 只监听本工具的录制目录。编辑器或 IDE 完成写入后合并通知，空闲时线程一直休眠。
            bool pending = false;
            for (;;) {
                auto event = WaitForSingleObject(changes, pending ? 1200 : INFINITE);
                if (event == WAIT_OBJECT_0) {
                    if (!FindNextChangeNotification(changes)) break;
                    pending = true;
                } else if (event == WAIT_TIMEOUT) {
                    if (!PostMessageW(window, WM_APP + 4, 0, 0)) break;
                    pending = false;
                } else break;
            }
            FindCloseChangeNotification(changes);
        }).detach();
    });
    unsigned generation = (action == L"Build" || action == L"Launch") ? ++currentLog : 0;
    std::thread(DoBackend, window, action, std::move(request), generation).detach();
}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    using namespace qb;
    int count;
    auto args = CommandLineToArgvW(GetCommandLineW(), &count);
    try {
        auto command = std::vector<std::wstring>(args, args + count);
        LocalFree(args);
        for (size_t i = 1; i < command.size(); ++i) {
            if (command[i] == L"--project" && i + 1 < command.size()) project = fs::absolute(command[++i]);
            else if (command[i].rfind(L"-DisablePlugins=", 0) == 0) disabledList = command[i].substr(16);
        }
        if (project.empty() || !fs::is_regular_file(project) || _wcsicmp(project.extension().c_str(), L".uproject") != 0)
            throw std::runtime_error(Utf8(L"请通过项目的 StartEditorQuickBuild.bat 打开，或传入 --project 工程.uproject。"));
        std::wstring exe(32768, L'\0');
        exe.resize(GetModuleFileNameW(nullptr, exe.data(), static_cast<DWORD>(exe.size())));
        backend = fs::path(exe).parent_path().parent_path() / L"Backend.ps1";
        if (!fs::is_regular_file(backend)) throw std::runtime_error(Utf8(L"插件缺少 Launcher\\Backend.ps1。"));
        return RunQuickBuildWindow(instance, project.wstring());
    } catch (const std::exception& error) {
        MessageBoxW(nullptr, Wide(error.what()).c_str(), L"UEEditorQuickBuild", MB_OK | MB_ICONERROR);
        return 1;
    }
}
