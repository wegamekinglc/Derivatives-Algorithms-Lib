//
// Created by wegam on 2021/12/26.
//

#pragma once

#include <memory>

#include <dal/math/vectors.hpp>

namespace Dal {
    class Random_ {
    public:
        virtual ~Random_() = default;
        virtual void FillUniform(Vector_<>* deviates) = 0;
        virtual void FillNormal(Vector_<>* deviates) = 0;
        // Optional fast path: fill `nPacks` groups of 4 paths into SoA layout
        // dst[(pack * NDim() + dim) * 4 + lane]. Returns false when unsupported.
        virtual bool FillNormalPacks(double* /*dst*/, size_t /*nPacks*/) { return false; }
        // Optional fast path: fill `nPacks` groups of 8 paths into SoA layout
        // dst[(pack * NDim() + dim) * 8 + lane]. Returns false when unsupported.
        virtual bool FillNormalPacks8(double* /*dst*/, size_t /*nPacks*/) { return false; }
        virtual void SkipTo(size_t nPoints) = 0;
        virtual void SkipNormalTo(size_t nPoints) { SkipTo(nPoints); }
        [[nodiscard]] virtual std::unique_ptr<Random_> Clone() const = 0;
        [[nodiscard]] virtual size_t NDim() const = 0;
    };
} // namespace Dal
