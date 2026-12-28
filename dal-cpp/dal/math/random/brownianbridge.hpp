//
// Created by wegam on 2022/10/29.
//

#pragma once

#include <vector>

#include <dal/platform/platform.hpp>
#include <dal/math/random/base.hpp>
#include <dal/math/vectors.hpp>

namespace Dal {
    class BrownianBridgeTransform_ {
        size_t ndim_;
        bool unitStep_ = false;
        Vector_<int> bridgeIndex_;
        Vector_<int> leftIndex_;
        Vector_<int> rightIndex_;
        Vector_<> leftWeight_;
        Vector_<> rightWeight_;
        Vector_<> stdDev_;
        Vector_<> t_;
        Vector_<> sqrtdt_;

        void Initialize();
        template <size_t LANES_> void ApplyBridgeStep(int i, const double* src, double* dst) const;
        template <size_t LANES_> void ApplyDifferences(double* dst) const;
        template <size_t LANES_> void ApplyPackImpl(const double* src, double* dst) const;

    public:
        explicit BrownianBridgeTransform_(size_t nDim);
        void Apply(const Vector_<>& innerDeviates, Vector_<>* deviates) const;
        void ApplyPack(const double* src, double* dst) const;
        void ApplyPack8(const double* src, double* dst) const;
        [[nodiscard]] size_t NDim() const { return ndim_; }
    };

    class BrownianBridge_ : public Random_ {
        std::unique_ptr<Random_> rsg_;
        BrownianBridgeTransform_ transform_;
        Vector_<> innerDeviates_;
        std::vector<double> innerPacks_;

    public:
        explicit BrownianBridge_(std::unique_ptr<Random_>&& rsg);

        void FillUniform(Vector_<>* deviates) override;
        void FillNormal(Vector_<>* deviates) override;
        bool FillNormalPacks(double* dst, size_t nPacks) override;
        bool FillNormalPacks8(double* dst, size_t nPacks) override;

        void SkipTo(size_t nPoints) override { SkipNormalTo(nPoints); }
        void SkipNormalTo(size_t nPoints) override { rsg_->SkipNormalTo(nPoints); }

        [[nodiscard]] std::unique_ptr<Random_> Clone() const override { return std::make_unique<BrownianBridge_>(rsg_->Clone()); }

        [[nodiscard]] size_t NDim() const override { return transform_.NDim(); }
    };

    // Sobol coordinate factor * nSteps + bridgeCoordinate maps to output step * nFactors + factor.
    class FactorBrownianBridge_ : public Random_ {
        std::unique_ptr<Random_> rsg_;
        size_t nFactors_;
        BrownianBridgeTransform_ transform_;
        Vector_<> innerDeviates_;
        Vector_<> factorInput_;
        Vector_<> factorOutput_;
        std::vector<double> innerPacks_;
        std::vector<double> factorOutPacks_;

        template <size_t LANES_> void TransformFactorPack(const double* src, double* dst);

    public:
        FactorBrownianBridge_(std::unique_ptr<Random_>&& rsg, size_t nFactors);
        void FillUniform(Vector_<>* deviates) override;
        void FillNormal(Vector_<>* deviates) override;
        bool FillNormalPacks(double* dst, size_t nPacks) override;
        bool FillNormalPacks8(double* dst, size_t nPacks) override;
        void SkipTo(size_t nPoints) override { SkipNormalTo(nPoints); }
        void SkipNormalTo(size_t nPoints) override { rsg_->SkipNormalTo(nPoints); }
        [[nodiscard]] std::unique_ptr<Random_> Clone() const override { return std::make_unique<FactorBrownianBridge_>(rsg_->Clone(), nFactors_); }
        [[nodiscard]] size_t NDim() const override { return rsg_->NDim(); }
    };
} // namespace Dal
