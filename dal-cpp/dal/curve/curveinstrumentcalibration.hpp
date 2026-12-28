#pragma once

#include <dal/curve/curveparameterization.hpp>
#include <dal/math/optimization/underdetermined.hpp>
#include <dal/script/calibrationpreparation.hpp>

namespace Dal {
    class CurveInstrumentCalibrationEvidence_;
    class PreparedCurveInstruments_;
    struct CurveInstrumentCalibrationSpec_;
    struct TermCurveBindings_;
    namespace CurveInstrumentInternal {
        struct PreparedCurvePriceContext_;
        PreparedCurvePriceContext_ PrepareCurvePriceContext(const PreparedCurveInstruments_&);
        std::unique_ptr<Underdetermined::Jacobian_> NativeAadJacobian(const PreparedCurveInstruments_&, const Vector_<>&);
    } // namespace CurveInstrumentInternal
    struct CurveScriptRoute_ {
        String_ id_;
        bool projection_ = false;
        CollateralType_ collateral_ = CollateralType_::Value_::OIS;
        PeriodLength_ tenor_;
        bool overnight_ = false, useTargetCurve_ = false;
    };

    class CandidateCurveGeometry_ {
        CurveCalibrationSpec_ geometry_;
        Vector_<CurveScriptRoute_> routes_;
        CurveDefinition_ definition_;
        String_ targetOvernightRoute_, identity_;
        std::map<std::string, Handle_<DiscountCurve_>> overnightCurves_;
        Handle_<TermCurveBindings_> term_;
        std::optional<std::pair<Date_, Date_>> targetDomain_;
        std::map<const DiscountCurve_*, std::pair<Date_, Date_>> backgroundDomains_;
        template <class T_> friend class CandidateCurveProvider_;

    public:
        CandidateCurveGeometry_(const CurveCalibrationSpec_& geometry, const Vector_<CurveScriptRoute_>& routes);
        explicit CandidateCurveGeometry_(const CurveInstrumentCalibrationSpec_& spec);
        CandidateCurveGeometry_& operator=(const CandidateCurveGeometry_&) = delete;
        [[nodiscard]] const String_& Identity() const { return identity_; }
        [[nodiscard]] const CurveDefinition_& Definition() const { return definition_; }
        [[nodiscard]] bool HasOvernightContext() const { return targetDomain_.has_value() && !term_; }
        [[nodiscard]] bool HasTermContext() const { return bool(term_); }
        [[nodiscard]] bool HasExplicitDomains() const { return targetDomain_.has_value(); }
    };

    template <class T_> class CandidateCurveProvider_ {
        std::shared_ptr<const CandidateCurveGeometry_> geometry_;
        std::shared_ptr<Tape::DiscountCurve_<T_>> target_;

    public:
        struct CurveBinding_ {
            const Tape::DiscountCurve_<T_>* target_ = nullptr;
            const DiscountCurve_* background_ = nullptr;
            std::optional<std::pair<Date_, Date_>> domain_;
            const DiscountCurve_* factor_ = nullptr;
        };
        [[nodiscard]] const CurveScriptRoute_& Route(const String_& id, bool projection) const;
        [[nodiscard]] CurveBinding_ Bind(const CurveScriptRoute_& route) const;
        [[nodiscard]] T_ Discount(const CurveScriptRoute_& route, const Date_& from, const Date_& to) const;
        [[nodiscard]] T_ Discount(const CurveBinding_& binding, const CurveScriptRoute_& route, const Date_& from, const Date_& to) const;
        CandidateCurveProvider_(const CurveCalibrationSpec_& geometry, const Vector_<CurveScriptRoute_>& routes, const Vector_<T_>& parameters);
        CandidateCurveProvider_(std::shared_ptr<const CandidateCurveGeometry_> geometry, const Vector_<T_>& parameters);
        [[nodiscard]] T_ Discount(const String_& route, const Date_& from, const Date_& to) const;
        [[nodiscard]] T_ Forward(const String_& route, const Date_& start, const Date_& end, const DayBasis_& basis) const;
        [[nodiscard]] T_
        Forward(const CurveBinding_& binding, const CurveScriptRoute_& route, const Date_& start, const Date_& end, const DayBasis_& basis) const;
        [[nodiscard]] const std::shared_ptr<Tape::DiscountCurve_<T_>>& Target() const { return target_; }
    };

    struct CurveInstrumentGeometry_ {
        Date_ today_;
        String_ ccy_, curveName_ = "calibrated";
        Vector_<Date_> knotDates_;
        CurveParameterization_ parameterization_ = CurveParameterization_::Value_::PIECEWISE_LINEAR_FWD;
        CurveKnotPolicy_ knotPolicy_ = CurveKnotPolicy_::Value_::INPUT;
        LogDfScheme_ logDfScheme_ = LogDfScheme_::Value_::LOG_LINEAR;
        Handle_<DiscountCurve_> baseCurve_;
        bool calibrateDiscountCurve_ = true;
        CollateralType_ targetCollateral_ = CollateralType_::Value_::OIS;
        PeriodLength_ targetTenor_;
        DayBasis_ liborBasis_ = DayBasis::Act365F();
        String_ targetOvernightRoute_;
    };
    struct CurveInstrumentMarket_ {
        std::map<CollateralType_, Handle_<DiscountCurve_>> discountCurves_;
        std::map<PeriodLength_, Handle_<DiscountCurve_>> forwardCurves_;
        Vector_<CurveScriptRoute_> routes_;
        std::map<std::string, Handle_<DiscountCurve_>> overnightCurves_;
        Handle_<TermCurveBindings_> term_ = {};
    };
    struct CurveInstrumentSolver_ {
        CurveSolveMode_ solveMode_ = CurveSolveMode_::Value_::EXACT;
        double initialGuess_ = .05, smoothingWeight_ = 1.;
        Vector_<> initialGuessPerNode_;
        int maxEvaluations_ = 200, maxRestarts_ = 20;
        Vector_<> parameterScales_;
        std::optional<double> fitWeight_, fitNormTolerance_;
    };
    struct CurveInstrumentCalibrationSpec_ {
        CurveInstrumentGeometry_ geometry_;
        CurveInstrumentMarket_ market_;
        Script::ScriptValuationSettings_ valuation_;
        Vector_<Handle_<CalibrationObservation_>> observations_;
        CurveInstrumentSolver_ solver_;
        Vector_<Handle_<PreparedCompoundedOis_>> compoundedOis_;
    };
    struct CurveInstrumentCalibrationOptions_ {
        CalibrationEvaluation_ evaluation_ = CalibrationEvaluation_::Value_::AutoFast;
        CalibrationDerivative_ jacobianMode_ = CalibrationDerivative_::Value_::FiniteDifference;
        double differenceStep_ = 1e-6;
        bool computeQuoteJacobian_ = false;
        std::shared_ptr<CalibrationPreparationCache_> preparationCache_;
    };
    struct CurveInstrumentCalibrationResult_ {
        Handle_<DiscountCurve_> curve_;
        Handle_<CalibrationReport_> report_;
        std::shared_ptr<const CurveInstrumentCalibrationSpec_> resolvedSpec_;
        std::shared_ptr<const CurveInstrumentCalibrationOptions_> resolvedOptions_;
        std::shared_ptr<const CurveInstrumentCalibrationEvidence_> evidence_;
        CalibrationObservationAxes_ axes_;
        Vector_<CalibrationPreparationCapability_> capabilities_;
        CurveDefinition_ definition_;
        Vector_<CurveFreeParameter_> freeParameters_;
        Vector_<> initialParameters_, parameterScales_, parameters_, coordinates_, modelMeasures_, rawResiduals_, scaledResiduals_;
        Matrix_<> nativeWeights_, weights_, quoteJacobian_;
        CalibrationDerivative_ derivativeMethod_ = CalibrationDerivative_::Value_::None;
        CurveSolveMode_ solveMode_ = CurveSolveMode_::Value_::EXACT;
        std::optional<double> fitWeight_, fitNormTolerance_;
        double rawNorm_ = 0., scaledNorm_ = 0., maxAbsScaledResidual_ = 0.;
        int evaluations_ = 0, gradients_ = 0;
        int diagnosticEvaluations_ = 0, diagnosticGradients_ = 0;
        bool fitWithinTolerance_ = false;
        String_ termination_, planIdentity_, candidateIdentity_, objectiveIdentity_;
    };
    class CurveInstrumentCalibrationCandidate_ final : public Storable_ {
        CurveInstrumentCalibrationResult_ result_;

    public:
        explicit CurveInstrumentCalibrationCandidate_(CurveInstrumentCalibrationResult_ result);
        [[nodiscard]] const CurveInstrumentCalibrationResult_& Result() const { return result_; }
        void Write(Archive::Store_&) const override;
    };
    class PreparedCurveInstruments_ {
        CurveInstrumentCalibrationSpec_ spec_;
        CurveInstrumentCalibrationOptions_ options_;
        CurveDefinition_ definition_;
        CalibrationObservationAxes_ axes_;
        Vector_<PreparedCalibrationInstrument_> plans_;
        Vector_<CalibrationPreparationCapability_> capabilities_;
        std::shared_ptr<const CurveInstrumentCalibrationSpec_> frozenSpec_;
        std::shared_ptr<const CurveInstrumentCalibrationOptions_> frozenOptions_;
        std::shared_ptr<const CandidateCurveGeometry_> geometry_;
        std::shared_ptr<const CurveInstrumentCalibrationEvidence_> evidence_;
        std::shared_ptr<const std::map<std::string, String_>> contextIdentities_;
        std::shared_ptr<const std::map<std::string, PreparedCalibrationInstrument_>> compoundedPrices_;
        struct CompiledKernelCache_;
        std::shared_ptr<CompiledKernelCache_> compiledKernel_;
        String_ planIdentity_;
        [[nodiscard]] std::unique_ptr<Underdetermined::Jacobian_> AadJacobian(const Vector_<>&) const;
        friend CurveInstrumentInternal::PreparedCurvePriceContext_
        CurveInstrumentInternal::PrepareCurvePriceContext(const PreparedCurveInstruments_&);
        friend std::unique_ptr<Underdetermined::Jacobian_> CurveInstrumentInternal::NativeAadJacobian(const PreparedCurveInstruments_&,
                                                                                                      const Vector_<>&);

    public:
        explicit PreparedCurveInstruments_(const CurveInstrumentCalibrationSpec_& spec, const CurveInstrumentCalibrationOptions_& options = {});
        [[nodiscard]] const CurveDefinition_& Definition() const { return definition_; }
        [[nodiscard]] const CalibrationObservationAxes_& Axes() const { return axes_; }
        [[nodiscard]] const Vector_<PreparedCalibrationInstrument_>& Plans() const { return plans_; }
        [[nodiscard]] const CurveInstrumentCalibrationSpec_& Spec() const { return spec_; }
        [[nodiscard]] CurveInstrumentCalibrationResult_ Describe() const;
        [[nodiscard]] CurveInstrumentCalibrationResult_ Evaluate(const Vector_<>& parameters, bool derivatives = true) const;
        [[nodiscard]] Vector_<> Residuals(const Vector_<>& parameters) const;
        [[nodiscard]] std::unique_ptr<Underdetermined::Jacobian_> Jacobian(const Vector_<>& parameters) const;
    };
    CurveInstrumentCalibrationResult_ CalibrateCurveInstruments(const CurveInstrumentCalibrationSpec_& spec,
                                                                const CurveInstrumentCalibrationOptions_& options = {});
    struct MultiCurveInstrumentCalibrationSpec_ {
        Vector_<CurveInstrumentCalibrationSpec_> stages_;
    };
    struct MultiCurveInstrumentCalibrationResult_ {
        std::map<CollateralType_, Handle_<DiscountCurve_>> discountCurves_;
        std::map<PeriodLength_, Handle_<DiscountCurve_>> forwardCurves_;
        Vector_<CurveInstrumentCalibrationResult_> stages_;
    };
    MultiCurveInstrumentCalibrationResult_ CalibrateCurveInstruments(const MultiCurveInstrumentCalibrationSpec_& spec,
                                                                     const CurveInstrumentCalibrationOptions_& options = {});

    struct LegacyCurveObjectiveMapping_ {
        CurveCalibrationSpec_ nativeSpec_;
        CurveCalibrationOptions_ nativeOptions_;
        int rows_ = 0;
        double legacyTau_ = 0., legacyFitTolerance_ = 0., fitNormTolerance_ = 0.;
        std::optional<double> fitWeight_;
    };
    LegacyCurveObjectiveMapping_ ImportLegacyCurveObjective(const CurveCalibrationSpec_& spec, const CurveCalibrationOptions_& options = {});
    CurveCalibrationResult_ CalibrateLegacyCurve(const LegacyCurveObjectiveMapping_& imported);
} // namespace Dal
