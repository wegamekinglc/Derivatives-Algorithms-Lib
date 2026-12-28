#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/curve/eventcalibration.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/platform/initall.hpp>

#include "../../exampletable.hpp"
#include "../meetingmarket.hpp"

using namespace Dal;
using namespace Dal::MeetingExample;

namespace {
    const Vector_<EventRatePeriod_> PERIODS{{"OIS1", TODAY, Date_(2029, 12, 17)},
                                            {"OIS2", TODAY, Date_(2029, 12, 28)},
                                            {"OIS3", TODAY, Date_(2030, 1, 9)},
                                            {"Term1", TODAY, Date_(2030, 1, 3), true},
                                            {"Term2", Date_(2029, 12, 10), Date_(2030, 1, 10), true}};
    const Vector_<> QUOTES{.040470169573663124, .039605049159934617, .039786419768397113, .041431576363259247, .041006919297828494};

    void PrintFit(const TermCurveBook_& book, const EventCurveRates_<>& fit) {
        Examples::Table_ quoteTable("Joint fit of single-period ACT/360 rates (bp)",
                                    {Examples::LeftCol("Quote", 8), Examples::RightCol("Market", 14), Examples::RightCol("Fitted", 14),
                                     Examples::RightCol("Residual", 14)});
        for (size_t i = 0; i < PERIODS.size(); ++i) {
            const auto& row = PERIODS[i];
            const double factor =
                row.projectTerm_ ? book.ProjectionFactor(CSA, TERM, row.start_, row.end_) : book.Discount(CSA, row.start_, row.end_);
            const double model = (1. / factor - 1.) * 360. / (row.end_ - row.start_);
            const double error = (model - QUOTES[i]) * 1.e4;
            REQUIRE(std::abs(error) < 1.e-7, "Repricing failed for " + row.id_);
            quoteTable.AddRow({row.id_.c_str(), ExampleFloat(QUOTES[i] * 1.e4, 8), ExampleFloat(model * 1.e4, 8), ExampleFloat(error, 8)});
        }
        quoteTable.Print(std::cout, true);

        Examples::Table_ paramTable("Fitted meeting-turn parameters (bp)",
                                    {Examples::LeftCol("Parameter", 14), Examples::RightCol("Fitted (bp)", 14)});
        for (size_t i = 0; i < fit.discount_.size(); ++i)
            paramTable.AddRow({DISCOUNT.ParameterIds()[i].c_str(), ExampleFloat(fit.discount_[i] * 1.e4, 6)});
        for (size_t i = 0; i < fit.spread_.size(); ++i)
            paramTable.AddRow({SPREAD.ParameterIds()[i].c_str(), ExampleFloat(fit.spread_[i] * 1.e4, 6)});
        paramTable.Print();
    }

    double PrintRisk(const PreparedEventCalibration_& plan, const Vector_<>& aadRisks, const Script::ScriptValuationSettings_& settings) {
        const auto revalue = [&](const Vector_<>& bumps) {
            const auto bumped = plan.Fit(bumps);
            return Market(bumped.discount_, bumped.spread_).Price(COUPON, settings);
        };
        Examples::Table_ table("1M coupon quote risk (USD/bp)",
                               {Examples::LeftCol("Quote", 8), Examples::RightCol("AAD", 15), Examples::RightCol("Bump and refit", 15),
                                Examples::RightCol("Abs diff", 12)});
        Examples::ScopedClock_ clock;
        for (size_t i = 0; i < QUOTES.size(); ++i) {
            auto up = QUOTES, down = QUOTES;
            up[i] += 1.e-6;
            down[i] -= 1.e-6;
            const double fd = 50. * (revalue(up) - revalue(down));
            REQUIRE(std::abs(aadRisks[i] - fd) < 1.e-6, "Risk mismatch for " + plan.QuoteIds()[i]);
            table.AddRow({plan.QuoteIds()[i].c_str(), ExampleFloat(aadRisks[i], 6), ExampleFloat(fd, 6),
                          Examples::FmtSci(std::abs(aadRisks[i] - fd), 2)});
        }
        const double fdMs = clock.ElapsedMs();
        table.Print();
        return fdMs;
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
    const auto [fit, fitMs] = Examples::TimedMedian([&] { return plan.Fit(QUOTES); }, 1, 5);
    const auto book = Market(fit.discount_, fit.spread_);
    PrintFit(book, fit);
    std::cout << "Repricing passed. Reciprocal condition " << ExampleFloat(plan.ReciprocalCondition(), 6) << '\n';

    const auto contract = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(NewTermCouponScriptInstrument("1M", COUPON)));
    const auto spec = book.Bind(CSA, {}, Geometry(DISCOUNT));
    const PreparedTermScript_ discount(contract, spec), spread(contract, book.Bind(CSA, TERM, Geometry(SPREAD)));
    const double pv = book.Price(COUPON, spec.valuation_);
    const double interpreted = discount.Price(DISCOUNT.Forwards(fit.discount_), false);

    double aadPv = 0.0;
    Vector_<> aadRisks(QUOTES.size(), 0.0);
    const double aadMs = Examples::MeasureMedianMs(
        [&] {
            AAD::RecordingScope_ recording;
            Vector_<AAD::Number_> quotes(QUOTES.size());
            for (size_t i = 0; i < quotes.size(); ++i)
                recording.RegisterInput(quotes[i], QUOTES[i]);
            recording.StartRecording();
            const auto active = plan.Record(&recording, quotes);
            auto d = discount.Price(DISCOUNT.Forwards(active.discount_), true);
            auto s = spread.Price(SPREAD.Forwards(active.spread_), true);
            recording.FinishRecording();
            REQUIRE(std::abs(AAD::Value(d) - pv) < 1.e-6 && std::abs(AAD::Value(s) - pv) < 1.e-6, "Unexpected AAD value");
            aadPv = AAD::Value(d);
            AAD::Adjoint(d) = 1.;
            AAD::Adjoint(s) = 1.;
            recording.Reverse();
            for (size_t i = 0; i < quotes.size(); ++i)
                aadRisks[i] = 1.e-4 * AAD::Adjoint(quotes[i]);
        },
        1, 5);
    REQUIRE(std::abs(pv + 1983.807750901) < 1.e-6 && std::abs(interpreted - pv) < 1.e-6, "Unexpected 1M coupon value");

    Examples::Table_ pvTable("1M coupon valuation comparison", {Examples::LeftCol("Method", 16), Examples::RightCol("PV (USD)", 16)});
    pvTable.AddRow({"Native", ExampleFloat(pv, 6)});
    pvTable.AddRow({"Interpreter", ExampleFloat(interpreted, 6)});
    pvTable.AddRow({"Bytecode AAD", ExampleFloat(aadPv, 6)});
    pvTable.Print();

    const double fdMs = PrintRisk(plan, aadRisks, spec.valuation_);
    Examples::PrintPerformanceTable({{"Joint event curve fit", "scalar", "5 quotes", fitMs, "median of 5"},
                                     {"Coupon quote risk (AAD)", AAD::CurrentEngine().c_str(), "5 quote DV01s", aadMs, "median of 5"},
                                     {"Bump and refit (10 fits)", "scalar", "5 quotes +/-", fdMs,
                                      Examples::FmtSpeedup(fdMs / aadMs) + " AAD speedup"}});
    return 0;
}
