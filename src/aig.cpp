#include "aig.hpp"

#include <fstream>
#include <iterator>
#include <limits>
#include <sstream>
#include <stdexcept>

namespace lsv {
namespace {

std::uint32_t number(const std::string& text) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) {
        throw std::runtime_error("Invalid unsigned integer in AIGER: " + text);
    }
    const auto value = std::stoull(text);
    if (value > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("AIGER integer exceeds 32-bit literal range");
    }
    return static_cast<std::uint32_t>(value);
}

std::string line(std::istream& stream) {
    std::string result;
    if (!std::getline(stream, result)) {
        throw std::runtime_error("Truncated AIGER file");
    }
    if (!result.empty() && result.back() == '\r') {
        result.pop_back();
    }
    return result;
}

// Binary AIGER 的 delta 使用 little-endian 7-bit varint。
std::uint32_t delta(std::istream& stream) {
    std::uint32_t value = 0;
    for (unsigned shift = 0; shift <= 28; shift += 7) {
        const auto byte = stream.get();
        if (byte == std::char_traits<char>::eof()) {
            throw std::runtime_error("Truncated binary AND gate");
        }
        if (shift == 28 && (byte & 0xf0) != 0) {
            throw std::runtime_error("Overflow in binary AIGER delta");
        }
        value |= static_cast<std::uint32_t>(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) {
            return value;
        }
    }
    throw std::runtime_error("Invalid binary AIGER delta");
}

}  // namespace

void Aig::validate() const {
    if (static_cast<std::uint64_t>(inputs.size()) + gates.size() != max_variable ||
        max_variable > std::numeric_limits<Literal>::max() / 2) {
        throw std::invalid_argument("AIG expects dense node ids: M = inputs + AND gates");
    }
    if ((!input_names.empty() && input_names.size() != inputs.size()) ||
        (!output_names.empty() && output_names.size() != outputs.size())) {
        throw std::invalid_argument("AIG port names and port literals have different lengths");
    }
    std::vector<bool> defined(static_cast<std::size_t>(max_variable) + 1, false);
    defined[0] = true;
    const auto define = [&](Literal literal) {
        const auto node = literal >> 1;
        if (literal == 0 || (literal & 1U) != 0 || node > max_variable || defined[node]) {
            throw std::invalid_argument("AIG contains an invalid or duplicate node definition");
        }
        defined[node] = true;
    };
    const auto require_defined = [&](Literal literal) {
        const auto node = literal >> 1;
        if (node > max_variable || !defined[node]) {
            throw std::invalid_argument("AIG contains an undefined or non-topological fanin/output");
        }
    };
    for (const auto input : inputs) define(input);
    for (const auto& gate : gates) {
        require_defined(gate.first);
        require_defined(gate.second);
        define(gate.output);
    }
    for (const auto output : outputs) require_defined(output);
}

Aig Aig::read_binary(const std::filesystem::path& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        throw std::runtime_error("Cannot read AIGER: " + path.string());
    }
    std::istringstream header(line(stream));
    std::string magic;
    header >> magic;
    if (magic != "aig") {
        throw std::runtime_error("Expected binary 'aig' header: " + path.string());
    }
    std::vector<std::uint32_t> fields;
    std::string token;
    while (header >> token) {
        fields.push_back(number(token));
    }
    if (fields.size() < 5 || fields.size() > 9) {
        throw std::runtime_error("Invalid AIGER header field count");
    }
    const auto maximum = fields[0];
    const auto input_count = fields[1];
    const auto latch_count = fields[2];
    const auto output_count = fields[3];
    const auto and_count = fields[4];
    if (latch_count != 0) {
        throw std::runtime_error("Sequential AIGER is unsupported: expected zero latches");
    }
    for (std::size_t i = 5; i < fields.size(); ++i) {
        if (fields[i] != 0) {
            throw std::runtime_error("AIGER property sections are unsupported");
        }
    }
    // Binary format 的 PI 與 AND id 連續排列；組合電路 M = I + A。
    if (maximum > std::numeric_limits<Literal>::max() / 2 ||
        static_cast<std::uint64_t>(input_count) + and_count != maximum) {
        throw std::runtime_error("Inconsistent binary AIGER variable counts");
    }
    // 每個 output 至少有 digit+newline，每個 AND 至少有兩個 delta bytes。
    // 先用檔案大小限制宣告數目，避免損壞 header 導致不合理的記憶體配置。
    if (2ULL * output_count + 2ULL * and_count > std::filesystem::file_size(path)) {
        throw std::runtime_error("AIGER counts exceed available file data");
    }
    Aig aig;
    aig.max_variable = maximum;
    aig.inputs.reserve(input_count);
    aig.outputs.reserve(output_count);
    aig.gates.reserve(and_count);
    for (std::uint32_t i = 0; i < input_count; ++i) {
        aig.inputs.push_back(2 * (i + 1));
    }
    for (std::uint32_t i = 0; i < output_count; ++i) {
        const auto literal = number(line(stream));
        if (literal / 2 > maximum) {
            throw std::runtime_error("Output literal exceeds AIGER maximum variable");
        }
        aig.outputs.push_back(literal);
    }
    for (std::uint32_t i = 0; i < and_count; ++i) {
        const Literal lhs = 2 * (input_count + i + 1);
        const auto first_delta = delta(stream);
        if (first_delta == 0 || first_delta > lhs) {
            throw std::runtime_error("Invalid first AND delta / non-topological AIG");
        }
        const Literal first = lhs - first_delta;
        const auto second_delta = delta(stream);
        if (second_delta > first) {
            throw std::runtime_error("Invalid second AND delta");
        }
        aig.gates.push_back({lhs, first, first - second_delta});
    }
    aig.input_names.resize(input_count);
    aig.output_names.resize(output_count);
    // AND data 沒有結尾換行；下一個 byte 已是 symbol table 的第一個字元。
    std::string symbol;
    while (std::getline(stream, symbol)) {
        if (!symbol.empty() && symbol.back() == '\r') {
            symbol.pop_back();
        }
        if (symbol == "c") {
            break;  // 之後是任意 comment bytes，ABC 的 module comment 可能含 NUL。
        }
        if (symbol.empty() || (symbol[0] != 'i' && symbol[0] != 'o')) {
            throw std::runtime_error("Invalid AIGER symbol line");
        }
        const auto separator = symbol.find(' ');
        if (separator == std::string::npos || separator + 1 == symbol.size()) {
            throw std::runtime_error("Invalid AIGER port symbol");
        }
        const auto index = number(symbol.substr(1, separator - 1));
        auto& names = symbol[0] == 'i' ? aig.input_names : aig.output_names;
        if (index >= names.size() || !names[index].empty()) {
            throw std::runtime_error("Duplicate or out-of-range AIGER symbol index");
        }
        names[index] = symbol.substr(separator + 1);
    }
    return aig;
}

void Aig::write_ascii(const std::filesystem::path& path) const {
    std::ofstream stream(path, std::ios::binary);
    if (!stream) {
        throw std::runtime_error("Cannot write ASCII AIGER: " + path.string());
    }
    stream << "aag " << max_variable << ' ' << inputs.size() << " 0 "
           << outputs.size() << ' ' << gates.size() << '\n';
    for (const auto input : inputs) {
        stream << input << '\n';
    }
    for (const auto output : outputs) {
        stream << output << '\n';
    }
    for (const auto& gate : gates) {
        stream << gate.output << ' ' << gate.first << ' ' << gate.second << '\n';
    }
    for (std::size_t i = 0; i < input_names.size(); ++i) {
        if (!input_names[i].empty()) {
            stream << 'i' << i << ' ' << input_names[i] << '\n';
        }
    }
    for (std::size_t i = 0; i < output_names.size(); ++i) {
        if (!output_names[i].empty()) {
            stream << 'o' << i << ' ' << output_names[i] << '\n';
        }
    }
    stream << "c\nGenerated by LSV circuit_to_aig; combinational AIG\n";
    stream.close();
    if (!stream) {
        throw std::runtime_error("Failed while writing ASCII AIGER: " + path.string());
    }
}

std::vector<bool> Aig::evaluate(const std::vector<bool>& input_values) const {
    if (input_values.size() != inputs.size()) {
        throw std::runtime_error("AIG simulation input count mismatch");
    }
    std::vector<bool> values(static_cast<std::size_t>(max_variable) + 1, false);
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        values[inputs[i] / 2] = input_values[i];
    }
    const auto read = [&values](Literal literal) {
        return values[literal / 2] != static_cast<bool>(literal & 1U);
    };
    for (const auto& gate : gates) {
        values[gate.output / 2] = read(gate.first) && read(gate.second);
    }
    std::vector<bool> result;
    result.reserve(outputs.size());
    for (const auto output : outputs) {
        result.push_back(read(output));
    }
    return result;
}

}  // namespace lsv
