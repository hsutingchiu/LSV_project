#include "contest_input.hpp"

#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>

namespace lsv {
namespace {

std::string trim(const std::string& text) {
    const auto begin = text.find_first_not_of(" \t\r\n");
    return begin == std::string::npos ? "" : text.substr(begin, text.find_last_not_of(" \t\r\n") - begin + 1);
}

std::size_t count(std::istream& stream, const char* kind) {
    std::string token;
    if (!(stream >> token) || token.find_first_not_of("0123456789") != std::string::npos) {
        throw std::runtime_error(std::string("Invalid/missing ") + kind + " in contest input");
    }
    const auto value = std::stoull(token);
    if (value > static_cast<unsigned>(std::numeric_limits<int>::max())) throw std::runtime_error("Contest input count out of range");
    return static_cast<std::size_t>(value);
}

}  // namespace

std::array<std::filesystem::path, 2> read_contest_input(const std::filesystem::path& input) {
    std::ifstream stream(input);
    if (!stream) throw std::runtime_error("Cannot read contest input: " + input.string());
    std::array<std::filesystem::path, 2> circuits;
    const auto parent = std::filesystem::absolute(input).parent_path();
    for (std::size_t circuit = 0; circuit < 2; ++circuit) {
        std::string line;
        while (std::getline(stream, line)) {
            // 接受 Windows CRLF 與第一行的 UTF-8 BOM。
            if (circuit == 0 && line.compare(0, 3, "\xef\xbb\xbf") == 0) line.erase(0, 3);
            line = trim(line);
            if (!line.empty()) break;
        }
        if (line.empty()) throw std::runtime_error("Missing circuit path in contest input");
        if (line.front() == '"') {
            std::istringstream quoted(line);
            std::string extra, path;
            if (!(quoted >> std::quoted(path)) || (quoted >> extra)) throw std::runtime_error("Invalid quoted circuit path");
            line = path;
        }
        if (line.empty()) throw std::runtime_error("Empty circuit path in contest input");
        auto path = std::filesystem::path(line);
        circuits[circuit] = (path.is_absolute() ? path : parent / path).lexically_normal();
        if (!std::filesystem::is_regular_file(circuits[circuit])) {
            throw std::runtime_error("Circuit from contest input is not a regular file: " + circuits[circuit].string());
        }
        const auto buses = count(stream, "bus count");
        for (std::size_t bus = 0; bus < buses; ++bus) {
            const auto ports = count(stream, "bus width");
            if (ports == 0) throw std::runtime_error("Bus width must be positive");
            // 只消耗各 bus 的 port names，暫不保存、檢查其方向或建立 bus constraints。
            for (std::size_t port = 0; port < ports; ++port) {
                std::string name;
                if (!(stream >> name)) throw std::runtime_error("Truncated bus in contest input");
            }
        }
        line.clear();
        std::getline(stream, line);
        if (!trim(line).empty()) throw std::runtime_error("Unexpected data after bus section");
    }
    std::string extra;
    if (stream >> extra) throw std::runtime_error("Unexpected trailing data in contest input");
    return circuits;
}

}  // namespace lsv
