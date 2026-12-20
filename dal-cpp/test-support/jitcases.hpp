#pragma once

#include <algorithm>
#include <array>
#include <string_view>

#include <dal/model/blackscholes.hpp>
#include <dal/model/correlatedblackscholes.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/script/event.hpp>
#include <dal/script/settings.hpp>

namespace Dal::JitCases {
    constexpr std::array<std::string_view, 10> NAMES{"call",   "digital", "asian",   "lookback", "upout",
                                                     "basket", "spread",  "bermput", "bermcall", "bermstraddle"};

    constexpr std::array<std::string_view, 4> RATE_NAMES{"gsr", "cap", "swaption", "gsr3"};

    inline bool IsRate(std::string_view name) { return std::find(RATE_NAMES.begin(), RATE_NAMES.end(), name) != RATE_NAMES.end(); }

    inline Date_ Today() { return Date_(2024, 1, 2); }

    inline Script::ScriptProductData_ Product(std::string_view name) {
        Vector_<Cell_> dates;
        Vector_<String_> events;
        const auto add = [&](int days, const String_& event) {
            dates.emplace_back(Today().AddDays(days));
            events.push_back(event);
        };
        const auto bond = [](int days) { return "FIX(IR[USD,DF," + Date::ToString(Today().AddDays(days)) + "])"; };
        if (name == "gsr") {
            add(365, "pay PAYS 100 * MAX(" + bond(1825) + " - 0.86, 0)");
        } else if (name == "gsr3") {
            dates.emplace_back("K");
            events.emplace_back("0.035");
            add(365, "pay PAYS 100 * MAX(FIX(IR[USD,SWAP,2Y]) - K, 0) ON 2025-02-03");
        } else if (name == "cap") {
            for (int day : {90, 180, 270, 360})
                add(day, "pay PAYS 100 * MAX(1 - 1.0075 * " + bond(day + 90) + ", 0)");
        } else if (name == "swaption") {
            const auto annuity = bond(730) + " + " + bond(1095) + " + " + bond(1460) + " + " + bond(1825);
            add(365, "pay PAYS 100 * MAX(1 - " + bond(1825) + " - 0.035 * (" + annuity + "), 0)");
        } else if (name == "call") {
            dates.emplace_back("K");
            events.emplace_back("99");
            add(365, "pay PAYS MAX(SPOT() - K, 0)");
        } else if (name == "digital") {
            add(365, "IF SPOT() >= 100:2 THEN pay PAYS 1 ELSE pay PAYS 0 END");
        } else if (name == "asian") {
            for (int i = 1; i < 12; ++i)
                add(i * 30, "APPEND(fixings, SPOT())");
            add(365, "APPEND(fixings, SPOT()) pay PAYS MAX(AVERAGE(fixings) - 100, 0)");
        } else if (name == "lookback") {
            add(0, "high = SPOT()");
            for (int i = 1; i < 12; ++i)
                add(i * 30, "high = MAX(high, SPOT())");
            add(365, "pay PAYS MAX(high - SPOT(), 0)");
        } else if (name == "upout") {
            add(0, "alive = 1");
            for (int i = 1; i <= 52; ++i)
                add(i * 7, "IF SPOT() >= 125:0.1 THEN alive = 0 END");
            add(365, "pay PAYS alive * MAX(SPOT() - 100, 0)");
        } else if (name == "basket") {
            add(365, "pay PAYS MAX(0.5 * (FIX(EQ[A]) + FIX(EQ[B])) - 98, 0)");
        } else if (name == "spread") {
            add(180, "previous = FIX(EQ[B])");
            add(365, "pay PAYS MAX(FIX(EQ[A]) - 0.5 * (previous + FIX(EQ[B])) - 5, 0)");
        } else {
            REQUIRE(name == "bermput" || name == "bermcall" || name == "bermstraddle", "Unknown JIT case");
            const String_ intrinsic = name == "bermput"    ? "MAX(103 - SPOT(), 0)"
                                      : name == "bermcall" ? "MAX(SPOT() - 97, 0)"
                                                           : "MAX(100 - SPOT(), 0) + MAX(SPOT() - 100, 0)";
            for (int i = 1; i <= 7; ++i)
                add(i * 45, "EXERCISE " + intrinsic);
            add(365, "pay PAYS " + intrinsic);
        }
        return {"jit", dates, events};
    }

    inline Handle_<ModelData_> Model(std::string_view name, double spot = 100.0, double rho = 0.35) {
        if (IsRate(name)) {
            const auto today = Today();
            const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "USD", {today, today.AddDays(365), today.AddDays(1825)},
                                                                 {0.0, -0.035, -0.175}, {}, Matrix_<>(0, 0)));
            MultiFactorGSRVolSettings_ v;
            v.factorNames_ = {"level", "slope"};
            if (name == "gsr3")
                v.factorNames_.push_back("curvature");
            const int n = static_cast<int>(v.factorNames_.size());
            v.gKnotDates_ = {today};
            v.hKnotDates_ = {today, today.AddDays(365)};
            v.gValues_ = Matrix_<>(n, 1, 0.01);
            v.hValues_ = Matrix_<>(n, 2, 1.0);
            v.hValues_(1, 0) = -0.4;
            v.hValues_(0, 1) = 0.8;
            v.hValues_(1, 1) = 0.6;
            if (n == 3) {
                v.hValues_(2, 0) = 0.45;
                v.hValues_(2, 1) = -0.3;
            }
            v.correlations_ = Matrix_<>(n, n, rho);
            for (int i = 0; i < n; ++i)
                v.correlations_(i, i) = 1.0;
            const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("vol", v));
            return Handle_<ModelData_>(new MultiFactorGSRModelData_("rates", curve, vol));
        }
        if (name == "basket" || name == "spread") {
            Matrix_<> correlation(2, 2, rho);
            correlation(0, 0) = correlation(1, 1) = 1.0;
            return Handle_<ModelData_>(
                new CorrelatedBSModelData_("pair", {"EQ[A]", "EQ[B]"}, {spot, 95}, {0.2, 0.28}, {0.01, 0.02}, 0.03, correlation));
        }
        return Handle_<ModelData_>(new BSModelData_("bs", spot, 0.24, 0.04, 0.055));
    }

    inline Script::MonteCarloSettings_ Settings(const String_& engine, std::string_view name = {}) {
        Script::MonteCarloSettings_ s;
        s.aadEngine_ = engine;
        s.enableAad_ = true;
        s.usePassiveConstants_ = name == "gsr3";
        s.smooth_ = 0.5;
        s.lsmcTrainingPaths_ = 4096;
        return s;
    }

    inline Script::ScriptValuationSettings_ Valuation() {
        Script::ScriptValuationSettings_ valuation;
        valuation.evaluationDate_ = Today();
        return valuation;
    }
} // namespace Dal::JitCases
