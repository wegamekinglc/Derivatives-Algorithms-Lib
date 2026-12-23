//
// Created by wegam on 2026/8/17.
//

#include <iostream>
#include <sstream>
#include <string>

//  DAL headers first: <windows.h> macros (VOID, ...) clash with DAL enums
#include <dal/platform/initall.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/event.hpp>
#include <dal/storage/globals.hpp>

#ifdef _WIN32
#include <windows.h>
#endif

#include "../../exampletable.hpp"

using namespace std;
using namespace Dal;
using namespace Dal::Script;

int main() {
#ifdef _WIN32
    SetConsoleOutputCP(CP_UTF8);
#endif

    Dal::RegisterAll_::Init();
    Global::Dates_::SetEvaluationDate(Date_(2022, 9, 25));

    Vector_<Cell_> eventDates;
    Vector_<String_> events;
    eventDates.emplace_back("BARRIER");
    events.emplace_back("150.00");
    eventDates.emplace_back("STRIKE");
    events.emplace_back("120.00");
    eventDates.emplace_back(Date_(2022, 9, 25));
    events.emplace_back("alive = 1");
    eventDates.emplace_back("START: 2022-09-25\nEND: 2023-09-25\nFREQ: 3M");
    events.emplace_back("IF spot() > BARRIER:0.1 THEN alive = 0 END");
    eventDates.emplace_back(Date_(2023, 9, 25));
    events.emplace_back("uoc pays alive * MAX(spot() - STRIKE, 0.0)");

    Examples::ScopedClock_ clock;
    ScriptProduct_ product(eventDates, events);
    product.IndexVariables();
    const double parseMs = clock.ElapsedMs();

    const auto renderTree = [&](bool ascii, int width) {
        std::ostringstream oss;
        product.DebugTree(oss, ascii, width);
        return oss.str();
    };
    const auto [unicodeWide, wideMs] = Examples::TimedMedian([&] { return renderTree(false, 125); }, 1, 5);
    const auto [unicodeNarrow, narrowMs] = Examples::TimedMedian([&] { return renderTree(false, 40); }, 1, 5);
    const auto [asciiNarrow, asciiMs] = Examples::TimedMedian([&] { return renderTree(true, 40); }, 1, 5);

    cout << "\n=== Unicode tree (width = 125) ===\n" << unicodeWide;
    cout << "\n=== Unicode tree (width = 40) ===\n" << unicodeNarrow;
    cout << "\n=== ASCII tree (width = 40) ===\n" << asciiNarrow;

    Examples::Table_ summary("Script tree dump summary",
                             {Examples::LeftCol("Format", 24), Examples::RightCol("Width", 8), Examples::RightCol("Output bytes", 14),
                              Examples::RightCol("Median (ms)", 12)});
    summary.AddRow({"Unicode (inline)", "125", std::to_string(unicodeWide.size()), Examples::FmtMs(wideMs)});
    summary.AddRow({"Unicode (expanded)", "40", std::to_string(unicodeNarrow.size()), Examples::FmtMs(narrowMs)});
    summary.AddRow({"ASCII fallback", "40", std::to_string(asciiNarrow.size()), Examples::FmtMs(asciiMs)});
    summary.Print(std::cout, true);

    Examples::PrintPerformanceTable({{"Parse + IndexVariables", "parser", "6 events", parseMs, ""},
                                     {"DebugTree (Unicode 125)", "formatter", std::to_string(unicodeWide.size()) + " B", wideMs, "median of 5"}});
    return 0;
}
