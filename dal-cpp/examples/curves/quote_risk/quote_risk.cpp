#include <iomanip>
#include <iostream>
#include <memory>
#include <string>

#include <dal/platform/platform.hpp>
#include <dal/curve/curveblock.hpp>
#include <dal/curve/piecewiseconstant.hpp>
#include <dal/curve/quoteriskaggregation.hpp>
#include <dal/curve/quoteriskprovenance.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/curve/ycinstrument.hpp>
#include <dal/indice/fixingsnapshot.hpp>
#include <dal/platform/initall.hpp>
#include <dal/time/holidays.hpp>

#include "../../exampletable.hpp"

using namespace Dal;

namespace {
    RateIndexConvention_ Index() {
        RateIndexConvention_ result;
        result.forecastTenor_ = PeriodLength_("6M");
        result.dayBasis_ = DayBasis_("ACT_365F");
        result.businessDayConvention_ = BizDayConvention_("Unadjusted");
        result.fixingHolidays_ = Holidays::None();
        result.accrualHolidays_ = Holidays::None();
        result.collateral_ = CollateralType_(CollateralType_::Value_::OIS);
        return result;
    }

    CurveCalibrationSpec_ CalibrationSpec() {
        CurveCalibrationSpec_ spec;
        spec.today_ = Date_(2025, 1, 2);
        spec.ccy_ = "USD";
        spec.curveName_ = "usd_quote_risk";
        spec.targetCollateral_ = CollateralType_(CollateralType_::Value_::OIS);
        spec.parameterization_ = CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD;
        spec.knotPolicy_ = CurveKnotPolicy_::Value_::INPUT;
        spec.solveMode_ = CurveSolveMode_::Value_::EXACT;
        spec.liborBasis_ = DayBasis_("ACT_365F");
        spec.tolerance_ = 1.0e-10;
        spec.initialGuess_ = 0.02;
        // A piecewise-constant forward applies to the right of its knot, so a maturity at the
        // last knot leaves that forward unconstrained and the residual Jacobian rank-deficient
        // (the calibration driver then withholds the effective inverse). Anchor knot 0 at today
        // and mature instrument i at knot i + 1, the canonical well-posed shape.
        spec.knotDates_ = {spec.today_, Date::AddMonths(spec.today_, 6), Date::AddMonths(spec.today_, 12), Date::AddMonths(spec.today_, 24)};

        const Handle_<DiscountCurve_> known(NewDiscountPWC("known_usd", spec.ccy_, PiecewiseConstant_(spec.knotDates_, {0.020, 0.023, 0.026, 0.029})));
        const CurveBlock_ knownBlock(known, spec.liborBasis_);
        const RateIndexConvention_ index = Index();
        for (int i = 1; i < static_cast<int>(spec.knotDates_.size()); ++i) {
            const Date_& maturity = spec.knotDates_[i];
            const Handle_<YCInstrument_> prototype(new Deposit_(spec.today_, spec.today_, maturity, 0.0, index));
            const double quote = (*prototype->Precompute(Handle_<YieldCurve_>()))(knownBlock);
            spec.instruments_.push_back(Handle_<YCInstrument_>(new Deposit_(spec.today_, spec.today_, maturity, quote, index)));
        }
        return spec;
    }

    RateTradeDefinition_ Trade(const CurveCalibrationSpec_& spec) {
        DepositTradeTerms_ terms;
        terms.notional_ = 1'000'000.0;
        terms.contractRate_ = 0.022;
        terms.lend_ = true;
        terms.index_ = Index();
        terms.discountComponentKey_ = "discount";
        return {"deposit-1", RateInstrumentType_::Value_::DEPOSIT, spec.today_, spec.today_, spec.knotDates_.back(), Ccy_(spec.ccy_), terms};
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const CurveCalibrationSpec_ spec = CalibrationSpec();
    CurveCalibrationOptions_ options;
    options.computeForwardJacobian_ = false;
    const auto [calibration, calMs] = Examples::TimedMedian(
        [&] { return std::make_shared<CurveCalibrationResult_>(CalibrateYieldCurve(spec, options)); }, 1, 5);

    RatePricingMarket_ market;
    market.valuationTime_ = DateTime_(spec.today_, 9, 0);
    market.resultCurrency_ = Ccy_(spec.ccy_);
    market.curveComponents_["discount"] = Handle_<DiscountCurve_>(std::shared_ptr<const DiscountCurve_>(calibration, calibration->curve_.get()));
    market.fixings_ = Handle_<MarketFixingSnapshot_>(new MarketFixingSnapshot_());

    RateQuoteRiskProvenanceConfig_ config;
    config.calibrationId_ = "usd-ois";
    config.componentKeyByParameterBlock_[spec.curveName_] = "discount";
    const auto [provenance, provMs] =
        Examples::TimedMedian([&] { return BuildSingleCurveQuoteRiskProvenance(spec, *calibration, options, market, config); }, 1, 5);
    REQUIRE(provenance.Available(), provenance.Reason());
    const auto trade = Trade(spec);
    const auto [risk, aggMs] = Examples::TimedMedian([&] { return AggregateRatePortfolioQuoteRisk({trade}, market, {provenance}); }, 1, 5);
    REQUIRE(risk.provenanceFailures_.empty(), "Quote-risk aggregation reported a provenance failure");
    REQUIRE(risk.policy_ == "UnconvertedByActualPvCcy", "Unexpected quote-risk currency policy");

    std::cout << "axis scheme: " << provenance.Axis().scheme_ << '\n';
    std::cout << "axis fingerprint: " << provenance.Axis().fingerprint_ << '\n';
    std::cout << "state scheme: " << provenance.State().scheme_ << '\n';
    std::cout << "state fingerprint: " << provenance.State().fingerprint_ << '\n';
    std::cout << "policy: " << risk.policy_ << '\n';
    Examples::Table_ table("Quote risk by market instrument",
                           {Examples::LeftCol("Quote key", 28), Examples::LeftCol("Currency", 8), Examples::RightCol("dPV/dDecimalQuote", 18),
                            Examples::RightCol("DV01", 16)});
    for (const auto& bucket : risk.buckets_)
        table.AddRow({bucket.quoteKey_.c_str(), bucket.actualPvCcy_.String(), ExampleFloat(bucket.dPvDDecimalQuote_, 6),
                      ExampleFloat(bucket.dv01_, 6)});
    table.Print();
    Examples::PrintPerformanceTable({{"Curve calibration", "Native C++", "3 deposits", calMs, "median of 5"},
                                     {"Quote-risk provenance", "Native C++", "1 curve", provMs, "median of 5"},
                                     {"Portfolio quote-risk aggregation", "Native C++", "1 trade, 3 buckets", aggMs, "median of 5"}});
    return 0;
}
