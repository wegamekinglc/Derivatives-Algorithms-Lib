//
// Created by wegam on 2020/12/27.
//

#include <dal/platform/platform.hpp>

#include <dal/math/random/quasirandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/math/vectors.hpp>
#include <dal/platform/initall.hpp>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

#include "../../exampletable.hpp"

using namespace Dal;

int main() {
    Dal::RegisterAll_::Init();

    struct SobolNormalSetting_ {
        bool precise_;
        bool polish_;
    };

    const SobolNormalSetting_ settings[] = {
        {false, false},
        {true, false},
        {true, true},
    };
    const int numDims = 5;
    Examples::Table_ table("Sobol sequence timing comparison (" + std::to_string(numDims) + " dimensions, elapsed ms)",
                           {Examples::RightCol("Paths", 10), Examples::RightCol("Uniform (ms)", 13), Examples::RightCol("Normal fast", 13),
                            Examples::RightCol("Normal precise", 14), Examples::RightCol("Normal polish", 14),
                            Examples::RightCol("SoA 4-lane (ms)", 15), Examples::RightCol("SoA speedup", 11)});

    double checksum = 0.0;
    double lastScalarMs = 0.0;
    double lastSoaMs = 0.0;
    for (int p = 10; p <= 22; ++p) {
        const size_t numPaths = size_t{1} << p;
        Vector_<> dst;
        std::unique_ptr<SequenceSet_> rsg(NewSobol(numDims, 1000));

        Examples::ScopedClock_ clock;
        for (size_t j = 0; j < numPaths; ++j) {
            rsg->FillUniform(&dst);
            checksum += dst[0];
        }
        const double uniformMs = clock.ElapsedMs();

        std::vector<std::string> row{std::to_string(numPaths), Examples::FmtMs(uniformMs)};
        double fastNormalMs = 0.0;
        for (size_t idx = 0; idx < 3; ++idx) {
            rsg = NewSobol(numDims, 1000, settings[idx].precise_, settings[idx].polish_);
            clock.Reset();
            for (size_t j = 0; j < numPaths; ++j) {
                rsg->FillNormal(&dst);
                checksum += dst[0];
            }
            const double normalMs = clock.ElapsedMs();
            if (idx == 0)
                fastNormalMs = normalMs;
            row.push_back(Examples::FmtMs(normalMs));
        }

        rsg = NewSobol(numDims, 1000, false, false);
        const size_t nPacks = numPaths / 4;
        std::vector<double> packs(nPacks * static_cast<size_t>(numDims) * 4);
        clock.Reset();
        const bool usedSoa = rsg->FillNormalPacks(packs.data(), nPacks);
        const double soaMs = clock.ElapsedMs();
        REQUIRE(usedSoa, "Expected Sobol 4-lane SoA FillNormalPacks support");
        checksum += packs.back();
        row.push_back(Examples::FmtMs(soaMs));
        row.push_back(Examples::FmtSpeedup(fastNormalMs / soaMs));
        table.AddRow(std::move(row));
        lastScalarMs = fastNormalMs;
        lastSoaMs = soaMs;
    }
    REQUIRE(std::isfinite(checksum), "Sobol checksum must be finite");

    table.Print(std::cout, true);
    const double mDrawsPerSec = (static_cast<double>(size_t{1} << 22) * numDims / 1e6) / (lastSoaMs / 1000.0);
    Examples::PrintPerformanceTable(
        {{"Scalar FillNormal (fast)", "scalar", "4194304 x 5", lastScalarMs, ""},
         {"4-lane SoA FillNormalPacks", "AVX2 SoA", "4194304 x 5", lastSoaMs,
          Examples::FmtSpeedup(lastScalarMs / lastSoaMs) + "; " + ExampleFloat(mDrawsPerSec, 1) + " M draws/s"}});
    return 0;
}
