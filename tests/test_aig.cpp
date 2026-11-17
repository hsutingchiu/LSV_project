#include "abc_converter.hpp"

#include <array>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

void require(bool condition, const std::string& message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void write(const fs::path& path, const std::string& content) {
    std::ofstream stream(path, std::ios::binary);
    stream.write(content.data(), static_cast<std::streamsize>(content.size()));
    require(static_cast<bool>(stream), "Cannot write test fixture");
}

std::string read(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    require(static_cast<bool>(stream), "Cannot read test output");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

template <class Function>
void expect_failure(Function function, const std::string& message) {
    bool failed = false;
    try {
        function();
    } catch (const std::exception&) {
        failed = true;
    }
    require(failed, message);
}

struct TemporaryDirectory {
    TemporaryDirectory() {
        auto pattern = (fs::temp_directory_path() / "lsv-aig-test-XXXXXX").string();
        std::vector<char> buffer(pattern.begin(), pattern.end());
        buffer.push_back('\0');
        const auto created = ::mkdtemp(buffer.data());
        require(created != nullptr, "Cannot create test directory");
        path = created;
    }
    ~TemporaryDirectory() {
        std::error_code ignored;
        fs::remove_all(path, ignored);
    }
    fs::path path;
};

// 用 ABC CEC 的另一條驗證流程交叉檢查 Verilog -> binary AIGER。
// 名稱匹配保留預設值，避免 port 順序不同時錯把不同訊號比較在一起。
void check_cec(const fs::path& abc, const fs::path& original, const fs::path& aig,
               const fs::path& work) {
    fs::create_directories(work);
    fs::copy_file(original, work / "original.v", fs::copy_options::overwrite_existing);
    fs::copy_file(aig, work / "converted.aig", fs::copy_options::overwrite_existing);
    write(work / "check.abc", "read_verilog original.v\nstrash\ncec -T 20 converted.aig\n");
    // fork 前 flush，避免子程序的 freopen 再次輸出父程序尚未送出的測試訊息。
    std::cout.flush();
    std::cerr.flush();
    const auto child = ::fork();
    require(child >= 0, "Cannot fork ABC CEC");
    if (child == 0) {
        if (::chdir(work.c_str()) != 0) {
            ::_exit(126);
        }
        if (!std::freopen("cec.log", "w", stdout) || !std::freopen("cec.log", "a", stderr)) {
            ::_exit(126);
        }
        ::execl(abc.c_str(), abc.c_str(), "-s", "-f", "check.abc", static_cast<char*>(nullptr));
        ::_exit(127);
    }
    int status = 0;
    while (::waitpid(child, &status, 0) < 0) {
        require(errno == EINTR, "waitpid failed for ABC CEC");
    }
    const auto log = read(work / "cec.log");
    require(WIFEXITED(status) && WEXITSTATUS(status) == 0 &&
            log.find("Networks are equivalent") != std::string::npos,
            "CEC did not prove equivalence for " + original.string() + ":\n" + log);
}

std::map<std::string, bool> simulate(const lsv::Aig& aig, bool a, bool b, bool unused) {
    const std::map<std::string, bool> pi = {{"a", a}, {"b", b}, {"unused", unused}};
    std::vector<bool> inputs;
    for (const auto& name : aig.input_names) {
        inputs.push_back(pi.at(name));
    }
    const auto values = aig.evaluate(inputs);
    std::map<std::string, bool> outputs;
    for (std::size_t i = 0; i < values.size(); ++i) {
        outputs.emplace(aig.output_names[i], values[i]);
    }
    return outputs;
}

void test_primitives(const fs::path& abc, const fs::path& work) {
    // 檔名刻意包含空白、分號及引號，確認路徑沒有被當成 shell/ABC commands。
    const auto first = work / "primitives ; 'source'.v";
    const auto second = work / "constants source.v";
    write(first, R"(
module top(a,b,unused,p_and,p_or,p_nand,p_nor,p_xor,p_xnor,p_not,p_buf,p_mix);
input a,b,unused;
output p_and,p_or,p_nand,p_nor,p_xor,p_xnor,p_not,p_buf,p_mix;
wire t;
or g8(p_mix,t,1'b0);
and g0(p_and,a,b);
or g1(p_or,a,b);
nand g2(p_nand,a,b);
nor g3(p_nor,a,b);
xor g4(p_xor,a,b);
xnor g5(p_xnor,a,b);
not g6(p_not,a);
buf g7(p_buf,b);
and g9(t,a,1'b1);
endmodule
)");
    write(second, R"(
module top(a,b,unused,zero,one,inverted,copy,alias);
input a,b,unused;
output zero,one,inverted,copy,alias;
buf g0(zero,1'b0);
buf g1(one,1'b1);
not g2(inverted,a);
buf g3(copy,a);
buf g4(alias,a);
endmodule
)");
    const auto results = lsv::convert_circuits(first, second, work / "output ; spaces", abc.string());
    require(results[0].aig.inputs.size() == 3 && results[1].aig.inputs.size() == 3,
            "strash must retain unused primary inputs");
    require(results[1].aig.gates.empty(), "Buffers, NOTs and constants should not require AND nodes");
    for (int bits = 0; bits < 8; ++bits) {
        const bool a = (bits & 1) != 0;
        const bool b = (bits & 2) != 0;
        const bool unused = (bits & 4) != 0;
        const auto first_values = simulate(results[0].aig, a, b, unused);
        const std::map<std::string, bool> expected = {
            {"p_and", a && b}, {"p_or", a || b}, {"p_nand", !(a && b)},
            {"p_nor", !(a || b)}, {"p_xor", a != b}, {"p_xnor", a == b},
            {"p_not", !a}, {"p_buf", b}, {"p_mix", a}};
        require(first_values == expected, "Primitive truth table mismatch");
        const std::map<std::string, bool> constants = {
            {"zero", false}, {"one", true}, {"inverted", !a}, {"copy", a}, {"alias", a}};
        require(simulate(results[1].aig, a, b, unused) == constants, "Constant/alias truth table mismatch");
    }
    check_cec(abc, first, results[0].binary_path, work / "cec1");
    check_cec(abc, second, results[1].binary_path, work / "cec2");
    for (const auto& result : results) {
        const auto ascii = read(result.ascii_path);
        require(ascii.rfind("aag ", 0) == 0, "Missing ASCII AIGER header");
        require(ascii.find("i2 unused\n") != std::string::npos, "Missing unused PI symbol in ASCII output");
        expect_failure([&] { result.aig.evaluate({}); }, "Wrong simulation input count should fail");
    }
    // 第二份電路失敗時，不發布第一份新的 AIG。
    const auto before = read(results[0].binary_path);
    write(second, "this is not Verilog\n");
    expect_failure([&] { lsv::convert_circuits(first, second, work / "output ; spaces", abc.string()); },
                   "Invalid second circuit must fail");
    require(read(results[0].binary_path) == before, "Partial conversion overwrote existing graph");
    expect_failure([&] { lsv::convert_circuits(first, work / "missing.v", work / "none", abc.string()); },
                   "Missing source must fail");
    expect_failure([&] { lsv::convert_circuits(first, first, work / "none", "/missing/abc"); },
                   "Missing ABC must fail");
    std::cout << "[PASS] primitives, constants, port names, paths, failure handling\n";
}

void test_reader(const fs::path& work) {
    const auto file = work / "bad.aig";
    const std::vector<std::string> malformed = {
        "aag 0 0 0 0 0\n", "aig 1 0 1 0 0\n", "aig 1 1 0 1 0\n9\n",
        "aig 3 1 0 0 1\n", "aig 1 0 0 0 1\n", "aig 0 0 0 0 0 1\n",
        "aig 1 1 0 0 0\ni2 invalid\n", "aig 1 1 0 0 0\ni0 x\ni0 y\n",
        std::string("aig 1 0 0 0 1\n") + char(0) + char(0),
        std::string("aig 1 0 0 0 1\n") + char(3) + char(0),
    };
    for (const auto& bytes : malformed) {
        write(file, bytes);
        expect_failure([&] { lsv::Aig::read_binary(file); }, "Malformed AIGER was accepted");
    }
    write(file, "aig 0 0 0 2 0\n0\n1\no0 zero\no1 one\nc\ncomment\n");
    require(lsv::Aig::read_binary(file).evaluate({}) == std::vector<bool>({false, true}),
            "Constant-only AIGER failed");
    std::cout << "[PASS] binary AIGER reader validation\n";
}

void test_benchmarks(const fs::path& abc, const fs::path& root, const fs::path& work) {
    unsigned pairs = 0;
    for (const auto& collection : {root / "ProblemA_testcase", root / "ProblemA_hidden"}) {
        if (!fs::is_directory(collection)) {
            continue;
        }
        for (const auto& entry : fs::recursive_directory_iterator(collection)) {
            if (entry.path().filename() != "circuit_1.v") {
                continue;
            }
            const auto first = entry.path();
            const auto second = first.parent_path() / "circuit_2.v";
            const auto directory = work / first.parent_path().filename();
            const auto results = lsv::convert_circuits(first, second, directory, abc.string());
            check_cec(abc, first, results[0].binary_path, directory / "cec1");
            check_cec(abc, second, results[1].binary_path, directory / "cec2");
            ++pairs;
            std::cout << "[PASS] " << first.parent_path().filename().string()
                      << " both circuits converted and CEC equivalent" << std::endl;
        }
    }
    require(pairs != 0, "No benchmark pairs found; pass the project root as second argument");
    std::cout << "[PASS] " << pairs << " benchmark pairs (" << pairs * 2 << " circuits)\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        require(argc == 3, "Usage: test_aig /absolute/path/to/abc PROJECT_ROOT");
        // 測試子程序要在各自的暫存目錄執行，ABC 路徑必須先轉為絕對路徑。
        fs::path abc = argv[1];
        if (abc.string().find('/') == std::string::npos) {
            const char* environment = std::getenv("PATH");
            std::string entries = environment ? environment : "";
            std::size_t start = 0;
            while (true) {
                const auto end = entries.find(':', start);
                const auto directory = entries.substr(start, end - start);
                const auto candidate = fs::path(directory.empty() ? "." : directory) / abc;
                if (fs::is_regular_file(candidate) && ::access(candidate.c_str(), X_OK) == 0) {
                    abc = candidate;
                    break;
                }
                require(end != std::string::npos, "Cannot find ABC in PATH; use an absolute path");
                start = end + 1;
            }
        }
        abc = fs::absolute(abc);
        const auto root = fs::absolute(argv[2]);
        TemporaryDirectory work;
        test_reader(work.path);
        test_primitives(abc, work.path);
        test_benchmarks(abc, root, work.path);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "[FAIL] " << error.what() << '\n';
        return 1;
    }
}
