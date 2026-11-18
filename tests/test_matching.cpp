#include "matching.hpp"
#include "contest_input.hpp"

#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace fs = std::filesystem;
namespace mx = lsv::maxsat;
namespace {

void require(bool ok, const std::string& message) { if (!ok) throw std::runtime_error(message); }
template<class F> void rejects(F f, const std::string& message) {
    bool rejected = false;
    try { f(); } catch (const std::exception&) { rejected = true; }
    require(rejected, message);
}

struct Directory {
    fs::path path;
    Directory() {
        std::string pattern = (fs::temp_directory_path() / "lsv-match-test-XXXXXX").string();
        std::vector<char> buffer(pattern.begin(), pattern.end()); buffer.push_back('\0');
        const auto created = ::mkdtemp(buffer.data()); require(created != nullptr, "mkdtemp failed"); path = created;
    }
    ~Directory() { std::error_code ignored; fs::remove_all(path, ignored); }
};

bool satisfies(const mx::Clause& clause, const mx::Model& model) {
    for (const auto l : clause) if ((model[l < 0 ? -l : l] == 1) == (l > 0)) return true;
    return false;
}

lsv::Aig named(lsv::Aig aig) {
    for (std::size_t i = 0; i < aig.inputs.size(); ++i) aig.input_names.push_back("in" + std::to_string(i));
    for (std::size_t i = 0; i < aig.outputs.size(); ++i) aig.output_names.push_back("out" + std::to_string(i));
    return aig;
}

std::array<lsv::Aig, 2> learning_circuits() {
    lsv::Aig f, g;
    f.max_variable = 2; f.inputs = {2, 4}; f.outputs = {2, 0}; // x1 故意不在任何 f support。
    g.max_variable = 3; g.inputs = {2, 4}; g.gates = {{6, 2, 4}}; g.outputs = {6, 7};
    return {named(f), named(g)};
}

void test_support() {
    lsv::Aig a;
    a.max_variable = 7; a.inputs = {2, 4, 6};
    a.gates = {{8, 2, 3}, {10, 8, 5}, {12, 11, 1}, {14, 12, 8}};
    a.outputs = {8, 9, 10, 12, 14, 0, 1, 6};
    const auto support = lsv::structural_support(a);
    require(support.outputs == std::vector<std::vector<std::size_t>>{{0}, {0}, {0,1}, {0,1}, {0,1}, {}, {}, {2}},
            "Structural support lost inversion/reconvergence/structurally constant cone");
    require(!a.evaluate({0,0,0})[0] && !a.evaluate({1,1,1})[0], "Test cancellation gate is not constant");
    // 超過一個 64-bit word，PI port 順序刻意與 node id 不同。
    lsv::Aig wide; wide.max_variable = 132;
    for (unsigned i = 1; i <= 130; ++i) wide.inputs.push_back(2 * i);
    std::swap(wide.inputs[0], wide.inputs[129]);
    wide.gates = {{262, 2, 128}, {264, 262, 260}}; wide.outputs = {265};
    require(lsv::structural_support(wide).outputs[0] == std::vector<std::size_t>{0,63,129}, "Multiword support/port order failed");
    a.gates[0].first = 8;
    rejects([&] { lsv::structural_support(a); }, "Cyclic AIG accepted for support");
    std::cout << "[PASS] structural support: constants, inversion, reconvergence, multiword PI sets\n";
}

// 小型窮舉專用：n1=n2=m1=m2=2，沒有 sequential AMO auxiliary。
// input code: 0 free, 1 zero, 2 one, 3/4 +/-x0, 5/6 +/-x1。
lsv::MappingCandidate candidate(unsigned input_code, unsigned output_code) {
    lsv::MappingCandidate result;
    for (unsigned i = 0; i < 2; ++i) {
        const auto c = input_code % 7; input_code /= 7;
        lsv::InputBinding b;
        if (c == 1) b.kind = lsv::InputBindingKind::Zero;
        if (c == 2) b.kind = lsv::InputBindingKind::One;
        if (c >= 3) b = {lsv::InputBindingKind::Input, (c - 3) / 2, (c - 3) % 2 != 0};
        result.inputs.push_back(b);
        const auto o = output_code % 5; output_code /= 5;
        result.outputs.push_back({o != 0, o == 0 ? 0U : (o - 1) / 2, o != 0 && (o - 1) % 2 != 0});
    }
    return result;
}

// 從獨立的 a/b、P、q 取值補齊衍生變數；P/q 不由這裡改值，
// 讓測試也能檢查未綁定/常數 input 的任意 payload，以及被綁定時的錯誤 payload。
void complete_source_relations(const lsv::MappingVariables& v, mx::Model& model) {
    for (std::size_t i = 0; i < v.a.size(); ++i) {
        model[v.v[i]] = 0;
        for (std::size_t j = 0; j < v.a[i].size(); ++j) {
            model[v.s[i][j]] = model[v.a[i][j]] || model[v.b[i][j]];
            model[v.v[i]] |= model[v.s[i][j]];
        }
    }
    for (const auto& pair : v.pairs) {
        bool same_source = true;
        for (std::size_t bit = 0; bit < pair.q_equal.size(); ++bit) {
            const bool equal = model[v.q[pair.first][bit]] == model[v.q[pair.second][bit]];
            model[pair.q_equal[bit]] = equal;
            same_source &= equal;
        }
        const bool same_phase = model[v.p[pair.first]] == model[v.p[pair.second]];
        model[pair.p_equal] = same_phase;
        const bool both_matched = model[v.v[pair.first]] && model[v.v[pair.second]];
        model[pair.t] = both_matched && same_source && same_phase;
        model[pair.u] = both_matched && same_source && !same_phase;
    }
}

mx::Model mapping_model(const lsv::MappingProblem& p, const lsv::MappingCandidate& c) {
    mx::Model model(static_cast<std::size_t>(p.formula.variable_count()) + 1, 0);
    const auto& v = p.variables;
    for (std::size_t i = 0; i < c.inputs.size(); ++i) {
        const auto& b = c.inputs[i];
        if (b.kind == lsv::InputBindingKind::Zero) model[v.z[i]] = 1;
        if (b.kind == lsv::InputBindingKind::One) model[v.o[i]] = 1;
        if (b.kind == lsv::InputBindingKind::Input) {
            model[b.inverted ? v.b[i][b.circuit1_index] : v.a[i][b.circuit1_index]] = 1;
            model[v.p[i]] = b.inverted;
            for (std::size_t bit = 0; bit < v.q[i].size(); ++bit) model[v.q[i][bit]] = (b.circuit1_index >> bit) & 1U;
        }
    }
    for (std::size_t i = 0; i < c.outputs.size(); ++i) {
        const auto& b = c.outputs[i];
        if (!b.selected) continue;
        model[b.inverted ? v.d[i][b.circuit1_index] : v.c[i][b.circuit1_index]] = 1;
        model[v.alpha[i]] = model[v.beta[b.circuit1_index]] = 1;
    }
    complete_source_relations(v,model);
    return model;
}

lsv::Counterexample valuation(const std::array<lsv::Aig,2>& aigs, unsigned bits) {
    lsv::Counterexample e;
    for (unsigned i = 0; i < 2; ++i) {
        e.inputs[i] = {static_cast<bool>(bits & (1U << (2*i))), static_cast<bool>(bits & (1U << (2*i+1)))};
        e.outputs[i] = aigs[i].evaluate(e.inputs[i]);
    }
    return e;
}

bool respects_inputs(const lsv::MappingCandidate& c, const lsv::Counterexample& e) {
    for (std::size_t i = 0; i < c.inputs.size(); ++i) {
        const auto& b = c.inputs[i];
        if (b.kind == lsv::InputBindingKind::Zero && e.inputs[1][i]) return false;
        if (b.kind == lsv::InputBindingKind::One && !e.inputs[1][i]) return false;
        if (b.kind == lsv::InputBindingKind::Input && e.inputs[1][i] != (e.inputs[0][b.circuit1_index] != b.inverted)) return false;
    }
    return true;
}
bool differs(const lsv::MappingCandidate& c, const lsv::Counterexample& e) {
    for (std::size_t i = 0; i < c.outputs.size(); ++i) {
        const auto& b = c.outputs[i];
        if (b.selected && e.outputs[1][i] != (e.outputs[0][b.circuit1_index] != b.inverted)) return true;
    }
    return false;
}
bool valid(const std::array<lsv::Aig,2>& aigs, const lsv::MappingCandidate& c) {
    for (unsigned bits = 0; bits < 16; ++bits) {
        const auto e = valuation(aigs, bits);
        if (respects_inputs(c,e) && differs(c,e)) return false;
    }
    return true;
}
std::size_t brute_optimum(const std::array<lsv::Aig,2>& aigs) {
    std::size_t best = 0;
    for (unsigned in = 0; in < 49; ++in) for (unsigned out = 0; out < 25; ++out) {
        const auto c = candidate(in,out);
        if (c.points() > best && valid(aigs,c)) best = c.points();
    }
    return best;
}

void test_formulation_and_learning(const lsv::sat::Solver& solver,
                                   const std::array<lsv::Aig,2>& aigs = learning_circuits()) {
    const auto problem = lsv::build_mapping_problem(2,2,2,2);
    const auto& v = problem.variables;
    require(problem.formula.soft_clauses().size() == 4 && problem.formula.total_soft_weight() == 4, "Wrong alpha/beta objective");
    std::array<lsv::OutputSupport,2> supports;
    for (std::size_t c=0;c<2;++c) {
        auto exact=lsv::functional_support(aigs[c],solver);
        require(exact.complete(),"Learning test did not obtain exact functional support");
        supports[c]=std::move(*exact.support);
    }
    std::vector<std::vector<mx::Clause>> learned;
    for (unsigned bits = 0; bits < 16; ++bits) learned.push_back(lsv::learn_from_counterexample(v,supports,valuation(aigs,bits)));
    std::size_t checked = 0;
    for (unsigned in = 0; in < 49; ++in) for (unsigned out = 0; out < 25; ++out) {
        const auto c = candidate(in,out);
        const auto model = mapping_model(problem,c);
        require(problem.formula.evaluate(model) == 4-c.points(), "Mapping constraints/objective reject a legal assignment");
        require(lsv::decode_mapping(problem,model).points() == c.points(), "Decode changed score");
        if (valid(aigs,c)) {
            // 所有正確 mapping 都必須保留，即使反例來自另一組 mapping。
            for (const auto& clauses : learned) for (const auto& clause : clauses) require(satisfies(clause,model), "Learning removed a correct mapping");
        } else {
            for (unsigned bits = 0; bits < 16; ++bits) {
                const auto e = valuation(aigs,bits);
                if (!respects_inputs(c,e) || !differs(c,e)) continue;
                bool blocks = false;
                for (const auto& clause : learned[bits]) blocks |= !satisfies(clause,model);
                require(blocks, "Learning did not block invalid mapping");
            }
        }
        ++checked;
    }
    // 獨立檢查 S/V、逐 bit equality、phase equality 及 t/u 的每個方向。
    for (unsigned in = 0; in < 49; ++in) {
        const auto model = mapping_model(problem,candidate(in,0));
        const auto& pair = v.pair(0,1);
        auto variables = pair.q_equal;
        variables.insert(variables.end(),{pair.p_equal,pair.t,pair.u});
        for (std::size_t i = 0; i < v.a.size(); ++i) {
            variables.insert(variables.end(),v.s[i].begin(),v.s[i].end());
            variables.push_back(v.v[i]);
        }
        for (const auto var : variables) { auto flipped = model; flipped[var] ^= 1; rejects([&]{problem.formula.evaluate(flipped);}, "Incomplete source/phase/t/u equivalence"); }

        // 一個 bit 的 q 與一個 P，每個 y 共兩個自由 payload bits，窮舉全部 16 種。
        // 綁定時只有指定來源及相位可行；未綁定及常數時全部可行，且 t/u 都受 V 保護。
        const auto c = candidate(in,0);
        for (unsigned bits = 0; bits < 16; ++bits) {
            auto varied = model;
            bool allowed = true;
            for (std::size_t i = 0; i < 2; ++i) {
                const bool phase = ((bits >> (2*i)) & 1U) != 0;
                const auto source = (bits >> (2*i+1)) & 1U;
                varied[v.p[i]] = phase;
                varied[v.q[i][0]] = static_cast<std::int8_t>(source);
                if (c.inputs[i].kind == lsv::InputBindingKind::Input) {
                    allowed &= phase == c.inputs[i].inverted && source == c.inputs[i].circuit1_index;
                }
            }
            complete_source_relations(v,varied);
            bool accepted = true;
            try { problem.formula.evaluate(varied); } catch (const std::runtime_error&) { accepted = false; }
            require(accepted == allowed, "Source/phase constraints do not match PDF H5-H9");
        }
    }
    auto illegal = mapping_model(problem,candidate(0,0)); illegal[v.z[0]] = illegal[v.o[0]] = 1;
    rejects([&]{problem.formula.evaluate(illegal);},"Input AMO missing");
    illegal = mapping_model(problem,candidate(0,0)); illegal[v.c[0][0]] = illegal[v.d[0][1]] = 1;
    rejects([&]{problem.formula.evaluate(illegal);},"Output AMO missing");
    std::cout << "[PASS] " << checked << " mappings: objective, S/P/V/q and t/u, sound learning with functional support\n";
}

mx::Formula hard_only(const mx::Formula& f) {
    mx::Formula result;
    for (int i = 0; i < f.variable_count(); ++i) result.new_variable();
    for (const auto& clause : f.hard_clauses()) result.add_hard_clause(clause);
    return result;
}

void test_support_size_constraints(const lsv::sat::Solver& solver,const fs::path& dir) {
    auto problem=lsv::build_mapping_problem(2,2,3,3);
    std::array<lsv::OutputSupport,2> supports;
    supports[0].outputs={{},{0},{0,1}};
    supports[1].outputs={{},{0},{0,1}};
    const auto before=problem.formula.hard_clauses().size();
    const auto variables=problem.formula.variable_count();
    const auto soft=problem.formula.soft_clauses().size();
    const auto weight=problem.formula.total_soft_weight();
    const auto pruned=lsv::add_support_size_constraints(problem,supports);
    require(pruned==3 && problem.formula.hard_clauses().size()==before+2*pruned,"Wrong number of support size hard units");
    require(problem.formula.variable_count()==variables && problem.formula.soft_clauses().size()==soft &&
            problem.formula.total_soft_weight()==weight,"Support size filtering changed variables/objective");
    mx::SolveOptions options; options.artifact_directory=dir; options.timeout_seconds=5;
    for (std::size_t i=0;i<3;++i) for (std::size_t j=0;j<3;++j) {
        for (const auto selector:{problem.variables.c[i][j],problem.variables.d[i][j]}) {
            auto forced=hard_only(problem.formula);
            forced.add_hard_clause({selector});
            forced.add_hard_clause({problem.variables.alpha[i]});
            forced.add_hard_clause({problem.variables.beta[j]});
            const auto result=solver.solve(forced,options);
            const bool forbidden=supports[0].outputs[j].size()>supports[1].outputs[i].size();
            require(result.status==(forbidden ? lsv::sat::Status::Unsatisfiable : lsv::sat::Status::Satisfiable),
                    "Support size filtering has wrong direction/boundary or missed an output phase");
        }
    }
    auto invalid=supports; invalid[1].outputs.pop_back();
    const auto current=problem.formula.hard_clauses().size();
    rejects([&]{lsv::add_support_size_constraints(problem,invalid);},"Mismatched support dimensions accepted");
    require(problem.formula.hard_clauses().size()==current,"Invalid support left partial constraints");
    auto empty=lsv::build_mapping_problem(0,0,0,0);
    require(lsv::add_support_size_constraints(empty,{})==0 && empty.formula.hard_clauses().empty(),"Zero-output support filtering failed");
    std::cout<<"[PASS] support size pruning: both phases, strict direction, equal/empty supports and invalid dimensions\n";
}

void test_binary_source_encoding(const lsv::sat::Solver& solver,const fs::path& dir) {
    mx::SolveOptions options; options.artifact_directory=dir; options.timeout_seconds=5;
    std::size_t checked=0;
    for (const std::size_t n1 : {0U,1U,3U,4U,5U}) {
        const auto problem=lsv::build_mapping_problem(n1,2,0,0);
        const auto& v=problem.variables;
        const std::size_t width=n1<=1 ? 0 : n1<=4 ? 2 : 3;
        require(v.q.size()==2 && v.q[0].size()==width && v.q[1].size()==width,"Wrong binary source width");
        std::vector<lsv::InputBinding> bindings{{lsv::InputBindingKind::Unbound,0,false},
            {lsv::InputBindingKind::Zero,0,false},{lsv::InputBindingKind::One,0,false}};
        for (std::size_t j=0;j<n1;++j) for (const bool invert : {false,true})
            bindings.push_back({lsv::InputBindingKind::Input,j,invert});
        for (const auto& first:bindings) for (const auto& second:bindings) {
            const std::array<lsv::InputBinding,2> pair{first,second};
            auto formula=hard_only(problem.formula);
            for (std::size_t i=0;i<2;++i) {
                const auto& b=pair[i];
                const bool matched=b.kind==lsv::InputBindingKind::Input;
                for (std::size_t j=0;j<n1;++j) {
                    formula.add_hard_clause({matched && b.circuit1_index==j && !b.inverted ? v.a[i][j] : -v.a[i][j]});
                    formula.add_hard_clause({matched && b.circuit1_index==j && b.inverted ? v.b[i][j] : -v.b[i][j]});
                }
                formula.add_hard_clause({b.kind==lsv::InputBindingKind::Zero ? v.z[i] : -v.z[i]});
                formula.add_hard_clause({b.kind==lsv::InputBindingKind::One ? v.o[i] : -v.o[i]});
                if (!matched) {
                    // 包含 n1 非 2 次方時的無效 source code；V=false 時仍允許這些 bits。
                    formula.add_hard_clause({v.p[i]});
                    for (const auto bit:v.q[i]) formula.add_hard_clause({bit});
                }
            }
            const auto result=solver.solve(formula,options);
            require(result.status==lsv::sat::Status::Satisfiable,"Legal source mapping rejected");
            for (std::size_t i=0;i<2;++i) {
                const bool matched=pair[i].kind==lsv::InputBindingKind::Input;
                require((result.model[v.v[i]]==1)==matched,"V includes free/constant input or omits source");
                if (!matched) continue;
                require((result.model[v.p[i]]==1)==pair[i].inverted,"P has wrong polarity");
                for (std::size_t bit=0;bit<width;++bit)
                    require((result.model[v.q[i][bit]]==1)==(((pair[i].circuit1_index>>bit)&1U)!=0),"q encodes wrong source");
            }
            const auto& p=v.pair(0,1);
            const bool same_source=first.kind==lsv::InputBindingKind::Input && second.kind==lsv::InputBindingKind::Input && first.circuit1_index==second.circuit1_index;
            const bool t=same_source && first.inverted==second.inverted;
            const bool u=same_source && first.inverted!=second.inverted;
            require((result.model[p.t]==1)==t && (result.model[p.u]==1)==u,"t/u does not match selected sources and phases");
            if (n1==3 && first.kind==lsv::InputBindingKind::Input && second.kind==lsv::InputBindingKind::Input) {
                // 兩個 source bits 的比較也必須雙向成立，不能讓 solver 任意選 t/u。
                formula.add_hard_clause({t ? -p.t : p.t});
                require(solver.solve(formula,options).status==lsv::sat::Status::Unsatisfiable,"t is not equivalent to source/phase relation");
            }
            ++checked;
        }
    }
    std::cout<<"[PASS] "<<checked<<" source pairs: zero/single PI, multibit/non-power-of-two sources, phase and V guards\n";
}

void test_sat_and_miter(const lsv::sat::Solver& solver, const fs::path& dir) {
    mx::SolveOptions options; options.artifact_directory = dir; options.timeout_seconds = 5;
    mx::Formula f; const auto v = f.new_variable(); f.add_hard_clause({v});
    require(solver.solve(f,options).status == lsv::sat::Status::Satisfiable, "MiniSAT SAT failed");
    f.add_hard_clause({-v}); require(solver.solve(f,options).status == lsv::sat::Status::Unsatisfiable,"MiniSAT UNSAT failed");
    f = mx::Formula{}; f.new_variable();
    require(solver.solve(f,options).status == lsv::sat::Status::Satisfiable,"Empty CNF failed");
    f.add_hard_clause({}); require(solver.solve(f,options).status == lsv::sat::Status::Unsatisfiable,"Empty hard clause failed");
    f = mx::Formula{}; f.add_soft_clause(1,{}); rejects([&]{solver.solve(f,options);},"SAT accepted soft clauses");
    const auto mapping = lsv::build_mapping_problem(3,1,0,0);
    auto row = mapping.variables.a[0]; row.insert(row.end(),mapping.variables.b[0].begin(),mapping.variables.b[0].end());
    row.insert(row.end(),{mapping.variables.z[0],mapping.variables.o[0]});
    // 窮舉 sequential AMO 的投影，不依賴其 auxiliary assignment。
    for (unsigned bits = 0; bits < (1U << row.size()); ++bits) {
        if (__builtin_popcount(bits) > 2) continue;
        auto fixed = hard_only(mapping.formula);
        for (unsigned i = 0; i < row.size(); ++i) fixed.add_hard_clause({(bits & (1U << i)) ? row[i] : -row[i]});
        const bool sat = solver.solve(fixed,options).status == lsv::sat::Status::Satisfiable;
        require(sat == (__builtin_popcount(bits) <= 1),"Sequential AMO projection incorrect");
    }
    const auto aigs = learning_circuits(); const auto circuits = lsv::encode_circuit_pair(aigs[0],aigs[1]);
    std::mt19937 random(42);
    for (unsigned i = 0; i < 24; ++i) {
        const auto c = candidate(random()%49, random()%25);
        const bool sat = solver.solve(lsv::build_miter(circuits,c),options).status == lsv::sat::Status::Satisfiable;
        require(sat == !valid(aigs,c), "Miter disagrees with exhaustive independent PI values");
    }
    // 單一 input，包含直接 PO、反相 PO 與常數 PO，逐一測試 positive/negative miter。
    lsv::Aig one; one.max_variable=1; one.inputs={2}; one.outputs={2,3,0,1};
    const auto base = lsv::encode_circuit_pair(one,one);
    lsv::MappingCandidate c; c.inputs={{lsv::InputBindingKind::Input,0,false}}; c.outputs.resize(4);
    for (unsigned i=0;i<4;++i) for (unsigned j=0;j<4;++j) for (bool invert : {false,true}) {
        std::fill(c.outputs.begin(),c.outputs.end(),lsv::OutputBinding{}); c.outputs[i]={true,j,invert};
        bool equivalent = true;
        for (bool input : {false,true}) { const auto outputs=one.evaluate({input}); equivalent &= outputs[i] == (outputs[j] != invert); }
        require((solver.solve(lsv::build_miter(base,c),options).status == lsv::sat::Status::Unsatisfiable) == equivalent,"Constant/alias miter phase wrong");
    }
    std::cout << "[PASS] MiniSAT, sequential AMO, unbound PIs, XOR/XNOR, constants and aliases\n";
}

class FirstCandidate final : public mx::Solver {
public:
    explicit FirstCandidate(const mx::Solver& next) : next_(next) {}
    mx::Result solve(const mx::Formula& formula, const mx::SolveOptions& options) const override {
        if (calls_++ != 0) return next_.solve(formula,options);
        const auto p=lsv::build_mapping_problem(2,2,2,2);
        auto c=candidate(0,0); c.outputs={{true,0,false},{true,1,false}};
        mx::Result r; r.status=mx::Status::Optimal; r.model=mapping_model(p,c); r.cost=formula.evaluate(r.model);
        require(r.cost==0,"Seed candidate must be provably optimal for H^(0)"); return r;
    }
private:
    const mx::Solver& next_; mutable unsigned calls_=0;
};
class UnknownSat final : public lsv::sat::Solver {
public:
    lsv::sat::Result solve(const mx::Formula&,const mx::SolveOptions&) const override { return {}; }
};

void check_result(const std::array<lsv::Aig,2>& aigs,const lsv::MatchingResult& r) {
    require(r.status==lsv::MatchingStatus::Matched && r.optimal,"Flow did not prove optimum");
    require(r.support_complete && r.functional_support_pairs<=r.structural_support_pairs,"Flow did not use completed functional support");
    require(valid(aigs,r.candidate),"Final mapping fails exhaustive truth table");
    require(r.points==brute_optimum(aigs),"Flow score differs from brute force optimum");
    require(fs::exists(r.matching_path) && fs::exists(r.directory/"result.txt"),"Missing matching/report");
}

// 代理實際 solver，檢查前一次查詢已清除，避免只在整個 matching 結束時才回收。
class RecordingMaxsat final : public mx::Solver {
public:
    explicit RecordingMaxsat(const mx::Solver& solver) : solver_(solver) {}
    mx::Result solve(const mx::Formula& formula, const mx::SolveOptions& options) const override {
        for (const auto& previous : paths) require(!fs::exists(previous), "Previous MaxSAT query was retained");
        paths.push_back(options.artifact_directory);
        return solver_.solve(formula,options);
    }
    mutable std::vector<fs::path> paths;
private:
    const mx::Solver& solver_;
};
class RecordingSat final : public lsv::sat::Solver {
public:
    explicit RecordingSat(const lsv::sat::Solver& solver) : solver_(solver) {}
    lsv::sat::Result solve(const mx::Formula& formula, const mx::SolveOptions& options) const override {
        for (const auto& previous : paths) require(!fs::exists(previous), "Previous SAT query was retained");
        paths.push_back(options.artifact_directory);
        return solver_.solve(formula,options);
    }
    mutable std::vector<fs::path> paths;
private:
    const lsv::sat::Solver& solver_;
};
class FailingMaxsat final : public mx::Solver {
public:
    mx::Result solve(const mx::Formula&,const mx::SolveOptions& options) const override {
        path=options.artifact_directory;
        fs::create_directories(path); std::ofstream(path/"unfinished.wcnf") << "test";
        throw std::runtime_error("simulated solver failure");
    }
    mutable fs::path path;
};

void test_retention(const mx::Solver& maxsat,const lsv::sat::Solver& sat,const fs::path& dir) {
    const auto aigs=learning_circuits();
    lsv::MatchingOptions options; options.artifact_directory=dir; options.timeout_seconds=30;
    FirstCandidate seed(maxsat); RecordingMaxsat recording(seed); RecordingSat sat_recording(sat);
    const auto result=lsv::match_circuits(aigs,recording,sat_recording,options);
    check_result(aigs,result);
    require(std::distance(fs::directory_iterator(result.directory),fs::directory_iterator{})==2,"Default mode left debug artifacts");
    for (const auto& p:recording.paths) require(!fs::exists(p),"MaxSAT query not cleaned");
    for (const auto& p:sat_recording.paths) require(!fs::exists(p),"SAT query not cleaned");

    options.max_iterations=1; FirstCandidate limit_seed(maxsat); RecordingMaxsat limit_recording(limit_seed);
    const auto limited=lsv::match_circuits(aigs,limit_recording,sat,options);
    require(limited.status==lsv::MatchingStatus::Unknown,"Expected iteration limit");
    require(std::distance(fs::directory_iterator(limited.directory),fs::directory_iterator{})==1,"UNKNOWN retained intermediate files");
    for (const auto& p:limit_recording.paths) require(!fs::exists(p),"UNKNOWN did not clean query");

    options.max_iterations=0; FailingMaxsat failing;
    rejects([&]{lsv::match_circuits(aigs,failing,sat,options);},"Solver failure ignored");
    require(!failing.path.empty() && !fs::exists(failing.path),"Exception did not clean query");

    options.keep_artifacts=true; options.matching_output=dir/"explicit result"/"answer.match";
    FirstCandidate debug_seed(maxsat);
    const auto debug=lsv::match_circuits(aigs,debug_seed,sat,options);
    check_result(aigs,debug);
    require(debug.points==result.points && debug.matching_path==fs::absolute(options.matching_output),"Debug changed result or ignored output path");
    for (const char* name:{"supports.tsv","circuits.cnf","mapping_initial.wcnf","mapping_final.wcnf","iterations.tsv","counterexamples.tsv","learned_clauses.tsv"})
        require(fs::exists(debug.directory/name),"--keep-artifacts omitted debug file");
    require(fs::is_directory(debug.directory/"iteration-0"/"miter"),"Debug omitted SAT files");
    std::cout<<"[PASS] bounded temporary files, cleanup on success/UNKNOWN/exception, opt-in debug, explicit output\n";
}

void test_contest_input(const fs::path& dir) {
    fs::create_directories(dir/"case with spaces"/"nested");
    const auto input=dir/"case with spaces"/"input";
    std::ofstream(dir/"case with spaces"/"first circuit.v")<<"first";
    std::ofstream(dir/"case with spaces"/"nested"/"second.v")<<"second";
    const auto write=[&](const std::string& text){std::ofstream f(input,std::ios::binary);f<<text;};
    write("\xef\xbb\xbf\"first circuit.v\"\r\n2\r\n2 arbitrary ignored\r\n1 bus\r\nnested/second.v\r\n0");
    const auto paths=lsv::read_contest_input(input);
    require(paths[0]==fs::absolute(input.parent_path()/"first circuit.v") && paths[1]==fs::absolute(input.parent_path()/"nested"/"second.v"),"Paths not relative to input directory");
    write(paths[0].string()+"\n0\n"+paths[1].string()+"\n0\n");
    require(lsv::read_contest_input(input)==paths,"Absolute circuit paths failed");
    for (const auto& text:{"first circuit.v\n-1\n", "first circuit.v\n1\n0\n", "first circuit.v\n1\n2 onlyone", "missing.v\n0\n", "first circuit.v\n0\n"}) {
        write(text); rejects([&]{lsv::read_contest_input(input);},"Malformed/truncated contest input accepted");
    }
    write("first circuit.v\n0\nnested/second.v\n0\nextra");
    rejects([&]{lsv::read_contest_input(input);},"Trailing input data ignored");
    unsigned cases=0;
    for (const auto& root:{fs::path("ProblemA_testcase/release"),fs::path("ProblemA_hidden")}) {
        if (!fs::exists(root)) continue;
        for (const auto& entry:fs::directory_iterator(root)) {
            if (fs::is_regular_file(entry.path()/"input")) {lsv::read_contest_input(entry.path()/"input");++cases;}
        }
    }
    std::cout<<"[PASS] contest input parsing, ignored buses, relative/absolute paths, CRLF/BOM, "<<cases<<" benchmark inputs\n";
}

void test_flow(const mx::Solver& maxsat,const lsv::sat::Solver& sat,const fs::path& directory) {
    lsv::MatchingOptions options; options.artifact_directory=directory; options.timeout_seconds=30;
    const auto aigs=learning_circuits(); FirstCandidate seeded(maxsat);
    const auto r=lsv::match_circuits(aigs,seeded,sat,options); check_result(aigs,r);
    require(r.iterations>1 && r.learned_clauses>0 && r.points==3,"Learning/partial optimum path not exercised");
    require(r.maxsat_score_drops.size()==1,"Expected one MaxSAT score drop from 4 to 3");
    const auto& drop=r.maxsat_score_drops.front();
    require(drop.iteration>0 && drop.previous_iteration+1==drop.iteration &&
            drop.previous_points==4 && drop.points==3,"Score drop recorded wrong iteration/direction or compared a stale result");
    std::ifstream drop_report_file(r.directory/"result.txt");
    const std::string drop_report((std::istreambuf_iterator<char>(drop_report_file)),std::istreambuf_iterator<char>());
    require(drop_report.find("MaxSAT score decrease iterations (0-based): "+std::to_string(drop.iteration)+"\n")!=std::string::npos &&
            drop_report.find("MaxSAT score decrease at iteration "+std::to_string(drop.iteration)+": 4 -> 3 (previous result: iteration "+
                             std::to_string(drop.previous_iteration)+")\n")!=std::string::npos,"Result report omitted score drop details");
    auto redundant=aigs;
    lsv::Aig projected; projected.max_variable=5; projected.inputs={2,4};
    projected.gates={{6,2,4},{8,2,5},{10,7,9}}; projected.outputs={11,10};
    redundant[1]=named(projected);
    options.keep_artifacts=true;
    const auto reduced=lsv::match_circuits(redundant,maxsat,sat,options); check_result(redundant,reduced);
    require(reduced.structural_support_pairs==5 && reduced.functional_support_pairs==3,"Flow did not remove redundant y1 from support");
    std::ifstream support_file(reduced.directory/"supports.tsv");
    const std::string exported((std::istreambuf_iterator<char>(support_file)),std::istreambuf_iterator<char>());
    require(exported.find("2\t0\tout0\t0\tin0\n")!=std::string::npos &&
            exported.find("0,1")==std::string::npos,"supports.tsv did not export functional support");
    // f0=x0*x1 有兩個 functional PI；g0=y0 與 g1=1 都不能對應到 f0。
    lsv::Aig f,g;
    f.max_variable=3; f.inputs={2,4}; f.gates={{6,2,4}}; f.outputs={6,0};
    g.max_variable=2; g.inputs={2,4}; g.outputs={2,1};
    const std::array<lsv::Aig,2> filtered_aigs{named(f),named(g)};
    const auto filtered=lsv::match_circuits(filtered_aigs,maxsat,sat,options);
    check_result(filtered_aigs,filtered);
    require(filtered.support_size_pruned_pairs==2 && filtered.points==3,"Flow did not prune the unsupported output pairs");
    const auto initial=mx::Formula::read_wcnf(filtered.directory/"mapping_initial.wcnf");
    require(filtered.initial_h_variables==static_cast<std::size_t>(initial.variable_count()) &&
            filtered.initial_h_clauses==initial.hard_clauses().size(),"Initial H statistics differ from initial WCNF");
    std::ifstream report_file(filtered.directory/"result.txt");
    const std::string report((std::istreambuf_iterator<char>(report_file)),std::istreambuf_iterator<char>());
    require(report.find("Initial H variables: "+std::to_string(initial.variable_count())+"\n")!=std::string::npos &&
            report.find("Initial H hard clauses: "+std::to_string(initial.hard_clauses().size())+"\n")!=std::string::npos &&
            report.find("Output pairs pruned by support size: 2\n")!=std::string::npos &&
            report.find("c/d variables forced false by support size: 4\n")!=std::string::npos,
            "Result report omitted initial H/pruning statistics");
    const auto ids=lsv::build_mapping_problem(2,2,2,2).variables;
    for (std::size_t i=0;i<2;++i) for (const auto selector:{ids.c[i][0],ids.d[i][0]}) {
        require(std::find(initial.hard_clauses().begin(),initial.hard_clauses().end(),mx::Clause{-selector})!=initial.hard_clauses().end(),
                "Initial WCNF omitted support size hard constraint");
    }
    options.keep_artifacts=false;
    options.max_iterations=1; FirstCandidate limit_seed(maxsat);
    const auto limited=lsv::match_circuits(aigs,limit_seed,sat,options);
    require(limited.status==lsv::MatchingStatus::Unknown && limited.matching_path.empty() && !fs::exists(limited.directory/"matching.out"),"Iteration limit exposed an unverified candidate");
    require(limited.maxsat_score_drops.empty(),"First iteration incorrectly counted as score drop");
    options.max_iterations=0; UnknownSat unknown; FirstCandidate unknown_seed(maxsat);
    const auto stopped=lsv::match_circuits(aigs,unknown_seed,unknown,options);
    require(stopped.status==lsv::MatchingStatus::Unknown && stopped.matching_path.empty(),"UNKNOWN miter accepted as match");
    options.timeout_seconds=1e-9;
    const auto timed=lsv::match_circuits(aigs,maxsat,sat,options);
    require(timed.status==lsv::MatchingStatus::Unknown && timed.iterations==0,"Overall timeout ignored");
    options.timeout_seconds=30;
    std::mt19937 random(73);
    for (unsigned test=0;test<6;++test) {
        std::array<lsv::Aig,2> pair;
        for (auto& aig:pair) {
            aig.max_variable=5; aig.inputs={2,4};
            for (unsigned node=3;node<=5;++node) {
                const auto a=static_cast<unsigned>(random()%(2*node)),b=static_cast<unsigned>(random()%(2*node));
                aig.gates.push_back({2*node,a,b});
            }
            aig.outputs={static_cast<unsigned>(random()%12),static_cast<unsigned>(random()%12)}; aig=named(aig);
        }
        check_result(pair,lsv::match_circuits(pair,maxsat,sat,options));
    }
    // 零 PI/常數 PO 與零 PO 邊界；miter 仍需正確處理空 OR。
    lsv::Aig zero; zero.outputs={0,1}; zero=named(zero);
    const auto constants=lsv::match_circuits({zero,zero},maxsat,sat,options);
    require(constants.status==lsv::MatchingStatus::Matched && constants.points==4,"Constant-only matching failed");
    const auto empty=lsv::match_circuits({lsv::Aig{},lsv::Aig{}},maxsat,sat,options);
    require(empty.status==lsv::MatchingStatus::Matched && empty.points==0,"Zero-output matching failed");
    std::cout << "[PASS] MaxSAT/SAT loop vs brute force, partial optimum, learning, UNKNOWN/limits, zero ports\n";
}

int fake_sat(const std::string& reply,const fs::path& result) {
    if(reply=="timeout") { std::this_thread::sleep_for(std::chrono::seconds(5)); return 0; }
    std::ofstream out(result);
    if(reply=="valid") {out<<"SAT\n1 -2 0\n";return 10;}
    if(reply=="bad-model") {out<<"SAT\n-1 -2 0\n";return 10;}
    if(reply=="truncated") {out<<"SAT\n1 -2\n";return 10;}
    if(reply=="conflict") {out<<"SAT\n1 -1 0\n";return 10;}
    if(reply=="range") {out<<"SAT\n3 0\n";return 10;}
    if(reply=="mismatch") {out<<"UNSAT\n";return 10;}
    out<<"SAT\n1 -2 0\n"; return 1;
}

void test_sat_protocol(const std::string& self,const fs::path& dir) {
    lsv::sat::MiniSatSolver solver(self); mx::Formula f; f.new_variable(); f.new_variable(); f.add_hard_clause({1,2});
    mx::SolveOptions options; options.artifact_directory=dir; options.timeout_seconds=2;
    ::setenv("LSV_TEST_SAT_REPLY","valid",1);
    require(solver.solve(f,options).status==lsv::sat::Status::Satisfiable,"Valid fake SAT rejected");
    for (const char* reply:{"bad-model","truncated","conflict","range","mismatch","crash"}) {
        ::setenv("LSV_TEST_SAT_REPLY",reply,1); rejects([&]{solver.solve(f,options);},"Invalid SAT protocol accepted");
    }
    ::setenv("LSV_TEST_SAT_REPLY","timeout",1); options.timeout_seconds=0.02;
    const auto timed=solver.solve(f,options);
    require(timed.status==lsv::sat::Status::Unknown && timed.timed_out,"SAT timeout accepted as UNSAT");
    ::unsetenv("LSV_TEST_SAT_REPLY");
    std::cout << "[PASS] SAT model/protocol validation and real process timeout\n";
}

}  // namespace

int main(int argc,char** argv) {
    try {
        if (argc==4 && std::string(argv[1])=="-verb=0") {
            const auto env=std::getenv("LSV_TEST_SAT_REPLY");
            return fake_sat(env?env:"crash",argv[3]);
        }
        require(argc==3,"Usage: test_matching OPEN_WBO MINISAT");
        Directory directory;
        mx::OpenWboSolver maxsat(argv[1]); lsv::sat::MiniSatSolver sat(argv[2]);
        test_support(); test_formulation_and_learning(sat);
        // y0*y1 + y0*~y1 = y0：learning 必須省略結構上存在、功能上無關的 y1。
        auto redundant=learning_circuits();
        lsv::Aig projected; projected.max_variable=5; projected.inputs={2,4};
        projected.gates={{6,2,4},{8,2,5},{10,7,9}}; projected.outputs={11,10};
        redundant[1]=named(projected);
        test_formulation_and_learning(sat,redundant);
        // 結構上含 PI，但兩個輸出實為常數：functional support 皆為空。
        lsv::Aig cancelled; cancelled.max_variable=3; cancelled.inputs={2,4};
        cancelled.gates={{6,2,3}}; cancelled.outputs={6,7};
        redundant[1]=named(cancelled);
        test_formulation_and_learning(sat,redundant);
        test_support_size_constraints(sat,directory.path/"support size constraints");
        test_binary_source_encoding(sat,directory.path/"binary source encoding");
        test_sat_and_miter(sat,directory.path/"SAT artifacts ; spaces");
        test_flow(maxsat,sat,directory.path/"flow");
        test_retention(maxsat,sat,directory.path/"retention");
        test_contest_input(directory.path/"contest input");
        test_sat_protocol(fs::absolute(argv[0]).string(),directory.path/"protocol");
        return 0;
    } catch (const std::exception& e) {std::cerr<<"[FAIL] "<<e.what()<<'\n';return 1;}
}
