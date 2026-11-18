#include "matching.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <random>
#include <stdexcept>
#include <unistd.h>

namespace fs = std::filesystem;
namespace {

void require(bool ok,const std::string& message) { if (!ok) throw std::runtime_error(message); }
template<class F> void rejects(F f,const std::string& message) {
    bool rejected=false;
    try {f();} catch (const std::exception&) {rejected=true;}
    require(rejected,message);
}
struct Directory {
    fs::path path;
    Directory() {
        auto pattern=(fs::temp_directory_path()/"lsv-functional-test-XXXXXX").string();
        std::vector<char> buffer(pattern.begin(),pattern.end()); buffer.push_back('\0');
        const auto created=::mkdtemp(buffer.data()); require(created!=nullptr,"mkdtemp failed"); path=created;
    }
    ~Directory() {std::error_code ignored; fs::remove_all(path,ignored);}
};

// 直接用 Aig::evaluate 窮舉兩個 PI assignments，只翻轉一個 input；獨立於新模組的打包/SAT 編碼。
lsv::OutputSupport brute_support(const lsv::Aig& aig) {
    require(aig.inputs.size()<16,"Brute force fixture too wide");
    lsv::OutputSupport result; result.outputs.resize(aig.outputs.size());
    for (std::size_t input=0;input<aig.inputs.size();++input) {
        std::vector<bool> dependent(aig.outputs.size(),false);
        for (std::size_t assignment=0;assignment<(std::size_t{1}<<aig.inputs.size());++assignment) {
            if ((assignment>>input)&1U) continue;
            std::vector<bool> values;
            for (std::size_t p=0;p<aig.inputs.size();++p) values.push_back(((assignment>>p)&1U)!=0);
            const auto before=aig.evaluate(values); values[input]=!values[input]; const auto after=aig.evaluate(values);
            for (std::size_t o=0;o<dependent.size();++o) dependent[o]=dependent[o] || before[o]!=after[o];
        }
        for (std::size_t o=0;o<dependent.size();++o) if (dependent[o]) result.outputs[o].push_back(input);
    }
    return result;
}

lsv::Aig reconvergent() {
    lsv::Aig aig; aig.max_variable=6; aig.inputs={2,4,6};
    aig.gates={{8,2,4},{10,2,5},{12,9,11}};
    aig.outputs={13,12,8,9,6,0,1}; // x0, ~x0, x0*x1, ~(x0*x1), x2, 0, 1。
    return aig;
}

// 最後一個 PI 雖然在結構中，但 (base*z) OR (base*~z) = base。
lsv::Aig absorption(std::size_t inputs) {
    require(inputs>=2,"Invalid absorption fixture");
    lsv::Aig aig; aig.max_variable=static_cast<unsigned>(inputs);
    for (unsigned p=1;p<=inputs;++p) aig.inputs.push_back(2*p);
    const auto make_and=[&](lsv::Literal a,lsv::Literal b) {
        const auto out=2U*++aig.max_variable; aig.gates.push_back({out,a,b}); return out;
    };
    auto base=aig.inputs[0];
    for (std::size_t p=1;p+1<inputs;++p) base=make_and(base,aig.inputs[p]);
    const auto positive=make_and(base,aig.inputs.back()),negative=make_and(base,aig.inputs.back()^1U);
    const auto output=make_and(positive^1U,negative^1U)^1U;
    aig.outputs={output,output^1U,output};
    return aig;
}

class RecordingSat final : public lsv::sat::Solver {
public:
    explicit RecordingSat(const lsv::sat::Solver& solver):solver_(solver) {}
    lsv::sat::Result solve(const lsv::maxsat::Formula& f,const lsv::maxsat::SolveOptions& options) const override {
        for (const auto& p:paths) require(!fs::exists(p),"Support queries accumulated temporary files");
        paths.push_back(options.artifact_directory);
        return solver_.solve(f,options);
    }
    mutable std::vector<fs::path> paths;
private:
    const lsv::sat::Solver& solver_;
};
class UnknownSat final : public lsv::sat::Solver {
public:
    lsv::sat::Result solve(const lsv::maxsat::Formula&,const lsv::maxsat::SolveOptions&) const override {return {};}
};
class UnusedMaxsat final : public lsv::maxsat::Solver {
public:
    lsv::maxsat::Result solve(const lsv::maxsat::Formula&,const lsv::maxsat::SolveOptions&) const override {
        ++calls; throw std::runtime_error("Mapping must not start with incomplete functional support");
    }
    mutable unsigned calls=0;
};
class FailingSat final : public lsv::sat::Solver {
public:
    lsv::sat::Result solve(const lsv::maxsat::Formula&,const lsv::maxsat::SolveOptions& options) const override {
        path=options.artifact_directory; fs::create_directories(path);
        std::ofstream(path/"partial.cnf")<<"incomplete";
        throw std::runtime_error("simulated failure");
    }
    mutable fs::path path;
};
class InvalidWitnessSat final : public lsv::sat::Solver {
public:
    lsv::sat::Result solve(const lsv::maxsat::Formula& formula,const lsv::maxsat::SolveOptions&) const override {
        lsv::sat::Result r; r.status=lsv::sat::Status::Satisfiable;
        r.model.assign(static_cast<std::size_t>(formula.variable_count())+1,0); return r;
    }
};

void test_exact_methods(const lsv::sat::Solver& solver,const fs::path& dir) {
    const auto aig=reconvergent();
    const std::vector<std::vector<std::size_t>> expected{{0},{0},{0,1},{0,1},{2},{},{}};
    require(lsv::structural_support(aig).outputs[0]==std::vector<std::size_t>{0,1},"Fixture lost structural input");
    auto truth=lsv::functional_support(aig,solver);
    require(truth.complete() && truth.support->outputs==expected && truth.sat_queries==0,"Truth table support incorrect");
    require(truth.truth_table_cones==2 && truth.reused_outputs==3,"Duplicate/complement outputs were not reused");
    lsv::FunctionalSupportOptions options; options.truth_table_max_inputs=0;
    RecordingSat recording(solver);
    auto sat=lsv::functional_support(aig,recording,options);
    require(sat.complete() && sat.support->outputs==expected && sat.sat_queries==4,"SAT cofactor support incorrect");
    for (const auto& path:recording.paths) require(!fs::exists(path),"SAT support left temporary files");

    // 非單調 node ids 與不同於 node id 的 PI port 順序。
    lsv::Aig permuted; permuted.max_variable=5; permuted.inputs={4,2};
    permuted.gates={{10,4,2},{6,4,3},{8,11,7}}; permuted.outputs={9,8};
    const auto reordered=lsv::functional_support(permuted,solver,options);
    require(reordered.complete() && reordered.support->outputs==std::vector<std::vector<std::size_t>>{{0},{0}},"SAT cone compaction lost topological/PI order");

    lsv::Aig cancelled; cancelled.max_variable=2; cancelled.inputs={2}; cancelled.gates={{4,2,3}}; cancelled.outputs={4,5};
    const auto constant=lsv::functional_support(cancelled,solver,options);
    require(constant.complete() && constant.support->outputs==std::vector<std::vector<std::size_t>>{{},{}},"SAT did not prove cancellation independent");

    // 大於一個 structural bitset word，但實際 cone 很小：不應依全電路 PI 數選 SAT。
    lsv::Aig wide; wide.max_variable=132;
    for (unsigned i=1;i<=130;++i) wide.inputs.push_back(2*i);
    std::swap(wide.inputs[0],wide.inputs[129]);
    wide.gates={{262,2,128},{264,262,260}}; wide.outputs={265};
    const auto sparse=lsv::functional_support(wide,solver);
    require(sparse.complete() && sparse.support->outputs[0]==std::vector<std::size_t>{0,63,129} && sparse.sat_queries==0,"Sparse global PI indices incorrectly evaluated");

    auto deep=reconvergent(); auto tail=deep.outputs[0];
    for (unsigned depth=0;depth<10000;++depth) {
        const auto out=2U*++deep.max_variable;
        deep.gates.push_back({out,tail,1}); tail=out;
    }
    deep.outputs={tail,tail^1U};
    const auto deep_truth=lsv::functional_support(deep,solver);
    const auto deep_sat=lsv::functional_support(deep,solver,options);
    require(deep_truth.complete() && deep_sat.complete() &&
            deep_truth.support->outputs==std::vector<std::vector<std::size_t>>{{0},{0}} &&
            deep_sat.support->outputs==deep_truth.support->outputs,"Deep cone traversal/evaluation failed");

    for (const std::size_t count:{7U,12U,13U}) {
        const auto large=absorption(count);
        const auto result=lsv::functional_support(large,solver);
        std::vector<std::size_t> inputs;
        for (std::size_t i=0;i+1<count;++i) inputs.push_back(i);
        require(result.complete() && result.support->outputs==std::vector<std::vector<std::size_t>>(3,inputs),"Multiword truth table/automatic SAT fallback incorrect");
        require(result.sat_queries==(count>12 ? count : 0),"Wrong method selected for structural cone size");
        if (count==13) {
            options.truth_table_max_inputs=13;
            const auto reference=lsv::functional_support(large,solver,options);
            require(reference.complete() && reference.support->outputs==result.support->outputs && reference.sat_queries==0,"Large truth table and SAT disagree");
        }
    }

    options.truth_table_max_inputs=0; options.keep_artifacts=true; options.artifact_directory=dir/"support debug";
    const auto debug=lsv::functional_support(aig,solver,options);
    require(debug.complete() && fs::is_directory(options.artifact_directory/"output-0"/"input-0"),"Support debug queries were not retained");
    std::cout<<"[PASS] exact truth table/SAT supports, cofactor cancellation, sparse/reordered/deep cones, aliases and method threshold\n";
}

void test_random(const lsv::sat::Solver& solver) {
    std::mt19937 random(20261119);
    for (unsigned test=0;test<60;++test) {
        lsv::Aig aig;
        const auto inputs=test%7;
        aig.max_variable=inputs;
        for (unsigned i=1;i<=inputs;++i) aig.inputs.push_back(2*i);
        for (unsigned g=0;g<10;++g) {
            const auto range=2*aig.max_variable+2;
            const auto a=static_cast<unsigned>(random()%range),b=static_cast<unsigned>(random()%range);
            aig.gates.push_back({2U*++aig.max_variable,a,b});
        }
        for (unsigned o=0;o<6;++o) aig.outputs.push_back(static_cast<unsigned>(random()%(2*aig.max_variable+2)));
        const auto expected=brute_support(aig);
        const auto truth=lsv::functional_support(aig,solver);
        require(truth.complete() && truth.support->outputs==expected.outputs,"Packed truth table differs from exhaustive PI flips");
        if (test<14) {
            lsv::FunctionalSupportOptions options; options.truth_table_max_inputs=0;
            const auto sat=lsv::functional_support(aig,solver,options);
            require(sat.complete() && sat.support->outputs==expected.outputs,"SAT support differs from exhaustive PI flips");
        }
    }
    std::cout<<"[PASS] functional supports vs independent exhaustive PI flips for 60 random AIGs\n";
}

void test_unknown_and_validation(const lsv::sat::Solver& solver,const fs::path& dir) {
    lsv::FunctionalSupportOptions options; options.truth_table_max_inputs=0;
    UnknownSat unknown;
    const auto result=lsv::functional_support(reconvergent(),unknown,options);
    require(!result.complete() && !result.support && result.sat_queries==1,"UNKNOWN yielded a partial/approximate support");
    FailingSat failing;
    rejects([&]{lsv::functional_support(reconvergent(),failing,options);},"Support solver failure ignored");
    require(!failing.path.empty() && !fs::exists(failing.path),"Support exception retained temporary files");
    InvalidWitnessSat invalid;
    rejects([&]{lsv::functional_support(reconvergent(),invalid,options);},"Invalid support SAT witness accepted");
    options.timeout_seconds=1e-9;
    const auto timed=lsv::functional_support(reconvergent(),solver,options);
    require(!timed.complete() && timed.timed_out,"Functional support ignored overall time budget");
    options.timeout_seconds=std::numeric_limits<double>::quiet_NaN();
    rejects([&]{lsv::functional_support(reconvergent(),solver,options);},"Invalid timeout accepted");
    options.timeout_seconds=5; options.truth_table_max_inputs=21;
    rejects([&]{lsv::functional_support(reconvergent(),solver,options);},"Unsafe truth table threshold accepted");
    UnusedMaxsat unused;
    lsv::MatchingOptions match_options; match_options.artifact_directory=dir/"incomplete matching";
    const auto match=lsv::match_circuits({absorption(13),reconvergent()},unused,unknown,match_options);
    require(match.status==lsv::MatchingStatus::Unknown && !match.support_complete && match.iterations==0 && unused.calls==0,"Mapping/learning used incomplete functional support");
    require(match.matching_path.empty() && fs::exists(match.directory/"result.txt"),"Incomplete support emitted matching or omitted report");
    require(std::distance(fs::directory_iterator(match.directory),fs::directory_iterator{})==1,"Incomplete support left unnecessary artifacts");
    std::cout<<"[PASS] UNKNOWN/timeout never become functional support, witness validation, exception cleanup and flow gating\n";
}

}  // namespace

int main(int argc,char** argv) {
    try {
        require(argc==2,"Usage: test_functional_support MINISAT");
        Directory directory; lsv::sat::MiniSatSolver solver(argv[1]);
        test_exact_methods(solver,directory.path); test_random(solver);
        test_unknown_and_validation(solver,directory.path);
        return 0;
    } catch (const std::exception& e) {std::cerr<<"[FAIL] "<<e.what()<<'\n';return 1;}
}
