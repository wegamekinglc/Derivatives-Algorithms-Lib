//
// Created by wegam on 2022/4/3.
//

#pragma once

#include <dal/platform/platform.hpp>
#include <dal/math/vectors.hpp>

namespace Dal {
    Vector_<> SmoothedVals(const Vector_<>& x, const Vector_<>& y, const Vector_<>& weight = {}, double lambda = 0.0);
    Vector_<> SmoothedAdjacentVals(const Vector_<>& x, const Vector_<>& y, const Vector_<>& weight = {}, double lambda = 0.0);
} // namespace Dal
