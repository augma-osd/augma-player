#define _WIN32_WINNT 0x0600
#include <windows.h>
#include <tlhelp32.h>
#include <shellapi.h>
#include <wchar.h>

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE previous, PWSTR command, int show)
{
    (void)instance; (void)previous; (void)command; (void)show;
    int argc;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc != 3) return 2;
    int stop = !wcscmp(argv[1], L"close"), found = 0;
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return 2;
    PROCESSENTRY32W entry = { .dwSize = sizeof(entry) };
    if (Process32FirstW(snapshot, &entry)) do {
        if (_wcsicmp(entry.szExeFile, L"augma-player.exe") &&
            _wcsicmp(entry.szExeFile, L"augma-player-ui.exe") &&
            _wcsicmp(entry.szExeFile, L"tlvdemux.exe")) continue;
        HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | (stop ? PROCESS_TERMINATE | SYNCHRONIZE : 0), FALSE, entry.th32ProcessID);
        if (!p) { CloseHandle(snapshot); return 2; }
        wchar_t path[32768], expected[32768]; DWORD size = 32768;
        swprintf(expected, 32768, L"%ls\\%ls", argv[2], entry.szExeFile);
        if (!QueryFullProcessImageNameW(p, 0, path, &size)) { CloseHandle(p); CloseHandle(snapshot); return 2; }
        if (!_wcsicmp(path, expected)) {
            found = 1;
            if (stop && (!TerminateProcess(p, 0) || WaitForSingleObject(p, 10000) != WAIT_OBJECT_0)) { CloseHandle(p); CloseHandle(snapshot); return 2; }
        }
        CloseHandle(p);
    } while (Process32NextW(snapshot, &entry));
    CloseHandle(snapshot);
    return !stop && found ? 1 : 0;
}
