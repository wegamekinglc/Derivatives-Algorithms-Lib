#include <algorithm>
#include <cmath>

#include <dal/indice/index/fx.hpp>
#include <dal/model/hybriddata.hpp>
#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

namespace Dal {
#include <dal/auto/MG_HybridBSEquityData_v1_Read.inc>
#include <dal/auto/MG_HybridBSEquityData_v1_Write.inc>
#include <dal/auto/MG_HybridConstantCorrelationData_v1_Read.inc>
#include <dal/auto/MG_HybridConstantCorrelationData_v1_Write.inc>
#include <dal/auto/MG_HybridDeterministicRateData_v1_Read.inc>
#include <dal/auto/MG_HybridDeterministicRateData_v1_Write.inc>
#include <dal/auto/MG_HybridFxBasketData_v1_Read.inc>
#include <dal/auto/MG_HybridFxBasketData_v1_Write.inc>
#include <dal/auto/MG_HybridGSRRateData_v2_Read.inc>
#include <dal/auto/MG_HybridGSRRateData_v2_Write.inc>
#include <dal/auto/MG_HybridGSRSLVRateData_v1_Read.inc>
#include <dal/auto/MG_HybridGSRSLVRateData_v1_Write.inc>
#include <dal/auto/MG_HybridLocalVolEquityData_v1_Read.inc>
#include <dal/auto/MG_HybridLocalVolEquityData_v1_Write.inc>
#include <dal/auto/MG_HybridLogDfRateData_v1_Read.inc>
#include <dal/auto/MG_HybridLogDfRateData_v1_Write.inc>
#include <dal/auto/MG_HybridModelData_v1_Read.inc>
#include <dal/auto/MG_HybridModelData_v1_Write.inc>

    void HybridBSEquityData_::Write(Archive::Store_& dst) const {
        HybridBSEquityData_v1::XWrite(dst, name_, index_, currency_, factor_, spot_, vol_, div_);
    }

    namespace {
        void ValidateFxMarket(double spot, double vol, double rate) {
            REQUIRE(spot > 0.0 && std::isfinite(spot) && vol >= 0.0 && std::isfinite(vol) && std::isfinite(rate),
                    "InvalidHybridFx: expected positive FX spot, nonnegative volatility and finite foreign rate");
        }
    } // namespace

    HybridFxBasketData_::HybridFxBasketData_(const String_& name,
                                             const String_& currency,
                                             const String_& foreign,
                                             const String_& factor,
                                             double spot,
                                             double vol,
                                             double rate,
                                             const Vector_<Handle_<HybridBSEquityData_>>& equities)
        : HybridComponentData_("HybridFxBasketData_", name, currency), foreign_(foreign), factor_(factor), spot_(spot), vol_(vol), rate_(rate),
          equities_(equities) {
        REQUIRE(!name.empty() && !factor.empty(), "InvalidHybridFx: missing name or FX factor");
        const Ccy_ domestic(currency), other(foreign);
        REQUIRE(domestic.String() && other.String() && domestic != other, "InvalidHybridFx: expected two distinct currencies");
        index_ = FxIndexName(domestic, other);
        ValidateFxMarket(spot, vol, rate);
        for (const auto& equity : equities_)
            REQUIRE(equity && equity->currency_ == foreign, "InvalidHybridFx: equities must use " + foreign);
    }

    Vector_<String_> HybridFxBasketData_::RiskLabels() const {
        Vector_<String_> result{"spot:" + index_, "vol:" + index_, "rate:" + foreign_};
        for (const auto& equity : equities_)
            result.Append(equity->RiskLabels());
        return result;
    }

    Vector_<String_> HybridFxBasketData_::FactorNames() const {
        Vector_<String_> result{factor_};
        for (const auto& equity : equities_)
            result.push_back(equity->factor_);
        return result;
    }

    Vector_<String_> HybridFxBasketData_::ObservableNames() const {
        Vector_<String_> result{index_};
        for (const auto& equity : equities_)
            result.push_back(equity->index_);
        return result;
    }

    void HybridFxBasketData_::Write(Archive::Store_& dst) const {
        HybridFxBasketData_v1::XWrite(dst, name_, currency_, foreign_, factor_, spot_, vol_, rate_, equities_);
    }

    void HybridLocalVolEquityData_::Write(Archive::Store_& dst) const {
        HybridLocalVolEquityData_v1::XWrite(dst, name_, index_, currency_, factor_, spot_, div_, surface_, maxStep_);
    }

    void HybridGSRRateData_::Write(Archive::Store_& dst) const { HybridGSRRateData_v2::XWrite(dst, name_, factors_, curve_, vol_, multiVol_); }

    Vector_<String_> HybridGSRSLVRateData_::RiskLabels() const { return model_->RiskLabels(); }

    Vector_<String_> HybridGSRRateData_::RiskLabels() const {
        auto labels = curve_->RiskLabels();
        labels.Append(multiVol_ ? multiVol_->RiskLabels() : vol_->RiskLabels());
        return labels;
    }

    Matrix_<> HybridGSRSLVRateData_::FactorCorrelations() const { return model_->FactorCorrelations(); }

    namespace {
        struct ComponentFactors_ {
            size_t offset_;
            Matrix_<> block_;
        };

        void RequireBlockDimensions(const Matrix_<>& block, size_t width, const String_& name) {
            REQUIRE(block.Empty() || (block.Rows() == static_cast<int>(width) && block.Cols() == static_cast<int>(width)),
                    "InvalidHybridCorrelation: correlation block must match the factors of " + name);
        }

        Vector_<String_> GatherComponentFactors(const Vector_<Handle_<HybridComponentData_>>& components, Vector_<ComponentFactors_>* blocks) {
            Vector_<String_> names;
            for (const auto& component : components) {
                REQUIRE(component, "InvalidHybridCorrelation: null component");
                const auto factorNames = component->FactorNames();
                RequireBlockDimensions(component->FactorCorrelations(), factorNames.size(), component->Name());
                for (const auto& factor : factorNames) {
                    REQUIRE(!factor.empty() && std::find(names.begin(), names.end(), factor) == names.end(),
                            "InvalidHybridCorrelation: duplicate or empty factor " + factor);
                    names.push_back(factor);
                }
                blocks->push_back({names.size() - factorNames.size(), component->FactorCorrelations()});
            }
            REQUIRE(!names.empty(), "InvalidHybridCorrelation: at least one factor is required");
            return names;
        }

        // Zero is a legitimate correlation, so duplicate and intra-pair detection tracks
        // ownership in a companion mask instead of reading values back from the matrix.
        Matrix_<> FillCorrelationMatrix(const Vector_<String_>& names, const Vector_<ComponentFactors_>& blocks, Matrix_<char>* owned) {
            const int total = static_cast<int>(names.size());
            Matrix_<> correlations(total, total, 0.0);
            *owned = Matrix_<char>(total, total, 0);
            for (int i = 0; i < total; ++i)
                correlations(i, i) = 1.0;
            for (const auto& block : blocks) {
                if (block.block_.Empty())
                    continue;
                const int width = block.block_.Rows();
                for (int i = 0; i < width; ++i)
                    for (int j = 0; j < width; ++j) {
                        correlations(static_cast<int>(block.offset_) + i, static_cast<int>(block.offset_) + j) = block.block_(i, j);
                        (*owned)(static_cast<int>(block.offset_) + i, static_cast<int>(block.offset_) + j) = 1;
                    }
            }
            return correlations;
        }

        void ApplyFactorLinks(const Vector_<String_>& names, const Vector_<HybridFactorLink_>& links, Matrix_<char>* owned, Matrix_<>* correlations) {
            const auto slot = [&](const String_& factor) {
                const auto found = std::find(names.begin(), names.end(), factor);
                REQUIRE(found != names.end(), "InvalidHybridCorrelation: unknown factor " + factor);
                return static_cast<int>(found - names.begin());
            };
            for (const auto& link : links) {
                const int a = slot(link.factorA_), b = slot(link.factorB_);
                REQUIRE(a != b, "InvalidHybridCorrelation: a link must join two distinct factors");
                REQUIRE(std::isfinite(link.correlation_) && std::abs(link.correlation_) <= 1.0,
                        "InvalidHybridCorrelation: link correlations must be finite in [-1, 1]");
                REQUIRE((*owned)(a, b) == 0, "InvalidHybridCorrelation: duplicate correlation for " + link.factorA_ + " and " + link.factorB_);
                (*owned)(a, b) = (*owned)(b, a) = 1;
                (*correlations)(a, b) = (*correlations)(b, a) = link.correlation_;
            }
        }
    } // namespace

    Handle_<HybridCorrelationData_> AssembleHybridCorrelation(const String_& name,
                                                              const Vector_<Handle_<HybridComponentData_>>& components,
                                                              const Vector_<HybridFactorLink_>& links) {
        Vector_<ComponentFactors_> blocks;
        const auto names = GatherComponentFactors(components, &blocks);
        Matrix_<char> owned;
        auto correlations = FillCorrelationMatrix(names, blocks, &owned);
        ApplyFactorLinks(names, links, &owned, &correlations);
        return Handle_<HybridCorrelationData_>(new HybridConstantCorrelationData_(name, names, correlations));
    }

    void HybridGSRSLVRateData_::Write(Archive::Store_& dst) const { HybridGSRSLVRateData_v1::XWrite(dst, name_, volFactor_, bridgeFactor_, model_); }

    void HybridDeterministicRateData_::Write(Archive::Store_& dst) const { HybridDeterministicRateData_v1::XWrite(dst, name_, currency_, rate_); }

    void HybridLogDfRateData_::Write(Archive::Store_& dst) const { HybridLogDfRateData_v1::XWrite(dst, name_, currency_, times_, logDF_, scheme_); }

    void HybridConstantCorrelationData_::Write(Archive::Store_& dst) const {
        HybridConstantCorrelationData_v1::XWrite(dst, name_, factorNames_, correlations_);
    }

    void HybridModelData_::Write(Archive::Store_& dst) const { HybridModelData_v1::XWrite(dst, name_, domesticCurrency_, components_, correlation_); }

    std::unique_ptr<ModelData_> HybridModelData_::MutantModel(const String_* newName, const Slide_* slide) const {
        REQUIRE(!slide, "slides are not supported for HybridModelData");
        return std::make_unique<HybridModelData_>(*newName, domesticCurrency_, components_, correlation_);
    }
} // namespace Dal
