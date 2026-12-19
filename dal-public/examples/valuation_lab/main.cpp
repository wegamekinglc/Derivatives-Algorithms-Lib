#include <iomanip>
#include <string>

#include <dal-public/src/global.hpp>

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
        Dal::InitGlobalData(1);
        std::cout << std::setprecision(16);
        bool matched = false;
        for (const auto& lesson : lessons) {
            if (selected != "all" && selected != lesson.name_)
                continue;
            std::cout << "\n--- " << lesson.name_ << " ---\n";
            lesson.run_();
            matched = true;
        }
        return matched ? 0 : Usage();
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
