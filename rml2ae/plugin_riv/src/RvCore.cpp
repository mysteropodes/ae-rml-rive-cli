#include "RvCore.h"
#ifdef RV_WITH_RUNTIME
#include "RvRive.h"
#endif

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

namespace fs = std::filesystem;

namespace rv {

// ------------------------------------------------------------------------------------------------ paths
// Every path in this module is a UTF-8 std::string; on Windows it goes to the system as UTF-16.
#ifdef _WIN32
static std::wstring widen(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
static std::string narrow(const std::wstring& w) {
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static fs::path upath(const std::string& s) { return fs::path(widen(s)); }
static std::string ustr(const fs::path& p) { return narrow(p.wstring()); }
static FILE* openFile(const std::string& p, const char* mode) { return _wfopen(widen(p).c_str(), widen(mode).c_str()); }
static std::string envVar(const char* name) {
    const wchar_t* v = _wgetenv(widen(name).c_str());
    return v ? narrow(v) : std::string();
}
#else
static fs::path upath(const std::string& s) { return fs::path(s); }
static std::string ustr(const fs::path& p) { return p.string(); }
static FILE* openFile(const std::string& p, const char* mode) { return fopen(p.c_str(), mode); }
static std::string envVar(const char* name) {
    const char* v = getenv(name);
    return v ? v : "";
}
#endif

// ------------------------------------------------------------------------------------------------ folders, log
static std::string madeDir(const std::string& d) {
    std::error_code ec;
    fs::create_directories(upath(d), ec);
    return d;
}
#ifdef _WIN32
// %APPDATA%\RivePlayer (registry, log) and %LOCALAPPDATA%\RivePlayer\Cache (working copies of CLI projects)
std::string supportDir() {
    std::string b = envVar("APPDATA");
    if (b.empty()) b = envVar("USERPROFILE");
    return madeDir(b + "\\RivePlayer");
}
std::string cacheDir() {
    std::string b = envVar("LOCALAPPDATA");
    if (b.empty()) b = envVar("TEMP");
    return madeDir(b + "\\RivePlayer\\Cache");
}
#else
static std::string homeDir() {
    const std::string h = envVar("HOME");
    return h.empty() ? "/tmp" : h;
}
std::string supportDir() { return madeDir(homeDir() + "/Library/Application Support/RivePlayer"); }
std::string cacheDir() { return madeDir(homeDir() + "/Library/Caches/RivePlayer"); }
#endif
std::string registryPath() { return supportDir() + "/sources.tsv"; }
std::string logPath() { return supportDir() + "/riveplayer.log"; }

void logLine(const std::string& s) {
    static std::mutex m;
    std::lock_guard<std::mutex> lk(m);
    FILE* f = openFile(logPath(), "a");
    if (!f) return;
    time_t t = time(nullptr);
    char ts[32];
    strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%S", localtime(&t));
    fprintf(f, "%s  %s\n", ts, s.c_str());
    fclose(f);
}

// ------------------------------------------------------------------------------------------------ registry
static std::mutex g_regMutex;
static std::map<int, std::string> readRegistry() {
    std::map<int, std::string> r;
    std::ifstream f(upath(registryPath()));
    std::string line;
    while (std::getline(f, line)) {
        size_t tab = line.find('\t');
        if (tab == std::string::npos || line.empty() || line[0] == '#') continue;
        int id = atoi(line.substr(0, tab).c_str());
        std::string p = line.substr(tab + 1);
        while (!p.empty() && (p.back() == '\r' || p.back() == '\n')) p.pop_back();
        if (id > 0 && !p.empty()) r[id] = p;
    }
    return r;
}
std::string resolveSource(int id) {
    std::lock_guard<std::mutex> lk(g_regMutex);
    auto r = readRegistry();
    auto it = r.find(id);
    return it == r.end() ? std::string() : it->second;
}
int registerSource(const std::string& dir) {
    std::lock_guard<std::mutex> lk(g_regMutex);
    auto r = readRegistry();
    int next = 1;
    for (auto& kv : r) {
        if (kv.second == dir) return kv.first;
        next = std::max(next, kv.first + 1);
    }
    FILE* f = openFile(registryPath(), "a");
    if (!f) return 0;
    fprintf(f, "%d\t%s\n", next, dir.c_str());
    fclose(f);
    return next;
}

// ------------------------------------------------------------------------------------------------ CLI process
// One `rive <dir> --commands --quiet [extra]` process, driven over its standard input and output.
#ifdef _WIN32
static std::string findCli() {
    std::vector<std::string> c;
    const std::string e = envVar("RIVE_CLI");
    if (!e.empty()) c.push_back(e);
    const std::string home = envVar("USERPROFILE");
    if (!home.empty()) c.push_back(home + "\\.rive\\bin\\rive.exe");
    for (auto& p : c) {
        DWORD a = GetFileAttributesW(widen(p).c_str());
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return p;
    }
    wchar_t found[32768];
    DWORD n = SearchPathW(nullptr, L"rive.exe", nullptr, (DWORD)(sizeof found / sizeof found[0]), found, nullptr);
    return n > 0 && n < sizeof found / sizeof found[0] ? narrow(found) : std::string();
}
static const char* kCliHint = "rive CLI not found (%USERPROFILE%\\.rive\\bin\\rive.exe, the PATH or %RIVE_CLI%)";

static std::wstring quoteArg(const std::string& a) {
    // CommandLineToArgvW rules: backslashes only count before a quote
    std::wstring w = widen(a), q = L"\"";
    size_t slashes = 0;
    for (wchar_t ch : w) {
        if (ch == L'\\') { ++slashes; q += ch; continue; }
        if (ch == L'"') { q.append(slashes + 1, L'\\'); }
        slashes = 0;
        q += ch;
    }
    q.append(slashes, L'\\');
    q += L'"';
    return q;
}

class Session {
public:
    ~Session() { stop(); }
    bool start(const std::string& cli, const std::string& dir, const std::vector<std::string>& extra, std::string& err) {
        stop();
        SECURITY_ATTRIBUTES sa = {sizeof sa, nullptr, TRUE};
        HANDLE inR = nullptr, inW = nullptr, outR = nullptr, outW = nullptr;
        if (!CreatePipe(&inR, &inW, &sa, 0)) { err = "pipe failed"; return false; }
        if (!CreatePipe(&outR, &outW, &sa, 1 << 16)) { CloseHandle(inR); CloseHandle(inW); err = "pipe failed"; return false; }
        SetHandleInformation(inW, HANDLE_FLAG_INHERIT, 0);   // our ends stay with the host
        SetHandleInformation(outR, HANDLE_FLAG_INHERIT, 0);
        HANDLE nul = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0, nullptr);

        // the child inherits these three handles and nothing else of the host's
        HANDLE inherit[3] = {inR, outW, nul};
        const DWORD nInherit = nul != INVALID_HANDLE_VALUE ? 3 : 2;
        SIZE_T attrSize = 0;
        InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
        std::vector<char> attrBuf(attrSize);
        auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
        bool haveAttrs = InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize) &&
                         UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherit, nInherit * sizeof(HANDLE), nullptr, nullptr);

        STARTUPINFOEXW si;
        ZeroMemory(&si, sizeof si);
        si.StartupInfo.cb = sizeof si;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput = inR;
        si.StartupInfo.hStdOutput = outW;
        si.StartupInfo.hStdError = nul != INVALID_HANDLE_VALUE ? nul : nullptr;
        si.lpAttributeList = haveAttrs ? attrs : nullptr;

        std::wstring cmd = quoteArg(cli) + L" " + quoteArg(dir) + L" --commands --quiet";
        for (auto& a : extra) cmd += L" " + quoteArg(a);
        // the host's environment plus RIVE_NO_TUI=1
        std::wstring env;
        if (wchar_t* block = GetEnvironmentStringsW()) {
            const wchar_t* p = block;
            while (*p) { size_t n = wcslen(p); env.append(p, n + 1); p += n + 1; }
            FreeEnvironmentStringsW(block);
        }
        env += L"RIVE_NO_TUI=1";
        env.push_back(L'\0');
        env.push_back(L'\0');

        PROCESS_INFORMATION pi;
        ZeroMemory(&pi, sizeof pi);
        const DWORD flags = CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | (haveAttrs ? EXTENDED_STARTUPINFO_PRESENT : 0);
        BOOL ok = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, TRUE, flags, &env[0], nullptr, &si.StartupInfo, &pi);
        const DWORD code = GetLastError();
        if (haveAttrs) DeleteProcThreadAttributeList(attrs);
        CloseHandle(inR);
        CloseHandle(outW);
        if (nul != INVALID_HANDLE_VALUE) CloseHandle(nul);
        if (!ok) { CloseHandle(inW); CloseHandle(outR); err = "cannot start " + cli + " (error " + std::to_string((unsigned long)code) + ")"; return false; }
        CloseHandle(pi.hThread);
        proc_ = pi.hProcess;
        w_ = inW;
        r_ = outR;
        buf_.clear();
        return true;
    }
    void stop() {
        if (!proc_) return;
        send("quit");
        CloseHandle(w_);
        if (WaitForSingleObject(proc_, 200) == WAIT_TIMEOUT) { TerminateProcess(proc_, 1); WaitForSingleObject(proc_, 2000); }
        CloseHandle(r_);
        CloseHandle(proc_);
        proc_ = w_ = r_ = nullptr;
    }
    bool alive() const { return proc_ != nullptr; }
    bool send(const std::string& line) {
        if (!w_) return false;
        std::string s = line + "\n";
        size_t off = 0;
        while (off < s.size()) {
            DWORD n = 0;
            if (!WriteFile(w_, s.data() + off, (DWORD)(s.size() - off), &n, nullptr)) return false;
            off += n;
        }
        return true;
    }
    // The answer to one command: the next line that starts with "ok " or "err ".
    bool recv(std::string& reply, int timeoutMs = 120000) {
        const ULONGLONG deadline = GetTickCount64() + (ULONGLONG)timeoutMs;
        for (;;) {
            size_t nl;
            while ((nl = buf_.find('\n')) != std::string::npos) {
                std::string line = buf_.substr(0, nl);
                buf_.erase(0, nl + 1);
                if (!line.empty() && line.back() == '\r') line.pop_back();
                if (line.rfind("ok", 0) == 0) { reply = line; return true; }
                if (line.rfind("err", 0) == 0) { reply = line; return false; }
            }
            DWORD avail = 0;
            if (!PeekNamedPipe(r_, nullptr, 0, nullptr, &avail, nullptr)) { reply = "the rive CLI exited"; return false; }
            if (avail == 0) {
                if (GetTickCount64() > deadline) { reply = "timeout"; return false; }
                // a pipe cannot be waited on: wait on the process instead (it wakes at once if the CLI dies)
                if (WaitForSingleObject(proc_, 1) == WAIT_OBJECT_0) {
                    if (!PeekNamedPipe(r_, nullptr, 0, nullptr, &avail, nullptr) || avail == 0) { reply = "the rive CLI exited"; return false; }
                }
                continue;
            }
            char tmp[4096];
            DWORD n = 0;
            if (!ReadFile(r_, tmp, (DWORD)std::min<size_t>(sizeof tmp, avail), &n, nullptr) || n == 0) { reply = "the rive CLI exited"; return false; }
            buf_.append(tmp, (size_t)n);
        }
    }
    bool cmd(const std::string& line, std::string& reply) { return send(line) ? recv(reply) : (reply = "write failed", false); }

private:
    HANDLE proc_ = nullptr, w_ = nullptr, r_ = nullptr;
    std::string buf_;
};
#else
static std::string findCli() {
    std::vector<std::string> c;
    const std::string e = envVar("RIVE_CLI");
    if (!e.empty()) c.push_back(e);
    c.push_back(homeDir() + "/.rive/bin/rive");
    c.push_back("/opt/homebrew/bin/rive");
    c.push_back("/usr/local/bin/rive");
    for (auto& p : c)
        if (access(p.c_str(), X_OK) == 0) return p;
    return "";
}
static const char* kCliHint = "rive CLI not found (~/.rive/bin/rive, /opt/homebrew/bin/rive or $RIVE_CLI)";

class Session {
public:
    ~Session() { stop(); }
    bool start(const std::string& cli, const std::string& dir, const std::vector<std::string>& extra, std::string& err) {
        stop();
        int in[2], out[2];
        if (pipe(in) != 0) { err = "pipe failed"; return false; }
        if (pipe(out) != 0) { close(in[0]); close(in[1]); err = "pipe failed"; return false; }
        posix_spawn_file_actions_t fa;
        posix_spawn_file_actions_init(&fa);
        posix_spawn_file_actions_adddup2(&fa, in[0], 0);
        posix_spawn_file_actions_adddup2(&fa, out[1], 1);
        posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
        posix_spawnattr_t at;
        posix_spawnattr_init(&at);
#ifdef POSIX_SPAWN_CLOEXEC_DEFAULT
        posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);   // the host's descriptors stay with the host
#endif
        std::vector<std::string> envs;
        for (char** e = environ; e && *e; ++e) envs.push_back(*e);
        envs.push_back("RIVE_NO_TUI=1");
        std::vector<char*> envp;
        for (auto& s : envs) envp.push_back(&s[0]);
        envp.push_back(nullptr);
        std::vector<std::string> args = {cli, dir, "--commands", "--quiet"};
        args.insert(args.end(), extra.begin(), extra.end());
        std::vector<char*> argv;
        for (auto& a : args) argv.push_back(&a[0]);
        argv.push_back(nullptr);
        int rc = posix_spawn(&pid_, cli.c_str(), &fa, &at, argv.data(), envp.data());
        posix_spawn_file_actions_destroy(&fa);
        posix_spawnattr_destroy(&at);
        close(in[0]);
        close(out[1]);
        if (rc != 0) { close(in[1]); close(out[0]); pid_ = -1; err = std::string("cannot start ") + cli + ": " + strerror(rc); return false; }
        wfd_ = in[1];
        rfd_ = out[0];
#ifdef F_SETNOSIGPIPE
        fcntl(wfd_, F_SETNOSIGPIPE, 1);   // a dead CLI must never raise SIGPIPE in the host
#endif
        fcntl(wfd_, F_SETFD, FD_CLOEXEC);
        fcntl(rfd_, F_SETFD, FD_CLOEXEC);
        buf_.clear();
        return true;
    }
    void stop() {
        if (pid_ <= 0) return;
        send("quit");
        close(wfd_);
        int st = 0;
        for (int i = 0; i < 20 && waitpid(pid_, &st, WNOHANG) == 0; ++i) usleep(10000);
        if (waitpid(pid_, &st, WNOHANG) == 0) { kill(pid_, SIGKILL); waitpid(pid_, &st, 0); }
        close(rfd_);
        pid_ = -1;
        wfd_ = rfd_ = -1;
    }
    bool alive() const { return pid_ > 0; }
    bool send(const std::string& line) {
        if (wfd_ < 0) return false;
        std::string s = line + "\n";
        size_t off = 0;
        while (off < s.size()) {
            ssize_t n = write(wfd_, s.data() + off, s.size() - off);
            if (n < 0) { if (errno == EINTR) continue; return false; }
            off += (size_t)n;
        }
        return true;
    }
    // The answer to one command: the next line that starts with "ok " or "err ".
    bool recv(std::string& reply, int timeoutMs = 120000) {
        for (;;) {
            size_t nl;
            while ((nl = buf_.find('\n')) != std::string::npos) {
                std::string line = buf_.substr(0, nl);
                buf_.erase(0, nl + 1);
                if (line.rfind("ok", 0) == 0) { reply = line; return true; }
                if (line.rfind("err", 0) == 0) { reply = line; return false; }
            }
            struct pollfd p = {rfd_, POLLIN, 0};
            int r = poll(&p, 1, timeoutMs);
            if (r == 0) { reply = "timeout"; return false; }
            if (r < 0) { if (errno == EINTR) continue; reply = "poll failed"; return false; }
            char tmp[4096];
            ssize_t n = read(rfd_, tmp, sizeof tmp);
            if (n <= 0) { reply = "the rive CLI exited"; return false; }
            buf_.append(tmp, (size_t)n);
        }
    }
    bool cmd(const std::string& line, std::string& reply) { return send(line) ? recv(reply) : (reply = "write failed", false); }

private:
    pid_t pid_ = -1;
    int wfd_ = -1, rfd_ = -1;
    std::string buf_;
};
#endif

// ------------------------------------------------------------------------------------------------ CLI source
namespace {

std::string trim(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == ',' || s.back() == '\r')) s.pop_back();
    size_t a = 0;
    while (a < s.size() && s[a] == ' ') ++a;
    return s.substr(a);
}
std::string unquote(std::string s) {
    s = trim(s);
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') s = s.substr(1, s.size() - 2);
    return s;
}
// data-dump JSON is printed one "key": value per line; properties carry name / path / type / value.
std::vector<Prop> parseDump(const std::string& text) {
    std::vector<Prop> out;
    Prop cur;
    bool open = false;
    std::istringstream f(text);
    std::string line;
    auto flush = [&] { if (open && !cur.path.empty() && !cur.type.empty()) out.push_back(cur); cur = Prop(); open = false; };
    while (std::getline(f, line)) {
        std::string t = trim(line);
        auto val = [&](const char* key, std::string& dst) {
            std::string k = std::string("\"") + key + "\":";
            if (t.rfind(k, 0) != 0) return false;
            dst = unquote(t.substr(k.size()));
            return true;
        };
        std::string v;
        if (val("path", v)) { flush(); cur.path = v; open = true; }
        else if (open && val("type", v)) cur.type = v;
        else if (open && val("value", v)) cur.value = v;
    }
    flush();
    return out;
}

// Names of the top-level artboards declared in a project's .rml files (files in name order, artboards in file order).
std::vector<std::string> rmlArtboards(const std::string& dir) {
    std::vector<fs::path> files;
    std::error_code ec;
    for (auto& e : fs::directory_iterator(upath(dir), ec))
        if (e.is_regular_file(ec) && e.path().extension() == ".rml") files.push_back(e.path());
    std::sort(files.begin(), files.end());
    std::vector<std::string> out;
    for (auto& f : files) {
        std::ifstream in(f, std::ios::binary);
        std::string rml((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        size_t pos = 0;
        for (;;) {
            size_t a = rml.find("<Artboard", pos);
            if (a == std::string::npos) break;
            size_t close = rml.find('>', a);
            if (close == std::string::npos) break;
            pos = close + 1;
            const char next = a + 9 < rml.size() ? rml[a + 9] : 0;
            if (next != ' ' && next != '\n' && next != '\t' && next != '\r') continue;   // <ArtboardSomething
            const std::string tag = rml.substr(a, close - a);
            size_t n = tag.find(" name=\"");
            if (n == std::string::npos) continue;
            size_t e = tag.find('"', n + 7);
            if (e == std::string::npos) continue;
            const std::string name = tag.substr(n + 7, e - n - 7);
            if (!name.empty() && std::find(out.begin(), out.end(), name) == out.end()) out.push_back(name);
        }
    }
    return out;
}

const char* kShadeName[2] = {"black", "white"};
const char* kShadeFill[2] = {"FF000000", "FFFFFFFF"};

// Every artboard gets a solid background fill as its first child (what rml2ae's replay does).
std::string withBackground(const std::string& rml, const char* fillHex) {
    std::string out;
    size_t pos = 0;
    for (;;) {
        size_t a = rml.find("<Artboard", pos);
        if (a == std::string::npos) break;
        char next = a + 9 < rml.size() ? rml[a + 9] : 0;
        size_t close = rml.find('>', a);
        if (close == std::string::npos) break;
        out.append(rml, pos, close + 1 - pos);
        pos = close + 1;
        if ((next == ' ' || next == '\n' || next == '\t' || next == '\r') && rml[close - 1] != '/')
            out += std::string("<Fill name=\"RivePlayer background\"><SolidColor colorValue=\"") + fillHex + "\" name=\"C\"/></Fill>";
    }
    out.append(rml, pos, std::string::npos);
    return out;
}

class CliSource : public Source {
public:
    explicit CliSource(std::string dir) : dir_(std::move(dir)) {
        char h[32];
        snprintf(h, sizeof h, "%016zx", std::hash<std::string>()(dir_));
        work_ = cacheDir() + "/" + h;
    }
    ~CliSource() override {
        std::lock_guard<std::mutex> lk(m_);
        s_[0].stop();
        s_[1].stop();
    }
    std::vector<std::string> artboards() override {
        std::lock_guard<std::mutex> lk(m_);
        return rmlArtboards(dir_);
    }
    const std::vector<Prop>& props(int artboard) override {
        std::lock_guard<std::mutex> lk(m_);
        std::string err;
        ensure(1, artboard, err);
        return props_;
    }
    std::string describe() override { return dir_ + " (rive CLI stream)"; }

    bool frame(double t, const std::vector<Value>& values, int w, int h, bool alpha, Frame& out, std::string& err, int artboard, bool, FrameHints*) override {
        std::lock_guard<std::mutex> lk(m_);
        if (w <= 0 || h <= 0) { err = "empty size"; return false; }
        if (t < 0) t = 0;
        // A scene that paints its whole frame needs no un-matting: one capture instead of two. Checked again with
        // both captures every kOpaqueRecheck frames, in case the background goes away later in the film.
        const bool both = alpha && !(opaque_ && sinceCheck_ < kOpaqueRecheck);
        const int n = both ? 2 : 1;
        if (!ensure(n, artboard, err)) return false;
        // each process gets what it misses (the white one may have sat out a run of opaque frames), then both draw
        int pending[2] = {0, 0};
        for (int i = 0; i < n; ++i) { pending[i] = prepare(i, t, values, w, h); if (pending[i] < 0) { err = "write failed"; return fail(err); } }
        std::string png[2];
        for (int i = 0; i < n; ++i) {
            png[i] = work_ + "/" + kShadeName[i] + "_frame.png";
            if (!st_[i].warm) { s_[i].send("screenshot " + png[i]); ++pending[i]; st_[i].warm = true; }   // see State::warm
            s_[i].send("screenshot " + png[i]);
            ++pending[i];
        }
        for (int i = 0; i < n; ++i)
            for (int k = 0; k < pending[i]; ++k) { std::string r; if (!s_[i].recv(r)) { err = "rive CLI: " + r; return fail(err); } }
        int bw = 0, bh = 0, ww = 0, wh = 0;
        std::vector<uint8_t> B, W;
        if (!readPng(png[0], bw, bh, B)) { err = "cannot read " + png[0]; return false; }
        out.width = bw; out.height = bh;
        if (n == 1) { ++sinceCheck_; out.rgba.swap(B); for (size_t i = 3; i < out.rgba.size(); i += 4) out.rgba[i] = 255; return true; }
        if (!readPng(png[1], ww, wh, W) || ww != bw || wh != bh) { err = "cannot read " + png[1]; return false; }
        // over black: B = premultiplied colour; over white: W = B + (1 - a) * 255  ->  a = 1 - (W - B) / 255
        out.rgba.resize(B.size());
        int minA = 255;
        for (size_t i = 0; i < B.size(); i += 4) {
            int d = std::max(std::max((int)W[i] - B[i], (int)W[i + 1] - B[i + 1]), (int)W[i + 2] - B[i + 2]);
            int a = 255 - std::min(255, std::max(0, d));
            if (a < minA) minA = a;
            out.rgba[i] = (uint8_t)std::min<int>(B[i], a);
            out.rgba[i + 1] = (uint8_t)std::min<int>(B[i + 1], a);
            out.rgba[i + 2] = (uint8_t)std::min<int>(B[i + 2], a);
            out.rgba[i + 3] = (uint8_t)a;
        }
        const bool wasOpaque = opaque_;
        opaque_ = minA >= 250;   // a few levels of slack: the two processes dither their gradients independently
        sinceCheck_ = 0;
        if (opaque_ != wasOpaque) logLine("source " + dir_ + (opaque_ ? ": opaque frame, one capture per frame from now" : ": transparent areas, two captures per frame"));
        return true;
    }

private:
    bool fail(const std::string& err) {
        logLine("source " + dir_ + ": " + err);
        s_[0].stop(); s_[1].stop();   // next frame starts clean
        stamp_.clear();
        return false;
    }
    // What one CLI process has been told so far.
    struct State {
        double time = 0;
        int w = 0, h = 0;
        bool fit = false;
        // The first capture after a load or a resize comes out incomplete (measured on the globe: 569 KB against
        // 1.1 MB for every later one at the same time), so one capture is thrown away first.
        bool warm = false;
        std::map<std::string, std::string> sent;
    };
    void resetState() { st_[0] = State(); st_[1] = State(); }
    // Sends process i the commands that bring it to (t, values, size); returns how many answers to read, -1 on failure.
    int prepare(int i, double t, const std::vector<Value>& values, int w, int h) {
        State& st = st_[i];
        int sent = 0;
        auto put = [&](const std::string& c) { if (!s_[i].send(c)) return false; ++sent; return true; };
        // Going back in time: the scene is rebuilt and replayed from 0 (state machines and scripts only run forward).
        if (t < st.time - 1e-6) { if (!put("reload")) return -1; st = State(); }
        if (!st.fit) { if (!put("fit contain")) return -1; st.fit = true; }
        if (w != st.w || h != st.h) {
            if (!put("viewport " + std::to_string(w) + "x" + std::to_string(h))) return -1;
            st.w = w; st.h = h; st.warm = false;
        }
        for (const auto& v : values) {
            auto it = st.sent.find(v.path);
            if (it != st.sent.end() && it->second == v.text) continue;
            if (!put("data " + v.path + "=" + v.text)) return -1;
            st.sent[v.path] = v.text;
        }
        char adv[64];
        snprintf(adv, sizeof adv, "advance %.6fs", std::max(0.0, t - st.time));
        if (!put(adv)) return -1;
        st.time = t;
        return sent;
    }
    // Stamp of the project's own files (top level): any edit in Rive re-syncs the working copies.
    std::string stampOf() {
        std::string s;
        std::error_code ec;
        for (auto& e : fs::directory_iterator(upath(dir_), ec)) {
            if (!e.is_regular_file(ec)) continue;
            const auto when = fs::last_write_time(e.path(), ec).time_since_epoch().count();
            const auto size = fs::file_size(e.path(), ec);
            s += ustr(e.path().filename()) + ":" + std::to_string((long long)when) + ":" + std::to_string((long long)size) + ";";
        }
        return s;
    }
    bool syncCopy(int shade, std::string& err) {
        std::error_code ec;
        const std::string d = work_ + "/" + kShadeName[shade];
        fs::remove_all(upath(d), ec);
        fs::create_directories(upath(d), ec);
        for (auto& e : fs::directory_iterator(upath(dir_), ec)) {
            const std::string name = ustr(e.path().filename());
            if (name.empty() || name[0] == '.') continue;
            if (e.is_directory(ec)) {
                if (name == "build" || name == "render") continue;
                // a link when the system allows it (Windows needs a privilege for it), else a copy
                std::error_code linkErr;
#ifdef _WIN32
                linkErr = std::make_error_code(std::errc::operation_not_supported);  // Windows: always copy (the CLI does not follow the link)
#else
                fs::create_directory_symlink(e.path(), upath(d + "/" + name), linkErr);
#endif
                if (linkErr) fs::copy(e.path(), upath(d + "/" + name), fs::copy_options::recursive | fs::copy_options::overwrite_existing, ec);
            } else if (e.path().extension() == ".rml") {
                std::ifstream in(e.path(), std::ios::binary);
                std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                std::ofstream o(upath(d + "/" + name), std::ios::binary);
                o << withBackground(text, kShadeFill[shade]);
            } else {
                fs::copy_file(e.path(), upath(d + "/" + name), fs::copy_options::overwrite_existing, ec);
            }
        }
        if (!fs::exists(upath(d + "/rive.yaml"), ec)) { err = "no rive.yaml in " + dir_; return false; }
        return true;
    }
    bool ensure(int n, int artboard, std::string& err) {
        std::string st = stampOf();
        if (st.empty()) { err = "cannot read " + dir_; return false; }
        // the artboard is chosen when the CLI starts: another artboard = another pair of processes
        std::vector<std::string> extra;
        if (artboard > 0) {
            const auto names = rmlArtboards(dir_);
            if (artboard > (int)names.size()) { err = "artboard " + std::to_string(artboard) + ": the project has " + std::to_string(names.size()); return false; }
            extra.push_back("--artboard=" + names[(size_t)artboard - 1]);
            st += "artboard=" + names[(size_t)artboard - 1];
        }
        const bool changed = st != stamp_;
        if (changed) { s_[0].stop(); s_[1].stop(); }
        bool started = false;
        if (cli_.empty()) cli_ = findCli();
        if (cli_.empty()) { err = kCliHint; return false; }
        for (int i = 0; i < n; ++i) {
            if (s_[i].alive()) continue;
            if (!syncCopy(i, err)) return false;
            if (!s_[i].start(cli_, work_ + "/" + kShadeName[i], extra, err)) return false;
            std::string r;
            if (!s_[i].cmd("advance 0", r)) { err = "the project does not load: " + r + " (see " + work_ + "/" + kShadeName[i] + "/build)"; s_[i].stop(); return false; }
            if (i == 0) {
                const std::string dump = work_ + "/dump.json";
                if (s_[0].cmd("data-dump " + dump, r)) {
                    std::ifstream in(upath(dump));
                    std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    props_ = parseDump(text);
                } else props_.clear();
            }
            st_[i] = State();   // a fresh process starts at 0 and catches up on its own in prepare()
            started = true;
        }
        if (changed || started) {
            if (changed) { resetState(); opaque_ = false; sinceCheck_ = 0; }
            stamp_ = st;
            logLine("source ready: " + dir_ + " (" + std::to_string(props_.size()) + " view model properties, cli " + cli_ + ")");
        }
        return true;
    }

    std::mutex m_;
    std::string dir_, work_, cli_, stamp_;
    Session s_[2];
    std::vector<Prop> props_;
    State st_[2];
    bool opaque_ = false;
    int sinceCheck_ = 0;
    static constexpr int kOpaqueRecheck = 30;
};

std::mutex g_srcMutex;
std::map<std::string, std::shared_ptr<Source>> g_sources;

}  // namespace

std::shared_ptr<Source> Source::open(const std::string& projectDir, std::string& err) {
    std::string dir = projectDir;
    while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\')) dir.pop_back();
    std::error_code ec;
    const bool isRiv = dir.size() > 4 && dir.compare(dir.size() - 4, 4, ".riv") == 0;
    if (isRiv) {
#ifdef RV_WITH_RUNTIME
        if (!fs::exists(upath(dir), ec)) { err = "no such file: " + dir; return nullptr; }
        std::lock_guard<std::mutex> lk(g_srcMutex);
        auto it = g_sources.find(dir);
        if (it != g_sources.end()) return it->second;
        auto s = openRivFile(dir);
        g_sources[dir] = s;
        return s;
#else
        err = "this build has no rive-runtime: .riv files cannot be read, only Rive CLI project folders";
        return nullptr;
#endif
    }
    // a file inside the project (rive.yaml, scene.rml) stands for its folder
    if (fs::exists(upath(dir), ec) && !fs::is_directory(upath(dir), ec)) dir = ustr(upath(dir).parent_path());
    if (!fs::exists(upath(dir + "/rive.yaml"), ec)) { err = "not a .riv nor a Rive CLI project (no rive.yaml): " + dir; return nullptr; }
    std::lock_guard<std::mutex> lk(g_srcMutex);
    auto it = g_sources.find(dir);
    if (it != g_sources.end()) return it->second;
    auto s = std::make_shared<CliSource>(dir);
    g_sources[dir] = s;
    return s;
}

void closeAllSources() {
    std::lock_guard<std::mutex> lk(g_srcMutex);
    g_sources.clear();
}

}  // namespace rv
