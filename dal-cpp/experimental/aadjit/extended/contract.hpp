#pragma once

#include "../script/contract.hpp"

namespace Dal::JitStudy::Extended {
    constexpr std::array<std::string_view, 10> PRODUCTS{"basket",   "spread",       "worst",    "beststrip", "bermput",
                                                        "bermcall", "bermstraddle", "bondcall", "cap",       "swaption"};
    constexpr double WIDTH = 0.5;
    constexpr double EQUITY_RHO = 0.35;
    constexpr double GSR_RHO = 0.25;
    constexpr size_t TRAINING = 4096;

    enum class Family_ { EQUITY, EXERCISE, RATES };

    struct Instruction_ {
        int op_;
        size_t slot_ = 0;
        double value_ = 0.0;
    };

    struct Fit_ {
        double mean_, sigma_;
        std::vector<double> coefficients_;
    };

    struct Event_ {
        double t_, dt_;
        std::vector<Instruction_> ops_;
        std::vector<double> maturities_;
    };

    struct Contract_ {
        std::string_view name_;
        Family_ family_;
        Inputs_ inputs_;
        size_t steps_;
        size_t offset_ = 0;
        double trainNs_ = 0.0;
        std::vector<Event_> events_;
        std::vector<Fit_> policy_;

        explicit Contract_(std::string_view name);
    };

    Result_ Native(const Contract_& c, size_t paths);
    double DoublePrice(const Contract_& c, const Inputs_& x, size_t paths);
    Mc::Engine_ MakeAadet(const Contract_& c, const Inputs_& x, size_t workers);
    Mc::Engine_ MakeAdept(const Contract_& c, const Inputs_& x, size_t workers);
    Mc::Engine_ MakeJit(const Contract_& c, const Inputs_& x, size_t workers);
} // namespace Dal::JitStudy::Extended
