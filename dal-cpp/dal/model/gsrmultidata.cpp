#include <dal/platform/platform.hpp>

#include <dal/model/gsrmultidata.hpp>
#include <dal/platform/strict.hpp>

namespace Dal {
#include <dal/auto/MG_GSRBasisModelData_v1_Read.inc>
#include <dal/auto/MG_GSRBasisModelData_v1_Write.inc>
#include <dal/auto/MG_MultiFactorGSRModelData_v1_Read.inc>
#include <dal/auto/MG_MultiFactorGSRModelData_v1_Write.inc>
#include <dal/auto/MG_MultiFactorGSRVolData_v1_Read.inc>
#include <dal/auto/MG_MultiFactorGSRVolData_v1_Write.inc>

    void MultiFactorGSRVolData_::Write(Archive::Store_& dst) const {
        MultiFactorGSRVolData_v1::XWrite(dst, name_, factorNames_, gKnotDates_, gValues_, hKnotDates_, hValues_, correlations_);
    }
    void MultiFactorGSRModelData_::Write(Archive::Store_& dst) const { MultiFactorGSRModelData_v1::XWrite(dst, name_, curve_, vol_); }
    std::unique_ptr<ModelData_> MultiFactorGSRModelData_::MutantModel(const String_* newName, const Slide_* slide) const {
        REQUIRE(!slide, "slides are not supported for MultiFactorGSRModelData");
        return std::make_unique<MultiFactorGSRModelData_>(*newName, curve_, vol_);
    }

    namespace {
        Vector_<int> BasisMonths(const Handle_<MultiFactorGSRModelData_>& gaussian, const Vector_<String_>& tenors, const Vector_<String_>& factors) {
            REQUIRE(gaussian, "InvalidGSRBasis: a multi-factor Gaussian model is required");
            REQUIRE(!tenors.empty() && tenors.size() == factors.size(), "InvalidGSRBasis: supply one named factor per selected tenor");
            const auto& vol = *gaussian->vol_;
            const auto& names = vol.factorNames_;
            const auto& projections = gaussian->curve_->projectionTenors_;
            Vector_<int> months(names.size(), 0);
            Vector_<char> used(projections.size() + 1, 0);
            for (size_t i = 0; i < tenors.size(); ++i) {
                const auto it = std::find(names.begin(), names.end(), factors[i]);
                REQUIRE(it != names.end(), "InvalidGSRBasis: unknown factor " + factors[i]);
                const auto slot = static_cast<size_t>(it - names.begin());
                REQUIRE(months[slot] == 0, "InvalidGSRBasis: duplicate factor " + factors[i]);
                const auto projection = GSRProjection::Slot(projections, tenors[i]);
                REQUIRE(projection != 0, "InvalidGSRBasis: missing projection curve for " + tenors[i]);
                REQUIRE(!used[projection], "InvalidGSRBasis: duplicate tenor " + tenors[i]);
                used[projection] = 1;
                for (int k = 0; k < vol.hValues_.Cols(); ++k)
                    REQUIRE(vol.hValues_(static_cast<int>(slot), k) == 0., "InvalidGSRBasis: H must be zero for " + factors[i]);
                const auto& key = projections[projection - 1];
                months[slot] = PeriodLength_(key.substr(key.rfind(',') + 1)).Months();
            }
            REQUIRE(tenors.size() < names.size(), "InvalidGSRBasis: leave at least one OIS factor");
            return months;
        }
    } // namespace

    GSRBasisModelData_::GSRBasisModelData_(const String_& name,
                                           const Handle_<MultiFactorGSRModelData_>& gaussian,
                                           const Vector_<String_>& tenors,
                                           const Vector_<String_>& basisFactors)
        : ModelData_("GSRBasisModelData", name), gaussian_(gaussian), tenors_(tenors), basisFactors_(basisFactors),
          basisMonths_(BasisMonths(gaussian_, tenors_, basisFactors_)) {}

    void GSRBasisModelData_::Write(Archive::Store_& dst) const { GSRBasisModelData_v1::XWrite(dst, name_, gaussian_, tenors_, basisFactors_); }

    std::unique_ptr<ModelData_> GSRBasisModelData_::MutantModel(const String_* newName, const Slide_* slide) const {
        REQUIRE(!slide, "slides are not supported for GSRBasisModelData");
        return std::make_unique<GSRBasisModelData_>(*newName, gaussian_, tenors_, basisFactors_);
    }
} // namespace Dal
