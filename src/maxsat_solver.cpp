#include "maxsat.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdlib>
#include <fcntl.h>
#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <utility>

namespace lsv::maxsat {
namespace fs = std::filesystem;
namespace {

fs::path resolve_executable(const std::string& name) {
    if (name.empty()) {
        throw std::runtime_error("MaxSAT executable cannot be empty");
    }
    const auto usable = [](const fs::path& path) {
        return fs::is_regular_file(path) && ::access(path.c_str(), X_OK) == 0;
    };
    if (name.find('/') != std::string::npos) {
        const auto path = fs::absolute(name);
        if (usable(path)) {
            return path;
        }
    } else {
        const char* environment = std::getenv("PATH");
        const std::string paths = environment ? environment : "";
        std::size_t start = 0;
        while (true) {
            const auto end = paths.find(':', start);
            const auto directory = paths.substr(start, end - start);
            const auto path = fs::absolute(fs::path(directory.empty() ? "." : directory) / name);
            if (usable(path)) {
                return path;
            }
            if (end == std::string::npos) {
                break;
            }
            start = end + 1;
        }
    }
    throw std::runtime_error("Cannot execute MaxSAT solver: " + name +
                             "; run bash tools/install_maxsat.sh or specify --solver PATH");
}

fs::path run_directory(const fs::path& parent) {
    fs::create_directories(parent);
    auto pattern = (fs::absolute(parent) / "run-XXXXXX").string();
    std::vector<char> buffer(pattern.begin(), pattern.end());
    buffer.push_back('\0');
    const auto result = ::mkdtemp(buffer.data());
    if (result == nullptr) {
        throw std::runtime_error("Cannot create MaxSAT run directory");
    }
    return result;
}

struct ProcessResult {
    int exit_code;
    bool timed_out;
};

ProcessResult run(const fs::path& executable, const fs::path& formula,
                  const fs::path& log_path, double timeout_seconds) {
    const int log = ::open(log_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (log < 0) {
        throw std::runtime_error("Cannot create MaxSAT solver log");
    }
    const auto child = ::fork();
    if (child < 0) {
        ::close(log);
        throw std::runtime_error("Cannot fork MaxSAT process");
    }
    if (child == 0) {
        if (::dup2(log, STDOUT_FILENO) < 0 || ::dup2(log, STDERR_FILENO) < 0) {
            ::_exit(126);
        }
        ::close(log);
        // 指定 OLL（支援 weighted / unweighted），強制輸出 model。
        // exec 不經 shell：路徑中有空白、分號等也不會變成 command。
        ::execl(executable.c_str(), executable.c_str(), "-algorithm=4", "-no-bmo",
                "-verbosity=0", "-print-model", formula.c_str(), static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(log);
    const auto start = std::chrono::steady_clock::now();
    int status = 0;
    bool timed_out = false;
    while (true) {
        const auto waited = ::waitpid(child, &status, WNOHANG);
        if (waited == child) {
            break;
        }
        if (waited < 0 && errno != EINTR) {
            throw std::runtime_error("Cannot wait for MaxSAT process");
        }
        const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        if (elapsed >= timeout_seconds) {
            timed_out = true;
            // 直接 exec 的 child 就是真正 solver；先 TERM，再限時 KILL，並 wait 回收。
            ::kill(child, SIGTERM);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            auto reaped = ::waitpid(child, &status, WNOHANG);
            if (reaped == 0 || (reaped < 0 && errno == EINTR)) {
                ::kill(child, SIGKILL);
                do {
                    reaped = ::waitpid(child, &status, 0);
                } while (reaped < 0 && errno == EINTR);
            }
            if (reaped != child) {
                throw std::runtime_error("Cannot reap timed-out MaxSAT process");
            }
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return {WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status), timed_out};
}

void parse_result(const Formula& formula, Result& result) {
    std::ifstream stream(result.log_path);
    if (!stream) {
        throw std::runtime_error("Cannot read MaxSAT log");
    }
    std::optional<Status> reported;
    std::optional<Weight> objective;
    Model model(static_cast<std::size_t>(formula.variable_count()) + 1, -1);
    bool has_model = false;
    std::string raw;
    while (std::getline(stream, raw)) {
        if (result.timed_out && stream.eof()) {
            break;  // timeout 可能截斷最後一行，不能把不完整的 v line 當成 model。
        }
        std::istringstream line(raw);
        std::string prefix;
        if (!(line >> prefix)) {
            continue;
        }
        if (prefix == "s") {
            std::string first, second, extra;
            line >> first;
            if (first == "OPTIMUM" && (line >> second) && second == "FOUND" && !(line >> extra)) {
                reported = Status::Optimal;
            } else if (first == "SATISFIABLE" && !(line >> extra)) {
                reported = Status::Feasible;
            } else if (first == "UNSATISFIABLE" && !(line >> extra)) {
                reported = Status::Unsatisfiable;
            } else if (first == "UNKNOWN" && !(line >> extra)) {
                reported = Status::Unknown;
            } else {
                throw std::runtime_error("Unsupported MaxSAT status line: " + raw);
            }
        } else if (prefix == "o") {
            std::string value, extra;
            if (!(line >> value) || value.find_first_not_of("0123456789") != std::string::npos ||
                (line >> extra)) {
                throw std::runtime_error("Invalid MaxSAT objective line");
            }
            objective = std::stoull(value);
            // 若 solver 回報另一個 incumbent，新的一組 v lines 屬於該 incumbent。
            std::fill(model.begin(), model.end(), -1);
            has_model = false;
        } else if (prefix == "v") {
            has_model = true;
            std::string token;
            while (line >> token) {
                const bool negative = token[0] == '-';
                const auto digits = negative ? token.substr(1) : token;
                if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) {
                    throw std::runtime_error("Invalid MaxSAT model literal");
                }
                const auto variable = std::stoull(digits);
                if (variable > static_cast<std::uint64_t>(std::numeric_limits<int>::max())) {
                    throw std::runtime_error("MaxSAT model literal out of range");
                }
                if (variable == 0 || variable > static_cast<std::uint64_t>(formula.variable_count())) {
                    continue;  // optional terminator / solver 內部 auxiliary variables。
                }
                const std::int8_t value = negative ? 0 : 1;
                if (model[variable] != -1 && model[variable] != value) {
                    throw std::runtime_error("Conflicting MaxSAT model assignments");
                }
                model[variable] = value;
            }
        }
    }
    const int code = result.solver_exit_code;
    if (!result.timed_out) {
        if (code != 0 && code != 10 && code != 20 && code != 30 && code != 40) {
            throw std::runtime_error("MaxSAT solver failed (exit " + std::to_string(code) +
                                     "); see " + result.log_path.string());
        }
        if (!reported || (code == 30 && reported != Status::Optimal) ||
            (code == 20 && reported != Status::Unsatisfiable) ||
            (code == 10 && reported != Status::Feasible) ||
            (code == 40 && reported != Status::Unknown) ||
            (reported == Status::Optimal && code != 0 && code != 30) ||
            (reported == Status::Unsatisfiable && code != 0 && code != 20)) {
            throw std::runtime_error("MaxSAT status missing or contradicting process exit code; see " +
                                     result.log_path.string());
        }
    }
    if (!result.timed_out && reported == Status::Unsatisfiable) {
        if (has_model) {
            throw std::runtime_error("UNSAT result unexpectedly includes a model");
        }
        result.status = Status::Unsatisfiable;
        return;
    }
    if (has_model) {
        // 未使用變數可能不出現在 solver model；先補 false，接著檢查整份公式。
        for (auto& value : model) {
            if (value == -1) {
                value = 0;
            }
        }
        Weight recomputed = 0;
        try {
            recomputed = formula.evaluate(model);
            if (!objective || recomputed != *objective) {
                throw std::runtime_error("Model cost differs from solver objective");
            }
        } catch (const std::exception& error) {
            if (result.timed_out) {
                result.status = Status::Unknown;
                return;  // 部分 model 尚未寫完，不是可行解，也不表示 UNSAT。
            }
            throw std::runtime_error(std::string("Invalid MaxSAT model: ") + error.what() +
                                     "; see " + result.log_path.string());
        }
        result.model = std::move(model);
        result.cost = recomputed;
        result.status = !result.timed_out && reported == Status::Optimal ? Status::Optimal : Status::Feasible;
    } else {
        if (!result.timed_out && (reported == Status::Optimal || reported == Status::Feasible)) {
            throw std::runtime_error("MaxSAT solver reported a solution without a model");
        }
        result.status = Status::Unknown;
    }
}

}  // namespace

OpenWboSolver::OpenWboSolver(std::string executable) : executable_(std::move(executable)) {}

Result OpenWboSolver::solve(const Formula& formula, const SolveOptions& options) const {
    if (!std::isfinite(options.timeout_seconds) || options.timeout_seconds <= 0) {
        throw std::invalid_argument("MaxSAT timeout must be finite and positive");
    }
    const auto executable = resolve_executable(executable_);
    const auto directory = run_directory(options.artifact_directory);
    Result result;
    result.formula_path = directory / "problem.wcnf";
    result.log_path = directory / "solver.log";
    formula.write_wcnf(result.formula_path);
    const auto started = std::chrono::steady_clock::now();

    bool has_literal = false;
    bool empty_hard = false;
    for (const auto& clause : formula.hard_clauses()) {
        has_literal |= !clause.empty();
        empty_hard |= clause.empty();
    }
    for (const auto& clause : formula.soft_clauses()) {
        has_literal |= !clause.literals.empty();
    }
    if (empty_hard || !has_literal) {
        // 空公式及只有常量 clause 的公式可直接判定；亦避免上游在 0-variable
        // model 上的 assert。這是通用 MaxSAT 邊界處理，不是 matching constraint。
        std::ofstream log(result.log_path);
        if (!log) {
            throw std::runtime_error("Cannot write trivial MaxSAT log");
        }
        if (empty_hard) {
            result.status = Status::Unsatisfiable;
            log << "c Empty hard clause\ns UNSATISFIABLE\n";
        } else {
            result.status = Status::Optimal;
            result.model.assign(static_cast<std::size_t>(formula.variable_count()) + 1, 0);
            result.cost = formula.evaluate(result.model);
            log << "c Trivial formula solved by C++ adapter\no " << *result.cost << "\ns OPTIMUM FOUND\n";
        }
    } else {
        const auto process = run(executable, result.formula_path, result.log_path, options.timeout_seconds);
        result.solver_exit_code = process.exit_code;
        result.timed_out = process.timed_out;
        parse_result(formula, result);
    }
    result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    return result;
}

}  // namespace lsv::maxsat
