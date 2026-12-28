#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/curve/ratepnl.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/platform/initall.hpp>

#include "../../exampletable.hpp"
#include "../meetingmarket.hpp"

using namespace Dal;
using namespace Dal::MeetingExample;

namespace {
    const Date_ CLOSE_DATE(2029, 12, 4), HORIZON(2030, 1, 31);

    EventRateSnapshot_ Snapshot(const Date_& date, const Vector_<>& quotes) {
        const Date_ middle = date.AddDays(15);
        return {{HORIZON, {{"First", date}, {"Second", middle}}},
                {HORIZON, {{"Spread", date}}},
                {{"OIS15", date, middle}, {"OIS45", date, date.AddDays(45)}, {"Term31", date, date.AddDays(31), true}},
                quotes};
    }

    Vector_<TermPnlPosition_> Positions() {
        const DayBasis_ basis("ACT_360");
        const Date_ fixing(2029, 12, 13), oldFixing(2029, 11, 4);
        const TermCoupon_ outright{CSA, TERM, {}, fixing, fixing, Date_(2030, 1, 12), Date_(2030, 1, 14), basis, 1.e7, .043};
        const TermCoupon_ spread{CSA, TERM, BASE, CLOSE_DATE, Date_(2029, 12, 6), Date_(2030, 1, 6), Date_(2030, 1, 8), basis, 1.e7, .003};
        const TermCoupon_ settling{CSA, TERM, {}, oldFixing, oldFixing, CLOSE_DATE, CLOSE_DATE, basis, 1.e6, .042};
        auto added = outright;
        added.strike_ = .041;
        return {{"Outright", outright, 1., {}, -2040., -1555.}, {"Basis", spread, -.5}, {"Settling", settling}, {"New", added, 1., 90.}};
    }

    void PrintRisk(const TermPnlResult_& report, const TermPnlResult_& interpreted) {
        Examples::Table_ table("Closing quote risk after published fixings",
                               {Examples::LeftCol("Quote", 8), Examples::RightCol("Synthetic (bp)", 14), Examples::RightCol("Move (bp)", 12),
                                Examples::RightCol("USD/bp", 12), Examples::RightCol("Delta (USD)", 14)});
        for (size_t i = 0; i < report.buckets_.size(); ++i) {
            const auto& b = report.buckets_[i];
            REQUIRE(std::abs(b.dv01_ - interpreted.buckets_[i].dv01_) < 1.e-7, "Script risk mismatch for " + b.id_);
            table.AddRow({b.id_.c_str(), ExampleFloat(1.e4 * b.synthetic_, 6), ExampleFloat(b.moveBp_, 6), ExampleFloat(b.dv01_, 6),
                          ExampleFloat(b.contribution_, 6)});
        }
        table.Print();
    }

    void PrintPnl(const TermPnlResult_& p) {
        Examples::Table_ summary("Portfolio P&L summary (2029-12-03 to 2029-12-04)",
                                 {Examples::LeftCol("Component", 20), Examples::RightCol("USD", 16)});
        summary.AddRow({"Opening mark", ExampleFloat(p.opening_, 6)});
        summary.AddRow({"Closing ex cash", ExampleFloat(p.closing_, 6)});
        summary.AddRow({"Settlement cash", ExampleFloat(p.settledCash_, 6)});
        summary.AddRow({"Entry cost paid", ExampleFloat(p.entryCost_, 6)});
        summary.AddRow({"Net P&L", ExampleFloat(p.total_, 6)});
        summary.Print();

        Examples::Table_ attr("P&L attribution", {Examples::LeftCol("Attribution", 20), Examples::RightCol("USD", 16)});
        attr.AddRow({"Time", ExampleFloat(p.theta_, 6)});
        attr.AddRow({"Interpolation", ExampleFloat(p.interpolation_, 6)});
        attr.AddRow({"Fixing", ExampleFloat(p.fixing_, 6)});
        attr.AddRow({"Quote delta", ExampleFloat(p.delta_, 6)});
        attr.AddRow({"Price capture", ExampleFloat(p.capture_, 6)});
        attr.AddRow({"New trades", ExampleFloat(p.newTrades_, 6)});
        attr.AddRow({"Residual", ExampleFloat(p.residual_, 6)});
        const double sum = p.theta_ + p.interpolation_ + p.fixing_ + p.delta_ + p.capture_ + p.newTrades_ + p.residual_;
        attr.AddRow({"Sum", ExampleFloat(sum, 6)});
        attr.Print();
        REQUIRE(std::abs(sum - p.total_) < 1.e-8 && std::abs(p.total_ + 646.717447067) < 1.e-6, "Portfolio reconciliation failed");
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const auto opening = Snapshot(TODAY, {.041, .038, .042});
    const auto closing = Snapshot(CLOSE_DATE, {.0411, .0377, .0426});
    const auto positions = Positions();
    const TermPnlRoutes_ routes{CSA, BASE, TERM};
    const DateTime_ published(CLOSE_DATE, 0.);
    const MarketFixingSnapshot_::values_t values{{TERM.FixingKey(), {{DateTime_(Date_(2029, 11, 4), 0.), .045}, {published, .045}}},
                                                 {BASE.FixingKey(), {{published, .039}}}};
    const Handle_<MarketFixingSnapshot_> fixings(new MarketFixingSnapshot_(values));
    const auto [report, compMs] = Examples::TimedMedian([&] { return ExplainTermPnl(routes, opening, closing, positions, fixings, true); }, 1, 3);
    const auto [interpreted, interpMs] =
        Examples::TimedMedian([&] { return ExplainTermPnl(routes, opening, closing, positions, fixings, false); }, 1, 3);
    PrintRisk(report, interpreted);
    PrintPnl(report);
    Examples::PrintPerformanceTable({{"ExplainTermPnl (compiled script AAD)", AAD::CurrentEngine().c_str(), "4 positions, 3 quotes", compMs,
                                      "median of 3"},
                                     {"ExplainTermPnl (interpreted script AAD)", AAD::CurrentEngine().c_str(), "4 positions, 3 quotes", interpMs,
                                      "median of 3"}});
}
