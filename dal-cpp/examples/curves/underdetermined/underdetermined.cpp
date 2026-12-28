//
// Created by wegam on 2026/4/19.
//

#include <iostream>
#include <memory>
#include <string>
#include <dal/platform/platform.hpp>
#include <dal/curve/curveblock.hpp>
#include <dal/platform/initall.hpp>

#include "../../exampletable.hpp"

using namespace Dal;

int main() {
    RegisterAll_::Init();
    const Date_ today(2024, 1, 15);
    const String_& ccy = "USD";
    const DayBasis_ basis("ACT_365F");

    Vector_<Handle_<YCInstrument_>> instruments;
    instruments.push_back(Handle_<YCInstrument_>(new Deposit_(today, Date::AddMonths(today, 1), 0.0450, basis)));
    instruments.push_back(Handle_<YCInstrument_>(new STIR_(today, Date::AddMonths(today, 3), Date::AddMonths(today, 6), 0.0470, basis)));
    instruments.push_back(Handle_<YCInstrument_>(new STIR_(today, Date::AddMonths(today, 6), Date::AddMonths(today, 9), 0.0480, basis)));
    instruments.push_back(Handle_<YCInstrument_>(new Swap_(today, Date::AddMonths(today, 12), 0.0490, 6, basis)));
    instruments.push_back(Handle_<YCInstrument_>(new Swap_(today, Date::AddMonths(today, 24), 0.0500, 6, basis)));
    instruments.push_back(Handle_<YCInstrument_>(new Swap_(today, Date::AddMonths(today, 36), 0.0505, 6, basis)));
    instruments.push_back(Handle_<YCInstrument_>(new Swap_(today, Date::AddMonths(today, 60), 0.0510, 6, basis)));

    Vector_<Date_> knotDates = {
        Date::AddMonths(today, 1),
        Date::AddMonths(today, 3),
        Date::AddMonths(today, 6),
        Date::AddMonths(today, 9),
        Date::AddMonths(today, 12),
        Date::AddMonths(today, 18),
        Date::AddMonths(today, 24),
        Date::AddMonths(today, 36),
        Date::AddMonths(today, 48),
        Date::AddMonths(today, 60),
    };

    const int nParams = 2 * static_cast<int>(knotDates.size());
    const int nInstruments = static_cast<int>(instruments.size());

    std::cout << "Yield Curve Calibration via Underdetermined Search\n"
              << "Knot dates: " << knotDates.size() << "  |  Parameters: " << nParams << " (2 per knot: left + right)"
              << "  |  Instruments: " << nInstruments << "  |  DOF: " << nParams - nInstruments << "\n";

    const auto [dc, calMs] = Examples::TimedMedian(
        [&] { return std::unique_ptr<DiscountCurve_>(CalibrateYieldCurve(today, ccy, instruments, knotDates)); }, 1, 5);

    Examples::Table_ table("Repricing check",
                           {Examples::LeftCol("Instrument", 12), Examples::RightCol("Market (%)", 10), Examples::RightCol("Model (%)", 10),
                            Examples::RightCol("Error (bp)", 12)});
    CurveBlock_ calibYC(*dc);
    for (int i = 0; i < nInstruments; ++i) {
        Handle_<YCInstrument_::Rate_> rate = instruments[i]->Precompute(Handle_<YieldCurve_>());
        double modelRate = (*rate)(calibYC);
        double mktRate = instruments[i]->MarketRate();
        table.AddRow({instruments[i]->Name().c_str(), Examples::FmtFixed(mktRate * 100.0, 6), Examples::FmtFixed(modelRate * 100.0, 6),
                      ExampleFloat((modelRate - mktRate) * 10000.0, 6)});
    }
    table.Print();
    Examples::PrintPerformanceTable({{"Underdetermined calibration", "Native C++",
                                      std::to_string(nInstruments) + " quotes, " + std::to_string(nParams) + " params", calMs, "median of 5"}});
    return 0;
}
