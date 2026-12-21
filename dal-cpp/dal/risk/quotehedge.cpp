#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <set>

#include <dal/calibration/validation_internal.hpp>

#include <dal/math/aad/aad.hpp>
#include <dal/risk/quotehedge.hpp>

namespace Dal {
    namespace {
        template <class T_> void CheckRisk(const QuoteDv01_<T_>& risk) {
            REQUIRE(risk.currency_.String(), "Missing hedge currency");
            REQUIRE(!risk.quotes_.empty() && risk.quotes_.size() == risk.dv01_.size(), "Expected one DV01 per quote");
            for (const auto& value : risk.dv01_)
                REQUIRE(std::isfinite(AAD::Value(value)), "Nonfinite quote DV01");
        }

        template <class T_> void CheckWeights(const QuoteDv01_<T_>& p, const Matrix_<>& w) {
            CheckRisk(p);
            std::set<String_> quotes;
            for (const auto& id : p.quotes_)
                REQUIRE(CalibrationInternal::ValidId(id) && quotes.insert(id).second, "Invalid or duplicate risk quote");
            REQUIRE(w.Rows() > 0 && size_t(w.Cols()) == p.quotes_.size(), "Expected one hedge weight column per quote");
            for (int i = 0; i < w.Rows(); ++i)
                for (int j = 0; j < w.Cols(); ++j)
                    REQUIRE(std::isfinite(w(i, j)), "Nonfinite hedge weight");
        }

        template <class T_> void CheckHedges(const QuoteDv01_<T_>& p, const Vector_<QuoteHedge_<T_>>& hedges) {
            REQUIRE(!hedges.empty(), "Expected hedge instruments");
            std::set<String_> ids;
            for (const auto& h : hedges) {
                CheckRisk(h.unit_);
                REQUIRE(CalibrationInternal::ValidId(h.id_) && ids.insert(h.id_).second, "Invalid or duplicate hedge instrument");
                REQUIRE(h.unit_.currency_ == p.currency_ && h.unit_.quotes_ == p.quotes_, "Hedge currency or quote order mismatch");
                REQUIRE(std::numeric_limits<double>::infinity() > h.lower_ && h.upper_ > -std::numeric_limits<double>::infinity(),
                        "Invalid hedge limits");
            }
        }

        template <class T_> T_ Dot(const Vector_<T_>& a, const Vector_<T_>& b) {
            T_ result(0.);
            for (size_t i = 0; i < a.size(); ++i)
                result += a[i] * b[i];
            return result;
        }

        template <class T_> Vector_<T_> Weight(const Matrix_<>& w, const Vector_<T_>& v) {
            Vector_<T_> result(w.Rows(), T_(0.));
            for (int i = 0; i < w.Rows(); ++i)
                for (int j = 0; j < w.Cols(); ++j)
                    result[i] += w(i, j) * v[j];
            return result;
        }

        template <class T_> void Add(Vector_<T_>* target, const Vector_<T_>& unit, const T_& size) {
            for (size_t i = 0; i < target->size(); ++i)
                (*target)[i] += size * unit[i];
        }

        template <class T_> double Norm(const Vector_<T_>& col) {
            double norm = 0.;
            for (const auto& v : col)
                norm = std::hypot(norm, AAD::Value(v));
            REQUIRE(std::isfinite(norm), "Nonfinite weighted hedge exposure");
            return norm;
        }

        // Reorthogonalize scaled columns to avoid squaring the condition number.
        template <class T_> void Orthogonalize(size_t j, Vector_<Vector_<T_>>* columns, Vector_<Vector_<T_>>* r) {
            using std::sqrt;
            auto& col = (*columns)[j];
            for (int pass = 0; pass < 2; ++pass)
                for (size_t i = 0; i < j; ++i) {
                    const T_ d = Dot((*columns)[i], col);
                    (*r)[i][j] += d;
                    Add(&col, (*columns)[i], T_(-d));
                }
            (*r)[j][j] = sqrt(Dot(col, col));
            REQUIRE(AAD::Value((*r)[j][j]) > 1.e-8, "Dependent weighted hedge instruments");
            for (auto& v : col)
                v /= (*r)[j][j];
        }

        template <class T_> Vector_<T_> LeastSquares(Vector_<Vector_<T_>> columns, const Vector_<T_>& p) {
            const auto n = columns.size();
            REQUIRE(n <= p.size(), "Insufficient weighted risks for free hedge instruments");
            Vector_<> scales(n, 0.);
            Vector_<T_> q(n);
            Vector_<Vector_<T_>> r(n, Vector_<T_>(n, T_(0.)));
            for (size_t j = 0; j < n; ++j) {
                scales[j] = Norm(columns[j]);
                REQUIRE(scales[j] > 0., "Zero weighted hedge column");
                for (auto& v : columns[j])
                    v /= scales[j];
                Orthogonalize(j, &columns, &r);
                q[j] = -Dot(columns[j], p);
            }
            for (size_t i = n; i-- > 0;) {
                for (size_t j = i + 1; j < n; ++j)
                    q[i] -= r[i][j] * q[j];
                q[i] /= r[i][i];
            }
            for (size_t j = 0; j < n; ++j)
                q[j] /= scales[j];
            return q;
        }

        struct Bound_ {
            double lower_, upper_;
            bool Fixed() const { return lower_ == upper_; }
        };

        struct Point_ {
            Vector_<> q_;
            Vector_<bool> pinned_;
        };

        template <class T_> struct System_ {
            Vector_<T_> p_;
            Vector_<Vector_<T_>> columns_;

            Vector_<T_> Solve(const Point_& point) const {
                auto p = p_;
                Vector_<Vector_<T_>> free;
                for (size_t i = 0; i < columns_.size(); ++i) {
                    if (point.pinned_[i])
                        Add(&p, columns_[i], T_(point.q_[i]));
                    else
                        free.push_back(columns_[i]);
                }
                const auto x = LeastSquares(std::move(free), p);
                Vector_<T_> q(columns_.size());
                size_t index = 0;
                for (size_t i = 0; i < columns_.size(); ++i)
                    q[i] = point.pinned_[i] ? T_(point.q_[i]) : x[index++];
                return q;
            }
        };

        // Stop at the first boundary along the feasible line, then refit the remaining columns.
        bool Step(const Vector_<Bound_>& bounds, const Vector_<>& target, Point_* point) {
            auto& q = point->q_;
            size_t hit = q.size();
            double boundary = 0., fraction = 1.;
            for (size_t i = 0; i < q.size(); ++i) {
                REQUIRE(std::isfinite(target[i]), "Nonfinite hedge quantity");
                const double limit = std::clamp(target[i], bounds[i].lower_, bounds[i].upper_);
                if (limit == target[i])
                    continue;
                const double step = (limit - q[i]) / (target[i] - q[i]);
                if (step <= fraction) {
                    fraction = step;
                    hit = i;
                    boundary = limit;
                }
            }
            if (hit == q.size()) {
                q = target;
                return true;
            }
            for (size_t i = 0; i < q.size(); ++i)
                q[i] = std::clamp(q[i] + fraction * (target[i] - q[i]), bounds[i].lower_, bounds[i].upper_);
            q[hit] = boundary;
            point->pinned_[hit] = true;
            return false;
        }

        struct Optimality_ {
            size_t release_;
            bool stable_ = true;
        };

        double Margin(const Bound_& b, double q, bool pinned, const Vector_<>& col, const Vector_<>& residual, double tolerance) {
            const double norm = Norm(col);
            const double gradient = Dot(col, residual) / norm;
            REQUIRE(std::isfinite(gradient), "Nonfinite hedge gradient");
            if (pinned)
                return q == b.lower_ ? gradient : -gradient;
            REQUIRE(std::abs(gradient) <= tolerance, "Unresolved free hedge gradient");
            return std::min(q - b.lower_, b.upper_ - q) * norm;
        }

        Optimality_ CheckOptimum(const System_<double>& system, const Vector_<Bound_>& bounds, const Point_& point) {
            const auto& q = point.q_;
            auto r = system.p_;
            double scale = Norm(r);
            for (size_t i = 0; i < q.size(); ++i) {
                Add(&r, system.columns_[i], q[i]);
                scale += std::abs(q[i]) * Norm(system.columns_[i]);
            }
            REQUIRE(std::isfinite(scale), "Overflow in hedge exposure");
            const double tolerance = 1.e-11 * scale;
            Optimality_ check{q.size()};
            double worst = -tolerance;
            for (size_t i = 0; i < q.size(); ++i) {
                const auto& b = bounds[i];
                if (b.Fixed())
                    continue;
                const double margin = Margin(b, q[i], point.pinned_[i], system.columns_[i], r, tolerance);
                if (margin <= tolerance)
                    check.stable_ = false;
                if (margin < worst) {
                    worst = margin;
                    check.release_ = i;
                }
            }
            return check;
        }

        Point_ Optimize(const System_<double>& system, const Vector_<Bound_>& bounds, bool* stable) {
            Point_ point;
            for (const auto& b : bounds) {
                REQUIRE(b.lower_ <= b.upper_, "Inconsistent hedge quantity bounds");
                point.q_.push_back(std::clamp(0., b.lower_, b.upper_));
                point.pinned_.push_back(b.Fixed());
            }
            const auto n = bounds.size();
            // A cycling or unresolved active set must never yield an unchecked answer.
            for (size_t iteration = 0; iteration < 10 * (n + 1) * (n + 1); ++iteration) {
                if (!Step(bounds, system.Solve(point), &point))
                    continue;
                const auto check = CheckOptimum(system, bounds, point);
                if (check.release_ == n) {
                    *stable = check.stable_;
                    return point;
                }
                point.pinned_[check.release_] = false;
            }
            THROW("Hedge active set failed to converge");
        }

        Vector_<> Quantities(const System_<double>& system, const Vector_<Bound_>& bounds, bool* stable) {
            return Optimize(system, bounds, stable).q_;
        }

        Vector_<> Values(const Vector_<AAD::Number_>& v) {
            Vector_<> result;
            result.reserve(v.size());
            for (const auto& x : v)
                result.push_back(AAD::Value(x));
            return result;
        }

        Vector_<AAD::Number_> Quantities(const System_<AAD::Number_>& system, const Vector_<Bound_>& bounds, bool* stable) {
            System_<double> primal{Values(system.p_), {}};
            for (const auto& col : system.columns_)
                primal.columns_.push_back(Values(col));
            const auto point = Optimize(primal, bounds, stable);
            REQUIRE(*stable, "Hedge sensitivities are undefined at a change of active constraints");
            // Record only the selected free solve. Pinned quantities are constant within this region.
            auto q = system.Solve(point);
            // Allow a pinned output to seed a zero derivative even with passive constants enabled.
            for (auto& quantity : q)
                if (quantity.IsPassive())
                    AAD::PutOnTape(quantity);
            return q;
        }
    } // namespace

    template <class T_>
    QuoteHedgeResult_<T_> HedgeQuoteRisk(const QuoteDv01_<T_>& portfolio, const Vector_<QuoteHedge_<T_>>& hedges, const Matrix_<>& weights) {
        CheckWeights(portfolio, weights);
        CheckHedges(portfolio, hedges);
        System_<T_> system{Weight(weights, portfolio.dv01_), {}};
        Vector_<Bound_> bounds;
        for (const auto& h : hedges) {
            system.columns_.push_back(Weight(weights, h.unit_.dv01_));
            bounds.push_back({h.lower_, h.upper_});
        }
        QuoteHedgeResult_<T_> result{{}, portfolio, {}, T_(0.), true};
        const auto q = Quantities(system, bounds, &result.stable_);
        for (size_t i = 0; i < hedges.size(); ++i) {
            result.positions_.push_back({hedges[i].id_, q[i], AAD::Value(q[i]) == bounds[i].lower_, AAD::Value(q[i]) == bounds[i].upper_});
            Add(&result.residual_.dv01_, hedges[i].unit_.dv01_, q[i]);
        }
        CheckRisk(result.residual_);
        result.weighted_ = Weight(weights, result.residual_.dv01_);
        result.objective_ = Dot(result.weighted_, result.weighted_);
        REQUIRE(std::isfinite(AAD::Value(result.objective_)), "Nonfinite hedge objective");
        return result;
    }

    template QuoteHedgeResult_<> HedgeQuoteRisk(const QuoteDv01_<>&, const Vector_<QuoteHedge_<>>&, const Matrix_<>&);
    template QuoteHedgeResult_<AAD::Number_>
    HedgeQuoteRisk(const QuoteDv01_<AAD::Number_>&, const Vector_<QuoteHedge_<AAD::Number_>>&, const Matrix_<>&);
} // namespace Dal
