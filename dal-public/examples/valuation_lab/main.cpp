#include <iomanip>
#include <string>
#include <vector>

#include <dal-public/src/global.hpp>
#include <dal/math/aad/engine.hpp>

#include "../../../dal-cpp/examples/exampletable.hpp"
#include "lab.hpp"

namespace {
    struct Lesson_ {
        const char* name_;
        void (*run_)();
    };

    constexpr Lesson_ lessons[] = {
        {"settlement", Lab::Settlement}, {"engines", Lab::Engines},     {"policy", Lab::Policy},     {"portfolio", Lab::Portfolio},
        {"refit", Lab::Refit},           {"delivery", Lab::Delivery},   {"currency", Lab::Currency}, {"credit", Lab::Credit},
        {"inflation", Lab::Inflation},   {"dividends", Lab::Dividends},
    };

    int Usage() {
        std::cerr << "Expected all or one of";
        for (const auto& lesson : lessons)
            std::cerr << ' ' << lesson.name_;
        std::cerr << '\n';
        return 2;
    }
} // namespace

int main(int argc, char** argv) {
    if (argc > 2)
        return Usage();
    const std::string selected = argc == 2 ? argv[1] : "all";
    try {
        Dal::InitGlobalData();
        std::cout << std::setprecision(16);
        bool matched = false;
        std::vector<Dal::Examples::PerfRow_> perf;
        for (const auto& lesson : lessons) {
            if (selected != "all" && selected != lesson.name_)
                continue;
            std::cout << "\n--- " << lesson.name_ << " ---\n";
            Dal::Examples::ScopedClock_ clock;
            lesson.run_();
            perf.push_back({lesson.name_, Dal::AAD::CurrentEngine().c_str(), "lesson checks", clock.ElapsedMs(), ""});
            matched = true;
        }
        if (matched)
            Dal::Examples::PrintPerformanceTable(perf);
        return matched ? 0 : Usage();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
