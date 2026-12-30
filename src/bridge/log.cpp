#include "log.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>

namespace bridge::log
{
namespace
{
std::mutex g_logMutex;
FILE* g_logFile = nullptr;
std::atomic<bool> g_enabled { false };

std::wstring GetExeDirectory()
{
    wchar_t buf[MAX_PATH] {};
    const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return L"";
    std::wstring path(buf, len);
    const size_t slash = path.find_last_of(L"\\/");
    if (slash != std::wstring::npos)
        path.resize(slash + 1);
    return path;
}

bool ShouldEnableLogging(const std::wstring& exeDir, const std::wstring& prefix)
{
    std::wstring upperPrefix = prefix;
    for (auto& ch : upperPrefix)
    {
        if (ch >= L'a' && ch <= L'z')
            ch = static_cast<wchar_t>(ch - L'a' + L'A');
    }

    // Opt-in logging: set env var <PREFIX>_FSR2_BRIDGE_LOG=1 or create an empty
    // `<prefix>_fsr2_bridge_log_enable.txt` file next to the game executable.
    const std::wstring envName = upperPrefix + L"_FSR2_BRIDGE_LOG";
    wchar_t envBuf[8] {};
    if (GetEnvironmentVariableW(envName.c_str(), envBuf, 8) > 0 && envBuf[0] == L'1')
        return true;

    const std::wstring flagTxt = exeDir + prefix + L"_fsr2_bridge_log_enable.txt";
    const std::wstring flagDoubleTxt = exeDir + prefix + L"_fsr2_bridge_log_enable.txt.txt";
    return GetFileAttributesW(flagTxt.c_str()) != INVALID_FILE_ATTRIBUTES ||
           GetFileAttributesW(flagDoubleTxt.c_str()) != INVALID_FILE_ATTRIBUTES;
}
} // namespace

void Init(const wchar_t* prefix)
{
    std::lock_guard lock(g_logMutex);
    if (g_logFile != nullptr)
        return;

    const std::wstring pfx = (prefix != nullptr && prefix[0] != L'\0') ? prefix : L"re4";
    const std::wstring exeDir = GetExeDirectory();
    if (!ShouldEnableLogging(exeDir, pfx))
        return;

    const std::wstring logPath = exeDir + pfx + L"_fsr2_bridge.log";
    _wfopen_s(&g_logFile, logPath.c_str(), L"w");
    if (g_logFile != nullptr)
    {
        g_enabled.store(true, std::memory_order_release);
        std::fprintf(g_logFile, "=== %ls FSR2 -> OptiScaler Bridge Log ===\n", pfx.c_str());
        std::fflush(g_logFile);
    }
}

void Shutdown()
{
    g_enabled.store(false, std::memory_order_release);
    std::lock_guard lock(g_logMutex);
    if (g_logFile != nullptr)
    {
        std::fflush(g_logFile);
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
}

void Write(const char* level, const char* fmt, ...)
{
    if (!g_enabled.load(std::memory_order_acquire))
        return;

    std::lock_guard lock(g_logMutex);
    if (g_logFile == nullptr)
        return;

    SYSTEMTIME st {};
    GetLocalTime(&st);
    std::fprintf(g_logFile, "[%02u:%02u:%02u.%03u] [%s] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds, level);

    va_list args;
    va_start(args, fmt);
    std::vfprintf(g_logFile, fmt, args);
    va_end(args);

    std::fputc('\n', g_logFile);
    std::fflush(g_logFile);
}
} // namespace bridge::log
