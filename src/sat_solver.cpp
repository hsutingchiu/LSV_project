#include "sat.hpp"

#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <stdexcept>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace lsv::sat {
namespace fs = std::filesystem;
namespace {

fs::path executable_path(const std::string& name) {
    const auto usable = [](const fs::path& p) { return fs::is_regular_file(p) && ::access(p.c_str(), X_OK) == 0; };
    if (name.find('/') != std::string::npos) {
        const auto path = fs::absolute(name);
        if (usable(path)) return path;
    } else if (!name.empty()) {
        const char* env = std::getenv("PATH");
        const std::string paths = env ? env : "";
        std::size_t begin = 0;
        while (true) {
            const auto end = paths.find(':', begin);
            const auto dir = paths.substr(begin, end - begin);
            const auto path = fs::absolute(fs::path(dir.empty() ? "." : dir) / name);
            if (usable(path)) return path;
            if (end == std::string::npos) break;
            begin = end + 1;
        }
    }
    throw std::runtime_error("Cannot execute MiniSAT: " + name + "; specify --minisat PATH");
}

// 直接 fork/exec，不經 shell；timeout 終止並回收真正的 MiniSAT process。
std::pair<int, bool> run(const fs::path& executable, const Result& result, double seconds) {
    const int log = ::open(result.log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (log < 0) throw std::runtime_error("Cannot create MiniSAT log");
    const auto child = ::fork();
    if (child < 0) { ::close(log); throw std::runtime_error("Cannot fork MiniSAT"); }
    if (child == 0) {
        if (::dup2(log, STDOUT_FILENO) < 0 || ::dup2(log, STDERR_FILENO) < 0) ::_exit(126);
        ::close(log);
        ::execl(executable.c_str(), executable.c_str(), "-verb=0", result.formula_path.c_str(),
                result.model_path.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(log);
    int status = 0;
    const auto start = std::chrono::steady_clock::now();
    while (true) {
        const auto waited = ::waitpid(child, &status, WNOHANG);
        if (waited == child) return {WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status), false};
        if (waited < 0 && errno != EINTR) throw std::runtime_error("Cannot wait for MiniSAT");
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() >= seconds) {
            ::kill(child, SIGTERM);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            auto reaped = ::waitpid(child, &status, WNOHANG);
            if (reaped == 0 || (reaped < 0 && errno == EINTR)) {
                ::kill(child, SIGKILL);
                do { reaped = ::waitpid(child, &status, 0); } while (reaped < 0 && errno == EINTR);
            }
            if (reaped != child) throw std::runtime_error("Cannot reap timed-out MiniSAT");
            return {0, true};
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
}

}  // namespace

MiniSatSolver::MiniSatSolver(std::string executable) : executable_(std::move(executable)) {}

Result MiniSatSolver::solve(const maxsat::Formula& formula, const maxsat::SolveOptions& options) const {
    if (!formula.soft_clauses().empty()) throw std::invalid_argument("SAT solver accepts hard clauses only");
    if (!std::isfinite(options.timeout_seconds) || options.timeout_seconds <= 0) {
        throw std::invalid_argument("SAT timeout must be finite and positive");
    }
    const auto executable = executable_path(executable_);
    fs::create_directories(options.artifact_directory);
    auto pattern = (fs::absolute(options.artifact_directory) / "sat-XXXXXX").string();
    std::vector<char> buffer(pattern.begin(), pattern.end());
    buffer.push_back('\0');
    const auto created = ::mkdtemp(buffer.data());
    if (!created) throw std::runtime_error("Cannot create SAT run directory");
    Result result;
    result.formula_path = fs::path(created) / "problem.cnf";
    result.log_path = fs::path(created) / "solver.log";
    result.model_path = fs::path(created) / "model.txt";
    formula.write_cnf(result.formula_path);
    const auto process = run(executable, result, options.timeout_seconds);
    if (process.second) {
        result.timed_out = true;
        return result;  // UNKNOWN；被中斷的輸出不能當成 UNSAT 證明。
    }
    std::ifstream stream(result.model_path);
    std::string status;
    if (!(stream >> status) || (process.first != 10 && process.first != 20)) {
        throw std::runtime_error("MiniSAT failed or omitted its result; see " + result.log_path.string());
    }
    if (status == "UNSAT" && process.first == 20) {
        std::string extra;
        if (stream >> extra) throw std::runtime_error("Unexpected data after MiniSAT UNSAT result");
        result.status = Status::Unsatisfiable;
        return result;
    }
    if (status != "SAT" || process.first != 10) throw std::runtime_error("MiniSAT status/exit code mismatch");
    result.model.assign(static_cast<std::size_t>(formula.variable_count()) + 1, -1);
    std::string token;
    bool terminated = false;
    while (stream >> token) {
        const bool negative = token[0] == '-';
        const auto digits = negative ? token.substr(1) : token;
        if (terminated || digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) {
            throw std::runtime_error("Malformed MiniSAT model");
        }
        const auto id = std::stoull(digits);
        if (id == 0) { terminated = true; continue; }
        if (id > static_cast<std::size_t>(formula.variable_count())) throw std::runtime_error("MiniSAT model id out of range");
        const std::int8_t value = negative ? 0 : 1;
        if (result.model[id] != -1 && result.model[id] != value) throw std::runtime_error("Conflicting MiniSAT model");
        result.model[id] = value;
    }
    if (!terminated) throw std::runtime_error("MiniSAT model is missing its terminator");
    // MiniSAT 可能省略未出現在 clauses 的變數；補 false 後必須通過完整 hard CNF。
    for (auto& value : result.model) if (value == -1) value = 0;
    formula.evaluate(result.model);
    result.status = Status::Satisfiable;
    return result;
}

}  // namespace lsv::sat
