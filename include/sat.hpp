#pragma once

#include "maxsat.hpp"

namespace lsv::sat {

enum class Status { Satisfiable, Unsatisfiable, Unknown };

struct Result {
    Status status = Status::Unknown;
    maxsat::Model model;
    bool timed_out = false;
    std::filesystem::path formula_path, log_path, model_path;
};

class Solver {
public:
    virtual ~Solver() = default;
    virtual Result solve(const maxsat::Formula& formula, const maxsat::SolveOptions& options = {}) const = 0;
};

// 專用於 hard CNF 的 SAT 查詢；SAT model 會再經 Formula::evaluate 驗證。
class MiniSatSolver final : public Solver {
public:
    explicit MiniSatSolver(std::string executable = ".tools/minisat");
    Result solve(const maxsat::Formula& formula, const maxsat::SolveOptions& options = {}) const override;
private:
    std::string executable_;
};

}  // namespace lsv::sat
