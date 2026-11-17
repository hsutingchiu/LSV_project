#include "abc_converter.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

void usage() {
    std::cout << "Usage: circuit_to_aig CIRCUIT_1.v CIRCUIT_2.v [options]\n"
              << "  --out-dir DIR   Output directory (default: aig_output)\n"
              << "  --abc PATH      ABC executable (default: $ABC or abc in PATH)\n"
              << "  --help          Show this message\n"
              << "Writes circuit_1.aig/.aag, circuit_2.aig/.aag and ABC logs.\n";
}

}  // namespace

int main(int argc, char** argv) {
    try {
        std::vector<std::string> circuits;
        std::string output = "aig_output";
        const char* abc_environment = std::getenv("ABC");
        std::string abc = abc_environment ? abc_environment : "abc";
        for (int i = 1; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--help" || arg == "-h") {
                usage();
                return 0;
            }
            if (arg == "--out-dir" || arg == "--abc") {
                if (++i == argc || std::string(argv[i]).empty()) {
                    throw std::runtime_error("Missing value for " + arg);
                }
                (arg == "--out-dir" ? output : abc) = argv[i];
            } else if (arg.rfind("--", 0) == 0) {
                throw std::runtime_error("Unknown option: " + arg);
            } else {
                circuits.push_back(arg);
            }
        }
        if (circuits.size() != 2) {
            usage();
            throw std::runtime_error("Exactly two circuit files are required");
        }
        const auto results = lsv::convert_circuits(circuits[0], circuits[1], output, abc);
        for (std::size_t i = 0; i < results.size(); ++i) {
            const auto& result = results[i];
            std::cout << "Circuit " << i + 1 << ": PI=" << result.aig.inputs.size()
                      << " PO=" << result.aig.outputs.size()
                      << " AND=" << result.aig.gates.size()
                      << " variables=" << result.aig.max_variable << '\n'
                      << "  binary: " << result.binary_path.string() << '\n'
                      << "  ascii:  " << result.ascii_path.string() << '\n';
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "ERROR: " << error.what() << '\n';
        return 1;
    }
}
