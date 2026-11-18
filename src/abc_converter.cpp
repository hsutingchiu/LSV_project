#include "abc_converter.hpp"

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <sys/wait.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace lsv {
namespace fs = std::filesystem;
namespace {

class WorkDirectory {
public:
    WorkDirectory() {
        std::string pattern = (fs::temp_directory_path() / "lsv-aig-XXXXXX").string();
        std::vector<char> buffer(pattern.begin(), pattern.end());
        buffer.push_back('\0');
        const auto created = ::mkdtemp(buffer.data());
        if (created == nullptr) {
            throw std::runtime_error("Cannot create temporary ABC directory: " + std::string(std::strerror(errno)));
        }
        path = created;
    }

    ~WorkDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }

    WorkDirectory(const WorkDirectory&) = delete;
    WorkDirectory& operator=(const WorkDirectory&) = delete;
    fs::path path;
};

fs::path executable_path(const std::string& executable) {
    if (executable.empty()) {
        throw std::runtime_error("ABC executable cannot be empty");
    }
    // 在 chdir 到暫存目錄前解析 executable，讓相對路徑也可正常使用。
    if (executable.find('/') != std::string::npos) {
        const auto path = fs::absolute(executable);
        if (!fs::is_regular_file(path) || ::access(path.c_str(), X_OK) != 0) {
            throw std::runtime_error("ABC is not an executable file: " + path.string());
        }
        return path;
    }
    const char* raw_path = std::getenv("PATH");
    std::istringstream entries(raw_path ? raw_path : "");
    std::string entry;
    while (std::getline(entries, entry, ':')) {
        const auto path = fs::absolute(fs::path(entry.empty() ? "." : entry) / executable);
        if (fs::is_regular_file(path) && ::access(path.c_str(), X_OK) == 0) {
            return path;
        }
    }
    throw std::runtime_error("Cannot find ABC: " + executable + "; specify --abc /path/to/abc");
}

int run_abc(const fs::path& executable, const fs::path& directory, const std::string& script,
            const std::string& log_name) {
    const int log = ::open((directory / log_name).c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
    if (log < 0) {
        throw std::runtime_error("Cannot create ABC log");
    }
    const auto child = ::fork();
    if (child < 0) {
        ::close(log);
        throw std::runtime_error("Cannot fork ABC process");
    }
    if (child == 0) {
        if (::chdir(directory.c_str()) != 0 || ::dup2(log, STDOUT_FILENO) < 0 ||
            ::dup2(log, STDERR_FILENO) < 0) {
            ::_exit(126);
        }
        ::close(log);
        // 不使用 system()/shell。使用者路徑也不插入 ABC command 字串：
        // 原始 Verilog 先複製為固定檔名，避免空白、分號等造成 command injection。
        ::execl(executable.c_str(), executable.c_str(), "-s", "-f", script.c_str(),
                static_cast<char*>(nullptr));
        ::_exit(127);
    }
    ::close(log);
    int status = 0;
    while (::waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) {
            throw std::runtime_error("Cannot wait for ABC process");
        }
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
}

std::string log_tail(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        return "(ABC log unavailable)";
    }
    stream.seekg(0, std::ios::end);
    const auto size = stream.tellg();
    if (size > std::streamoff(3000)) {
        stream.seekg(size - std::streamoff(3000));
    } else {
        stream.seekg(0);
    }
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

}  // namespace

std::array<ConversionResult, 2> convert_circuits(
    const fs::path& circuit_1, const fs::path& circuit_2,
    const fs::path& output_directory, const std::string& abc_executable, bool keep_artifacts) {
    const std::array<fs::path, 2> sources = {fs::absolute(circuit_1), fs::absolute(circuit_2)};
    for (const auto& source : sources) {
        if (!fs::is_regular_file(source)) {
            throw std::runtime_error("Circuit is not a regular file: " + source.string());
        }
    }
    const auto executable = executable_path(abc_executable);
    const auto output = fs::absolute(output_directory);
    if (keep_artifacts) fs::create_directories(output);
    // 保護來源檔，即使使用者把來源放在輸出目錄，或誤用相同檔名。
    if (keep_artifacts) for (const auto& source : sources) {
        for (const auto& stem : {"circuit_1", "circuit_2"}) {
            for (const auto& suffix : {".aig", ".aag", ".abc.log"}) {
                const auto target = output / (std::string(stem) + suffix);
                if (fs::exists(target) && fs::equivalent(source, target)) {
                    throw std::runtime_error("Output would overwrite an input circuit: " + target.string());
                }
            }
        }
    }
    WorkDirectory work;
    std::array<ConversionResult, 2> results;
    for (std::size_t i = 0; i < sources.size(); ++i) {
        const auto stem = "circuit_" + std::to_string(i + 1);
        fs::copy_file(sources[i], work.path / (stem + ".v"));
        const auto script_name = stem + ".abc";
        {
            std::ofstream script(work.path / script_name);
            // strash 將各 primitive 分解為 AND + complemented edges，並做
            // structural hashing。保留所有 PI/PO，不執行會刪除介面的 cleanup。
            script << "read_verilog " << stem << ".v\n"
                   << "strash\n"
                   << "write_aiger -s " << stem << ".aig\n";
            script.close();
            if (!script) {
                throw std::runtime_error("Cannot write ABC script");
            }
        }
        const auto log_name = stem + ".abc.log";
        const int status = run_abc(executable, work.path, script_name, log_name);
        if (keep_artifacts) fs::copy_file(work.path / log_name, output / log_name, fs::copy_options::overwrite_existing);
        // 部分 ABC command 失敗時 process 仍回傳 0，所以也要檢查產物。
        const auto binary = work.path / (stem + ".aig");
        if (status != 0 || !fs::is_regular_file(binary)) {
            throw std::runtime_error("ABC conversion failed for " + sources[i].string() +
                                     " (exit " + std::to_string(status) + ")." +
                                     (keep_artifacts ? " See " + (output / log_name).string() : "") +
                                     "\n" + log_tail(work.path / log_name));
        }
        auto aig = Aig::read_binary(binary);
        // write_aiger -s 應保存每個 PI/PO 名稱；缺少名稱會使後續 matching 不可靠。
        for (const auto* names : {&aig.input_names, &aig.output_names}) {
            for (const auto& name : *names) {
                if (name.empty()) {
                    throw std::runtime_error("ABC output is missing a PI/PO name: " + sources[i].string());
                }
            }
        }
        const auto ascii = work.path / (stem + ".aag");
        if (keep_artifacts) aig.write_ascii(ascii);
        results[i] = {keep_artifacts ? output / binary.filename() : fs::path{},
                      keep_artifacts ? output / ascii.filename() : fs::path{}, std::move(aig)};
    }
    // 兩份都成功後才覆寫 AIG 產物，避免第二份失敗時發布第一份新 graph。
    if (keep_artifacts) for (const auto& result : results) {
        fs::copy_file(work.path / result.binary_path.filename(), result.binary_path,
                      fs::copy_options::overwrite_existing);
        fs::copy_file(work.path / result.ascii_path.filename(), result.ascii_path,
                      fs::copy_options::overwrite_existing);
    }
    return results;
}

}  // namespace lsv
