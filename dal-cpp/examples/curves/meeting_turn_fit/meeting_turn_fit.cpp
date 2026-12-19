#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/curve/eventcalibration.hpp>
#include <dal/platform/initall.hpp>

#include "../../floatformat.hpp"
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

    void PrintRates(const PreparedEventCurve_& curve, const Vector_<>& rates) {
        for (size_t i = 0; i < rates.size(); ++i)
            std::cout << std::left << std::setw(12) << curve.ParameterIds()[i].c_str() << std::right << std::setw(14)
                      << ExampleFloat(rates[i] * 1.e4, 6) << '\n';
    }

    void PrintFit(const TermCurveBook_& book, const EventCurveRates_<>& fit) {
        std::cout << "Joint fit of single-period ACT/360 rates (bp)\n"
                     "Quote          Market          Fitted              Residual\n"
                     "-----------------------------------------------------------\n";
        for (size_t i = 0; i < PERIODS.size(); ++i) {
            const auto& row = PERIODS[i];
            const double factor =
                row.projectTerm_ ? book.ProjectionFactor(CSA, TERM, row.start_, row.end_) : book.Discount(CSA, row.start_, row.end_);
            const double model = (1. / factor - 1.) * 360. / (row.end_ - row.start_);
            const double error = (model - QUOTES[i]) * 1.e4;
            REQUIRE(std::abs(error) < 1.e-7, "Repricing failed for " + row.id_);
            std::cout << std::left << std::setw(6) << row.id_.c_str() << std::right << std::setw(15) << ExampleFloat(QUOTES[i] * 1.e4, 8)
                      << std::setw(16) << ExampleFloat(model * 1.e4, 8) << std::setw(22) << ExampleFloat(error, 8) << '\n';
        }
        std::cout << "\nParameter      Fitted (bp)\n--------------------------\n";
        PrintRates(DISCOUNT, fit.discount_);
        PrintRates(SPREAD, fit.spread_);
    }

    void PrintRisk(const PreparedEventCalibration_& plan, const Vector_<AAD::Number_>& quotes, const Script::ScriptValuationSettings_& settings) {
        const auto revalue = [&](const Vector_<>& bumps) {
            const auto bumped = plan.Fit(bumps);
            return Market(bumped.discount_, bumped.spread_).Price(COUPON, settings);
        };
        std::cout << "\n1M coupon quote risk (USD/bp)\n"
                     "Quote           AADET     Bump and refit\n"
                     "----------------------------------------\n";
        for (size_t i = 0; i < quotes.size(); ++i) {
            auto up = QUOTES, down = QUOTES;
            up[i] += 1.e-6;
            down[i] -= 1.e-6;
            const double fd = 50. * (revalue(up) - revalue(down));
            const double aad = 1.e-4 * AAD::Adjoint(quotes[i]);
            REQUIRE(std::abs(aad - fd) < 1.e-6, "Risk mismatch for " + plan.QuoteIds()[i]);
            std::cout << std::left << std::setw(6) << plan.QuoteIds()[i].c_str() << std::right << std::setw(15) << ExampleFloat(aad, 6)
                      << std::setw(19) << ExampleFloat(fd, 6) << '\n';
        }
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
    const auto fit = plan.Fit(QUOTES);
    const auto book = Market(fit.discount_, fit.spread_);
    PrintFit(book, fit);
    std::cout << "Repricing passed. Reciprocal condition " << ExampleFloat(plan.ReciprocalCondition(), 6) << '\n';

    const auto contract = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(NewTermCouponScriptInstrument("1M", COUPON)));
    const auto spec = book.Bind(CSA, {}, Geometry(DISCOUNT));
    const PreparedTermScript_ discount(contract, spec), spread(contract, book.Bind(CSA, TERM, Geometry(SPREAD)));
    const double pv = book.Price(COUPON, spec.valuation_);
    const double interpreted = discount.Price(DISCOUNT.Forwards(fit.discount_), false);
    AAD::RecordingScope_ recording;
    Vector_<AAD::Number_> quotes(QUOTES.size());
    for (size_t i = 0; i < quotes.size(); ++i)
        recording.RegisterInput(quotes[i], QUOTES[i]);
    recording.StartRecording();
    const auto active = plan.Record(&recording, quotes);
    auto d = discount.Price(DISCOUNT.Forwards(active.discount_), true);
    auto s = spread.Price(SPREAD.Forwards(active.spread_), true);
    recording.FinishRecording();
    REQUIRE(std::abs(pv + 1983.807750901) < 1.e-6 && std::abs(interpreted - pv) < 1.e-6, "Unexpected 1M coupon value");
    REQUIRE(std::abs(AAD::Value(d) - pv) < 1.e-6 && std::abs(AAD::Value(s) - pv) < 1.e-6, "Unexpected AADET value");
    std::cout << "\n1M coupon             PV (USD)\n------------------------------\n"
              << "Native        " << std::setw(16) << ExampleFloat(pv, 6) << "\nInterpreter   " << std::setw(16) << ExampleFloat(interpreted, 6)
              << "\nBytecode AAD  " << std::setw(16) << ExampleFloat(AAD::Value(d), 6) << '\n';
    // The two bindings price the same coupon. Only their partial derivatives add.
    AAD::Adjoint(d) = 1.;
    AAD::Adjoint(s) = 1.;
    recording.Reverse();
    PrintRisk(plan, quotes, spec.valuation_);
}
