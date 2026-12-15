// 解析ワーカー（C++）。Python 版は batch/python/batch_worker.py（同じ動き・同じ status.json）。
//
//   batch_worker --data-root /mnt/data --job <job_id> [--spec spec/jobs.json]
//
// 依存はヘッダだけ（json.hpp と picosha2.h）。1 ファイルをコンパイルすればよい:
//   g++ -O2 -std=c++17 -I ../../cpp/main batch_worker.cpp -o batch_worker
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "json.hpp"
#include "picosha2.h"

using json = nlohmann::json;
namespace fs = std::filesystem;

static const char* WORKER = "cpp";

struct Cancelled {};

static std::string now_str()
{
    time_t t = time(NULL);
    std::tm tm_buf;
#ifdef _WIN32
    gmtime_s(&tm_buf, &t);
#else
    gmtime_r(&t, &tm_buf);
#endif
    char buf[32];
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm_buf);
    return buf;
}

static std::string getenv_s(const char* n)
{
    const char* p = getenv(n);
    return p ? p : "";
}

static void write_json(const fs::path& p, const json& j)
{
    fs::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f << j.dump(2);
    }
    // Windows では読む側（サーバ）が開いている瞬間に置き換えが失敗するので、少し待ってやり直す。
    // 失敗したまま捨てると、最後の SUCCEEDED が書かれずに RUNNING のまま残る
    std::error_code ec;
    for (int i = 0; i < 100; ++i) {
        fs::rename(tmp, p, ec);
        if (!ec) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::fprintf(stderr, "cannot replace %s: %s\n", p.string().c_str(), ec.message().c_str());
}

static json read_json(const fs::path& p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f) throw std::runtime_error("cannot read " + p.string());
    std::stringstream ss;
    ss << f.rdbuf();
    return json::parse(ss.str());
}

struct Job {
    fs::path root, dir, log_path;
    std::string id;
    json status;

    Job(const fs::path& r, const std::string& i) : root(r), id(i)
    {
        dir = root / "jobs" / id;
        log_path = dir / "log.txt";
        status = {{"state", "RUNNING"}, {"step", 0},       {"steps", 0},          {"step_name", ""},
                  {"message", ""},      {"worker", WORKER}, {"started_at", now_str()}, {"updated_at", now_str()}};
    }
    void log(const std::string& msg)
    {
        std::ofstream f(log_path, std::ios::binary | std::ios::app);
        f << "[" << now_str() << "] " << msg << "\n";
    }
    void set(const json& kw)
    {
        for (auto& el : kw.items()) status[el.key()] = el.value();
        status["updated_at"] = now_str();
        std::string st = status["state"];
        if (st == "SUCCEEDED" || st == "FAILED" || st == "CANCELLED") status["finished_at"] = now_str();
        write_json(dir / "status.json", status);
    }
    bool cancelled() const
    {
        std::error_code ec;
        return fs::exists(dir / "cancel", ec);
    }
};

static json find_spec(const std::string& given, const char* argv0)
{
    std::vector<std::string> cand;
    if (!given.empty()) cand.push_back(given);
    if (!getenv_s("JOBS_SPEC").empty()) cand.push_back(getenv_s("JOBS_SPEC"));
    cand.push_back("spec/jobs.json");
    fs::path here = fs::absolute(fs::path(argv0)).parent_path();
    cand.push_back((here / "jobs.json").string());
    cand.push_back((here / ".." / ".." / "spec" / "jobs.json").string());
    cand.push_back("/app/spec/jobs.json");
    for (auto& c : cand) {
        std::error_code ec;
        if (fs::is_regular_file(c, ec)) return read_json(c);
    }
    throw std::runtime_error("spec/jobs.json not found");
}

// {name} は values から、${NAME} は環境変数から。無ければ例外（Python 版の expand と同じ）
static std::string expand(const std::string& s, const json& values)
{
    static const std::regex re("\\$\\{([A-Za-z0-9_]+)\\}|\\{([A-Za-z0-9_]+)\\}");
    std::string out;
    auto begin = std::sregex_iterator(s.begin(), s.end(), re);
    size_t last = 0;
    for (auto it = begin; it != std::sregex_iterator(); ++it) {
        auto& m = *it;
        out += s.substr(last, (size_t)m.position() - last);
        if (m[1].matched) {
            std::string v = getenv_s(m[1].str().c_str());
            if (v.empty()) throw std::runtime_error("environment variable " + m[1].str() + " is not set");
            out += v;
        } else {
            std::string k = m[2].str();
            if (!values.contains(k)) throw std::runtime_error("unknown placeholder {" + k + "}");
            out += values[k].get<std::string>();
        }
        last = (size_t)(m.position() + m.length());
    }
    return out + s.substr(last);
}

static std::string detect_type(const std::string& h)
{
    auto at = [&](size_t i, const char* s) { return h.size() >= i + strlen(s) && h.compare(i, strlen(s), s) == 0; };
    if (h.size() >= 12 && at(4, "ftyp")) return at(8, "qt  ") ? "mov" : "mp4";
    if (h.size() >= 3 && (unsigned char)h[0] == 0xFF && (unsigned char)h[1] == 0xD8 && (unsigned char)h[2] == 0xFF)
        return "jpeg";
    if (at(0, "\x89PNG\r\n\x1a\n")) return "png";
    if (h.size() >= 4 && (unsigned char)h[0] == 0x1A && (unsigned char)h[1] == 0x45 && (unsigned char)h[2] == 0xDF &&
        (unsigned char)h[3] == 0xA3)
        return "mkv";
    if (at(0, "RIFF") && at(8, "AVI ")) return "avi";
    return "unknown";
}

static void builtin_probe(Job& job, const fs::path& input, const fs::path& out, const json& info)
{
    std::ifstream f(input, std::ios::binary);
    if (!f) throw std::runtime_error("cannot open input");
    picosha2::hash256_one_by_one h;
    std::vector<char> buf(4 << 20);
    std::string head;
    long long size = 0;
    while (f) {
        f.read(buf.data(), (std::streamsize)buf.size());
        std::streamsize n = f.gcount();
        if (n <= 0) break;
        if (head.empty()) head.assign(buf.data(), (size_t)std::min<std::streamsize>(n, 64));
        h.process(buf.begin(), buf.begin() + n);
        size += n;
        if (job.cancelled()) throw Cancelled();
    }
    h.finish();
    std::string hex;
    picosha2::get_hash_hex_string(h, hex);
    json res = {{"filename", info.value("filename", "")}, {"size", size}, {"sha256", hex}, {"type", detect_type(head)}};
    write_json(out / "probe.json", res);
    // Python の json.dumps(sort_keys=True) と同じ形（", " と ": "）でログに出す
    std::string line = "{";
    bool first = true;
    for (auto& el : res.items()) {
        line += (first ? "" : ", ") + json(el.key()).dump() + ": " + el.value().dump();
        first = false;
    }
    job.log("probe: " + line + "}");
}

// argv をそのまま（シェルなしで）実行。出力は log.txt。cancel を見ながら待つ
static int run_command(Job& job, const std::vector<std::string>& argv)
{
    if (argv[0] == "mkdir") {
        for (size_t i = 1; i < argv.size(); i++) {
            std::error_code ec;
            fs::create_directories(argv[i], ec);
        }
        return 0;
    }
    std::string cmdline;
    for (auto& a : argv) cmdline += (cmdline.empty() ? "" : " ") + a;
    job.log("$ " + cmdline);
#ifdef _WIN32
    std::wstring wlog = job.log_path.wstring();
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE hlog = CreateFileW(wlog.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    std::string cl;
    for (auto& a : argv) {
        if (!cl.empty()) cl += " ";
        bool q = a.empty() || a.find_first_of(" \t\"") != std::string::npos;
        if (!q) {
            cl += a;
            continue;
        }
        cl += "\"";
        for (char c : a) {
            if (c == '"') cl += "\\";
            cl += c;
        }
        cl += "\"";
    }
    int wn = MultiByteToWideChar(CP_UTF8, 0, cl.c_str(), -1, NULL, 0);
    std::wstring wcl(wn, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, cl.c_str(), -1, &wcl[0], wn);
    STARTUPINFOW si = {sizeof(si)};
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = NULL;
    si.hStdOutput = hlog;
    si.hStdError = hlog;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, &wcl[0], NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(hlog);
        job.log("cannot start " + argv[0]);
        return 127;
    }
    CloseHandle(hlog);
    while (WaitForSingleObject(pi.hProcess, 1000) == WAIT_TIMEOUT) {
        if (job.cancelled()) {
            TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, INFINITE);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            throw Cancelled();
        }
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
#else
    pid_t pid = fork();
    if (pid < 0) return 127;
    if (pid == 0) {
        int fd = open(job.log_path.c_str(), O_WRONLY | O_APPEND | O_CREAT, 0644);
        int nul = open("/dev/null", O_RDONLY);
        if (nul >= 0) dup2(nul, 0);
        if (fd >= 0) {
            dup2(fd, 1);
            dup2(fd, 2);
        }
        std::vector<char*> av;
        for (auto& a : argv) av.push_back(const_cast<char*>(a.c_str()));
        av.push_back(nullptr);
        execvp(av[0], av.data());
        dprintf(2, "cannot start %s\n", av[0]);
        _exit(127);
    }
    while (true) {
        int st = 0;
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) return WIFEXITED(st) ? WEXITSTATUS(st) : 128 + (WIFSIGNALED(st) ? WTERMSIG(st) : 0);
        if (job.cancelled()) {
            kill(pid, SIGKILL);
            waitpid(pid, &st, 0);
            throw Cancelled();
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
#endif
}

static bool wait_input(Job& job, const fs::path& p, long long size, double timeout)
{
    auto t0 = std::chrono::steady_clock::now();
    while (true) {
        std::error_code ec;
        if (fs::is_regular_file(p, ec) && (long long)fs::file_size(p, ec) == size) return true;
        double el = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (el > timeout || job.cancelled()) return false;
        std::this_thread::sleep_for(std::chrono::seconds(2));
    }
}

int main(int argc, char** argv)
{
    std::string data_root = getenv_s("DATA_ROOT"), job_id = getenv_s("JOB_ID"), spec_path;
    if (data_root.empty()) data_root = "/mnt/data";
    for (int i = 1; i + 1 < argc; i += 2) {
        std::string k = argv[i];
        if (k == "--data-root") data_root = argv[i + 1];
        else if (k == "--job") job_id = argv[i + 1];
        else if (k == "--spec") spec_path = argv[i + 1];
    }
    if (!std::regex_match(job_id, std::regex("[0-9a-f]{32}"))) {
        fprintf(stderr, "bad --job\n");
        return 2;
    }
    Job job(data_root, job_id);
    json info = read_json(job.dir / "job.json");
    std::string wd = getenv_s("WORK_DIR");
    fs::path work = wd.empty() ? fs::temp_directory_path() / ("lbb-" + job.id) : fs::path(wd);
    fs::path out = job.dir / "out";
    std::error_code ec;
    fs::create_directories(out, ec);
    fs::create_directories(work, ec);
    int rc = 0;
    try {
        json types = find_spec(spec_path, argv[0])["types"];
        std::string type = info["type"];
        if (!types.contains(type)) throw std::runtime_error("unknown job type: " + type);
        json spec = types[type];
        json steps = json::array();
        if (spec.contains("builtin")) steps.push_back({"(builtin)", spec["builtin"]});
        else if (spec.contains("steps")) steps = spec["steps"];
        job.set({{"state", "RUNNING"}, {"steps", steps.size()}, {"step", 0}, {"step_name", "waiting for input"}});
        job.log("job " + job.id + " type=" + type + " worker=" + WORKER);
        fs::path input = fs::path(data_root) / info["input"].get<std::string>();
        double wait = atof(getenv_s("INPUT_WAIT_SEC").empty() ? "900" : getenv_s("INPUT_WAIT_SEC").c_str());
        if (!wait_input(job, input, info["input_size"].get<long long>(), wait)) {
            if (job.cancelled()) throw Cancelled();
            throw std::runtime_error("input file did not appear: " + info["input"].get<std::string>());
        }
        json values = info.contains("params") && info["params"].is_object() ? info["params"] : json::object();
        values["input"] = input.string();
        values["out"] = out.string();
        values["work"] = work.string();
        values["job_id"] = job.id;
        for (size_t i = 0; i < steps.size(); i++) {
            if (job.cancelled()) throw Cancelled();
            const json& step = steps[i];
            if (step[0] == "(builtin)") {
                std::string b = step[1];
                job.set({{"step", i + 1}, {"step_name", b}});
                if (b == "probe") builtin_probe(job, input, out, info);
                else throw std::runtime_error("unknown builtin: " + b);
                continue;
            }
            std::vector<std::string> av;
            for (auto& s : step) av.push_back(expand(s.get<std::string>(), values));
            job.set({{"step", i + 1}, {"step_name", fs::path(av[0]).filename().string()}});
            int r = run_command(job, av);
            if (r != 0)
                throw std::runtime_error("step " + std::to_string(i + 1) + " (" + fs::path(av[0]).filename().string() +
                                         ") exited with " + std::to_string(r));
        }
        job.set({{"state", "SUCCEEDED"}, {"message", ""}});
        job.log("done");
    } catch (const Cancelled&) {
        job.set({{"state", "CANCELLED"}, {"message", "cancelled by user"}});
        job.log("cancelled");
        rc = 1;
    } catch (const std::exception& e) {
        job.set({{"state", "FAILED"}, {"message", e.what()}});
        job.log(std::string("failed: ") + e.what());
        rc = 1;
    }
    fs::remove_all(work, ec);
    return rc;
}
