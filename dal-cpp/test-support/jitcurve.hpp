#pragma once

#include <dal/curve/calibration.hpp>
#include <dal/curve/curveblock.hpp>
#include <dal/curve/ycinstrument.hpp>
#include <dal/curve/yclogdf.hpp>
#include <dal/protocol/collateraltype.hpp>

namespace Dal::JitCases {
    inline CurveCalibrationSpec_ SwapCurve(double shift = 0.0) {
        CurveCalibrationSpec_ spec;
        spec.today_ = Date_(2022, 1, 1);
        spec.ccy_ = "USD";
        spec.curveName_ = "jit_swap_curve";
        spec.targetCollateral_ = CollateralType_::Value_::OIS;
        spec.calibrateDiscountCurve_ = true;
        spec.parameterization_ = CurveParameterization_::Value_::LOG_DISCOUNT;
        spec.knotPolicy_ = CurveKnotPolicy_::Value_::INPUT;
        spec.solveMode_ = CurveSolveMode_::Value_::EXACT;
        spec.liborBasis_ = DayBasis_("ACT_365F");
        spec.tolerance_ = 1e-10;
        spec.fitTolerance_ = 1e-8;
        spec.smoothingWeight_ = 1.0;
        spec.logDfScheme_ = LogDfScheme_::Value_::LOG_LINEAR;
        spec.initialGuess_ = 0.03;

        RateLegConvention_ leg;
        leg.paymentLag_ = 0;
        leg.paymentFrequency_ = PeriodLength_("12M");
        leg.dayBasis_ = spec.liborBasis_;
        leg.accrualHolidays_ = leg.paymentHolidays_ = Holidays::None();
        leg.businessDayConvention_ = leg.paymentConvention_ = BizDayConvention_("Unadjusted");
        RateIndexConvention_ index;
        index.forecastTenor_ = leg.paymentFrequency_;
        index.dayBasis_ = spec.liborBasis_;
        index.fixingLag_ = index.spotLag_ = 0;
        index.fixingHolidays_ = index.accrualHolidays_ = Holidays::None();
        index.businessDayConvention_ = leg.businessDayConvention_;
        index.useProjectionCurve_ = false;
        for (int i = 0; i <= 24; ++i)
            spec.knotDates_.emplace_back(2022 + i, 1, 1);
        for (int i = 1; i <= 23; ++i) {
            const double quote = 0.01 + 0.025 * (i - 1) / 22.0 + shift;
            spec.instruments_.emplace_back(new Swap_(spec.today_, spec.today_, spec.knotDates_[i], quote, leg, index, leg));
        }
        return spec;
    }

    inline Vector_<> Calibrate(const CurveCalibrationSpec_& spec) {
        const auto result = CalibrateYieldCurve(spec, CurveCalibrationOptions_{});
        const auto& diagnostic = result.diagnostics_;
        REQUIRE(diagnostic.maxAbsResidual_ <= spec.fitTolerance_ && diagnostic.jacobian_.Rows() == 23, "Expected converged analytic fit");
        Vector_<> values = diagnostic.residuals_;
        for (const auto& date : spec.knotDates_)
            values.push_back((*result.curve_)(spec.today_, date));
        for (const auto* matrix : {&diagnostic.jacobian_, &diagnostic.effJacobianInverse_}) {
            REQUIRE(matrix->Rows() && matrix->Cols(), "Missing calibration matrix");
            for (int i = 0; i < matrix->Rows(); ++i)
                for (int j = 0; j < matrix->Cols(); ++j)
                    values.push_back((*matrix)(i, j));
        }
        return values;
    }
} // namespace Dal::JitCases
