#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/curve/eventcalibration.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/platform/initall.hpp>
#include <dal/risk/quotehedge.hpp>

#include "../../exampletable.hpp"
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
        Examples::Table_ table("Quote DV01 before/after constrained hedge vs bump-and-refit",
                               {Examples::LeftCol("Quote", 8), Examples::RightCol("Before (USD/bp)", 16), Examples::RightCol("After (USD/bp)", 16),
                                Examples::RightCol("Bump and refit", 16)});
        for (size_t i = 0; i < QUOTES.size(); ++i) {
            auto up = QUOTES, down = QUOTES;
            up[i] += 1.e-6;
            down[i] -= 1.e-6;
            const double fd = 50. * (Value(plan, up, hedge) - Value(plan, down, hedge));
            const double after = hedge.residual_.dv01_[i];
            REQUIRE(std::abs(fd - after) < 1.e-6, "Hedged DV01 does not match full refit");
            table.AddRow({initial.quotes_[i].c_str(), ExampleFloat(initial.dv01_[i], 6), ExampleFloat(after, 6), ExampleFloat(fd, 6)});
        }
        table.Print();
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
            Examples::Table_ table("Optimal quote hedge ratios",
                                   {Examples::LeftCol("Instrument", 10), Examples::RightCol("Unconstrained", 14),
                                    Examples::RightCol("B limited >= -0.60", 18)});
            for (size_t i = 0; i < hedges.size(); ++i)
                table.AddRow({hedges[i].id_.c_str(), ExampleFloat(free.positions_[i].quantity_, 6),
                              ExampleFloat(limited.positions_[i].quantity_, 6)});
            table.Print();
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
    const auto [interpreted, interpMs] = Examples::TimedMedian([&] { return Run(plan, false); }, 1, 3);
    const auto [compiled, compMs] = Examples::TimedOnce([&] { return Run(plan, true); });
    const double compSteadyMs = Examples::MeasureMedianMs(
        [&] {
            const auto fit = plan.Fit(QUOTES);
            const auto book = Market(fit.discount_, fit.spread_);
            const auto risk = Risk(plan, book, COUPON, true);
            Vector_<QuoteHedge_<>> hedges{{"A", Risk(plan, book, FIRST, true)}, {"B", Risk(plan, book, SECOND, true)}};
            hedges[1].lower_ = -.60;
            const auto limited = HedgeQuoteRisk(risk, hedges, Weights());
            REQUIRE(limited.positions_[1].atLower_, "Expected a binding quantity limit");
        },
        1, 3);
    REQUIRE(std::abs(compiled.objective_ - interpreted.objective_) < 1.e-8, "Script hedge objective mismatch");
    for (size_t i = 0; i < compiled.positions_.size(); ++i)
        REQUIRE(std::abs(compiled.positions_[i].quantity_ - interpreted.positions_[i].quantity_) < 1.e-10, "Script hedge quantity mismatch");
    Examples::PrintPerformanceTable({{"Quote hedge (interpreted script AAD)", AAD::CurrentEngine().c_str(), "5 quotes, 2 hedges", interpMs,
                                      "median of 3"},
                                     {"Quote hedge (compiled script AAD)", AAD::CurrentEngine().c_str(), "5 quotes, 2 hedges", compSteadyMs,
                                      "median of 3 (" + Examples::FmtMs(compMs) + " ms with FD check)"}});
}
