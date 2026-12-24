//
// Created by wegam on 2022/10/29.
//

#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/math/random/brownianbridge.hpp>
#include <dal/math/operators.hpp>
#include <dal/utilities/algorithms.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    namespace {
        size_t FactorSteps(const std::unique_ptr<Random_>& rsg, size_t nFactors) {
            REQUIRE(rsg && nFactors > 0 && rsg->NDim() > 0 && rsg->NDim() % nFactors == 0,
                    "InvalidBrownianBridge: dimension must be a positive multiple of the factor count");
            return rsg->NDim() / nFactors;
        }
    } // namespace

    BrownianBridgeTransform_::BrownianBridgeTransform_(size_t nDim)
        : ndim_(nDim), bridgeIndex_(ndim_), leftIndex_(ndim_), rightIndex_(ndim_), leftWeight_(ndim_), rightWeight_(ndim_), stdDev_(ndim_), t_(ndim_),
          sqrtdt_(ndim_) {
        REQUIRE(ndim_ > 0, "InvalidBrownianBridge: dimension must be positive");
        for (int i = 0; i < ndim_; ++i)
            t_[i] = static_cast<double>(i + 1);
        Initialize();
    }

    void BrownianBridgeTransform_::Initialize() {
        sqrtdt_[0] = std::sqrt(t_[0]);
        unitStep_ = sqrtdt_[0] == 1.0;
        for (int i = 1; i < ndim_; ++i) {
            sqrtdt_[i] = std::sqrt(t_[i] - t_[i - 1]);
            unitStep_ &= (sqrtdt_[i] == 1.0);
        }

        Vector_<int> map(ndim_, 0);
        map[ndim_ - 1] = 1;
        bridgeIndex_[0] = ndim_ - 1;
        stdDev_[0] = std::sqrt(t_[ndim_ - 1]);
        leftWeight_[0] = rightWeight_[0] = 0.0;
        for (int j = 0, i = 1; i < ndim_; ++i) {
            while (map[j] != 0U)
                ++j;
            int k = j;
            while (map[k] == 0U)
                ++k;
            int l = j + ((k - 1 - j) >> 1);
            map[l] = i;
            bridgeIndex_[i] = l;
            leftIndex_[i] = j;
            rightIndex_[i] = k;
            if (j != 0) {
                leftWeight_[i] = (t_[k] - t_[l]) / (t_[k] - t_[j - 1]);
                rightWeight_[i] = (t_[l] - t_[j - 1]) / (t_[k] - t_[j - 1]);
                stdDev_[i] = std::sqrt(((t_[l] - t_[j - 1]) * (t_[k] - t_[l])) / (t_[k] - t_[j - 1]));
            } else {
                leftWeight_[i] = (t_[k] - t_[l]) / t_[k];
                rightWeight_[i] = t_[l] / t_[k];
                stdDev_[i] = std::sqrt(t_[l] * (t_[k] - t_[l]) / t_[k]);
            }
            j = k + 1;
            if (j >= ndim_)
                j = 0; //  wrap around
        }
    }

    void BrownianBridgeTransform_::Apply(const Vector_<>& innerDeviates, Vector_<>* deviates) const {
        REQUIRE(innerDeviates.size() == ndim_, "InvalidBrownianBridge: input dimension mismatch");
        deviates->Resize(ndim_);
        (*deviates)[ndim_ - 1] = stdDev_[0] * innerDeviates[0];
        for (int i = 1; i < ndim_; ++i) {
            int j = leftIndex_[i];
            int k = rightIndex_[i];
            int l = bridgeIndex_[i];
            if (j != 0)
                (*deviates)[l] = leftWeight_[i] * (*deviates)[j - 1] + rightWeight_[i] * (*deviates)[k] + stdDev_[i] * innerDeviates[i];
            else
                (*deviates)[l] = rightWeight_[i] * (*deviates)[k] + stdDev_[i] * innerDeviates[i];
        }
        for (int i = ndim_ - 1; i >= 1; --i) {
            (*deviates)[i] -= (*deviates)[i - 1];
            (*deviates)[i] /= sqrtdt_[i];
        }
        (*deviates)[0] /= sqrtdt_[0];
    }

    template <size_t LANES_> void BrownianBridgeTransform_::ApplyBridgeStep(int i, const double* src, double* dst) const {
        const int j = leftIndex_[i];
        const int k = rightIndex_[i];
        const int l = bridgeIndex_[i];
        const double rw = rightWeight_[i];
        const double sd = stdDev_[i];
        double* const out = dst + static_cast<size_t>(l) * LANES_;
        const double* const right = dst + static_cast<size_t>(k) * LANES_;
        const double* const in = src + static_cast<size_t>(i) * LANES_;
        if (j != 0) {
            const double lw = leftWeight_[i];
            const double* const left = dst + static_cast<size_t>(j - 1) * LANES_;
            for (size_t lane = 0; lane < LANES_; ++lane)
                out[lane] = lw * left[lane] + rw * right[lane] + sd * in[lane];
        } else {
            for (size_t lane = 0; lane < LANES_; ++lane)
                out[lane] = rw * right[lane] + sd * in[lane];
        }
    }

    template <size_t LANES_> void BrownianBridgeTransform_::ApplyDifferences(double* dst) const {
        if (unitStep_) {
            for (size_t i = ndim_ - 1; i >= 1; --i)
                for (size_t lane = 0; lane < LANES_; ++lane)
                    dst[i * LANES_ + lane] -= dst[(i - 1) * LANES_ + lane];
            return;
        }
        for (size_t i = ndim_ - 1; i >= 1; --i) {
            const double scale = sqrtdt_[i];
            for (size_t lane = 0; lane < LANES_; ++lane)
                dst[i * LANES_ + lane] = (dst[i * LANES_ + lane] - dst[(i - 1) * LANES_ + lane]) / scale;
        }
        const double scale0 = sqrtdt_[0];
        for (size_t lane = 0; lane < LANES_; ++lane)
            dst[lane] /= scale0;
    }

    template <size_t LANES_> void BrownianBridgeTransform_::ApplyPackImpl(const double* src, double* dst) const {
        const double sd0 = stdDev_[0];
        double* const last = dst + (ndim_ - 1) * LANES_;
        for (size_t lane = 0; lane < LANES_; ++lane)
            last[lane] = sd0 * src[lane];
        for (int i = 1; i < static_cast<int>(ndim_); ++i)
            ApplyBridgeStep<LANES_>(i, src, dst);
        ApplyDifferences<LANES_>(dst);
    }

    void BrownianBridgeTransform_::ApplyPack(const double* src, double* dst) const { ApplyPackImpl<4>(src, dst); }

    void BrownianBridgeTransform_::ApplyPack8(const double* src, double* dst) const { ApplyPackImpl<8>(src, dst); }

    BrownianBridge_::BrownianBridge_(std::unique_ptr<Random_>&& rsg) : rsg_(std::move(rsg)), transform_(rsg_->NDim()), innerDeviates_(rsg_->NDim()) {}

    void BrownianBridge_::FillUniform(Vector_<>* deviates) {
        FillNormal(deviates);
        static auto func = [](double x) { return NCDF(x); };
        Transform(*deviates, func, deviates);
    }

    void BrownianBridge_::FillNormal(Vector_<>* deviates) {
        rsg_->FillNormal(&innerDeviates_);
        transform_.Apply(innerDeviates_, deviates);
    }

    bool BrownianBridge_::FillNormalPacks(double* dst, size_t nPacks) {
        if (nPacks == 0)
            return false;
        const size_t dim = NDim();
        const size_t total = nPacks * dim * 4;
        if (innerPacks_.size() < total)
            innerPacks_.resize(total);
        if (!rsg_->FillNormalPacks(innerPacks_.data(), nPacks))
            return false;
        for (size_t pack = 0; pack < nPacks; ++pack)
            transform_.ApplyPack(innerPacks_.data() + pack * dim * 4, dst + pack * dim * 4);
        return true;
    }

    bool BrownianBridge_::FillNormalPacks8(double* dst, size_t nPacks) {
        if (nPacks == 0)
            return false;
        const size_t dim = NDim();
        const size_t total = nPacks * dim * 8;
        if (innerPacks_.size() < total)
            innerPacks_.resize(total);
        if (!rsg_->FillNormalPacks8(innerPacks_.data(), nPacks))
            return false;
        for (size_t pack = 0; pack < nPacks; ++pack)
            transform_.ApplyPack8(innerPacks_.data() + pack * dim * 8, dst + pack * dim * 8);
        return true;
    }

    FactorBrownianBridge_::FactorBrownianBridge_(std::unique_ptr<Random_>&& rsg, size_t nFactors)
        : rsg_(std::move(rsg)), nFactors_(nFactors), transform_(FactorSteps(rsg_, nFactors_)), innerDeviates_(rsg_->NDim()),
          factorInput_(transform_.NDim()), factorOutput_(transform_.NDim()) {}

    void FactorBrownianBridge_::FillUniform(Vector_<>* deviates) {
        FillNormal(deviates);
        static auto func = [](double x) { return NCDF(x); };
        Transform(*deviates, func, deviates);
    }

    void FactorBrownianBridge_::FillNormal(Vector_<>* deviates) {
        rsg_->FillNormal(&innerDeviates_);
        deviates->Resize(NDim());
        const size_t nSteps = transform_.NDim();
        for (size_t factor = 0; factor < nFactors_; ++factor) {
            for (size_t coordinate = 0; coordinate < nSteps; ++coordinate)
                factorInput_[coordinate] = innerDeviates_[factor * nSteps + coordinate];
            transform_.Apply(factorInput_, &factorOutput_);
            for (size_t step = 0; step < nSteps; ++step)
                (*deviates)[step * nFactors_ + factor] = factorOutput_[step];
        }
    }

    template <size_t LANES_> void FactorBrownianBridge_::TransformFactorPack(const double* src, double* dst) {
        const size_t nSteps = transform_.NDim();
        for (size_t factor = 0; factor < nFactors_; ++factor) {
            if constexpr (LANES_ == 8)
                transform_.ApplyPack8(src + factor * nSteps * LANES_, factorOutPacks_.data());
            else
                transform_.ApplyPack(src + factor * nSteps * LANES_, factorOutPacks_.data());
            for (size_t step = 0; step < nSteps; ++step) {
                const double* const from = factorOutPacks_.data() + step * LANES_;
                double* const to = dst + (step * nFactors_ + factor) * LANES_;
                for (size_t lane = 0; lane < LANES_; ++lane)
                    to[lane] = from[lane];
            }
        }
    }

    bool FactorBrownianBridge_::FillNormalPacks(double* dst, size_t nPacks) {
        if (nPacks == 0)
            return false;
        const size_t nDim = NDim();
        const size_t nSteps = transform_.NDim();
        const size_t total = nPacks * nDim * 4;
        if (innerPacks_.size() < total)
            innerPacks_.resize(total);
        if (factorOutPacks_.size() < nSteps * 4)
            factorOutPacks_.resize(nSteps * 4);
        if (!rsg_->FillNormalPacks(innerPacks_.data(), nPacks))
            return false;
        for (size_t pack = 0; pack < nPacks; ++pack)
            TransformFactorPack<4>(innerPacks_.data() + pack * nDim * 4, dst + pack * nDim * 4);
        return true;
    }

    bool FactorBrownianBridge_::FillNormalPacks8(double* dst, size_t nPacks) {
        if (nPacks == 0)
            return false;
        const size_t nDim = NDim();
        const size_t nSteps = transform_.NDim();
        const size_t total = nPacks * nDim * 8;
        if (innerPacks_.size() < total)
            innerPacks_.resize(total);
        if (factorOutPacks_.size() < nSteps * 8)
            factorOutPacks_.resize(nSteps * 8);
        if (!rsg_->FillNormalPacks8(innerPacks_.data(), nPacks))
            return false;
        for (size_t pack = 0; pack < nPacks; ++pack)
            TransformFactorPack<8>(innerPacks_.data() + pack * nDim * 8, dst + pack * nDim * 8);
        return true;
    }
} // namespace Dal
