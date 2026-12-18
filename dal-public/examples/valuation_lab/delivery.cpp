#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/gsrtermsnapshot.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/valuationsnapshot.hpp>

#include "lab.hpp"

using namespace Dal;

namespace Lab {
    void Delivery() {
        const Date_ maturity(2028, 9, 28);
        const auto curve = [&](const String_& key, double logDf) { return DiscountLogDFNew(key, "USD", {TODAY, maturity}, {0., logDf}); };
        const GsrTermProjection_ direct{"A", "3M", curve("A", -0.08), "", ""};
        const GsrTermProjection_ spread{"B", "3M", curve("spread", -0.02), "A", "3M"};
        const auto rates = SnapshotGSRTermCurves("usd", "OIS", "CSA1", curve("ois", -0.04), {spread, direct}, {TODAY, maturity});
        const auto vol = NewGSRVolData("vol", {TODAY}, {0.}, {TODAY}, {1.});
        const auto model = NewGSRModelData("gsr", rates, vol);
        const String_ coupon = "swap PAYS FIX(IR[USD,TERM,B,3M,2027-09-28,2027-12-28,ACT_365F]) "
                               "- FIX(IR[USD,TERM,A,3M,2027-09-28,2027-12-28,ACT_365F]) ON 2027-12-28";
        const auto trade = NewScriptProduct("delivery", {Cell_("STREAM swap"), Cell_(END), Cell_(END)}, {"USD", "EXERCISE INTO swap", coupon});
        ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        const auto value = CaptureScriptValuation(trade, model, 128, valuation);
        const double difference = (std::exp(0.10 * 91 / 731) - std::exp(0.08 * 91 / 731)) / (91. / 365.);
        Check("term_spread_pv", value.values_.at("PV"), difference * std::exp(-0.04 * 456 / 731));
        Check("delivery_replay", ReplayValuation(value.archive_, value.fingerprint_).at("PV"), value.values_.at("PV"));

        // An exercise decision in the past leaves the delivered stream outstanding.
        const auto delivered = NewScriptProduct("past", {Cell_("STREAM swap"), Cell_(TODAY.AddDays(-7)), Cell_(maturity)},
                                                {"USD", "EXERCISE INTO swap", "swap PAYS 0.03"});
        valuation.amcExerciseHistoryThrough_ = TODAY;
        valuation.amcExercisedStream_ = "swap";
        Check("delivered_coupon", CaptureScriptValuation(delivered, model, 128, valuation).values_.at("PV"), 0.03 * std::exp(-0.04));
    }

    void Currency() {
        const Handle_<HybridBSEquityData_> share(new HybridBSEquityData_("stock", "EQ[A]", "EUR", "stock", 100., 0.2, 0.01));
        HybridSettings_ settings;
        settings.domesticCurrency_ = "USD";
        settings.components_ = {Handle_<HybridComponentData_>(new HybridDeterministicRateData_("cash", "USD", 0.05)),
                                Handle_<HybridComponentData_>(new HybridFxBasketData_("euro", "USD", "EUR", "fx", 1.2, 0.1, 0.03, {share}))};
        settings.correlation_ = AssembleHybridCorrelation("rho", settings.components_, {{"fx", "stock", 0.4}});
        const auto model = NewHybridModelData("cross", settings);
        ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = TODAY;
        MonteCarloSettings_ simulation;
        simulation.enableAad_ = true;
        const auto price = [&](const String_& payoff) {
            const auto trade = NewScriptProduct("stock", {Cell_(END)}, {"pay PAYS " + payoff});
            return ValueByMonteCarlo(trade, model, 32768, valuation, simulation);
        };
        const auto quanto = price("FIX(EQ[A])");
        const auto converted = price("FIX(EQ[A]) * FIX(FX[EUR/USD])");
        const double expected = 100. * std::exp(0.03 - 0.01 - 0.4 * 0.1 * 0.2 - 0.05);
        Check("quanto_pv", quanto.at("PV"), expected, 0.02);
        Check("quanto_fx_vega", quanto.at("d_vol:FX[EUR/USD]"), -0.4 * 0.2 * expected, 0.02);
        Check("converted_pv", converted.at("PV"), 120. * std::exp(-0.01), 0.03);
        Check("converted_fx_delta", converted.at("d_spot:FX[EUR/USD]"), 100. * std::exp(-0.01), 0.03);
    }
} // namespace Lab
