#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>

#include <dal/model/blackscholes.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/model/hybrid.hpp>
#include <dal/script/event.hpp>
#include <dal/script/settings.hpp>

#include "jitcases.hpp"

namespace Dal::WaveCases {
    constexpr std::array<std::string_view, 6> NAMES{"upout250", "lv_uoc", "hybrid_lv_gsr", "gsr_slv", "so_call", "so_uoc"};

    inline bool IsWave(std::string_view name) { return std::find(NAMES.begin(), NAMES.end(), name) != NAMES.end(); }

    inline size_t SmokePaths(std::string_view name) { return name == "so_call" ? 4096U : 2048U; }

    inline Matrix_<> SkewedLocalVolMatrix(const Vector_<>& spots, const Vector_<>& times, double refSpot) {
        Matrix_<> vols(spots.size(), times.size());
        for (int i = 0; i < vols.Rows(); ++i) {
            const double m = std::log(spots[static_cast<size_t>(i)] / refSpot);
            for (int j = 0; j < vols.Cols(); ++j)
                vols(i, j) = std::max(0.08, 0.22 - 0.10 * m + 0.04 * m * m + 0.015 * times[static_cast<size_t>(j)]);
        }
        return vols;
    }

    inline Handle_<GSRCurveData_> WaveGsrCurve() {
        const auto today = JitCases::Today();
        Matrix_<> proj(1, 3, 0.0);
        proj(0, 1) = -0.032;
        proj(0, 2) = -0.32;
        return Handle_<GSRCurveData_>(
            new GSRCurveData_("wave_curve", today, "USD", {today, today.AddDays(365), today.AddDays(3650)}, {0.0, -0.03, -0.30}, {"3M"}, proj));
    }

    inline Handle_<ModelData_> LocalVolHybridModel() {
        const auto spots = Vector::XRange(50.0, 200.0, 31);
        const auto times = Vector::XRange(0.0, 5.0, 61);
        const Handle_<LocalVolSurfaceData_> surface(new LocalVolSurfaceData_("wave_lv", spots, times, SkewedLocalVolMatrix(spots, times, 100.0)));
        const Vector_<Handle_<HybridComponentData_>> components{
            Handle_<HybridComponentData_>(new HybridLocalVolEquityData_("equity", "EQ[UOC]", "USD", "W_EQ", 100.0, 0.01, surface, 1.0)),
            Handle_<HybridComponentData_>(new HybridDeterministicRateData_("rate", "USD", 0.03))};
        const Handle_<HybridCorrelationData_> corr(new HybridConstantCorrelationData_("corr", {"W_EQ"}, Matrix_<>(1, 1, 1.0)));
        return Handle_<ModelData_>(new HybridModelData_("wave_lv_hybrid", "USD", components, corr));
    }

    inline Handle_<ModelData_> HybridLocalVolGsrModel() {
        const auto today = JitCases::Today();
        const auto spots = Vector::XRange(50.0, 200.0, 31);
        const auto times = Vector::XRange(0.0, 5.0, 61);
        const Handle_<LocalVolSurfaceData_> surface(new LocalVolSurfaceData_("wave_lv_gsr", spots, times, SkewedLocalVolMatrix(spots, times, 100.0)));
        const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today, today.AddDays(180)}, {0.014, 0.016}, {today}, {1.0}));
        HybridSettings_ h;
        h.domesticCurrency_ = "USD";
        h.components_ = {
            Handle_<HybridComponentData_>(new HybridGSRRateData_("rate", {"R0"}, WaveGsrCurve(), vol)),
            Handle_<HybridComponentData_>(new HybridLocalVolEquityData_("eq", "EQ[LV]", "USD", "W_EQ", 100.0, 0.01, surface, 1.0 / 24.0))};
        h.correlation_ = AssembleHybridCorrelation("corr", h.components_, {{"W_EQ", "R0", -0.25}});
        return Handle_<ModelData_>(new HybridModelData_("wave_hybrid_lv_gsr", h));
    }

    inline Handle_<ModelData_> GsrSlvModel() {
        const auto today = JitCases::Today();
        MultiFactorGSRVolSettings_ mv;
        mv.factorNames_ = {"R0"};
        mv.gKnotDates_ = {today};
        mv.hKnotDates_ = {today};
        mv.gValues_ = Matrix_<>(1, 1, 0.015);
        mv.hValues_ = Matrix_<>(1, 1, 1.0);
        mv.correlations_ = Matrix_<>(1, 1, 1.0);
        const Handle_<MultiFactorGSRVolData_> vol(new MultiFactorGSRVolData_("v", mv));
        const Handle_<MultiFactorGSRModelData_> g(new MultiFactorGSRModelData_("g_slv", WaveGsrCurve(), vol));
        Matrix_<> lev(5, 3);
        const double vals[5][3] = {{1.25, 1.20, 1.18}, {1.10, 1.08, 1.06}, {1.00, 1.00, 1.00}, {0.92, 0.94, 0.95}, {0.85, 0.88, 0.90}};
        for (int i = 0; i < 5; ++i)
            for (int j = 0; j < 3; ++j)
                lev(i, j) = vals[i][j];
        const Handle_<GSRLeverageData_> leverage(new GSRLeverageData_("lev", {-0.04, -0.02, 0.0, 0.02, 0.04}, {0.0, 0.5, 1.0}, lev));
        GSRSLVSettings_ slv;
        slv.kappa_ = 1.2;
        slv.volOfVol_ = 0.35;
        slv.varianceCorrelations_ = {-0.25};
        slv.maxStep_ = 1.0 / 52.0;
        return Handle_<ModelData_>(new GSRSLVModelData_("wave_gsr_slv", g, leverage, slv));
    }

    inline Script::ScriptProductData_ DailyBarrierProduct(int days) {
        const auto today = JitCases::Today();
        Vector_<Cell_> dates{Cell_("B"), Cell_("K"), Cell_(today)};
        Vector_<String_> events{"130.0", "100.0", "alive = 1"};
        for (int d = 1; d <= days; ++d) {
            dates.push_back(Cell_(today.AddDays(d)));
            events.push_back("IF SPOT() >= B:0.5 THEN alive = 0 END");
        }
        events.back() += " pay PAYS alive * MAX(SPOT() - K, 0)";
        return {"upout250", dates, events};
    }

    inline Script::ScriptProductData_ WeeklyUocProduct(const String_& name, const String_& strike, const String_& barrier, const String_& width) {
        const auto today = JitCases::Today();
        const Date_ mat3y = today.AddDays(3 * 365);
        const String_ sched = "START: " + Date::ToString(today) + " END: " + Date::ToString(mat3y) + " FREQ: 1W";
        return {name,
                {Cell_("STRIKE"), Cell_("BARRIER"), Cell_(today), Cell_(sched), Cell_(mat3y)},
                {strike, barrier, "alive = 1", "IF SPOT() >= BARRIER:" + width + " THEN alive = 0 END",
                 "IF SPOT() >= BARRIER:" + width + " THEN alive = 0 END pay PAYS alive * MAX(SPOT() - STRIKE, 0.0)"}};
    }

    inline Script::ScriptProductData_ Product(std::string_view name) {
        const auto today = JitCases::Today();
        if (name == "upout250")
            return DailyBarrierProduct(250);
        if (name == "lv_uoc")
            return WeeklyUocProduct("lv_uoc", "110.0", "145.0", "0.25");
        if (name == "hybrid_lv_gsr")
            return {"hybrid_lv_gsr",
                    {Cell_("K"), Cell_(today.AddDays(180)), Cell_(today.AddDays(365))},
                    {"100.0", "a = FIX(EQ[LV])",
                     "pay PAYS MAX(0.5 * (a + FIX(EQ[LV])) - K, 0.0) + 50.0 * MAX(FIX(IR[USD,SWAP,2Y]) - 0.03, 0.0)"}};
        if (name == "gsr_slv")
            return {"gsr_slv",
                    {Cell_("K"), Cell_(today.AddDays(91)), Cell_(today.AddDays(182)), Cell_(today.AddDays(273)), Cell_(today.AddDays(364))},
                    {"0.03", "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)", "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)",
                     "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)", "pay PAYS 25.0 * MAX(FIX(IR[USD,LIBOR_3M_LCH]) - K, 0)"}};
        if (name == "so_call")
            return {"so_call", {Cell_("K"), Cell_(today.AddDays(365))}, {"100.0", "pay PAYS MAX(SPOT() - K, 0.0)"}};
        REQUIRE(name == "so_uoc", "Unknown Wave JIT case");
        return WeeklyUocProduct("so_uoc", "120.0", "150.0", "0.1");
    }

    inline Handle_<ModelData_> Model(std::string_view name) {
        if (name == "lv_uoc")
            return LocalVolHybridModel();
        if (name == "hybrid_lv_gsr")
            return HybridLocalVolGsrModel();
        if (name == "gsr_slv")
            return GsrSlvModel();
        return Handle_<ModelData_>(new BSModelData_("bs", 100.0, 0.22, 0.03, 0.01));
    }

    inline Script::MonteCarloSettings_ Settings(const String_& engine, std::string_view name) {
        auto s = JitCases::Settings(engine, name);
        if (name == "so_call") {
            s.smooth_ = 0.25;
            s.secondOrderInputs_ = {"spot", "vol", "K"};
        } else if (name == "so_uoc") {
            s.smooth_ = 0.1;
            s.secondOrderInputs_ = {"spot", "vol"};
        }
        return s;
    }
} // namespace Dal::WaveCases
