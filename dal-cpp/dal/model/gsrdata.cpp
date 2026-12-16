#include <dal/model/gsrdata.hpp>
#include <dal/curve/termcurves.hpp>
#include <set>
#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

namespace Dal {
    size_t GSRProjection::Slot(const Vector_<String_>& keys, const String_& key) {
        if (Named(keys)) {
            const auto found = std::find(keys.begin(), keys.end(), key);
            REQUIRE(found != keys.end(), "Missing named GSR projection " + key);
            return 1 + static_cast<size_t>(found - keys.begin());
        }
        const int months = PeriodLength_(key).Months();
        for (size_t i = 0; i < keys.size(); ++i)
            if (PeriodLength_(keys[i]).Months() == months)
                return i + 1;
        return 0;
    }

    void GSRCurveData_::ValidateTermRoutes() const {
        std::set<String_> seen;
        const Ccy_ ccy(currency_);
        const auto& first = projectionTenors_.front();
        const auto prefix = first.substr(0, first.rfind('.') + 1);
        for (const auto& key : projectionTenors_) {
            const auto parts = String::Split(key, '.', true);
            REQUIRE(parts.size() == 5 && key.compare(0, prefix.size(), prefix) == 0, "GSR projections require one collateral agreement");
            const auto fields = String::Split(parts[4], ',', true);
            REQUIRE(fields.size() == 4, "Invalid GSR term projection " + key);
            const TermCollateral_ agreement{ccy, CollateralType_(parts[2]), parts[3]};
            const TermIndex_ index{ccy, fields[2], PeriodLength_(fields[3])};
            REQUIRE(index.tenor_.Months() > 0 && key == agreement.ProjectionRoute(index), "Invalid GSR term projection " + key);
            REQUIRE(seen.insert(key).second, "Duplicate GSR term projection " + key);
        }
    }

    Handle_<GSRCurveData_> SnapshotGSRTermCurves(const String_& name,
                                               const TermCurveBook_& book,
                                               const TermCollateral_& collateral,
                                               const Vector_<TermIndex_>& indices,
                                               const Vector_<Date_>& nodes) {
        REQUIRE(!indices.empty() && nodes.size() >= 2, "GSR term snapshot needs indices and at least two nodes");
        Vector_<String_> routes;
        Vector_<> discount(nodes.size(), 0.0);
        Matrix_<> projection(static_cast<int>(indices.size()), static_cast<int>(nodes.size()), 0.0);
        for (size_t i = 1; i < nodes.size(); ++i)
            discount[i] = std::log(book.Discount(collateral, nodes.front(), nodes[i]));
        for (size_t j = 0; j < indices.size(); ++j) {
            routes.push_back(collateral.ProjectionRoute(indices[j]));
            for (size_t i = 1; i < nodes.size(); ++i)
                projection(static_cast<int>(j), static_cast<int>(i)) =
                    std::log(book.ProjectionFactor(collateral, indices[j], nodes.front(), nodes[i]));
        }
        return Handle_<GSRCurveData_>(new GSRCurveData_(name, nodes.front(), collateral.currency_.String(), nodes, discount, routes, projection));
    }

#include <dal/auto/MG_GSRCurveData_v1_Read.inc>
#include <dal/auto/MG_GSRCurveData_v1_Write.inc>
#include <dal/auto/MG_GSRModelData_v1_Read.inc>
#include <dal/auto/MG_GSRModelData_v1_Write.inc>
#include <dal/auto/MG_GSRVolData_v1_Read.inc>
#include <dal/auto/MG_GSRVolData_v1_Write.inc>

    void GSRCurveData_::Write(Archive::Store_& dst) const {
        GSRCurveData_v1::XWrite(dst, name_, evaluationDate_, currency_, nodeDates_, discountLogDF_, projectionTenors_, projectionLogDF_);
    }

    void GSRVolData_::Write(Archive::Store_& dst) const { GSRVolData_v1::XWrite(dst, name_, gKnotDates_, gValues_, hKnotDates_, hValues_); }

    void GSRModelData_::Write(Archive::Store_& dst) const { GSRModelData_v1::XWrite(dst, name_, curve_, vol_); }

    std::unique_ptr<ModelData_> GSRModelData_::MutantModel(const String_* newName, const Slide_* slide) const {
        REQUIRE(!slide, "slides are not supported for GSRModelData");
        return std::make_unique<GSRModelData_>(*newName, curve_, vol_);
    }
} // namespace Dal
