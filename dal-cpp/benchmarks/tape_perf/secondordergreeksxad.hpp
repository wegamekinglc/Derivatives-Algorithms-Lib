#pragma once

#include <cmath>
#include <functional>

#include <XAD/XAD.hpp>
#include <dal/math/aad/secondorder.hpp>

namespace TapePerfGreeks {
    using Forward_ = xad::FReal<double>;
    using Active_ = xad::AReal<Forward_>;
    using XadFunction_ = std::function<Active_(const Dal::Vector_<Active_>&)>;

    class XadResult_ {
        double value_ = 0.0;
        Dal::Vector_<> point_, gradient_, directional_;
        Dal::Matrix_<> directions_, products_;

        friend class XadWorkspace_;

    public:
        double Value() const { return value_; }
        const auto& Point() const { return point_; }
        const auto& Gradient() const { return gradient_; }
        const auto& Directions() const { return directions_; }
        const auto& DirectionalDerivatives() const { return directional_; }
        const auto& HessianProducts() const { return products_; }
    };

    class XadWorkspace_ {
        xad::Tape<Forward_> tape_{false};

        static double Finite(double value) {
            REQUIRE(std::isfinite(value), "nonfinite XAD output");
            return value;
        }

        void Record(const XadFunction_& function, XadResult_* result) {
            const auto& directions = result->directions_;
            Dal::Vector_<Active_> inputs;
            inputs.reserve(result->point_.size());
            for (double value : result->point_)
                inputs.emplace_back(value);
            tape_.registerInputs(inputs.begin(), inputs.end());
            for (int row = 0; row < directions.Rows(); ++row) {
                for (int column = 0; column < directions.Cols(); ++column)
                    xad::derivative(xad::value(inputs[column])) = directions(row, column);
                tape_.newRecording();
                Active_ price = function(inputs);
                tape_.registerOutput(price);
                xad::derivative(price) = Forward_(1.0);
                tape_.computeAdjoints();

                const double value = Finite(xad::value(xad::value(price)));
                if (row == 0)
                    result->value_ = value;
                REQUIRE(value == result->value_, "XAD price changed across directions");
                result->directional_[row] = Finite(xad::derivative(xad::value(price)));
                for (int column = 0; column < directions.Cols(); ++column) {
                    const auto& adjoint = xad::derivative(inputs[column]);
                    if (row == 0)
                        result->gradient_[column] = Finite(xad::value(adjoint));
                    result->products_(row, column) = Finite(xad::derivative(adjoint));
                }
            }
        }

    public:
        XadResult_ Evaluate(const XadFunction_& function, const Dal::Vector_<>& point, const Dal::Matrix_<>& directions) {
            REQUIRE(function && directions.Rows() > 0 && static_cast<size_t>(directions.Cols()) == point.size(), "invalid XAD benchmark shape");
            (void)Dal::AAD::SecondOrderPayloadBytes(point.size(), directions.Rows());
            for (double value : point)
                REQUIRE(std::isfinite(value), "nonfinite XAD point");
            for (int row = 0; row < directions.Rows(); ++row)
                for (int column = 0; column < directions.Cols(); ++column)
                    REQUIRE(std::isfinite(directions(row, column)), "nonfinite XAD direction");

            const XadFunction_ ownedFunction = function;
            XadResult_ result;
            result.point_ = point;
            result.directions_ = directions;
            result.gradient_.Resize(point.size());
            result.directional_.Resize(directions.Rows());
            result.products_.Resize(directions.Rows(), directions.Cols());
            tape_.activate();
            try {
                Record(ownedFunction, &result);
                tape_.clearAll();
            } catch (...) {
                tape_.deactivate();
                throw;
            }
            tape_.deactivate();
            return result;
        }
    };
} // namespace TapePerfGreeks
