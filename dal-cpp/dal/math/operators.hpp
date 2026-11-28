//
// Created by wegam on 2021/8/8.
//

#pragma once

#include <cmath>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/forwardoverreverse.hpp>

namespace Dal {
    using std::sqrt;
    using std::exp;
    using std::abs;
    using std::max;
    using std::min;
    using std::pow;
    using std::erfc;
    using std::log;
    using AAD::Number_;

    using AAD::operator*;
    using AAD::operator+;
    using AAD::operator/;
    using AAD::operator-;
    using AAD::operator!=;
    using AAD::operator<;
    using AAD::operator<=;
    using AAD::operator>;
    using AAD::operator>=;
    using AAD::operator==;
    using AAD::exp;
    using AAD::abs;
    using AAD::log;
    using AAD::max;
    using AAD::min;
    using AAD::pow;
    using AAD::NCDF;
    using AAD::NPDF;
    using AAD::erfc;
    using AAD::sqrt;

    using AAD::Value;
    using AAD::Adjoint;
    using AAD::PutOnTape;

} // namespace Dal
