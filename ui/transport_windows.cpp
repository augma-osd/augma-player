#include "transport.h"
#include <windows.h>
#include <algorithm>
#include <cctype>
#include <string>

struct Transport::Impl {
    HANDLE process = nullptr;
    HANDLE input = nullptr;
    HANDLE output = nullptr;
    unsigned long seq = 0;
    std::string pending;
    bool send(const std::string &line) {
        std::string wire = line + "\n";
        DWORD sent = 0;
        return WriteFile(input, wire.data(), (DWORD)wire.size(), &sent, nullptr) && sent == wire.size();
    }
};

Transport::Transport() : p(new Impl) {}
Transport::~Transport() {
    if (p->input) CloseHandle(p->input);
    if (p->process) {
        WaitForSingleObject(p->process, INFINITE);
        CloseHandle(p->process);
    }
    if (p->output) CloseHandle(p->output);
    delete p;
}

bool Transport::start(const char *argv0) {
    (void)argv0;
    wchar_t path[32768];
    DWORD length = GetModuleFileNameW(nullptr, path, 32768);
    if (!length || length == 32768) return false;
    std::wstring exe(path, length);
    auto slash = exe.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    exe.resize(slash + 1);
    exe += L"augma-player.exe";
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE child_input = nullptr, child_output = nullptr;
    if (!CreatePipe(&child_input, &p->input, &sa, 0)) return false;
    if (!CreatePipe(&p->output, &child_output, &sa, 0)) {
        CloseHandle(child_input); CloseHandle(p->input); p->input = nullptr;
        return false;
    }
    SetHandleInformation(p->input, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(p->output, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = child_input;
    si.hStdOutput = child_output;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi = {};
    std::wstring command = L"\"" + exe + L"\" --stdio";
    BOOL ok = CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, TRUE,
                             CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(child_input);
    CloseHandle(child_output);
    if (!ok) return false;
    CloseHandle(pi.hThread);
    p->process = pi.hProcess;
    return true;
}

bool Transport::play(const std::string &source, const std::string &format) {
    if (source.find_first_of("\r\n") != std::string::npos) return false;
    ++p->seq;
    bool url = source.compare(0, 7, "http://") == 0 ||
               source.compare(0, 8, "https://") == 0;
    return p->send(std::string(url ? "PLAYURL " : "PLAYFILE ") +
                   std::to_string(p->seq) + " " + media_format(source, format) + " " + source);
}
bool Transport::stop() { return p->send("STOP " + std::to_string(++p->seq)); }
bool Transport::audio() { return p->send("AUDIO_NEXT"); }
std::string Transport::poll() {
    DWORD available = 0;
    if (PeekNamedPipe(p->output, nullptr, 0, nullptr, &available, nullptr) && available) {
        char buffer[4096]; DWORD n = 0;
        if (ReadFile(p->output, buffer, available < sizeof(buffer) ? available : sizeof(buffer), &n, nullptr))
            p->pending.append(buffer, n);
    }
    auto end = p->pending.find('\n');
    if (end == std::string::npos) return {};
    std::string line = p->pending.substr(0, end);
    p->pending.erase(0, end + 1);
    if (!line.empty() && line.back() == '\r') line.pop_back();
    return visible_event(line, p->seq) ? line : std::string();
}
