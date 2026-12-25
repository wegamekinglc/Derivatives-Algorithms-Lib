#include <algorithm>
#include <type_traits>

#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/ycconst.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/curve/ycpwlf.hpp>
#include <dal/curve/yczerorate.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/platform/strict.hpp>
#include <dal/utilities/algorithms.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal {
    namespace {
        struct CurveLayoutDescription_ {
            CurveParameterLayout_ layout_;
            Vector_<CurveFreeParameter_> parameters_;
        };

        void AppendParameter(CurveLayoutDescription_* result, const Date_& date, CurveFreeParameterComponent_ component) {
            result->parameters_.push_back({date, component});
        }

        CurveLayoutDescription_ DescribeLogDiscountLayout(const CurveDefinition_& definition) {
            const int storageNodes = static_cast<int>(definition.nodeDates_.size());
            CurveLayoutDescription_ result;
            result.layout_ = {storageNodes, storageNodes - 1, 1, true};
            for (int i = 1; i < storageNodes; ++i)
                AppendParameter(&result, definition.nodeDates_[i], CurveFreeParameterComponent_::Value_::LOG_DISCOUNT_FACTOR);
            return result;
        }

        CurveLayoutDescription_ DescribeConstantForwardLayout(const CurveDefinition_& definition) {
            CurveLayoutDescription_ result;
            const int storageNodes = static_cast<int>(definition.nodeDates_.size());
            result.layout_ = {storageNodes, storageNodes, 1, false};
            for (const auto& date : definition.nodeDates_)
                AppendParameter(&result, date, CurveFreeParameterComponent_::Value_::RIGHT_FORWARD);
            return result;
        }

        CurveLayoutDescription_ DescribeLinearForwardLayout(const CurveDefinition_& definition) {
            CurveLayoutDescription_ result;
            const int storageNodes = static_cast<int>(definition.nodeDates_.size());
            result.layout_ = {storageNodes, 2 * storageNodes, 2, false};
            for (const auto& date : definition.nodeDates_) {
                AppendParameter(&result, date, CurveFreeParameterComponent_::Value_::LEFT_FORWARD);
                AppendParameter(&result, date, CurveFreeParameterComponent_::Value_::RIGHT_FORWARD);
            }
            return result;
        }

        CurveLayoutDescription_ DescribeZeroRateLayout(const CurveDefinition_& definition) {
            const int storageNodes = static_cast<int>(definition.nodeDates_.size());
            REQUIRE(storageNodes >= 2, "BuildCurveParameterLayout: zero-rate definition needs an anchor and at least one future node");
            REQUIRE(definition.nodeDates_.front() == definition.anchorDate_,
                    "BuildCurveParameterLayout: zero-rate definition must begin at its anchor");
            REQUIRE(IsMonotonic(definition.nodeDates_), "BuildCurveParameterLayout: zero-rate definition dates must be strictly increasing");
            REQUIRE(definition.nodeDates_[1] > definition.anchorDate_,
                    "BuildCurveParameterLayout: zero-rate definition nodes must be strictly after the anchor");
            CurveLayoutDescription_ result;
            result.layout_ = {storageNodes, storageNodes - 1, 1, true};
            for (int i = 1; i < storageNodes; ++i)
                AppendParameter(&result, definition.nodeDates_[i], CurveFreeParameterComponent_::Value_::ZERO_RATE);
            return result;
        }

        CurveLayoutDescription_ DescribeCurveLayout(const CurveDefinition_& definition) {
            CurveLayoutDescription_ result;
            switch (definition.parameterization_.Switch()) {
            case CurveParameterization_::Value_::LOG_DISCOUNT:
                result = DescribeLogDiscountLayout(definition);
                break;
            case CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD:
                result = DescribeConstantForwardLayout(definition);
                break;
            case CurveParameterization_::Value_::PIECEWISE_LINEAR_FWD:
                result = DescribeLinearForwardLayout(definition);
                break;
            case CurveParameterization_::Value_::ZERO_RATE:
                result = DescribeZeroRateLayout(definition);
                break;
            default:
                REQUIRE(false, "Unknown curve parameterization");
            }
            REQUIRE(result.layout_.parameterCount_ == static_cast<int>(result.parameters_.size()),
                    "Curve parameter layout count must match its descriptors");
            return result;
        }

        template <class T_> CurveParameterState_ DescribeParameters(const T_* taggedCurve, const Date_& valuationDate) {
            using curve_t = std::decay_t<decltype(taggedCurve)>;
            CurveParameterState_ result;
            if constexpr (std::is_same_v<curve_t, const Tape::DiscountPWC_<double>*>) {
                result.definition_ =
                    MakeCurveDefinition(taggedCurve->Name(), taggedCurve->ccy_.String(), CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD,
                                        LogDfScheme_::Value_::LOG_LINEAR, taggedCurve->KnotDates(), valuationDate, DayBasis::Act365F());
                result.passiveParameters_ = taggedCurve->FRight();
            } else if constexpr (std::is_same_v<curve_t, const Tape::DiscountPWLF_<double>*>) {
                result.definition_ =
                    MakeCurveDefinition(taggedCurve->Name(), taggedCurve->ccy_.String(), CurveParameterization_::Value_::PIECEWISE_LINEAR_FWD,
                                        LogDfScheme_::Value_::LOG_LINEAR, taggedCurve->KnotDates(), valuationDate, DayBasis::Act365F());
                const Vector_<> left = taggedCurve->FLeft();
                const Vector_<> right = taggedCurve->FRight();
                result.passiveParameters_ = Vector_<>(2 * left.size());
                for (int i = 0; i < static_cast<int>(left.size()); ++i) {
                    result.passiveParameters_[2 * i] = left[i];
                    result.passiveParameters_[2 * i + 1] = right[i];
                }
            } else if constexpr (std::is_same_v<curve_t, const Tape::DiscountLogDF_<double>*>) {
                result.definition_ =
                    MakeCurveDefinition(taggedCurve->Name(), taggedCurve->ccy_.String(), CurveParameterization_::Value_::LOG_DISCOUNT,
                                        taggedCurve->Scheme(), taggedCurve->NodeDates(), taggedCurve->NodeDates().front(), taggedCurve->DayCount());
                const Vector_<> stored = taggedCurve->NodeLogDF();
                result.passiveParameters_ = Vector_<>(stored.begin() + 1, stored.end());
            } else if constexpr (std::is_same_v<curve_t, const Tape::DiscountZeroRate_<double>*>) {
                result.definition_ =
                    MakeCurveDefinition(taggedCurve->Name(), taggedCurve->ccy_.String(), CurveParameterization_::Value_::ZERO_RATE,
                                        taggedCurve->Scheme(), taggedCurve->NodeDates(), taggedCurve->AnchorDate(), taggedCurve->DayCount());
                result.passiveParameters_ = taggedCurve->NodeZeroRates();
            }
            result.passiveBase_ = taggedCurve->Base();
            result.expectedParameterCount_ = BuildCurveParameterLayout(result.definition_).parameterCount_;
            return result;
        }
    } // namespace

    CurveDefinition_ MakeCurveDefinition(const String_& name,
                                         const String_& ccy,
                                         CurveParameterization_ parameterization,
                                         LogDfScheme_ logDfScheme,
                                         const Vector_<Date_>& declaredKnots,
                                         const Date_& anchor,
                                         const DayBasis_& dayCount) {
        REQUIRE(!declaredKnots.empty(), "MakeCurveDefinition: declared knot dates must not be empty");
        REQUIRE(IsMonotonic(declaredKnots), "MakeCurveDefinition: declared knot dates must be strictly increasing");

        Vector_<Date_> nodeDates;
        switch (parameterization.Switch()) {
        case CurveParameterization_::Value_::LOG_DISCOUNT:
            REQUIRE(declaredKnots.front() >= anchor, "MakeCurveDefinition: log-DF knots must not precede the anchor");
            if (declaredKnots.front() != anchor)
                nodeDates.push_back(anchor);
            nodeDates.Append(declaredKnots);
            break;
        case CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD:
            REQUIRE(declaredKnots.front() >= anchor, "MakeCurveDefinition: piecewise-constant forward knots must not precede the anchor");
            nodeDates = declaredKnots;
            break;
        case CurveParameterization_::Value_::PIECEWISE_LINEAR_FWD:
            REQUIRE(declaredKnots.front() > anchor, "MakeCurveDefinition: forward knots must be after the anchor");
            nodeDates = declaredKnots;
            break;
        case CurveParameterization_::Value_::ZERO_RATE:
            REQUIRE(declaredKnots.front() > anchor, "MakeCurveDefinition: zero-rate knots must be after the anchor");
            nodeDates.push_back(anchor);
            nodeDates.Append(declaredKnots);
            break;
        default:
            REQUIRE(false, "Unknown curve parameterization");
        }

        return {name, ccy, parameterization, logDfScheme, nodeDates, dayCount, anchor};
    }

    CurveParameterLayout_ BuildCurveParameterLayout(const CurveDefinition_& definition) { return DescribeCurveLayout(definition).layout_; }

    Vector_<CurveFreeParameter_> DescribeCurveFreeParameters(const CurveDefinition_& definition) {
        return DescribeCurveLayout(definition).parameters_;
    }

    CurveParameterState_ InspectCurveParameters(const DiscountCurve_& curve, const Date_& valuationDate) {
        if (const auto* typed = dynamic_cast<const Tape::DiscountPWC_<double>*>(&curve))
            return DescribeParameters(typed, valuationDate);
        if (const auto* typed = dynamic_cast<const Tape::DiscountPWLF_<double>*>(&curve))
            return DescribeParameters(typed, valuationDate);
        if (const auto* typed = dynamic_cast<const Tape::DiscountLogDF_<double>*>(&curve))
            return DescribeParameters(typed, valuationDate);
        if (const auto* typed = dynamic_cast<const Tape::DiscountZeroRate_<double>*>(&curve))
            return DescribeParameters(typed, valuationDate);
        THROW("InspectCurveParameters: unsupported curve representation");
    }
    Vector_<AAD::Number_> RegisterCurveParameters(const Vector_<>& parameters) {
        Vector_<AAD::Number_> result(parameters.size());
        for (int i = 0; i < static_cast<int>(parameters.size()); ++i)
            AAD::RegisterIndependent(result[i], parameters[i]);
        return result;
    }

    namespace {
        template <class T_, class B_>
        std::unique_ptr<Tape::DiscountCurve_<T_>>
        BuildRawDiscountCurveUniqueT(const CurveDefinition_& definition, const Vector_<T_>& parameters, const Handle_<B_>& base) {
            const CurveParameterLayout_ layout = BuildCurveParameterLayout(definition);
            REQUIRE(static_cast<int>(parameters.size()) == layout.parameterCount_,
                    "BuildDiscountCurveT: parameter count does not match the curve layout");

            switch (definition.parameterization_.Switch()) {
            case CurveParameterization_::Value_::LOG_DISCOUNT: {
                Vector_<T_> logDf(definition.nodeDates_.size());
                logDf[0] = T_(0.0);
                std::copy(parameters.begin(), parameters.end(), logDf.begin() + 1);
                return std::make_unique<Tape::DiscountLogDF_<T_, B_>>(definition.name_, definition.ccy_, definition.nodeDates_, logDf,
                                                                      definition.dayCount_, definition.logDfScheme_, base);
            }
            case CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD:
                return std::make_unique<Tape::DiscountPWC_<T_, B_>>(definition.name_, definition.ccy_, definition.nodeDates_, parameters, base);
            case CurveParameterization_::Value_::PIECEWISE_LINEAR_FWD: {
                Vector_<T_> left(definition.nodeDates_.size());
                Vector_<T_> right(definition.nodeDates_.size());
                for (int i = 0; i < static_cast<int>(definition.nodeDates_.size()); ++i) {
                    left[i] = parameters[2 * i];
                    right[i] = parameters[2 * i + 1];
                }
                return std::make_unique<Tape::DiscountPWLF_<T_, B_>>(definition.name_, definition.ccy_, definition.nodeDates_, left, right, base);
            }
            case CurveParameterization_::Value_::ZERO_RATE: {
                const Vector_<Date_> maturities(definition.nodeDates_.begin() + 1, definition.nodeDates_.end());
                return std::make_unique<Tape::DiscountZeroRate_<T_, B_>>(
                    definition.name_, definition.ccy_, definition.anchorDate_, maturities, parameters, definition.dayCount_,
                    definition.logDfScheme_, base);
            }
            default:
                REQUIRE(false, "Unknown curve parameterization");
                return nullptr;
            }
        }
    } // namespace

    template <class T_, class B_>
    std::unique_ptr<Tape::DiscountCurve_<T_>>
    BuildDiscountCurveUniqueT(const CurveDefinition_& definition, const Vector_<T_>& parameters, const Handle_<B_>& base) {
        auto curve = BuildRawDiscountCurveUniqueT<T_, B_>(definition, parameters, base);
        if constexpr (std::is_same_v<T_, AAD::Jit::RecordNumber_>)
            return std::make_unique<MemoizedRecordDiscountCurve_>(std::move(curve), definition.anchorDate_);
        return curve;
    }

    template <class T_, class B_>
    std::shared_ptr<Tape::DiscountCurve_<T_>>
    BuildDiscountCurveT(const CurveDefinition_& definition, const Vector_<T_>& parameters, const Handle_<B_>& base) {
        return std::shared_ptr<Tape::DiscountCurve_<T_>>(BuildDiscountCurveUniqueT<T_, B_>(definition, parameters, base).release());
    }

    template std::unique_ptr<Tape::DiscountCurve_<double>> BuildDiscountCurveUniqueT<double, Tape::DiscountCurve_<double>>(
        const CurveDefinition_&, const Vector_<double>&, const Handle_<Tape::DiscountCurve_<double>>&);
    template std::unique_ptr<Tape::DiscountCurve_<AAD::Number_>> BuildDiscountCurveUniqueT<AAD::Number_, Tape::DiscountCurve_<double>>(
        const CurveDefinition_&, const Vector_<AAD::Number_>&, const Handle_<Tape::DiscountCurve_<double>>&);
    template std::unique_ptr<Tape::DiscountCurve_<AAD::Number_>> BuildDiscountCurveUniqueT<AAD::Number_, Tape::DiscountCurve_<AAD::Number_>>(
        const CurveDefinition_&, const Vector_<AAD::Number_>&, const Handle_<Tape::DiscountCurve_<AAD::Number_>>&);
    template std::unique_ptr<Tape::DiscountCurve_<AAD::Jit::RecordNumber_>>
    BuildDiscountCurveUniqueT<AAD::Jit::RecordNumber_, Tape::DiscountCurve_<double>>(const CurveDefinition_&,
                                                                                     const Vector_<AAD::Jit::RecordNumber_>&,
                                                                                     const Handle_<Tape::DiscountCurve_<double>>&);
    template std::unique_ptr<Tape::DiscountCurve_<AAD::Jit::RecordNumber_>>
    BuildDiscountCurveUniqueT<AAD::Jit::RecordNumber_, Tape::DiscountCurve_<AAD::Jit::RecordNumber_>>(
        const CurveDefinition_&, const Vector_<AAD::Jit::RecordNumber_>&, const Handle_<Tape::DiscountCurve_<AAD::Jit::RecordNumber_>>&);

    template std::shared_ptr<Tape::DiscountCurve_<double>> BuildDiscountCurveT<double, Tape::DiscountCurve_<double>>(
        const CurveDefinition_&, const Vector_<double>&, const Handle_<Tape::DiscountCurve_<double>>&);
    template std::shared_ptr<Tape::DiscountCurve_<AAD::Number_>> BuildDiscountCurveT<AAD::Number_, Tape::DiscountCurve_<double>>(
        const CurveDefinition_&, const Vector_<AAD::Number_>&, const Handle_<Tape::DiscountCurve_<double>>&);
    template std::shared_ptr<Tape::DiscountCurve_<AAD::Number_>> BuildDiscountCurveT<AAD::Number_, Tape::DiscountCurve_<AAD::Number_>>(
        const CurveDefinition_&, const Vector_<AAD::Number_>&, const Handle_<Tape::DiscountCurve_<AAD::Number_>>&);
    template std::shared_ptr<Tape::DiscountCurve_<AAD::Jit::RecordNumber_>>
    BuildDiscountCurveT<AAD::Jit::RecordNumber_, Tape::DiscountCurve_<double>>(
        const CurveDefinition_&, const Vector_<AAD::Jit::RecordNumber_>&, const Handle_<Tape::DiscountCurve_<double>>&);
    template std::shared_ptr<Tape::DiscountCurve_<AAD::Jit::RecordNumber_>>
    BuildDiscountCurveT<AAD::Jit::RecordNumber_, Tape::DiscountCurve_<AAD::Jit::RecordNumber_>>(
        const CurveDefinition_&, const Vector_<AAD::Jit::RecordNumber_>&, const Handle_<Tape::DiscountCurve_<AAD::Jit::RecordNumber_>>&);
} // namespace Dal
