#include "maxsat.hpp"

#include <fstream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace lsv::maxsat {
namespace {

// Open-WBO 的 parser / cost printing 使用 signed 64-bit；另保留 top 的 +1。
constexpr Weight max_total_weight = static_cast<Weight>(std::numeric_limits<std::int64_t>::max()) - 1;
constexpr Variable max_variables = std::numeric_limits<int>::max() / 2;

Weight unsigned_number(const std::string& text) {
    if (text.empty() || text.find_first_not_of("0123456789") != std::string::npos) {
        throw std::runtime_error("Invalid WCNF unsigned integer: " + text);
    }
    return std::stoull(text);
}

bool satisfied(const Clause& clause, const Model& model) {
    for (const auto literal : clause) {
        const auto variable = literal < 0 ? -literal : literal;
        if ((model[variable] == 1) == (literal > 0)) {
            return true;
        }
    }
    return false;  // 空 clause 永遠為 false。
}

}  // namespace

Variable Formula::new_variable() {
    if (variables_ >= max_variables) {
        throw std::overflow_error("Too many MaxSAT variables for the solver literal encoding");
    }
    return ++variables_;
}

void Formula::validate(const Clause& clause) const {
    for (const auto literal : clause) {
        if (literal == 0 || literal == std::numeric_limits<Literal>::min()) {
            throw std::invalid_argument("MaxSAT literals must be nonzero signed variable ids");
        }
        const auto variable = literal < 0 ? -literal : literal;
        if (variable > variables_) {
            throw std::invalid_argument("MaxSAT clause references an unallocated variable");
        }
    }
    if (hard_.size() + soft_.size() >= static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::overflow_error("Too many MaxSAT clauses");
    }
}

void Formula::add_hard_clause(Clause clause) {
    validate(clause);
    hard_.push_back(std::move(clause));
}

void Formula::add_soft_clause(Weight weight, Clause clause) {
    validate(clause);
    if (weight == 0) {
        throw std::invalid_argument("Soft clause weight must be positive");
    }
    if (weight > max_total_weight - total_weight_) {
        throw std::overflow_error("Soft weights exceed the solver's signed 64-bit cost range");
    }
    soft_.push_back({weight, std::move(clause)});
    total_weight_ += weight;
}

void Formula::write_wcnf(const std::filesystem::path& path) const {
    std::ofstream stream(path);
    if (!stream) {
        throw std::runtime_error("Cannot write WCNF: " + path.string());
    }
    const auto top = total_weight_ + 1;
    stream << "p wcnf " << variables_ << ' ' << hard_.size() + soft_.size() << ' ' << top << '\n';
    const auto write_clause = [&stream](Weight weight, const Clause& clause) {
        stream << weight;
        for (const auto literal : clause) {
            stream << ' ' << literal;
        }
        stream << " 0\n";
    };
    for (const auto& clause : hard_) {
        write_clause(top, clause);
    }
    for (const auto& clause : soft_) {
        write_clause(clause.weight, clause.literals);
    }
    stream.close();
    if (!stream) {
        throw std::runtime_error("Failed while writing WCNF: " + path.string());
    }
}

void Formula::write_cnf(const std::filesystem::path& path) const {
    if (!soft_.empty()) {
        throw std::invalid_argument("Cannot write plain CNF when soft clauses exist; use write_wcnf");
    }
    std::ofstream stream(path);
    if (!stream) {
        throw std::runtime_error("Cannot write CNF: " + path.string());
    }
    stream << "p cnf " << variables_ << ' ' << hard_.size() << '\n';
    for (const auto& clause : hard_) {
        for (const auto literal : clause) {
            stream << literal << ' ';
        }
        stream << "0\n";
    }
    stream.close();
    if (!stream) {
        throw std::runtime_error("Failed while writing CNF: " + path.string());
    }
}

Formula Formula::read_wcnf(const std::filesystem::path& path) {
    std::ifstream stream(path);
    if (!stream) {
        throw std::runtime_error("Cannot read WCNF: " + path.string());
    }
    Formula result;
    bool has_header = false;
    Weight top = 0;
    Weight expected_clauses = 0;
    Weight clauses = 0;
    std::optional<Weight> weight;
    Clause literals;
    std::string raw;
    while (std::getline(stream, raw)) {
        std::istringstream line(raw);
        std::string token;
        if (!(line >> token) || token == "c") {
            continue;
        }
        if (token == "p") {
            std::string type, vars, count, hard_weight, extra;
            if (has_header || !(line >> type >> vars >> count >> hard_weight) ||
                type != "wcnf" || (line >> extra)) {
                throw std::runtime_error("Expected one header: p wcnf VARIABLES CLAUSES TOP");
            }
            const auto variables = unsigned_number(vars);
            top = unsigned_number(hard_weight);
            expected_clauses = unsigned_number(count);
            if (variables > static_cast<Weight>(max_variables) || expected_clauses > INT32_MAX ||
                top == 0 || top > max_total_weight + 1) {
                throw std::runtime_error("WCNF header values exceed supported ranges");
            }
            result.variables_ = static_cast<Variable>(variables);
            has_header = true;
            continue;
        }
        if (!has_header) {
            throw std::runtime_error("WCNF clause before header");
        }
        // clause 可跨多行，0 是結尾，下一個 token 是下一組 weight。
        do {
            if (!weight) {
                weight = unsigned_number(token);
                if (*weight == 0 || *weight > max_total_weight + 1) {
                    throw std::runtime_error("WCNF clause weight must be positive and fit signed 64-bit");
                }
            } else {
                const bool negative = !token.empty() && token[0] == '-';
                const auto magnitude = unsigned_number(negative ? token.substr(1) : token);
                if (magnitude > static_cast<Weight>(result.variables_)) {
                    throw std::runtime_error("WCNF literal exceeds declared variable count");
                }
                if (magnitude == 0) {
                    if (*weight >= top) {
                        result.add_hard_clause(std::move(literals));
                    } else {
                        result.add_soft_clause(*weight, std::move(literals));
                    }
                    literals.clear();
                    weight.reset();
                    ++clauses;
                } else {
                    literals.push_back(static_cast<int>(magnitude) * (negative ? -1 : 1));
                }
            }
        } while (line >> token);
    }
    if (!has_header || weight || clauses != expected_clauses || result.total_weight_ >= top) {
        throw std::runtime_error("Incomplete WCNF, wrong clause count, or TOP is not greater than total soft weight");
    }
    return result;
}

Weight Formula::evaluate(const Model& model) const {
    if (model.size() != static_cast<std::size_t>(variables_) + 1) {
        throw std::runtime_error("MaxSAT model has incorrect variable count");
    }
    for (Variable variable = 1; variable <= variables_; ++variable) {
        if (model[variable] != 0 && model[variable] != 1) {
            throw std::runtime_error("MaxSAT model contains a non-Boolean value");
        }
    }
    for (const auto& clause : hard_) {
        if (!satisfied(clause, model)) {
            throw std::runtime_error("Solver model violates a hard clause");
        }
    }
    Weight cost = 0;
    for (const auto& clause : soft_) {
        if (!satisfied(clause.literals, model)) {
            cost += clause.weight;
        }
    }
    return cost;
}

const char* status_name(Status status) {
    switch (status) {
    case Status::Optimal: return "OPTIMAL";
    case Status::Feasible: return "FEASIBLE";
    case Status::Unsatisfiable: return "UNSATISFIABLE";
    case Status::Unknown: return "UNKNOWN";
    }
    return "UNKNOWN";
}

bool Result::value(Variable variable) const {
    if (variable <= 0 || static_cast<std::size_t>(variable) >= model.size()) {
        throw std::out_of_range("No model value for this MaxSAT variable");
    }
    return model[variable] == 1;
}

}  // namespace lsv::maxsat
