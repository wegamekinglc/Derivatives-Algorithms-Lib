#pragma once

#include <cstddef>

#include <dal/platform/platform.hpp>

#include <dal/math/random/base.hpp>

namespace Dal::Detail {
    BASE_EXPORT bool TryFillSobolNormalPacks(Random_* rsg, double* dst, size_t nPacks);

    inline bool TryFillNormalPacks(Random_* rsg, double* dst, size_t nPacks) { return rsg && nPacks > 0 && rsg->FillNormalPacks(dst, nPacks); }

    inline bool TryFillNormalPacks8(Random_* rsg, double* dst, size_t nPacks) { return rsg && nPacks > 0 && rsg->FillNormalPacks8(dst, nPacks); }
} // namespace Dal::Detail
