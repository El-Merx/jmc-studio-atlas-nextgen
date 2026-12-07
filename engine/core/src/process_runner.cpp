#include "atlas/core/process_runner.hpp"

#include <chrono>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <cerrno>
#endif

namespace atlas::core {

#ifdef _WIN32
namespace {
std::wstring widen(const std::string& s) {
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(static_cast<size_t>(n > 0 ? n - 1 : 0), L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}
std::wstring quoteArg(const std::wstring& a) {
    std::wstring r = L"\"";
    size_t bs = 0;
    for (wchar_t c : a) {
        if (c == L'\\') { ++bs; continue; }
        if (c == L'"') { r.append(bs * 2 + 1, L'\\'); r += L'"'; bs = 0; continue; }
        r.append(bs, L'\\'); bs = 0; r += c;
    }
    r.append(bs * 2, L'\\');
    r += L'"';
    return r;
}
} // namespace

ProcessResult runProcess(const std::string& exe, const std::vector<std::string>& args, unsigned timeoutMs) {
    ProcessResult res;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return res;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    std::wstring cmd = quoteArg(widen(exe));
    for (const auto& a : args) cmd += L" " + quoteArg(widen(a));
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        CloseHandle(rd); CloseHandle(wr);
        return res;
    }
    CloseHandle(wr);
    res.started = true;
    const auto t0 = std::chrono::steady_clock::now();
    char buf[4096];
    for (;;) {
        DWORD avail = 0;
        if (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD n = 0;
            if (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n > 0) res.output.append(buf, n);
            continue;
        }
        if (WaitForSingleObject(pi.hProcess, 10) == WAIT_OBJECT_0) {
            while (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
                DWORD n = 0;
                if (!ReadFile(rd, buf, sizeof(buf), &n, nullptr) || n == 0) break;
                res.output.append(buf, n);
            }
            break;
        }
        if (std::chrono::steady_clock::now() - t0 > std::chrono::milliseconds(timeoutMs)) {
            TerminateProcess(pi.hProcess, 1);
            res.timedOut = true;
            WaitForSingleObject(pi.hProcess, 2000);
            break;
        }
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    res.exitCode = res.timedOut ? -1 : static_cast<int>(code);
    CloseHandle(pi.hProcess); CloseHandle(pi.hThread); CloseHandle(rd);
    return res;
}
#else
ProcessResult runProcess(const std::string& exe, const std::vector<std::string>& args, unsigned timeoutMs) {
    ProcessResult res;
    int fds[2];
    if (pipe(fds) != 0) return res;
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(exe.c_str()));
    for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
    argv.push_back(nullptr);
    const pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return res; }
    if (pid == 0) {
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[0]); close(fds[1]);
        execv(exe.c_str(), argv.data());
        _exit(127);
    }
    close(fds[1]);
    res.started = true;
    const auto t0 = std::chrono::steady_clock::now();
    char buf[4096];
    bool eof = false;
    while (!eof) {
        const auto el = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
        if (el >= static_cast<long long>(timeoutMs)) { kill(pid, SIGKILL); res.timedOut = true; break; }
        pollfd p{fds[0], POLLIN, 0};
        const int pr = poll(&p, 1, static_cast<int>(std::min<long long>(50, timeoutMs - el)));
        if (pr > 0) {
            const ssize_t n = read(fds[0], buf, sizeof(buf));
            if (n > 0) res.output.append(buf, static_cast<size_t>(n)); else eof = true;
        } else if (pr < 0 && errno != EINTR) break;
    }
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    if (!res.timedOut) {
        if (WIFEXITED(status)) res.exitCode = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) res.exitCode = 128 + WTERMSIG(status);
    }
    return res;
}
#endif

} // namespace atlas::core
