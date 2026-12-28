//
// Created by wegam on 2023/3/26.
//

#pragma once

#include <algorithm>
#include <cmath>
#include <vector>

#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/matrix/matrixs.hpp>
#include <dal/math/operators.hpp>
#include <dal/math/vectors.hpp>
#include <dal/storage/archive.hpp>

/*IF--------------------------------------------------------------------------
storable LocalVolSurfaceData
    Local volatility by spot and model time, with flat boundary extrapolation
version 1
&members
name is ?string
spots is number[]
times is number[]
vols is number[][]
-IF-------------------------------------------------------------------------*/

namespace Dal {
    struct LocalVolSurfaceData_ : Storable_ {
        Vector_<> spots_;
        Vector_<> times_;
        Matrix_<> vols_;

        LocalVolSurfaceData_(const String_& name, const Vector_<>& spots, const Vector_<>& times, const Matrix_<>& vols);
        void Write(Archive::Store_& dst) const override;
    };

    using LVComponent_ = LocalVolSurfaceData_;

    namespace AAD {
        namespace Jit {
            class RecordNumber_;
        }

        template <class T_> class LocalVolSurface_ {
            friend struct HybridJitAccess_;
            Vector_<> logSpots_;
            Vector_<> times_;
            Matrix_<T_> vols_;
            Vector_<> stepTimes_;
            Vector_<Vector_<T_>> stepVols_;
            Vector_<T_*> parameters_;

            void SetParameterPointers() {
                parameters_.clear();
                for (int i = 0; i < vols_.Rows(); ++i)
                    for (int j = 0; j < vols_.Cols(); ++j)
                        parameters_.push_back(&vols_(i, j));
            }

            [[nodiscard]] T_ TimeInterpolated(size_t row, double time) const {
                if (times_.size() == 1 || time <= times_.front())
                    return vols_(static_cast<int>(row), 0);
                if (time >= times_.back())
                    return vols_(static_cast<int>(row), vols_.Cols() - 1);
                const auto upper = std::upper_bound(times_.begin(), times_.end(), time);
                const auto hi = static_cast<int>(upper - times_.begin());
                const double weight = (time - times_[hi - 1]) / (times_[hi] - times_[hi - 1]);
                return (1.0 - weight) * vols_(static_cast<int>(row), hi - 1) + weight * vols_(static_cast<int>(row), hi);
            }

            template <class F_> [[nodiscard]] T_ SpotInterpolatedRecorded(const T_& logSpot, const F_& volAtRow) const {
                T_ result = volAtRow(0);
                for (size_t i = 0; i + 1 < logSpots_.size(); ++i) {
                    const double width = logSpots_[i + 1] - logSpots_[i];
                    const T_ slope = (volAtRow(i + 1) - volAtRow(i)) / width;
                    const T_ shifted = logSpot - logSpots_[i];
                    // Left-tie on MAX/MIN preserves right-continuous interior knots and zero left-boundary slope.
                    const T_ clamped = Dal::min(width, i == 0 ? Dal::max(0.0, shifted) : Dal::max(shifted, 0.0));
                    result += slope * clamped;
                }
                return result;
            }

            [[nodiscard]] double TimeInterpolatedValue(size_t row, double time) const {
                if (times_.size() == 1 || time <= times_.front())
                    return Value(vols_(static_cast<int>(row), 0));
                if (time >= times_.back())
                    return Value(vols_(static_cast<int>(row), vols_.Cols() - 1));
                const auto hi = static_cast<int>(std::upper_bound(times_.begin(), times_.end(), time) - times_.begin());
                const double w = (time - times_[hi - 1]) / (times_[hi] - times_[hi - 1]);
                return (1.0 - w) * Value(vols_(static_cast<int>(row), hi - 1)) + w * Value(vols_(static_cast<int>(row), hi));
            }

            [[nodiscard]] double EvalScalarLookup(double logSpot, double time) const {
                if (logSpots_.size() == 1 || logSpot <= logSpots_.front())
                    return TimeInterpolatedValue(0, time);
                if (logSpot >= logSpots_.back())
                    return TimeInterpolatedValue(logSpots_.size() - 1, time);
                const auto hi = static_cast<size_t>(std::upper_bound(logSpots_.begin(), logSpots_.end(), logSpot) - logSpots_.begin());
                const double w = (logSpot - logSpots_[hi - 1]) / (logSpots_[hi] - logSpots_[hi - 1]);
                return (1.0 - w) * TimeInterpolatedValue(hi - 1, time) + w * TimeInterpolatedValue(hi, time);
            }

            [[nodiscard]] bool TryContiguousRecordTable(Jit::RecordScope_** scopeOut, size_t* baseOut) const {
                if constexpr (!std::is_same_v<T_, Jit::RecordNumber_>) {
                    return false;
                } else {
                    auto* scope = Jit::RecordScope_::Current();
                    if (!scope || logSpots_.empty() || times_.empty())
                        return false;
                    const size_t rows = logSpots_.size();
                    const size_t cols = times_.size();
                    const auto at = [&](size_t idx) -> const Jit::RecordNumber_& {
                        return vols_(static_cast<int>(idx / cols), static_cast<int>(idx % cols));
                    };
                    if (!scope->TryContiguousActiveBase(rows * cols, at, baseOut))
                        return false;
                    *scopeOut = scope;
                    return true;
                }
            }

            [[nodiscard]] bool TryRecordLookup2D(double time, const T_& logSpot, T_* out) const {
                if constexpr (!std::is_same_v<T_, Jit::RecordNumber_>) {
                    return false;
                } else {
                    Jit::RecordScope_* scope = nullptr;
                    size_t base = 0;
                    if (!TryContiguousRecordTable(&scope, &base))
                        return false;
                    const double primal = EvalScalarLookup(Value(logSpot), time);
                    *out = scope->RecordLookup2D(logSpot, time, base, logSpots_.size(), times_.size(),
                                                 std::vector<double>(logSpots_.begin(), logSpots_.end()),
                                                 std::vector<double>(times_.begin(), times_.end()), primal);
                    return true;
                }
            }

            template <class F_> [[nodiscard]] T_ SpotInterpolated(const T_& logSpot, const F_& volAtRow) const {
                if constexpr (std::is_same_v<T_, Jit::RecordNumber_>)
                    return SpotInterpolatedRecorded(logSpot, volAtRow);
                if (logSpots_.size() == 1 || Value(logSpot) <= logSpots_.front())
                    return volAtRow(0);
                if (Value(logSpot) >= logSpots_.back())
                    return volAtRow(logSpots_.size() - 1);
                const auto upper = std::upper_bound(logSpots_.begin(), logSpots_.end(), Value(logSpot));
                const auto hi = static_cast<size_t>(upper - logSpots_.begin());
                const T_ weight = (logSpot - logSpots_[hi - 1]) / (logSpots_[hi] - logSpots_[hi - 1]);
                return (1.0 - weight) * volAtRow(hi - 1) + weight * volAtRow(hi);
            }

        public:
            explicit LocalVolSurface_(const LocalVolSurfaceData_& data)
                : logSpots_(data.spots_.size()), times_(data.times_), vols_(data.vols_.Rows(), data.vols_.Cols()) {
                for (size_t i = 0; i < logSpots_.size(); ++i)
                    logSpots_[i] = std::log(data.spots_[i]);
                for (int i = 0; i < vols_.Rows(); ++i)
                    for (int j = 0; j < vols_.Cols(); ++j)
                        vols_(i, j) = T_(data.vols_(i, j));
                SetParameterPointers();
            }
            LocalVolSurface_(const LocalVolSurface_& other)
                : logSpots_(other.logSpots_), times_(other.times_), vols_(other.vols_), stepTimes_(other.stepTimes_), stepVols_(other.stepVols_) {
                SetParameterPointers();
            }
            LocalVolSurface_& operator=(const LocalVolSurface_& other) {
                if (this != &other) {
                    logSpots_ = other.logSpots_;
                    times_ = other.times_;
                    vols_ = other.vols_;
                    stepTimes_ = other.stepTimes_;
                    stepVols_ = other.stepVols_;
                    SetParameterPointers();
                }
                return *this;
            }
            [[nodiscard]] T_ Vol(double time, const T_& spot) const {
                REQUIRE(std::isfinite(time) && std::isfinite(Value(spot)) && Value(spot) > 0.0,
                        "InvalidLocalVolSurface: query requires finite time and positive spot");
                const T_ logSpot = Dal::log(spot);
                T_ lookup;
                if (TryRecordLookup2D(time, logSpot, &lookup))
                    return lookup;
                return SpotInterpolated(logSpot, [&](size_t row) { return TimeInterpolated(row, time); });
            }
            void Prepare(const Vector_<>& stepTimes) {
                for (const double time : stepTimes)
                    REQUIRE(std::isfinite(time), "InvalidLocalVolSurface: preparation requires finite step times");
                stepTimes_ = stepTimes;
                Jit::RecordScope_* scope = nullptr;
                size_t base = 0;
                if (TryContiguousRecordTable(&scope, &base)) {
                    stepVols_.clear();
                    return;
                }
                stepVols_.Resize(stepTimes.size());
                for (size_t step = 0; step < stepTimes.size(); ++step) {
                    auto& column = stepVols_[step];
                    column.Resize(logSpots_.size());
                    for (size_t row = 0; row < column.size(); ++row)
                        column[row] = TimeInterpolated(row, stepTimes[step]);
                }
            }
            [[nodiscard]] T_ VolAtLogSpot(size_t step, const T_& logSpot) const {
                REQUIRE(step < stepTimes_.size(), "InvalidLocalVolSurface: step is outside the prepared times");
                REQUIRE(std::isfinite(Value(logSpot)), "InvalidLocalVolSurface: query requires finite log spot");
                T_ lookup;
                if (TryRecordLookup2D(stepTimes_[step], logSpot, &lookup))
                    return lookup;
                if (step < stepVols_.size())
                    return SpotInterpolated(logSpot, [&](size_t row) { return stepVols_[step][row]; });
                return SpotInterpolated(logSpot, [&](size_t row) { return TimeInterpolated(row, stepTimes_[step]); });
            }
            [[nodiscard]] const Vector_<T_*>& Parameters() const { return parameters_; }
        };
    } // namespace AAD
} // namespace Dal
