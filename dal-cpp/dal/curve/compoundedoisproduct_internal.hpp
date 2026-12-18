#pragma once

#include <dal/calibration/validation_internal.hpp>
#include <dal/curve/compoundedois.hpp>

namespace Dal::CompoundedOisInternal {
    // Keep multiplication depth logarithmic even for long coupons.
    template <class F_>
    void AppendProduct(const Vector_<CompoundedOisResolvedObservation_>& rows, size_t first, size_t last, const F_& index, String_* text) {
        if (last - first == 1) {
            const auto& row = rows[first];
            const auto name = index(first, text->size());
            *text += "(1+" + CalibrationInternal::NumberText(row.compoundingAccrual_) + "*FIX(" + name + "," +
                     Date::ToString(row.fixingTime_.Date()) + "))";
            return;
        }
        const size_t middle = first + (last - first) / 2;
        *text += "(";
        AppendProduct(rows, first, middle, index, text);
        *text += "*";
        AppendProduct(rows, middle, last, index, text);
        *text += ")";
    }
} // namespace Dal::CompoundedOisInternal
