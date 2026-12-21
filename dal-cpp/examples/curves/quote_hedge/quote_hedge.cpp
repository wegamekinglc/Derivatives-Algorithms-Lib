#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/curve/eventcalibration.hpp>
#include <dal/platform/initall.hpp>
#include <dal/risk/quotehedge.hpp>

#include "../../floatformat.hpp"
#include "../meetingmarket.hpp"

using namespace Dal;
using namespace Dal::MeetingExample;

namespace {
    const Vector_<> QUOTES{.04, .0395, .0397, .0414, .041};
    const Date_ EARLY(2029, 12, 5), LATE(2029, 12, 13), JAN4(2030, 1, 4), JAN12(2030, 1, 12);
    const Vector_<EventRatePeriod_> PERIODS{{"OIS13", TODAY, TODAY.AddDays(13)},
                                            {"OIS26", TODAY, TODAY.AddDays(26)},
                                            {"OIS39", TODAY, TODAY.AddDays(39)},
                                            {"TermA", EARLY, JAN4, true},
                                            {"TermB", LATE, JAN12, true}};
    const TermCoupon_ FIRST{CSA, TERM, {}, EARLY, EARLY, JAN4, JAN4, DayBasis_("ACT_360"), 1.e7, QUOTES[3]};
    const TermCoupon_ SECOND{CSA, TERM, {}, LATE, LATE, JAN12, JAN12, DayBasis_("ACT_360"), 1.e7, QUOTES[4]};

    QuoteDv01_<> Risk(const PreparedEventCalibration_& plan, const TermCurveBook_& book, const TermCoupon_& coupon, bool compiled) {
        const auto json = DumpCalibrationInstrumentJson(NewTermCouponScriptInstrument("Coupon", coupon));
        const auto instrument = LoadCalibrationInstrumentJson(json);
        const PreparedTermScript_ discount(instrument, book.Bind(CSA, {}, Geometry(DISCOUNT)));
        const PreparedTermScript_ spread(instrument, book.Bind(CSA, TERM, Geometry(SPREAD)));
        AAD::RecordingScope_ recording;
        Vector_<AAD::Number_> rates(QUOTES.size());
        for (size_t i = 0; i < rates.size(); ++i)
            recording.RegisterInput(rates[i], QUOTES[i]);
        recording.StartRecording();
        const auto fit = plan.Record(&recording, rates);
        auto d = discount.Price(DISCOUNT.Forwards(fit.discount_), compiled);
        auto s = spread.Price(SPREAD.Forwards(fit.spread_), compiled);
        recording.FinishRecording();
        // These are two partial derivatives of the same coupon.
        AAD::Adjoint(d) = 1.;
        AAD::Adjoint(s) = 1.;
        recording.Reverse();
        QuoteDv01_<> result{USD, plan.QuoteIds(), {}};
        for (const auto& rate : rates)
            result.dv01_.push_back(1.e-4 * AAD::AdjointValue(rate));
        return result;
    }

    Matrix_<> Weights() {
        Matrix_<> w(8, 5, 0.);
        for (int i = 0; i < 5; ++i)
            w(i, i) = 1.;
        w(5, 1) = w(5, 3) = w(6, 2) = w(6, 4) = 2.;
        w(7, 3) = w(7, 4) = 1.5;
        return w;
    }

    double Value(const PreparedEventCalibration_& plan, const Vector_<>& quotes, const QuoteHedgeResult_<>& hedge) {
        const auto fit = plan.Fit(quotes);
        const auto book = Market(fit.discount_, fit.spread_);
        const auto settings = book.Bind(CSA, {}, Geometry(DISCOUNT)).valuation_;
        return book.Price(COUPON, settings) + hedge.positions_[0].quantity_ * book.Price(FIRST, settings) +
               hedge.positions_[1].quantity_ * book.Price(SECOND, settings);
    }

    void Show(const PreparedEventCalibration_& plan, const QuoteDv01_<>& initial, const QuoteHedgeResult_<>& hedge) {
        std::cout << "\nQuote       Before (USD/bp)     After (USD/bp)      Bump and refit\n"
                     "------------------------------------------------------------------\n";
        for (size_t i = 0; i < QUOTES.size(); ++i) {
            auto up = QUOTES, down = QUOTES;
            up[i] += 1.e-6;
            down[i] -= 1.e-6;
            const double fd = 50. * (Value(plan, up, hedge) - Value(plan, down, hedge));
            const double after = hedge.residual_.dv01_[i];
            REQUIRE(std::abs(fd - after) < 1.e-6, "Hedged DV01 does not match full refit");
            std::cout << std::left << std::setw(9) << initial.quotes_[i].c_str() << std::right << std::setw(18) << ExampleFloat(initial.dv01_[i], 6)
                      << std::setw(19) << ExampleFloat(after, 6) << std::setw(20) << ExampleFloat(fd, 6) << '\n';
        }
    }

    QuoteHedgeResult_<> Run(const PreparedEventCalibration_& plan, bool compiled) {
        const auto fit = plan.Fit(QUOTES);
        const auto book = Market(fit.discount_, fit.spread_);
        const auto risk = Risk(plan, book, COUPON, compiled);
        Vector_<QuoteHedge_<>> hedges{{"A", Risk(plan, book, FIRST, compiled)}, {"B", Risk(plan, book, SECOND, compiled)}};
        const auto free = HedgeQuoteRisk(risk, hedges, Weights());
        hedges[1].lower_ = -.60;
        const auto limited = HedgeQuoteRisk(risk, hedges, Weights());
        if (compiled) {
            std::cout << "Instrument    Unconstrained    B limited to -0.60 or more\n"
                         "---------------------------------------------------------\n";
            for (size_t i = 0; i < hedges.size(); ++i)
                std::cout << std::left << std::setw(11) << hedges[i].id_.c_str() << std::right << std::setw(16)
                          << ExampleFloat(free.positions_[i].quantity_, 6) << std::setw(30) << ExampleFloat(limited.positions_[i].quantity_, 6)
                          << '\n';
            Show(plan, risk, limited);
        }
        REQUIRE(limited.positions_[1].atLower_, "Expected a binding quantity limit");
        REQUIRE(std::abs(limited.positions_[0].quantity_ - free.positions_[0].quantity_) > 1.e-3, "Expected hedge A to be reoptimized");
        return limited;
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const PreparedEventCalibration_ plan(DISCOUNT, SPREAD, PERIODS);
    const auto interpreted = Run(plan, false);
    const auto compiled = Run(plan, true);
    REQUIRE(std::abs(compiled.objective_ - interpreted.objective_) < 1.e-8, "Script hedge objective mismatch");
    for (size_t i = 0; i < compiled.positions_.size(); ++i)
        REQUIRE(std::abs(compiled.positions_[i].quantity_ - interpreted.positions_[i].quantity_) < 1.e-10, "Script hedge quantity mismatch");
}
