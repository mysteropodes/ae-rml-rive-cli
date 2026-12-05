#include "RvCore.h"
#ifdef RV_WITH_RUNTIME
#include "RvRive.h"
#endif

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sstream>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
namespace fs = std::filesystem;

namespace rv {

// ------------------------------------------------------------------------------------------------ folders, log
static std::string homeDir() {
    const char* h = getenv("HOME");
    return h ? h : "/tmp";
}
std::string supportDir() {
    std::string d = homeDir() + "/Library/Application Support/RivePlayer";
    mkdir(d.c_str(), 0755);
    return d;
}
std::string cacheDir() {
    std::string d = homeDir() + "/Library/Caches/RivePlayer";
    mkdir(d.c_str(), 0755);
    return d;
}
std::string registryPath() { return supportDir() + "/sources.tsv"; }
std::string logPath() { return supportDir() + "/riveplayer.log"; }

void logLine(const std::string& s) {
    static std::mutex m;
    std::lock_guard<std::mutex> lk(m);
    FILE* f = fopen(logPath().c_str(), "a");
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
    std::ifstream f(registryPath());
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
    FILE* f = fopen(registryPath().c_str(), "a");
    if (!f) return 0;
    fprintf(f, "%d\t%s\n", next, dir.c_str());
    fclose(f);
    return next;
}

// ------------------------------------------------------------------------------------------------ CLI process
static std::string findCli() {
    const char* e = getenv("RIVE_CLI");
    std::vector<std::string> c;
    if (e && *e) c.push_back(e);
    c.push_back(homeDir() + "/.rive/bin/rive");
    c.push_back("/opt/homebrew/bin/rive");
    c.push_back("/usr/local/bin/rive");
    for (auto& p : c)
        if (access(p.c_str(), X_OK) == 0) return p;
    return "";
}

class Session {
public:
    ~Session() { stop(); }
    bool start(const std::string& cli, const std::string& dir, std::string& err) {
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
        posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);   // the host's descriptors stay with the host
        std::vector<std::string> envs;
        for (char** e = environ; e && *e; ++e) envs.push_back(*e);
        envs.push_back("RIVE_NO_TUI=1");
        std::vector<char*> envp;
        for (auto& s : envs) envp.push_back(&s[0]);
        envp.push_back(nullptr);
        std::string a0 = cli, a1 = dir, a2 = "--commands", a3 = "--quiet";
        char* argv[] = {&a0[0], &a1[0], &a2[0], &a3[0], nullptr};
        int rc = posix_spawn(&pid_, cli.c_str(), &fa, &at, argv, envp.data());
        posix_spawn_file_actions_destroy(&fa);
        posix_spawnattr_destroy(&at);
        close(in[0]);
        close(out[1]);
        if (rc != 0) { close(in[1]); close(out[0]); pid_ = -1; err = std::string("cannot start ") + cli + ": " + strerror(rc); return false; }
        wfd_ = in[1];
        rfd_ = out[0];
        fcntl(wfd_, F_SETNOSIGPIPE, 1);   // a dead CLI must never raise SIGPIPE in the host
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
    const std::vector<Prop>& props() override {
        std::lock_guard<std::mutex> lk(m_);
        std::string err;
        ensure(1, err);
        return props_;
    }
    std::string describe() override { return dir_ + " (rive CLI stream)"; }

    bool frame(double t, const std::vector<Value>& values, int w, int h, bool alpha, Frame& out, std::string& err) override {
        std::lock_guard<std::mutex> lk(m_);
        if (w <= 0 || h <= 0) { err = "empty size"; return false; }
        if (t < 0) t = 0;
        // A scene that paints its whole frame needs no un-matting: one capture instead of two. Checked again with
        // both captures every kOpaqueRecheck frames, in case the background goes away later in the film.
        const bool both = alpha && !(opaque_ && sinceCheck_ < kOpaqueRecheck);
        const int n = both ? 2 : 1;
        if (!ensure(n, err)) return false;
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
        for (auto& e : fs::directory_iterator(dir_, ec)) {
            if (!e.is_regular_file(ec)) continue;
            struct stat st;
            if (stat(e.path().c_str(), &st) == 0) s += e.path().filename().string() + ":" + std::to_string((long long)st.st_mtime) + ":" + std::to_string((long long)st.st_size) + ";";
        }
        return s;
    }
    bool syncCopy(int shade, std::string& err) {
        std::error_code ec;
        const std::string d = work_ + "/" + kShadeName[shade];
        fs::remove_all(d, ec);
        fs::create_directories(d, ec);
        for (auto& e : fs::directory_iterator(dir_, ec)) {
            const std::string name = e.path().filename().string();
            if (name.empty() || name[0] == '.') continue;
            if (e.is_directory(ec)) {
                if (name == "build" || name == "render") continue;
                fs::create_directory_symlink(e.path(), d + "/" + name, ec);
            } else if (e.path().extension() == ".rml") {
                std::ifstream in(e.path(), std::ios::binary);
                std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                std::ofstream o(d + "/" + name, std::ios::binary);
                o << withBackground(text, kShadeFill[shade]);
            } else {
                fs::copy_file(e.path(), d + "/" + name, fs::copy_options::overwrite_existing, ec);
            }
        }
        if (!fs::exists(d + "/rive.yaml", ec)) { err = "no rive.yaml in " + dir_; return false; }
        return true;
    }
    bool ensure(int n, std::string& err) {
        const std::string st = stampOf();
        if (st.empty()) { err = "cannot read " + dir_; return false; }
        const bool changed = st != stamp_;
        if (changed) { s_[0].stop(); s_[1].stop(); }
        bool started = false;
        if (cli_.empty()) cli_ = findCli();
        if (cli_.empty()) { err = "rive CLI not found (~/.rive/bin/rive, /opt/homebrew/bin/rive or $RIVE_CLI)"; return false; }
        for (int i = 0; i < n; ++i) {
            if (s_[i].alive()) continue;
            if (!syncCopy(i, err)) return false;
            if (!s_[i].start(cli_, work_ + "/" + kShadeName[i], err)) return false;
            std::string r;
            if (!s_[i].cmd("advance 0", r)) { err = "the project does not load: " + r + " (see " + work_ + "/" + kShadeName[i] + "/build)"; s_[i].stop(); return false; }
            if (i == 0) {
                const std::string dump = work_ + "/dump.json";
                if (s_[0].cmd("data-dump " + dump, r)) {
                    std::ifstream in(dump);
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
    while (dir.size() > 1 && dir.back() == '/') dir.pop_back();
    struct stat st;
    const bool isRiv = dir.size() > 4 && dir.compare(dir.size() - 4, 4, ".riv") == 0;
    if (isRiv) {
#ifdef RV_WITH_RUNTIME
        if (stat(dir.c_str(), &st) != 0) { err = "no such file: " + dir; return nullptr; }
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
    if (stat(dir.c_str(), &st) == 0 && !S_ISDIR(st.st_mode)) dir = dir.substr(0, dir.find_last_of('/'));
    if (stat((dir + "/rive.yaml").c_str(), &st) != 0) { err = "not a .riv nor a Rive CLI project (no rive.yaml): " + dir; return nullptr; }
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
