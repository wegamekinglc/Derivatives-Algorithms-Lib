#pragma once

#include <cstddef>

#include <dal/platform/platform.hpp>

#include <dal/math/random/base.hpp>

namespace Dal::Detail {
    BASE_EXPORT bool TryFillSobolNormalPacks(Random_* rsg, double* dst, size_t nPacks);
} // namespace Dal::Detail
