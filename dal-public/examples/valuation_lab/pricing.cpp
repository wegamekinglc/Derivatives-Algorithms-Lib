#include <dal-public/src/exercisepolicyrisk.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/pricingregistry.hpp>
#include <dal-public/src/valuationsnapshot.hpp>

#include "../../../dal-cpp/examples/mccomparison.hpp"
#include "lab.hpp"

using namespace Dal;

namespace Lab {
    void Settlement() {
        const auto fixed = TODAY.AddDays(-7);
        const auto trade = NewScriptProduct("fixed", {Cell_(fixed)}, {"coupon PAYS FIX(EQ[A]) ON 2027-09-28"});
        const auto model = NewBSModelData("BS", 100., 0.2, 0.05, 0.);
        ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        valuation.fixings_.reset(new MarketFixingSnapshot_({{"EQ[A]", {{DateTime_(fixed), 91.}}}}));
        MonteCarloSettings_ simulation;
        simulation.enableAad_ = true;
        const auto saved = CaptureScriptValuation(trade, model, 128, valuation, simulation);
        const auto pv = 91. * std::exp(-0.05);
        Check("unpaid_pv", saved.values_.at("PV"), pv);
        Check("unpaid_rate", saved.values_.at("d_rate"), -pv);

        valuation.fixings_.reset(new MarketFixingSnapshot_({{"EQ[A]", {{DateTime_(fixed), 105.}}}}));
        Check("corrected_pv", ValueByMonteCarlo(trade, model, 128, valuation, simulation).at("PV"), 105. * std::exp(-0.05));
        Check("replayed_pv", ReplayValuation(saved.archive_, saved.fingerprint_).at("PV"), pv);
        std::cout << "Original archive fingerprint " << saved.fingerprint_ << '\n';
    }

    void Engines() {
        PricingRequest_ request;
        request.evaluationDate_ = TODAY;
        request.model_ = NewBSModelData("BS", 100., 0.2, 0.05, 0.);
        request.contract_ = EquityVanilla_{OptionType_("PUT"), 100., {END}};
        request.riskOrder_ = 1;
        auto registry = MakePricingRegistry();
        const auto plan = registry.Select(request);
        const auto value = plan.Value(request);
        Check("european_pv", value.price_, 5.5735260223, 1e-8);
        Check("european_delta", value.risks_.at("Delta"), -0.3631693488, 1e-8);
        auto moved = request;
        moved.model_ = NewBSModelData("BS", 105., 0.2, 0.05, 0.);
        Check("same_engine_pv", plan.Value(moved).price_, ValueByPricingMethod(moved).price_);

        request.riskOrder_ = 0;
        request.contract_ = EquityVanilla_{OptionType_("PUT"), 100., {MID, END}};
        for (const auto& row : registry.Inspect(request))
            std::cout << row.id_ << "  " << (row.candidate_.reason_.empty() ? "eligible" : row.candidate_.reason_) << '\n';
        const auto pde = registry.Value(request);
        REQUIRE(pde.method_ == "PDE" && pde.price_ > value.price_, "Unexpected Bermudan selection or premium");
        Report("bermudan_pde", pde.price_);
        request.method_ = "MonteCarlo";
        Check("bermudan_lsmc", registry.Value(request).price_, pde.price_, 0.05);
    }

    void Policy() {
        ExercisePolicyRequest_ request;
        const String_ exercise = "EXERCISE MAX(100 - SPOT(), 0)";
        request.inputs_.product_ = NewScriptProduct("put", {Cell_(MID), Cell_(END)}, {exercise, exercise});
        request.inputs_.model_ = NewBSModelData("BS", 100., 0.2, 0.05, 0.);
        request.valuation_.evaluationDate_ = TODAY;
        request.paths_ = 4096;
        request.simulation_.lsmcTrainingPaths_ = 4096;
        request.simulation_.smooth_ = 0.5;
        request.bumps_ = {{"model:0", 0.5}, {"model:1", 0.01}};
        const auto report = AnalyzeExercisePolicy(request);
        Report("hard_pv", report.hardPrice_);
        Report("smooth_pv", report.smoothPrice_);
        const auto& spot = report.risks_.front();
        REQUIRE(spot.axis_.label_ == "spot", "Expected a BS spot axis");
        Report("frozen_delta", spot.frozen_);
        Report("policy_delta", spot.policy_);
        Check("retrained_delta", spot.retrained_, spot.frozen_ + spot.policy_);
        Report("reprice_delta", report.differences_.front().gradient_);
        Check("mixed_spot_vol", report.hessian_(0, 1), report.hessian_(1, 0));

        for (const auto& mode : {"Frozen", "RetrainedBump"}) {
            request.simulation_.lsmcPolicyRiskMode_ = mode;
            const auto first = Examples::CompareFirstOrder(String_(mode) + " (core MC)", *request.inputs_.product_, request.inputs_.model_,
                                                           request.paths_, request.valuation_, request.simulation_);
            REQUIRE(std::abs(first.aggregated_ / request.paths_ - report.smoothPrice_) <= 1e-9, "Policy price differs from MC");
            const auto delta = request.simulation_.lsmcPolicyRiskMode_ == "Frozen" ? spot.frozen_ : spot.retrained_;
            REQUIRE(std::abs(first["spot"] - delta) <= 1e-8, "Policy delta differs from MC");
        }
    }
} // namespace Lab
