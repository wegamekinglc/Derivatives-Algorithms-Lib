#include <dal/platform/platform.hpp>

#include <array>
#include <cmath>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#include <dal/curve/curveinstrumentcalibration.hpp>
#include <dal/curve/curvescript.hpp>
#include <dal/curve/jointcalibration.hpp>
#include <dal/curve/quoteriskaggregation.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/platform/initall.hpp>

#include "../../exampletable.hpp"

using namespace Dal;

namespace {
    const Date_ TODAY(2027, 1, 6), SIX_MONTHS(2027, 7, 6), YEAR(2028, 1, 6);
    constexpr double NOTIONAL = 1'000'000., SPREAD = .0015, BP = 1.e-4;
    using Quotes_ = std::array<double, 3>;

    RateLegConvention_ Leg(const char* tenor) {
        RateLegConvention_ leg;
        leg.paymentFrequency_ = PeriodLength_(tenor);
        leg.dayBasis_ = DayBasis_("ACT_360");
        leg.businessDayConvention_ = leg.paymentConvention_ = BizDayConvention_("Unadjusted");
        return leg;
    }

    RateIndexConvention_ IndexFor(const char* tenor) {
        RateIndexConvention_ index;
        index.useProjectionCurve_ = true;
        index.forecastTenor_ = PeriodLength_(tenor);
        index.dayBasis_ = DayBasis_("ACT_360");
        index.businessDayConvention_ = BizDayConvention_("Unadjusted");
        index.fixingLag_ = 0;
        return index;
    }

    JointMultiCurveCalibrationSpec_ Calibration(const Quotes_& q) {
        JointMultiCurveCalibrationSpec_ spec;
        spec.today_ = TODAY;
        spec.ccy_ = "AUD";
        spec.tolerance_ = 1.e-11;
        spec.initialGuess_ = .03;
        JointCurveDeclaration_ discount;
        discount.curveName_ = "ois";
        discount.parameterization_ = CurveParameterization_::Value_::LOG_DISCOUNT;
        discount.knotDates_ = {YEAR};
        auto six = discount, three = discount;
        six.calibrateDiscountCurve_ = three.calibrateDiscountCurve_ = false;
        six.curveName_ = "six";
        three.curveName_ = "three";
        six.targetTenor_ = PeriodLength_("6M");
        three.targetTenor_ = PeriodLength_("3M");
        discount.instruments_.emplace_back(new Deposit_(TODAY, YEAR, q[0], DayBasis_("ACT_360")));
        six.instruments_.emplace_back(new Swap_(TODAY, TODAY, YEAR, q[1], Leg("6M"), IndexFor("6M"), Leg("6M")));
        three.instruments_.emplace_back(new BasisSwap_(TODAY, TODAY, YEAR, q[2], IndexFor("3M"), Leg("3M"), IndexFor("6M"), Leg("6M")));
        spec.curves_ = {discount, six, three};
        return spec;
    }

    RateTradeDefinition_ Trade() {
        BasisTradeTerms_ terms;
        terms.notional_ = NOTIONAL;
        terms.contractSpread_ = SPREAD;
        terms.receiveReferencePaySpread_ = false;
        terms.spreadLeg_ = Leg("3M");
        terms.referenceLeg_ = Leg("6M");
        terms.spreadIndex_ = IndexFor("3M");
        terms.referenceIndex_ = IndexFor("6M");
        terms.spreadFixingIdentity_ = {"AUD-3M", 11, 0};
        terms.referenceFixingIdentity_ = {"AUD-6M", 11, 0};
        terms.discountComponentKey_ = "ois";
        terms.spreadForecastComponentKey_ = "three";
        terms.referenceForecastComponentKey_ = "six";
        return {"basis", RateInstrumentType_("BASIS_SWAP"), TODAY, TODAY, SIX_MONTHS, Ccy_("AUD"), terms};
    }

    RatePricingMarket_ Market(const JointMultiCurveCalibrationResult_& fit) {
        RatePricingMarket_ market;
        market.valuationTime_ = DateTime_(TODAY);
        market.resultCurrency_ = Ccy_("AUD");
        market.fixings_.reset(new MarketFixingSnapshot_());
        market.curveComponents_ = {{"ois", fit.discountCurves_.at(CollateralType_("OIS"))},
                                   {"six", fit.forwardCurves_.at(PeriodLength_("6M"))},
                                   {"three", fit.forwardCurves_.at(PeriodLength_("3M"))}};
        return market;
    }

    using Script_ = Handle_<CalibrationInstrument_>;

    Script_ Reload(const Script_& source) { return LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(source)); }

    struct Scripts_ {
        Script_ deposit_, swap_, basis_, trade_;
    };

    CurveInstrumentCalibrationResult_ ScriptMeasures(const Scripts_& scripts, const Quotes_& quotes, bool derivatives = false) {
        CurveInstrumentCalibrationSpec_ spec;
        spec.geometry_.ccy_ = "AUD";
        spec.geometry_.today_ = TODAY;
        spec.valuation_.evaluationDate_ = TODAY;
        spec.geometry_.parameterization_ = CurveParameterization_::Value_::LOG_DISCOUNT;
        spec.geometry_.knotDates_ = {TODAY, YEAR};
        spec.valuation_.fixings_.reset(new MarketFixingSnapshot_());
        spec.market_.routes_ = {{"AUD.OIS"}};
        CurveInstrumentCalibrationOptions_ options;
        options.jacobianMode_ = CalibrationDerivative_::Value_::AAD;
        const auto fit = [&](const Script_& instrument, const String_& measure, const String_& unit, double value) {
            const auto quote = NewCalibrationMarketQuote("quote", value, CalibrationValueUnit_::Parse(unit));
            spec.observations_ = {NewCalibrationObservation("fit", instrument, measure, quote, 1.e-11)};
            const auto result = CalibrateCurveInstruments(spec, options);
            REQUIRE(result.fitWithinTolerance_, "Script calibration missed its quote");
            return result;
        };
        const auto discount = fit(scripts.deposit_, "ParRate", "Rate", quotes[0]);
        spec.market_.discountCurves_[CollateralType_("OIS")] = discount.curve_;
        const auto project = [&](const PeriodLength_& tenor) {
            spec.geometry_.calibrateDiscountCurve_ = false;
            spec.geometry_.targetTenor_ = tenor;
            spec.market_.routes_.push_back({CurveScriptProjectionRoute(Ccy_("AUD"), tenor), true, CollateralType_("OIS"), tenor});
        };
        project(PeriodLength_("6M"));
        const auto six = fit(scripts.swap_, "ParRate", "Rate", quotes[1]);
        spec.market_.forwardCurves_[PeriodLength_("6M")] = six.curve_;
        project(PeriodLength_("3M"));
        const auto three = fit(scripts.basis_, "BasisSpread", "BasisSpread", quotes[2]);
        const auto price = NewCalibrationMarketQuote("pv", 0., CalibrationValueUnit_::Parse("Price:AUD"));
        spec.observations_.push_back(NewCalibrationObservation("trade", scripts.trade_, "Price", price, 1.));
        return PreparedCurveInstruments_(spec, options).Evaluate(three.parameters_, derivatives);
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const Quotes_ quotes{.03, .036, .0012};
    const auto spec = Calibration(quotes);
    JointMultiCurveCalibrationOptions_ options;
    options.computeEffJacobianInverse_ = true;
    const auto [fit, jointMs] = Examples::TimedMedian([&] { return CalibrateJointMultiCurve(spec, options); }, 1, 3);
    REQUIRE(fit.jointMaxAbsResidual_ < spec.tolerance_ && fit.jacobianModeUsed_ == "ANALYTIC", "Joint fit failed");
    const auto& j = fit.jacobianAtSolution_;
    REQUIRE(j.Rows() == 3 && j.Cols() == 3 && std::abs(j(2, 1)) > .1 && std::abs(j(2, 2)) > .1, "Missing basis dependency");
    const auto market = Market(fit);
    const auto provenance =
        BuildJointMultiCurveQuoteRiskProvenance(spec, fit, options, market, {"aud", {{"curve:0", "ois"}, {"curve:1", "six"}, {"curve:2", "three"}}});
    REQUIRE(provenance.Available(), provenance.Reason());
    const auto trade = Trade();
    const auto [risk, riskMs] = Examples::TimedMedian([&] { return AggregateRatePortfolioQuoteRisk({trade}, market, {provenance}); }, 1, 5);
    REQUIRE(risk.provenanceFailures_.empty() && risk.buckets_.size() == 3, "Incomplete quote risk");
    const auto& terms = std::get<BasisTradeTerms_>(trade.terms_);
    const BasisSwap_ swap(TODAY, TODAY, SIX_MONTHS, SPREAD, terms.spreadIndex_, terms.spreadLeg_, terms.referenceIndex_, terms.referenceLeg_);
    const auto instrument = [&](int i) -> const YCInstrument_& { return *spec.curves_[i].instruments_.front(); };
    const Ccy_ aud("AUD");
    const Scripts_ scripts{Reload(NewDepositScriptInstrument(dynamic_cast<const Deposit_&>(instrument(0)), {"deposit", aud, "AUD.OIS"})),
                           Reload(NewSwapScriptInstrument(dynamic_cast<const Swap_&>(instrument(1)), {"swap", aud, "AUD.OIS"})),
                           Reload(NewBasisSwapScriptInstrument(dynamic_cast<const BasisSwap_&>(instrument(2)), {"basis-1y", aud, "AUD.OIS"})),
                           Reload(NewBasisSwapScriptInstrument(swap, {"basis-6m", aud, "AUD.OIS", NOTIONAL}))};
    const auto native = PriceRateTrade(trade, market);
    const auto [script, scriptMs] = Examples::TimedOnce([&] { return ScriptMeasures(scripts, quotes, true); });
    REQUIRE(std::abs(script.modelMeasures_[0] - quotes[2]) < spec.tolerance_, "Script did not recover the basis quote");
    REQUIRE(std::abs(script.quoteJacobian_(0, 0) - j(2, 2)) < 1.e-10, "Script and joint 3M derivatives differ");
    const double price = script.modelMeasures_[1];
    REQUIRE(native.succeeded_ && std::abs(native.pv_ - price) < 1.e-7, "Script and native basis prices differ");

    Examples::Table_ summary("Joint tenor-basis calibration & 6M basis PV (AUD)",
                             {Examples::LeftCol("Metric", 34), Examples::RightCol("Value", 18)});
    summary.AddRow({"d(1Y basis)/dlogDF (OIS)", Examples::FmtFixed(j(2, 0), 6)});
    summary.AddRow({"d(1Y basis)/dlogDF (6M)", Examples::FmtFixed(j(2, 1), 6)});
    summary.AddRow({"d(1Y basis)/dlogDF (3M)", Examples::FmtFixed(j(2, 2), 6)});
    summary.AddRow({"6M basis PV native (AUD)", Examples::FmtFixed(native.pv_, 6)});
    summary.AddRow({"6M basis PV script (AUD)", Examples::FmtFixed(price, 6)});
    summary.Print(std::cout, true);

    Examples::Table_ dv01Table("Quote DV01 comparison (AUD/bp)",
                               {Examples::LeftCol("Curve", 12), Examples::RightCol("AAD DV01", 15), Examples::RightCol("Script refit", 15),
                                Examples::RightCol("Abs diff", 12)});
    const std::map<String_, size_t> quoteIndex{{"curve:0", 0}, {"curve:1", 1}, {"curve:2", 2}};
    Examples::ScopedClock_ refitClock;
    for (const auto& bucket : risk.buckets_) {
        const auto i = quoteIndex.at(bucket.residualBlock_);
        auto up = quotes, down = quotes;
        up[i] += BP;
        down[i] -= BP;
        const auto reprice = [&](const Quotes_& q) {
            const auto values = ScriptMeasures(scripts, q);
            REQUIRE(std::abs(values.modelMeasures_[0] - q[2]) < spec.tolerance_, "Script did not recover the bumped basis quote");
            return values.modelMeasures_[1];
        };
        const double refit = .5 * (reprice(up) - reprice(down));
        dv01Table.AddRow({spec.curves_[i].curveName_.c_str(), Examples::FmtFixed(bucket.dv01_, 6), Examples::FmtFixed(refit, 6),
                          Examples::FmtSci(std::abs(bucket.dv01_ - refit), 2)});
        REQUIRE(std::abs(bucket.dv01_ - refit) < 1.e-5, "Quote risk failed the independent script refit");
    }
    const double refitMs = refitClock.ElapsedMs();
    dv01Table.Print();

    Examples::PrintPerformanceTable({{"Joint multi-curve calibration", AAD::CurrentEngine().c_str(), "3 curves (3x3)", jointMs, "median of 3"},
                                     {"Portfolio quote DV01 (AAD)", AAD::CurrentEngine().c_str(), "3 buckets", riskMs, "median of 5"},
                                     {"Staged script evaluation", AAD::CurrentEngine().c_str(), "3 stages", scriptMs, ""},
                                     {"Staged script refit FD (6x)", AAD::CurrentEngine().c_str(), "3 quotes +/-1bp", refitMs,
                                      Examples::FmtSpeedup(refitMs / riskMs) + " AAD speedup"}});
    return 0;
}
