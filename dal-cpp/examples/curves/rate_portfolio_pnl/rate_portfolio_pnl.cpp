#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/curve/ratepnl.hpp>
#include <dal/platform/initall.hpp>

#include "../../floatformat.hpp"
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
        std::cout << "Closing quote risk after published fixings\n"
                     "Quote    Synthetic (bp)   Move (bp)     USD/bp    Delta (USD)\n"
                     "-------------------------------------------------------------\n";
        for (size_t i = 0; i < report.buckets_.size(); ++i) {
            const auto& b = report.buckets_[i];
            REQUIRE(std::abs(b.dv01_ - interpreted.buckets_[i].dv01_) < 1.e-7, "Script risk mismatch for " + b.id_);
            std::cout << std::left << std::setw(8) << b.id_.c_str() << std::right << std::setw(15) << ExampleFloat(1.e4 * b.synthetic_, 6)
                      << std::setw(12) << ExampleFloat(b.moveBp_, 6) << std::setw(12) << ExampleFloat(b.dv01_, 6) << std::setw(15)
                      << ExampleFloat(b.contribution_, 6) << '\n';
        }
    }

    void PrintPnl(const TermPnlResult_& p) {
        const auto line = [](const char* label, double amount) {
            std::cout << std::left << std::setw(22) << label << std::right << std::setw(16) << ExampleFloat(amount, 6) << '\n';
        };
        std::cout << "\n2029-12-03 to 2029-12-04           USD\n--------------------------------------\n";
        line("Opening mark", p.opening_);
        line("Closing ex cash", p.closing_);
        line("Settlement cash", p.settledCash_);
        line("Entry cost paid", p.entryCost_);
        line("Net P&L", p.total_);
        std::cout << "\nAttribution                        USD\n--------------------------------------\n";
        line("Time", p.theta_);
        line("Interpolation", p.interpolation_);
        line("Fixing", p.fixing_);
        line("Quote delta", p.delta_);
        line("Price capture", p.capture_);
        line("New trades", p.newTrades_);
        line("Residual", p.residual_);
        const double sum = p.theta_ + p.interpolation_ + p.fixing_ + p.delta_ + p.capture_ + p.newTrades_ + p.residual_;
        line("Sum", sum);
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
    const auto report = ExplainTermPnl(routes, opening, closing, positions, fixings);
    PrintRisk(report, ExplainTermPnl(routes, opening, closing, positions, fixings, false));
    PrintPnl(report);
}
