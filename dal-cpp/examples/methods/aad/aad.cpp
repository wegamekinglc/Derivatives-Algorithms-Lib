//
// Created by wegam on 2020/12/21.
//

#include <algorithm>
#include <array>
#include <cmath>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/platform/initall.hpp>
#include <dal/platform/platform.hpp>
#include <iostream>
#include <string>
#include <vector>

#include "../../exampletable.hpp"

namespace {
    template <class T_> T_ BlackTest(const T_& fwd, const T_& vol, const T_& numeraire, const T_& strike, const T_& expiry, bool isCall) {
        using std::erfc;
        using std::log;
        using std::sqrt;
        constexpr double sqrtTwo = 1.4142135623730951;
        const double omega = isCall ? 1.0 : -1.0;
        const T_ sqrtVar = vol * sqrt(expiry);
        const T_ dMinus = log(fwd / strike) / sqrtVar - 0.5 * sqrtVar;
        const T_ dPlus = dMinus + sqrtVar;
        return numeraire * omega * (0.5 * fwd * erfc(-omega * dPlus / sqrtTwo) - 0.5 * strike * erfc(-omega * dMinus / sqrtTwo));
    }

    std::array<double, 6> AnalyticBlack(double fwd, double vol, double numeraire, double strike, double expiry, bool isCall) {
        constexpr double sqrtTwo = 1.4142135623730951;
        constexpr double sqrtTwoPi = 2.5066282746310005;
        const double omega = isCall ? 1.0 : -1.0;
        const double sqrtTime = std::sqrt(expiry);
        const double sqrtVar = vol * sqrtTime;
        const double dPlus = std::log(fwd / strike) / sqrtVar + 0.5 * sqrtVar;
        const double dMinus = dPlus - sqrtVar;
        const double cdfPlus = 0.5 * std::erfc(-omega * dPlus / sqrtTwo);
        const double cdfMinus = 0.5 * std::erfc(-omega * dMinus / sqrtTwo);
        const double pdfPlus = std::exp(-0.5 * dPlus * dPlus) / sqrtTwoPi;
        const double undiscounted = omega * (fwd * cdfPlus - strike * cdfMinus);
        return {numeraire * undiscounted,
                numeraire * omega * cdfPlus,
                numeraire * fwd * pdfPlus * sqrtTime,
                undiscounted,
                -numeraire * omega * cdfMinus,
                numeraire * fwd * pdfPlus * vol / (2.0 * sqrtTime)};
    }

    const char* SweepLabel(const Dal::AAD::SweepStatistics_& before) {
        const auto after = Dal::AAD::SweepStatistics();
        REQUIRE(after.jit_ > before.jit_ || after.aadet_ > before.aadet_, "Expected an AAD sweep");
        if (after.jit_ == before.jit_)
            return "Native AAD (AADET)";
        REQUIRE(Dal::AAD::CurrentEngine() == "JIT", "Unexpected JIT sweep");
        return "Native AAD (JIT)";
    }

    void AddRow(Dal::Examples::Table_* table,
                const std::string& method,
                const std::array<double, 6>& values,
                double elapsedMs,
                int rounds,
                bool hasRisk = true) {
        const double mEvalsPerSec = elapsedMs > 0.0 ? (static_cast<double>(rounds) / 1e6) / (elapsedMs / 1000.0) : 0.0;
        std::vector<std::string> row{method, Dal::Examples::FmtFixed(values[0], 6)};
        for (size_t i = 1; i < values.size(); ++i)
            row.push_back(hasRisk ? Dal::Examples::FmtFixed(values[i], 6) : "-");
        row.push_back(Dal::Examples::FmtMs(elapsedMs));
        row.push_back(ExampleFloat(mEvalsPerSec, 2));
        table->AddRow(std::move(row));
    }

    void VerifyReference(const std::array<double, 6>& values, const std::array<double, 6>& reference, const char* label) {
        for (size_t i = 0; i < values.size(); ++i)
            REQUIRE(std::isfinite(values[i]) && std::abs(values[i] - reference[i]) <= 1e-7 * std::max(1.0, std::abs(reference[i])),
                    Dal::String_(label) + " result differs from its analytic reference");
    }

    std::array<double, 6> RunCompiledJitBatch(const std::vector<double>& fwds,
                                              double vol,
                                              double numeraire,
                                              double strike,
                                              double expiry,
                                              bool isCall,
                                              int rounds,
                                              double* elapsedMs,
                                              size_t* codeBytes) {
        using namespace Dal::AAD::Jit;
        RecordScope_ record;
        const auto f = record.MarkInput(fwds[0]);
        const auto v = record.MarkInput(vol);
        const auto n = record.MarkInput(numeraire);
        const auto k = record.MarkInput(strike);
        const auto t = record.MarkInput(expiry);
        record.MarkOutput(BlackTest(f, v, n, k, t, isCall));
        const auto kernel = record.Compile();
        *codeBytes = kernel.codeBytes_;

        std::vector<Pack_> space(kernel.workspacePacks_);
        const size_t mask = fwds.size() - 1;
        const auto evalAll = [&]() -> std::array<double, 6> {
            std::array<double, 6> sums{};
            space[1].fill(vol);
            space[2].fill(numeraire);
            space[3].fill(strike);
            space[4].fill(expiry);
            for (int i = 0; i < rounds; i += 4) {
                for (size_t lane = 0; lane < 4; ++lane)
                    space[0][lane] = fwds[(static_cast<size_t>(i) + lane) & mask];
                kernel.Prepare(space.data());
                kernel.Forward(space.data());
                kernel.ClearAdjoints(space.data());
                space[kernel.outputSeeds_[0]].fill(1.0);
                kernel.Reverse(space.data());
                for (size_t lane = 0; lane < 4; ++lane) {
                    sums[0] += space[kernel.outputs_[0]][lane];
                    for (size_t g = 0; g < 5; ++g)
                        sums[g + 1] += space[kernel.primalPacks_ + g][lane];
                }
            }
            for (double& s : sums)
                s /= static_cast<double>(rounds);
            return sums;
        };
        (void)evalAll();
        std::array<double, 6> values{};
        *elapsedMs = Dal::Examples::MeasureMedianMs([&] { values = evalAll(); }, 0, 3);
        return values;
    }
} // namespace

int main() {
    Dal::RegisterAll_::Init();
    constexpr int rounds = 1000000;
    constexpr size_t gridSize = 1024;
    const double expiry = 3.0;
    const double baseFwd = 100.0 * std::exp(0.02 * expiry);
    const double vol = 0.15;
    const double numeraire = std::exp(-0.05 * expiry);
    const double strike = 120.0;
    constexpr bool isCall = true;

    std::vector<double> fwds(gridSize);
    for (size_t i = 0; i < gridSize; ++i)
        fwds[i] = baseFwd * (1.0 + 0.002 * ((static_cast<double>(i) - 511.5) / 512.0));
    const size_t mask = gridSize - 1;

    Dal::Examples::Table_ table("Native AAD Black pricing and analytic risk (" + std::to_string(rounds) + " evaluations)",
                                {Dal::Examples::LeftCol("Method", 26), Dal::Examples::RightCol("PV", 12), Dal::Examples::RightCol("dP/dFwd", 12),
                                 Dal::Examples::RightCol("dP/dVol", 12), Dal::Examples::RightCol("dP/dNum", 12), Dal::Examples::RightCol("dP/dK", 12),
                                 Dal::Examples::RightCol("dP/dT", 12), Dal::Examples::RightCol("Elapsed (ms)", 12),
                                 Dal::Examples::RightCol("M evals/s", 10)});

    double passivePrice = 0.0;
    const double passiveMs = Dal::Examples::MeasureMedianMs(
        [&] {
            double total = 0.0;
            for (int i = 0; i < rounds; ++i)
                total += BlackTest(fwds[static_cast<size_t>(i) & mask], vol, numeraire, strike, expiry, isCall);
            passivePrice = total / rounds;
        },
        1, 3);
    AddRow(&table, "Passive (scalar double)", {passivePrice, 0.0, 0.0, 0.0, 0.0, 0.0}, passiveMs, rounds, false);

    std::array<double, 6> reference{};
    const double analyticMs = Dal::Examples::MeasureMedianMs(
        [&] {
            std::array<double, 6> sums{};
            for (int i = 0; i < rounds; ++i) {
                const auto a = AnalyticBlack(fwds[static_cast<size_t>(i) & mask], vol, numeraire, strike, expiry, isCall);
                for (size_t k = 0; k < sums.size(); ++k)
                    sums[k] += a[k];
            }
            for (size_t k = 0; k < sums.size(); ++k)
                reference[k] = sums[k] / rounds;
        },
        1, 3);

    Dal::AAD::Clear(*Dal::AAD::Tape());
    const auto before = Dal::AAD::SweepStatistics();
    Dal::Examples::ScopedClock_ tapeClock;
    std::array<double, 6> tapeValues{};
    {
        Dal::AAD::RecordingScope_ scope;
        Dal::AAD::Number_ fwdAad, volAad, numeraireAad, strikeAad, expiryAad;
        scope.RegisterInput(fwdAad, fwds[0]);
        scope.RegisterInput(volAad, vol);
        scope.RegisterInput(numeraireAad, numeraire);
        scope.RegisterInput(strikeAad, strike);
        scope.RegisterInput(expiryAad, expiry);
        scope.StartRecording();
        const auto checkpoint = scope.MakeCheckpoint();
        double priceSum = 0.0;
        for (int i = 0; i < rounds; ++i) {
            scope.Restore(checkpoint);
            const Dal::AAD::Number_ fwdInput = fwdAad + (fwds[static_cast<size_t>(i) & mask] - fwds[0]);
            Dal::AAD::Number_ price = BlackTest(fwdInput, volAad, numeraireAad, strikeAad, expiryAad, isCall);
            priceSum += Dal::AAD::Value(price);
            scope.FinishRecording();
            Dal::AAD::NativeOperations_::SetSeed(price, 1.0);
            scope.ReverseSuffix(checkpoint);
        }
        scope.ReversePrefix(checkpoint);
        tapeValues[0] = priceSum / rounds;
        const std::array<const Dal::AAD::Number_*, 5> inputs{&fwdAad, &volAad, &numeraireAad, &strikeAad, &expiryAad};
        for (size_t i = 0; i < inputs.size(); ++i)
            tapeValues[i + 1] = Dal::AAD::NativeOperations_::ReadAdjoint(*inputs[i]) / rounds;
        scope.Close();
    }
    const double tapeMs = tapeClock.ElapsedMs();
    const char* tapeLabel = SweepLabel(before);
    AddRow(&table, tapeLabel, tapeValues, tapeMs, rounds);
    VerifyReference(tapeValues, reference, tapeLabel);

    double jitBatchMs = 0.0;
    size_t jitCodeBytes = 0;
    if (Dal::AAD::CurrentEngine() == "JIT" && Dal::AAD::JitAvailable()) {
        const auto jitValues = RunCompiledJitBatch(fwds, vol, numeraire, strike, expiry, isCall, rounds, &jitBatchMs, &jitCodeBytes);
        AddRow(&table, "Compiled AAD (JIT 4-lane)", jitValues, jitBatchMs, rounds);
        VerifyReference(jitValues, reference, "Compiled AAD (JIT 4-lane)");
    }

    AddRow(&table, "Analytic", reference, analyticMs, rounds);
    REQUIRE(std::abs(passivePrice - reference[0]) <= 1e-10 * std::max(1.0, std::abs(reference[0])),
            "Passive Black price differs from analytic reference");
    Dal::AAD::Clear(*Dal::AAD::Tape());

    table.Print(std::cout, true);

    std::vector<Dal::Examples::PerfRow_> perf{
        {"Passive scalar pricing", "scalar", std::to_string(rounds) + " evals", passiveMs, "PV only (median of 3)"},
        {tapeLabel, Dal::AAD::CurrentEngine().c_str(), std::to_string(rounds) + " sweeps", tapeMs, "per-eval tape replay"},
    };
    if (jitCodeBytes > 0) {
        perf.push_back({"Compiled AAD (4-lane AVX2)", "JIT", std::to_string(rounds) + " evals", jitBatchMs,
                        std::to_string(jitCodeBytes) + " B; " + Dal::Examples::FmtSpeedup(tapeMs / jitBatchMs) + " vs tape"});
    }
    perf.push_back({"Analytic pricing + Greeks", "scalar", std::to_string(rounds) + " evals", analyticMs, "closed form (median of 3)"});
    Dal::Examples::PrintPerformanceTable(perf);
    return 0;
}
