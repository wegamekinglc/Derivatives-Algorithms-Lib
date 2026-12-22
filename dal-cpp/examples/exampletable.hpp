#pragma once

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <locale>
#include <optional>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <dal/platform/platform.hpp>
#include <dal/utilities/exceptions.hpp>

#include "floatformat.hpp"

namespace Dal::Examples {
    using ::ExampleFloat;

    struct Column_ {
        std::string header_;
        bool left_ = false;
        size_t minWidth_ = 0;
    };

    inline Column_ LeftCol(std::string header, size_t minWidth = 0) { return {std::move(header), true, minWidth}; }
    inline Column_ RightCol(std::string header, size_t minWidth = 0) { return {std::move(header), false, minWidth}; }

    inline std::string FmtFixed(double value, int decimals = 6) {
        if (std::isnan(value))
            return "nan";
        if (std::isinf(value))
            return std::signbit(value) ? "-inf" : "inf";
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::fixed << std::setprecision(decimals) << value;
        return out.str();
    }

    inline std::string FmtSignedFixed(double value, int decimals = 6) {
        if (std::isnan(value))
            return "nan";
        if (std::isinf(value))
            return std::signbit(value) ? "-inf" : "inf";
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::showpos << std::fixed << std::setprecision(decimals) << value;
        return out.str();
    }

    inline std::string FmtSci(double value, int decimals = 3) {
        if (std::isnan(value))
            return "nan";
        if (std::isinf(value))
            return std::signbit(value) ? "-inf" : "inf";
        std::ostringstream out;
        out.imbue(std::locale::classic());
        out << std::scientific << std::setprecision(decimals) << value;
        return out.str();
    }

    inline std::string FmtMs(double ms) { return ExampleFloat(ms, 3); }

    inline std::string FmtSpeedup(double ratio) { return ExampleFloat(ratio, 2) + "x"; }

    class ScopedClock_ {
        std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();

    public:
        void Reset() { start_ = std::chrono::steady_clock::now(); }

        [[nodiscard]] double ElapsedMs() const {
            return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start_).count();
        }
    };

    template <class F_> [[nodiscard]] double MeasureMedianMs(F_&& fn, size_t warmup = 1, size_t rounds = 5) {
        for (size_t i = 0; i < warmup; ++i)
            fn();
        std::vector<double> samples;
        samples.reserve(rounds);
        for (size_t i = 0; i < rounds; ++i) {
            ScopedClock_ clock;
            fn();
            samples.push_back(clock.ElapsedMs());
        }
        std::sort(samples.begin(), samples.end());
        const size_t mid = samples.size() / 2;
        return samples.size() % 2 == 1 ? samples[mid] : 0.5 * (samples[mid - 1] + samples[mid]);
    }

    template <class F_>
    [[nodiscard]] auto TimedMedian(F_&& fn, size_t warmup = 1, size_t rounds = 5) -> std::pair<std::decay_t<decltype(fn())>, double> {
        std::optional<std::decay_t<decltype(fn())>> value;
        for (size_t i = 0; i < warmup; ++i)
            value.emplace(fn());
        std::vector<double> samples;
        samples.reserve(rounds);
        for (size_t i = 0; i < rounds; ++i) {
            ScopedClock_ clock;
            value.emplace(fn());
            samples.push_back(clock.ElapsedMs());
        }
        std::sort(samples.begin(), samples.end());
        const size_t mid = samples.size() / 2;
        const double med = samples.size() % 2 == 1 ? samples[mid] : 0.5 * (samples[mid - 1] + samples[mid]);
        return {std::move(*value), med};
    }

    template <class F_>
    [[nodiscard]] auto TimedOnce(F_&& fn) -> std::pair<std::decay_t<decltype(fn())>, double> {
        ScopedClock_ clock;
        auto value = fn();
        return {std::move(value), clock.ElapsedMs()};
    }

    class Table_ {
        struct Entry_ {
            bool divider_ = false;
            std::vector<std::string> cells_;
        };

        std::string title_;
        std::vector<Column_> columns_;
        std::vector<Entry_> rows_;

        static void PrintCell(std::ostream& out, const std::string& text, size_t width, bool left) {
            if (text.size() >= width) {
                out << text;
                return;
            }
            const size_t pad = width - text.size();
            if (left)
                out << text << std::string(pad, ' ');
            else
                out << std::string(pad, ' ') << text;
        }

    public:
        Table_(std::string title, std::vector<Column_> columns) : title_(std::move(title)), columns_(std::move(columns)) {
            REQUIRE(!columns_.empty(), "Table requires at least one column");
        }

        void AddRow(std::vector<std::string> cells) {
            REQUIRE(cells.size() == columns_.size(), "Table row cell count mismatch");
            rows_.push_back({false, std::move(cells)});
        }

        void AddDivider() { rows_.push_back({true, {}}); }

        [[nodiscard]] bool Empty() const { return rows_.empty(); }

        void Print(std::ostream& out = std::cout, bool banner = false) const {
            constexpr size_t GUTTER = 2;
            std::vector<size_t> widths(columns_.size(), 0);
            for (size_t j = 0; j < columns_.size(); ++j)
                widths[j] = std::max(columns_[j].minWidth_, columns_[j].header_.size());
            for (const auto& entry : rows_) {
                if (entry.divider_)
                    continue;
                for (size_t j = 0; j < columns_.size(); ++j)
                    widths[j] = std::max(widths[j], entry.cells_[j].size());
            }
            size_t totalWidth = GUTTER * (columns_.size() - 1);
            for (const size_t w : widths)
                totalWidth += w;

            const std::string sep(totalWidth, '-');
            if (!title_.empty()) {
                if (banner) {
                    const size_t bannerWidth = std::max(totalWidth, title_.size() + 4);
                    out << '\n' << std::string(bannerWidth, '=') << "\n  " << title_ << '\n' << std::string(bannerWidth, '=') << "\n\n";
                } else {
                    out << '\n' << title_ << '\n';
                }
            }
            for (size_t j = 0; j < columns_.size(); ++j) {
                if (j > 0)
                    out << "  ";
                PrintCell(out, columns_[j].header_, widths[j], columns_[j].left_);
            }
            out << '\n' << sep << '\n';
            for (const auto& entry : rows_) {
                if (entry.divider_) {
                    out << sep << '\n';
                    continue;
                }
                for (size_t j = 0; j < columns_.size(); ++j) {
                    if (j > 0)
                        out << "  ";
                    PrintCell(out, entry.cells_[j], widths[j], columns_[j].left_);
                }
                out << '\n';
            }
            out << sep << '\n';
        }
    };

    struct PerfRow_ {
        std::string stage_;
        std::string engine_;
        std::string workload_;
        double elapsedMs_ = 0.0;
        std::string note_;
    };

    inline void PrintPerformanceTable(const std::vector<PerfRow_>& rows,
                                      const std::string& title = "Performance summary",
                                      std::ostream& out = std::cout) {
        if (rows.empty())
            return;
        const bool hasEngine = std::any_of(rows.begin(), rows.end(), [](const PerfRow_& r) { return !r.engine_.empty(); });
        const bool hasWorkload = std::any_of(rows.begin(), rows.end(), [](const PerfRow_& r) { return !r.workload_.empty(); });
        const bool hasNote = std::any_of(rows.begin(), rows.end(), [](const PerfRow_& r) { return !r.note_.empty(); });

        std::vector<Column_> cols{LeftCol("Stage", 24)};
        if (hasEngine)
            cols.push_back(LeftCol("Engine", 10));
        if (hasWorkload)
            cols.push_back(RightCol("Workload", 14));
        cols.push_back(RightCol("Elapsed (ms)", 12));
        if (hasNote)
            cols.push_back(LeftCol("Notes", 12));

        Table_ table(title, std::move(cols));
        for (const auto& row : rows) {
            std::vector<std::string> cells{row.stage_};
            if (hasEngine)
                cells.push_back(row.engine_.empty() ? "-" : row.engine_);
            if (hasWorkload)
                cells.push_back(row.workload_.empty() ? "-" : row.workload_);
            cells.push_back(FmtMs(row.elapsedMs_));
            if (hasNote)
                cells.push_back(row.note_.empty() ? "-" : row.note_);
            table.AddRow(std::move(cells));
        }
        table.Print(out);
    }
} // namespace Dal::Examples
