#include <chrono>
#include <iomanip>
#include <iostream>
#include <memory>

#include <dal/platform/platform.hpp>
#include <dal/curve/calibration.hpp>
#include <dal/curve/curveblock.hpp>
#include <dal/curve/ycinstrument.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/math/interp/interp.hpp>
#include <dal/math/interp/interplinear.hpp>
#include <dal/protocol/collateraltype.hpp>
#include <dal/protocol/rateconvention.hpp>
#include <dal/storage/globals.hpp>
#include <dal/time/date.hpp>
#include <dal/time/daybasis.hpp>
#include <dal/time/holidays.hpp>
#include <dal/time/periodlength.hpp>

#include "../../exampletable.hpp"

using namespace Dal;

namespace {
    // Calendar="all" in rateslib means every day is a business day. DAL's Holidays::None()
    // still treats weekends as non-business, so use Unadjusted to avoid rolling IMM/stub dates.
    RateLegConvention_ AnnualLeg() {
        RateLegConvention_ leg;
        leg.paymentLag_ = 0;
        leg.paymentFrequency_ = PeriodLength_("12M");
        leg.dayBasis_ = DayBasis_("ACT_365F");
        leg.accrualHolidays_ = Holidays::None();
        leg.paymentHolidays_ = Holidays::None();
        leg.businessDayConvention_ = BizDayConvention_("Unadjusted");
        leg.paymentConvention_ = BizDayConvention_("Unadjusted");
        return leg;
    }

    RateIndexConvention_ AnnualIndex() {
        RateIndexConvention_ idx;
        idx.forecastTenor_ = PeriodLength_("12M");
        idx.dayBasis_ = DayBasis_("ACT_365F");
        idx.fixingLag_ = 0;
        idx.spotLag_ = 0;
        idx.fixingHolidays_ = Holidays::None();
        idx.accrualHolidays_ = Holidays::None();
        idx.businessDayConvention_ = BizDayConvention_("Unadjusted");
        idx.useProjectionCurve_ = false;
        return idx;
    }

    // 14 knot dates from rateslib Table 6.2: 1 on the value date, 9 IMM/stub dates spanning
    // the first ~2.25y, and 4 annual rolls out to 10y.
    Vector_<Date_> PtirdsKnotDates() {
        return {
            Date_(2022, 1, 1),
            Date_(2022, 3, 15), Date_(2022, 6, 15), Date_(2022, 9, 21), Date_(2022, 12, 21),
            Date_(2023, 3, 15), Date_(2023, 6, 21), Date_(2023, 9, 20), Date_(2023, 12, 20),
            Date_(2024, 3, 15),
            Date_(2025, 1, 1), Date_(2027, 1, 1), Date_(2029, 1, 1), Date_(2032, 1, 1),
        };
    }

    // 13 instruments from rateslib Table 6.2: 9 single-period FRAs (the short end) plus
    // 4 annual-roll vanilla swaps (3y, 5y, 7y, 10y).
    Vector_<Handle_<YCInstrument_>> PtirdsInstruments(const Date_& today) {
        const auto fixedLeg = AnnualLeg();
        const auto floatIdx = AnnualIndex();
        const auto floatLeg = AnnualLeg();
        const auto mk = [&](const Date_& start, const Date_& end, double parPct) {
            return Handle_<YCInstrument_>(
                new Swap_(today, start, end, parPct / 100.0, fixedLeg, floatIdx, floatLeg));
        };
        Vector_<Handle_<YCInstrument_>> v;
        v.reserve(13);
        v.push_back(mk(Date_(2022, 1, 1), Date_(2022, 1, 3), 1.00));   // 1-business-day
        v.push_back(mk(Date_(2022, 3, 15), Date_(2022, 6, 15), 1.05));
        v.push_back(mk(Date_(2022, 6, 15), Date_(2022, 9, 21), 1.12));
        v.push_back(mk(Date_(2022, 9, 21), Date_(2022, 12, 21), 1.16));
        v.push_back(mk(Date_(2022, 12, 21), Date_(2023, 3, 15), 1.21));
        v.push_back(mk(Date_(2023, 3, 15), Date_(2023, 6, 21), 1.27));
        v.push_back(mk(Date_(2023, 6, 21), Date_(2023, 9, 20), 1.45));
        v.push_back(mk(Date_(2023, 9, 20), Date_(2023, 12, 20), 1.68));
        v.push_back(mk(Date_(2023, 12, 20), Date_(2024, 3, 15), 1.92));
        v.push_back(mk(Date_(2022, 1, 1), Date_(2025, 1, 1), 1.68));   // 3y
        v.push_back(mk(Date_(2022, 1, 1), Date_(2027, 1, 1), 2.10));   // 5y
        v.push_back(mk(Date_(2022, 1, 1), Date_(2029, 1, 1), 2.20));   // 7y
        v.push_back(mk(Date_(2022, 1, 1), Date_(2032, 1, 1), 2.07));   // 10y
        return v;
    }

    CurveCalibrationSpec_ BuildSpec(const Date_& today, LogDfScheme_ scheme) {
        CurveCalibrationSpec_ spec;
        spec.today_ = today;
        spec.ccy_ = "USD";
        spec.curveName_ = "ptirds";
        spec.parameterization_ = CurveParameterization_::Value_::LOG_DISCOUNT;
        spec.knotPolicy_ = CurveKnotPolicy_::Value_::INPUT;
        spec.solveMode_ = CurveSolveMode_::Value_::EXACT;
        spec.liborBasis_ = DayBasis_("ACT_365F");
        spec.tolerance_ = 1.0e-10;
        spec.fitTolerance_ = 1.0e-8;
        spec.smoothingWeight_ = 1.0;
        spec.knotDates_ = PtirdsKnotDates();
        spec.instruments_ = PtirdsInstruments(today);
        spec.logDfScheme_ = scheme;
        return spec;
    }

    const char* SchemeName(LogDfScheme_::Value_ s) {
        switch (s) {
            case LogDfScheme_::Value_::LOG_LINEAR: return "log-linear";
            case LogDfScheme_::Value_::LOG_CUBIC_NATURAL: return "log-cubic";
            case LogDfScheme_::Value_::MIXED: return "mixed";
            default: return "?";
        }
    }

    void PrintDfTable(const Vector_<Date_>& dates,
                      const Vector_<>& dfLinear,
                      const Vector_<>& dfCubic,
                      const Vector_<>& dfMixed) {
        Examples::Table_ table("Solved node discount factors (rateslib Table 6.2, 6 dp)",
                               {Examples::LeftCol("Node date", 10), Examples::RightCol("log-linear", 10), Examples::RightCol("log-cubic", 10),
                                Examples::RightCol("mixed", 10)});
        for (int i = 0; i < static_cast<int>(dates.size()); ++i)
            table.AddRow({Date::ToString(dates[i]).c_str(), Examples::FmtFixed(dfLinear[i], 6), Examples::FmtFixed(dfCubic[i], 6),
                          Examples::FmtFixed(dfMixed[i], 6)});
        table.Print();
    }

    // One-year continuously-compounded forward rate at each node: f = -d(log DF)/dt.
    // operator()(from, to) returns the forward DF DF(to)/DF(from) (< 1 for positive rates),
    // so f = -log(DF(to)/DF(from)) / yf over an ACT/365F year, comparable across all schemes.
    double AnnualForward(const DiscountCurve_& curve, const Date_& from, const DayBasis_& basis) {
        const auto to = Date::AddMonths(from, 12);
        const double yf = basis(from, to, nullptr);
        const double fwdDf = curve(from, to); // forward DF = DF(to)/DF(from)
        return -std::log(fwdDf) / yf;
    }

    void PrintForwardTable(const Vector_<Date_>& dates,
                           const DiscountCurve_& linear,
                           const DiscountCurve_& cubic,
                           const DiscountCurve_& mixed,
                           const DayBasis_& basis) {
        Examples::Table_ table("1y forward rates at node dates (%)",
                               {Examples::LeftCol("Node date", 10), Examples::RightCol("log-linear", 10), Examples::RightCol("log-cubic", 10),
                                Examples::RightCol("mixed", 10)});
        // Skip the terminal node: the 1y-ahead date lies beyond the last knot, so the
        // forward there depends on each scheme's extrapolation rule and is not comparable.
        for (int i = 0; i + 1 < static_cast<int>(dates.size()); ++i) {
            const auto& d = dates[i];
            table.AddRow({Date::ToString(d).c_str(), Examples::FmtFixed(AnnualForward(linear, d, basis) * 100.0, 6),
                          Examples::FmtFixed(AnnualForward(cubic, d, basis) * 100.0, 6),
                          Examples::FmtFixed(AnnualForward(mixed, d, basis) * 100.0, 6)});
        }
        table.Print();
    }
} // namespace

int main() {
    RegisterAll_::Init();

    const Date_ today(2022, 1, 1);
    const DayBasis_ basis("ACT_365F");

    std::cout << "interpolate_curve -- discount-curve interpolation (three LOG_DISCOUNT schemes)\n"
              << "Value date: " << Date::ToString(today) << "    14 nodes, 13 IRS/FRA instruments\n";

    // -- Calibrate each scheme --
    auto linSpec = BuildSpec(today, LogDfScheme_::Value_::LOG_LINEAR);
    auto cubSpec = BuildSpec(today, LogDfScheme_::Value_::LOG_CUBIC_NATURAL);
    auto mixSpec = BuildSpec(today, LogDfScheme_::Value_::MIXED);
    const auto calibrate = [](const CurveCalibrationSpec_& spec, double& elapsedMs) {
        const auto t0 = std::chrono::steady_clock::now();
        auto result = CalibrateYieldCurve(spec);
        const auto t1 = std::chrono::steady_clock::now();
        elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        return result;
    };
    double msLin = 0.0, msCub = 0.0, msMix = 0.0;
    const auto rLin = calibrate(linSpec, msLin);
    const auto rCub = calibrate(cubSpec, msCub);
    const auto rMix = calibrate(mixSpec, msMix);

    // -- Read back node DFs --
    const auto* cLin = dynamic_cast<const DiscountLogDF_*>(rLin.curve_.get());
    const auto* cCub = dynamic_cast<const DiscountLogDF_*>(rCub.curve_.get());
    const auto* cMix = dynamic_cast<const DiscountLogDF_*>(rMix.curve_.get());
    REQUIRE(cLin && cCub && cMix, "calibrated curve is not a DiscountLogDF_");

    const auto dates = cLin->NodeDates();
    PrintDfTable(dates, cLin->NodeDF(), cCub->NodeDF(), cMix->NodeDF());

    // -- Forward-rate comparison --
    PrintForwardTable(dates, *cLin, *cCub, *cMix, basis);

    // -- Repricing residuals --
    Examples::Table_ resTable("Repricing residuals and calibration time (per scheme)",
                              {Examples::LeftCol("Scheme", 12), Examples::RightCol("Max abs residual", 18), Examples::RightCol("RMS residual", 18),
                               Examples::LeftCol("Fit", 12), Examples::RightCol("Time (ms)", 10)});
    const auto addResRow = [&](const CurveCalibrationDiagnostics_& d, LogDfScheme_::Value_ scheme, double elapsedMs) {
        resTable.AddRow({SchemeName(scheme), ExampleFloat(d.maxAbsResidual_, 3), ExampleFloat(d.rmsResidual_, 3),
                         d.usedApproximateFit_ ? "approx fit" : "exact solve", Examples::FmtMs(elapsedMs)});
    };
    addResRow(rLin.diagnostics_, LogDfScheme_::Value_::LOG_LINEAR, msLin);
    addResRow(rCub.diagnostics_, LogDfScheme_::Value_::LOG_CUBIC_NATURAL, msCub);
    addResRow(rMix.diagnostics_, LogDfScheme_::Value_::MIXED, msMix);
    resTable.Print();
    Examples::PrintPerformanceTable({{"log-linear calibration", "Native C++", "14 nodes, 13 quotes", msLin, ""},
                                     {"log-cubic calibration", "Native C++", "14 nodes, 13 quotes", msCub, ""},
                                     {"mixed calibration", "Native C++", "14 nodes, 13 quotes", msMix, ""}});

    return 0;
}
