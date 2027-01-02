#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/matrix/covariance.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/risk/xva/slvbasisxva.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        double ExpM1Ratio(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

        double NormCdf(double x) { return 0.5 * std::erfc(-x * 0.70710678118654752440); }

        double DotVec(const Vector_<>& a, const Vector_<>& b) {
            double s = 0.0;
            for (size_t i = 0; i < a.size(); ++i)
                s += a[i] * b[i];
            return s;
        }

        Vector_<> SubVec(const Vector_<>& a, const Vector_<>& b) {
            Vector_<> out(a.size());
            for (size_t i = 0; i < a.size(); ++i)
                out[i] = a[i] - b[i];
            return out;
        }

        Matrix_<> SubMat(const Matrix_<>& a, const Matrix_<>& b) {
            Matrix_<> out(a.Rows(), a.Cols());
            for (int i = 0; i < a.Rows(); ++i)
                for (int j = 0; j < a.Cols(); ++j)
                    out(i, j) = a(i, j) - b(i, j);
            return out;
        }

        double QuadMat(const Vector_<>& v, const Matrix_<>& m) {
            double s = 0.0;
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    s += v[static_cast<size_t>(i)] * m(i, j) * v[static_cast<size_t>(j)];
            return s;
        }

        double BilinearMat(const Vector_<>& u, const Vector_<>& v, const Matrix_<>& m) {
            double s = 0.0;
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    s += u[static_cast<size_t>(i)] * m(i, j) * v[static_cast<size_t>(j)];
            return s;
        }

        String_ LowerAsciiLocal(const String_& input) {
            std::string out(input.begin(), input.end());
            for (char& ch : out)
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            return String_(out);
        }

        std::unique_ptr<Random_> CreateSlvBasisGenerator(const XvaSimulationSettings_& settings, size_t dim, size_t absOffset) {
            const String_ rsg = LowerAsciiLocal(settings.rsg_);
            if (rsg == "mrg32" || rsg == "irn") {
                auto gen = New(RNGType_(rsg == "mrg32" ? "MRG32" : "IRN"), settings.seed_, dim, true);
                if (absOffset > 0)
                    gen->SkipNormalTo(absOffset);
                return gen;
            }
            if (rsg == "sobol")
                return NewSobol(static_cast<int>(dim), absOffset, true, false);
            if (rsg == "rqmc")
                return NewDigitallyShiftedSobol(static_cast<int>(dim), absOffset, static_cast<std::uint64_t>(settings.seed_), true, false);
            THROW("InvalidXvaSimulationSettings: unsupported rsg '" + settings.rsg_ + "'");
        }

        String_ CanonicalRsgTagLocal(const XvaSimulationSettings_& settings) {
            const String_ rsg = LowerAsciiLocal(settings.rsg_);
            REQUIRE(rsg == "mrg32" || rsg == "irn" || rsg == "sobol" || rsg == "rqmc",
                    "InvalidXvaSimulationSettings: unsupported rsg '" + settings.rsg_ + "'");
            std::ostringstream os;
            os << rsg << ":seed=" << settings.seed_;
            return String_(os.str());
        }

        Matrix_<> CholeskyPsd(const Matrix_<>& cov) {
            const int n = cov.Rows();
            Matrix_<> lower(n, n, 0.0);
            Vector_<int> active;
            for (int i = 0; i < n; ++i)
                if (cov(i, i) > 1e-18)
                    active.push_back(i);
            if (active.empty())
                return lower;
            const int m = static_cast<int>(active.size());
            Matrix_<> sub(m, m, 0.0);
            for (int i = 0; i < m; ++i)
                for (int j = 0; j < m; ++j)
                    sub(i, j) = cov(active[static_cast<size_t>(i)], active[static_cast<size_t>(j)]);
            const Matrix_<> subL = AAD::CovarianceFactor(sub);
            for (int i = 0; i < m; ++i)
                for (int j = 0; j <= i; ++j)
                    lower(active[static_cast<size_t>(i)], active[static_cast<size_t>(j)]) = subL(i, j);
            return lower;
        }

        void ResolveTimeBracketLocal(const Vector_<>& times, double time, int* c0, int* c1, double* w) {
            if (time <= times.front()) {
                *c0 = 0;
                *c1 = 0;
                *w = 0.0;
                return;
            }
            const int last = static_cast<int>(times.size()) - 1;
            if (time >= times.back()) {
                *c0 = last;
                *c1 = last;
                *w = 0.0;
                return;
            }
            const int hi = static_cast<int>(std::upper_bound(times.begin(), times.end(), time) - times.begin());
            *c0 = hi - 1;
            *c1 = hi;
            *w = (time - times[static_cast<size_t>(hi - 1)]) / (times[static_cast<size_t>(hi)] - times[static_cast<size_t>(hi - 1)]);
        }

        double LookupLeverage2D(const Vector_<>& shifts, const Vector_<>& times, const Matrix_<>& vals, double time, double shift) {
            int c0 = 0, c1 = 0;
            double wt = 0.0;
            ResolveTimeBracketLocal(times, time, &c0, &c1, &wt);
            const auto atRow = [&](int r) { return (1.0 - wt) * vals(r, c0) + wt * vals(r, c1); };
            if (shift <= shifts.front())
                return atRow(0);
            if (shift >= shifts.back())
                return atRow(vals.Rows() - 1);
            const int hi = static_cast<int>(std::upper_bound(shifts.begin(), shifts.end(), shift) - shifts.begin());
            const double ws = (shift - shifts[static_cast<size_t>(hi - 1)]) / (shifts[static_cast<size_t>(hi)] - shifts[static_cast<size_t>(hi - 1)]);
            return (1.0 - ws) * atRow(hi - 1) + ws * atRow(hi);
        }

        double AdvanceAndersenQe(double v, double kappa, double eta, double dt, double zVar) {
            const double vPos = std::max(0.0, v);
            const double e = std::exp(-kappa * dt);
            const double m = 1.0 + (vPos - 1.0) * e;
            if (eta <= 1e-15)
                return std::max(0.0, m);
            const double sw = dt * ExpM1Ratio(-kappa * dt);
            const double s2 = vPos * eta * eta * e * sw + 0.5 * eta * eta * kappa * sw * sw;
            if (s2 <= 1e-30 || m <= 1e-15)
                return std::max(0.0, m);
            const double psi = s2 / (m * m);
            if (psi <= 1.5) {
                const double invPsi = 2.0 / psi;
                const double b2 = invPsi - 1.0 + std::sqrt(invPsi) * std::sqrt(std::max(0.0, invPsi - 1.0));
                const double term = std::sqrt(std::max(0.0, b2)) + zVar;
                return (m / (1.0 + b2)) * term * term;
            }
            const double p = (psi - 1.0) / (psi + 1.0);
            const double u = NormCdf(zVar);
            if (u <= p)
                return 0.0;
            const double beta = (1.0 - p) / m;
            return std::log(std::max(1.0, (1.0 - p) / std::max(1e-15, 1.0 - u))) / beta;
        }

        Vector_<Date_> BuildRequiredDateTimeline(const AAD::GSR_<double>& kernel, const Date_& evalDate, const Vector_<Date_>& requiredDates) {
            Date_ maxDate = evalDate;
            for (const auto& d : requiredDates) {
                REQUIRE(d.IsValid() && d >= evalDate, "InvalidXvaTimeline: required date precedes evaluation date");
                if (d > maxDate)
                    maxDate = d;
            }
            Vector_<Date_> simDates{evalDate};
            for (const auto& d : requiredDates)
                simDates.push_back(d);
            const double maxTime = (maxDate - evalDate) / DAYS_PER_YEAR;
            for (const double knot : kernel.RateKnots(maxTime)) {
                const int days = static_cast<int>(std::llround(knot * DAYS_PER_YEAR));
                const Date_ kd = evalDate.AddDays(days);
                if (kd > evalDate && kd < maxDate)
                    simDates.push_back(kd);
            }
            std::sort(simDates.begin(), simDates.end());
            simDates.erase(std::unique(simDates.begin(), simDates.end()), simDates.end());
            return simDates;
        }

        Vector_<double> BuildSlvSubStepGrid(const Vector_<double>& simTimes, const Vector_<double>& levTimes, double maxStep) {
            const double maxTime = simTimes.back();
            Vector_<double> knots = simTimes;
            for (const double t : levTimes)
                if (t > 0.0 && t < maxTime)
                    knots.push_back(t);
            std::sort(knots.begin(), knots.end());
            knots.erase(std::unique(knots.begin(), knots.end(), [](double a, double b) { return std::abs(a - b) <= 1e-12; }), knots.end());
            Vector_<double> grid{0.0};
            for (size_t i = 1; i < knots.size(); ++i) {
                const size_t nDiv = std::max<size_t>(1, static_cast<size_t>(std::ceil((knots[i] - knots[i - 1]) / maxStep - 1e-12)));
                for (size_t j = 1; j <= nDiv; ++j)
                    grid.push_back(j == nDiv ? knots[i] : knots[i - 1] + (knots[i] - knots[i - 1]) * static_cast<double>(j) / static_cast<double>(nDiv));
            }
            return grid;
        }

        void PackSymMatrix(const Matrix_<>& y, double* dst) {
            const int n = y.Rows();
            size_t k = 0;
            for (int i = 0; i < n; ++i)
                for (int j = i; j < n; ++j)
                    dst[k++] = y(i, j);
        }

        void ComputeStepLeverageVec(const GSRFactorLeverageData_& lev, double time, const Vector_<>& h, const Vector_<>& x, double* shiftOut, Vector_<>* out) {
            const size_t n = x.size();
            double shortShift = 0.0;
            for (size_t i = 0; i < n; ++i)
                shortShift += h[i] * x[i];
            *shiftOut = shortShift;
            out->Resize(n);
            if (!lev.perFactor_) {
                const double sVal = LookupLeverage2D(lev.rateShifts_, lev.times_, lev.factorSurfaces_[0], time, shortShift);
                std::fill(out->begin(), out->end(), sVal);
                return;
            }
            for (size_t i = 0; i < n; ++i) {
                const double coord = lev.useFactorCoordinate_ ? (h[i] * x[i]) : shortShift;
                (*out)[i] = LookupLeverage2D(lev.rateShifts_, lev.times_, lev.factorSurfaces_[i], time, coord);
            }
        }

        void AdvanceSlvQeStep(const GSRSLVEnhancedModelData_& model,
                              const Matrix_<>& condRateLower,
                              const Vector_<>& rhoV,
                              double dt,
                              const double* z,
                              double* v,
                              double* latentV,
                              double* vBarOut,
                              Vector_<>* deltaM) {
            const size_t n = rhoV.size();
            const double zVar = z[n];
            const double vNext = AdvanceAndersenQe(*v, model.kappa_, model.volOfVol_, dt, zVar);
            const double vBar = 0.5 * (*v + vNext);
            const double sqrtVBarDt = vBar > 0.0 ? std::sqrt(vBar * dt) : 0.0;
            const double iv = model.volOfVol_ > 1e-8 ? ((vNext - *v - model.kappa_ * (1.0 - vBar) * dt) / model.volOfVol_) : (sqrtVBarDt * zVar);
            for (size_t i = 0; i < n; ++i) {
                double orth = 0.0;
                for (size_t j = 0; j <= i; ++j)
                    orth += condRateLower(static_cast<int>(i), static_cast<int>(j)) * z[j];
                (*deltaM)[i] = rhoV[i] * iv + sqrtVBarDt * orth;
            }
            *vBarOut = vBar;
            *v = vNext;
            *latentV = vNext;
        }

        void AdvanceSlvEulerStep(const GSRSLVEnhancedModelData_& model,
                                 const Matrix_<>& driverLower,
                                 size_t n,
                                 double dt,
                                 double sqrtDt,
                                 const double* z,
                                 double* v,
                                 double* latentV,
                                 double* vBarOut,
                                 Vector_<>* deltaM) {
            Vector_<> corr(n + 1, 0.0);
            for (size_t i = 0; i < n + 1; ++i)
                for (size_t j = 0; j <= i; ++j)
                    corr[i] += driverLower(static_cast<int>(i), static_cast<int>(j)) * z[j];
            const double sqrtV = *v > 0.0 ? std::sqrt(*v) : 0.0;
            *vBarOut = *v;
            *latentV += dt * model.kappa_ * (1.0 - *v) + model.volOfVol_ * sqrtDt * sqrtV * corr[n];
            *v = std::max(*latentV, 0.0);
            for (size_t i = 0; i < n; ++i)
                (*deltaM)[i] = sqrtV * sqrtDt * corr[i];
        }

        void AdvanceSlvStepIncrements(const GSRSLVEnhancedModelData_& model,
                                      const Matrix_<>& condRateLower,
                                      const Matrix_<>& driverLower,
                                      const Vector_<>& rhoV,
                                      double dt,
                                      double sqrtDt,
                                      const double* z,
                                      double* v,
                                      double* latentV,
                                      double* vBarOut,
                                      Vector_<>* deltaM) {
            if (model.varianceScheme_ == GSRSLVVarianceScheme_::Value_::AndersenQE)
                AdvanceSlvQeStep(model, condRateLower, rhoV, dt, z, v, latentV, vBarOut, deltaM);
            else
                AdvanceSlvEulerStep(model, driverLower, rhoV.size(), dt, sqrtDt, z, v, latentV, vBarOut, deltaM);
        }

        void UpdateSlvXYL(const Matrix_<>& rateCorr,
                          const Vector_<>& g,
                          const Vector_<>& h,
                          const Vector_<>& lev,
                          double bankBase,
                          double dt,
                          double shift,
                          double vBar,
                          const Vector_<>& deltaM,
                          double zBridge,
                          Vector_<>* x,
                          Matrix_<>* y,
                          double* logN) {
            const size_t n = x->size();
            Vector_<> effG(n), effHg(n), covH(n, 0.0);
            double bridgeBaseVar = 0.0, noiseH = 0.0, yHH = 0.0;
            for (size_t i = 0; i < n; ++i) {
                effG[i] = lev[i] * g[i];
                effHg[i] = h[i] * effG[i];
                noiseH += effHg[i] * deltaM[i];
            }
            for (size_t i = 0; i < n; ++i) {
                double driftI = 0.0;
                for (size_t j = 0; j < n; ++j) {
                    const double rho = rateCorr(static_cast<int>(i), static_cast<int>(j));
                    covH[i] += effG[i] * effG[j] * rho * h[j];
                    bridgeBaseVar += effHg[i] * effHg[j] * rho;
                    driftI += (*y)(static_cast<int>(i), static_cast<int>(j)) * h[j];
                }
                yHH += h[i] * driftI;
                (*x)[i] += dt * driftI + 0.5 * dt * dt * vBar * covH[i] + effG[i] * deltaM[i];
            }
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j <= i; ++j) {
                    const double inc = dt * rateCorr(static_cast<int>(i), static_cast<int>(j)) * vBar * effG[i] * effG[j];
                    (*y)(static_cast<int>(i), static_cast<int>(j)) += inc;
                    (*y)(static_cast<int>(j), static_cast<int>(i)) = (*y)(static_cast<int>(i), static_cast<int>(j));
                }
            const double bVar = vBar * bridgeBaseVar * (dt * dt * dt / 12.0);
            *logN += bankBase + dt * shift + 0.5 * dt * dt * yHH + 2.0 * bVar + 0.5 * dt * noiseH + (bVar > 0.0 ? std::sqrt(bVar) : 0.0) * zBridge;
        }

        String_ ComputeSlvModelDigest(const GSRSLVEnhancedModelData_& model, const AAD::GSR_<double>& kernel) {
            std::ostringstream os;
            os << "GSRSLV:" << model.name_ << ":" << kernel.Currency() << ":nf=" << kernel.NumFactors() << ":k=" << model.kappa_
               << ":eta=" << model.volOfVol_ << ":pf=" << (model.leverage_.perFactor_ ? 1 : 0);
            return String_(os.str());
        }

        String_ ComputeBasisModelDigest(const GSRBasisModelData_& model, const AAD::GSR_<double>& kernel) {
            std::ostringstream os;
            os << "GSRBasis:" << model.name_ << ":" << kernel.Currency() << ":nf=" << kernel.NumFactors() << ":nt=" << model.tenors_.size();
            return String_(os.str());
        }

        std::optional<PaymentBoundary_> ResolveDistinctMarginBoundaryLocal(const XvaEvaluationConfig_& cfg) {
            std::optional<PaymentBoundary_> distinct;
            for (const auto& csa : cfg.csaAgreements_) {
                if (csa.marginCallBoundary_ == cfg.paymentBoundary_)
                    continue;
                REQUIRE(!distinct.has_value() || *distinct == csa.marginCallBoundary_,
                        "InvalidXvaConfig: mixed PrePayment and PostPayment CSA marginCallBoundary values are unsupported");
                distinct = csa.marginCallBoundary_;
            }
            return distinct;
        }

        bool IsLiveCoupon(const Date_& payDate, const Date_& obsDate, PaymentBoundary_ boundary) {
            return boundary == PaymentBoundary_::Value_::PrePayment ? (payDate >= obsDate) : (payDate > obsDate);
        }

        // -------------------- SLV Linear Revaluation (Conditional P(t, T; X_t, Y_t)) --------------------

        struct SlvBondTerm_ {
            double initLogRatio_ = 0.0;
            Vector_<> loading_;
        };

        SlvBondTerm_ MakeSlvBond(const GsrSlvPathEngine_& eng, const Date_& obsDate, const Date_& matDate) {
            if (matDate <= obsDate)
                return {0.0, Vector_<>(eng.NumFactors(), 0.0)};
            const double t0 = eng.Time(obsDate);
            const double t1 = eng.Time(matDate);
            return {eng.InitialLogDiscount(t1) - eng.InitialLogDiscount(t0), eng.BondLoading(t0, t1)};
        }

        double EvalSlvFraOne(const GsrSlvPathEngine_& eng,
                             const GsrSlvPathChunk_& chunk,
                             size_t p,
                             const Date_& obsDate,
                             size_t obsSimIdx,
                             const FraSpec_& c) {
            const double* xObs = chunk.State(p, obsSimIdx);
            const double* yObs = chunk.Covariance(p, obsSimIdx);
            const auto payBond = MakeSlvBond(eng, obsDate, c.paymentDate_);
            const double dfPay = GsrSlvPathEngine_::EvaluateSlvBond(payBond.initLogRatio_, payBond.loading_, xObs, yObs);
            double rate = 0.0;
            if (c.historicalFixing_.has_value()) {
                rate = *c.historicalFixing_;
            } else {
                const double scale = eng.ProjectionScale(c.accrualStart_, c.accrualEnd_, c.projectionTenor_);
                const Date_ refD = c.fixingDate_ <= obsDate ? c.fixingDate_ : obsDate;
                const size_t refIdx = c.fixingDate_ <= obsDate ? eng.DateIndex(c.fixingDate_) : obsSimIdx;
                const auto bS = MakeSlvBond(eng, refD, c.accrualStart_);
                const auto bE = MakeSlvBond(eng, refD, c.accrualEnd_);
                const double pS = GsrSlvPathEngine_::EvaluateSlvBond(bS.initLogRatio_, bS.loading_, chunk.State(p, refIdx), chunk.Covariance(p, refIdx));
                const double pE = GsrSlvPathEngine_::EvaluateSlvBond(bE.initLogRatio_, bE.loading_, chunk.State(p, refIdx), chunk.Covariance(p, refIdx));
                rate = (scale * (pS / pE) - 1.0) / c.accrual_;
            }
            const double denom = c.inAdvanceDiscounted_ ? (1.0 + c.accrual_ * rate) : 1.0;
            return c.notional_ * c.accrual_ * ((rate - c.fixedRate_) / denom) * dfPay;
        }

        double EvalSlvOisOne(const GsrSlvPathEngine_& eng,
                             const GsrSlvPathChunk_& chunk,
                             size_t p,
                             const Date_& obsDate,
                             size_t obsSimIdx,
                             const OisCouponSpec_& c) {
            const double* xObs = chunk.State(p, obsSimIdx);
            const double* yObs = chunk.Covariance(p, obsSimIdx);
            const auto payBond = MakeSlvBond(eng, obsDate, c.paymentDate_);
            const double dfPay = GsrSlvPathEngine_::EvaluateSlvBond(payBond.initLogRatio_, payBond.loading_, xObs, yObs);
            double realized = 1.0;
            double totalAcc = 0.0;
            Date_ tailStart = c.accrualEnd_;
            for (const auto& ob : c.observations_) {
                totalAcc += ob.compoundingAccrual_;
                if (ob.historicalFixing_.has_value()) {
                    realized *= (1.0 + ob.compoundingAccrual_ * (*ob.historicalFixing_));
                } else if (ob.rateStart_ <= obsDate) {
                    const size_t idx = eng.DateIndex(ob.rateStart_);
                    const auto b = MakeSlvBond(eng, ob.rateStart_, ob.rateEnd_);
                    const double dfOn = GsrSlvPathEngine_::EvaluateSlvBond(b.initLogRatio_, b.loading_, chunk.State(p, idx), chunk.Covariance(p, idx));
                    const double rOn = (1.0 / dfOn - 1.0) / ob.rateAccrual_;
                    realized *= (1.0 + ob.compoundingAccrual_ * rOn);
                } else if (ob.rateStart_ < tailStart) {
                    tailStart = ob.rateStart_;
                }
            }
            double futureFactor = 1.0;
            if (tailStart < c.accrualEnd_) {
                const auto bS = MakeSlvBond(eng, obsDate, tailStart);
                const auto bE = MakeSlvBond(eng, obsDate, c.accrualEnd_);
                futureFactor = GsrSlvPathEngine_::EvaluateSlvBond(bS.initLogRatio_, bS.loading_, xObs, yObs) /
                               GsrSlvPathEngine_::EvaluateSlvBond(bE.initLogRatio_, bE.loading_, xObs, yObs);
            }
            return c.notional_ * ((realized * futureFactor - 1.0) + c.spread_ * totalAcc) * dfPay;
        }

        // -------------------- Stochastic Basis Linear Revaluation --------------------

        double EvalBasisFraOne(const GsrBasisPathEngine_& eng,
                               const GsrPathChunk_& chunk,
                               size_t p,
                               const Date_& obsDate,
                               size_t obsSimIdx,
                               const FraSpec_& c) {
            const double* xObs = chunk.State(p, obsSimIdx);
            const double dfPay = GsrPathEngine_::EvaluateBond(eng.PrepareBond(obsDate, c.paymentDate_, -1), xObs);
            double rate = 0.0;
            if (c.historicalFixing_.has_value()) {
                rate = *c.historicalFixing_;
            } else {
                const double scale = eng.ProjectionScale(c.accrualStart_, c.accrualEnd_, c.projectionTenor_);
                const int bSlot = eng.BasisFactorSlot(c.projectionTenor_);
                const Date_ refD = c.fixingDate_ <= obsDate ? c.fixingDate_ : obsDate;
                const size_t refIdx = c.fixingDate_ <= obsDate ? eng.DateIndex(c.fixingDate_) : obsSimIdx;
                const auto bS = eng.PrepareBond(refD, c.accrualStart_, bSlot);
                const auto bE = eng.PrepareBond(refD, c.accrualEnd_, -1);
                rate = (scale * (GsrPathEngine_::EvaluateBond(bS, chunk.State(p, refIdx)) / GsrPathEngine_::EvaluateBond(bE, chunk.State(p, refIdx))) -
                        1.0) /
                       c.accrual_;
            }
            const double denom = c.inAdvanceDiscounted_ ? (1.0 + c.accrual_ * rate) : 1.0;
            return c.notional_ * c.accrual_ * ((rate - c.fixedRate_) / denom) * dfPay;
        }

        double EvalBasisOisOne(const GsrBasisPathEngine_& eng,
                               const GsrPathChunk_& chunk,
                               size_t p,
                               const Date_& obsDate,
                               size_t obsSimIdx,
                               const OisCouponSpec_& c) {
            const double* xObs = chunk.State(p, obsSimIdx);
            const double dfPay = GsrPathEngine_::EvaluateBond(eng.PrepareBond(obsDate, c.paymentDate_, -1), xObs);
            double realized = 1.0, totalAcc = 0.0;
            Date_ tailStart = c.accrualEnd_;
            for (const auto& ob : c.observations_) {
                totalAcc += ob.compoundingAccrual_;
                if (ob.historicalFixing_.has_value()) {
                    realized *= (1.0 + ob.compoundingAccrual_ * (*ob.historicalFixing_));
                } else if (ob.rateStart_ <= obsDate) {
                    const size_t idx = eng.DateIndex(ob.rateStart_);
                    const double dfOn = GsrPathEngine_::EvaluateBond(eng.PrepareBond(ob.rateStart_, ob.rateEnd_, -1), chunk.State(p, idx));
                    realized *= (1.0 + ob.compoundingAccrual_ * ((1.0 / dfOn - 1.0) / ob.rateAccrual_));
                } else if (ob.rateStart_ < tailStart) {
                    tailStart = ob.rateStart_;
                }
            }
            double futureFactor = 1.0;
            if (tailStart < c.accrualEnd_) {
                futureFactor = GsrPathEngine_::EvaluateBond(eng.PrepareBond(obsDate, tailStart, -1), xObs) /
                               GsrPathEngine_::EvaluateBond(eng.PrepareBond(obsDate, c.accrualEnd_, -1), xObs);
            }
            return c.notional_ * ((realized * futureFactor - 1.0) + c.spread_ * totalAcc) * dfPay;
        }

        PathwiseCreditWeights_ SlicePathwiseWeights(const PathwiseCreditWeights_& full, size_t start, size_t count, size_t nIntervals) {
            PathwiseCreditWeights_ sub;
            if (!full.counterpartyIntervalProb_.empty()) {
                sub.counterpartyIntervalProb_.Resize(count * nIntervals);
                std::copy_n(full.counterpartyIntervalProb_.begin() + static_cast<ptrdiff_t>(start * nIntervals), count * nIntervals,
                            sub.counterpartyIntervalProb_.begin());
            }
            if (!full.ownIntervalProb_.empty()) {
                sub.ownIntervalProb_.Resize(count * nIntervals);
                std::copy_n(full.ownIntervalProb_.begin() + static_cast<ptrdiff_t>(start * nIntervals), count * nIntervals,
                            sub.ownIntervalProb_.begin());
            }
            return sub;
        }

        Vector_<std::optional<Date_>> InferNsMaturitiesLocal(const Vector_<XvaTrade_>& trades, const Vector_<NettingSetGrouping_>& groupings) {
            Vector_<std::optional<Date_>> out(groupings.size());
            for (size_t g = 0; g < groupings.size(); ++g) {
                const Date_ m = InferNettingSetFinalMaturity(trades, groupings[g].tradeIndices_);
                if (m.IsValid())
                    out[g] = m;
            }
            return out;
        }

        Vector_<String_> ExtractTradeIdsLocal(const Vector_<XvaTrade_>& trades) {
            Vector_<String_> ids;
            ids.reserve(trades.size());
            for (const auto& t : trades)
                ids.push_back(t.tradeId_);
            return ids;
        }

        size_t ComputeSubChunkSize(size_t userChunk, size_t nObs, size_t nTrades) {
            const size_t bpp = std::max<size_t>(1, nObs * std::max<size_t>(1, nTrades)) * sizeof(double);
            const size_t cap = std::max<size_t>(64, ((4U * 1024U * 1024U) / bpp) & ~size_t(63));
            return std::min(userChunk, cap);
        }

        struct SlvDiagAccum_ {
            Vector_<> sumDf_;
            Vector_<> sumVar_;
        };
        Matrix_<> BuildConditionalRateLower(const Matrix_<>& rateCorr, const Vector_<>& rhoV) {
            const size_t n = rhoV.size();
            Matrix_<> condCorr(static_cast<int>(n), static_cast<int>(n), 0.0);
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j < n; ++j)
                    condCorr(static_cast<int>(i), static_cast<int>(j)) = rateCorr(static_cast<int>(i), static_cast<int>(j)) - rhoV[i] * rhoV[j];
            return CholeskyPsd(condCorr);
        }
    } // namespace

    // -------------------- GsrSlvPathEngine_ --------------------

    GsrSlvPathEngine_::GsrSlvPathEngine_(const GSRSLVEnhancedModelData_& model,
                                         const Vector_<Date_>& requiredDates,
                                         const XvaSimulationSettings_& settings,
                                         PaymentBoundary_ boundary)
        : model_(model), kernel_(*model.gaussian_), evaluationDate_(*kernel_.EvaluationDate()), settings_(settings),
          numFactors_(kernel_.NumFactors()) {
        model_.Validate();
        REQUIRE(settings_.nPaths_ > 0 && settings_.chunkSize_ > 0, "InvalidGsrSlvPathEngine: nPaths and chunkSize must be positive");
        simDates_ = BuildRequiredDateTimeline(kernel_, evaluationDate_, requiredDates);
        simTimes_.Resize(simDates_.size());
        for (size_t i = 0; i < simDates_.size(); ++i)
            simTimes_[i] = (simDates_[i] - evaluationDate_) / DAYS_PER_YEAR;
        stepGrid_ = BuildSlvSubStepGrid(simTimes_, model_.leverage_.times_, model_.maxStep_);
        simDateStepIdx_.Resize(simTimes_.size());
        for (size_t i = 0; i < simTimes_.size(); ++i)
            simDateStepIdx_[i] = static_cast<size_t>(std::lower_bound(stepGrid_.begin(), stepGrid_.end(), simTimes_[i] - 1e-12) - stepGrid_.begin());

        rateCorr_ = model_.gaussian_->vol_->correlations_;
        rhoV_ = model_.varianceCorrelations_.empty() ? Vector_<>(numFactors_, 0.0) : model_.varianceCorrelations_;
        condRateLower_ = BuildConditionalRateLower(rateCorr_, rhoV_);

        steps_.Resize(stepGrid_.size() > 1 ? stepGrid_.size() - 1 : 0);
        for (size_t k = 0; k < steps_.size(); ++k) {
            const double t0 = stepGrid_[k], t1 = stepGrid_[k + 1];
            steps_[k] = {t0, t1 - t0, std::sqrt(t1 - t0), kernel_.InitialLogDiscount(t0) - kernel_.InitialLogDiscount(t1),
                         kernel_.FactorVolatilities(t0), kernel_.ShortRateLoadings(t0)};
        }

        identity_.modelDigest_ = ComputeSlvModelDigest(model_, kernel_);
        identity_.numeraireCcy_ = kernel_.Currency();
        identity_.simGrid_ = simDates_;
        identity_.rngSignature_ = CanonicalRsgTagLocal(settings_);
        identity_.pathOffset_ = settings_.pathOffset_;
        identity_.pathCount_ = settings_.nPaths_;
        identity_.boundary_ = boundary;
    }

    Matrix_<> GsrSlvPathEngine_::BaseStateVariance(double from, double to) const {
        return SubMat(kernel_.GaussianVariance(to), kernel_.GaussianVariance(from));
    }

    double GsrSlvPathEngine_::Time(const Date_& date) const {
        REQUIRE(date >= evaluationDate_, "InvalidGsrSlvDate: date precedes evaluation date");
        return (date - evaluationDate_) / DAYS_PER_YEAR;
    }

    size_t GsrSlvPathEngine_::DateIndex(const Date_& date) const {
        const auto it = std::lower_bound(simDates_.begin(), simDates_.end(), date);
        REQUIRE(it != simDates_.end() && *it == date, "InvalidGsrSlvDate: date not present on simulation timeline");
        return static_cast<size_t>(it - simDates_.begin());
    }

    double GsrSlvPathEngine_::ProjectionScale(const Date_& start, const Date_& end, const String_& tenor) const {
        if (tenor.empty() || String::Equivalent(tenor, "OIS"))
            return 1.0;
        const double tS = Time(start), tE = Time(end);
        const double lp = kernel_.InitialLogProjection(tS, tenor) - kernel_.InitialLogProjection(tE, tenor);
        const double ld = kernel_.InitialLogDiscount(tS) - kernel_.InitialLogDiscount(tE);
        return std::exp(lp - ld);
    }

    double GsrSlvPathEngine_::EvaluateSlvBond(double initLogRatio, const Vector_<>& loading, const double* stateX, const double* symCovY) {
        const size_t n = loading.size();
        double lin = 0.0, quad = 0.0;
        size_t idx = 0;
        for (size_t i = 0; i < n; ++i) {
            lin += loading[i] * stateX[i];
            quad += loading[i] * loading[i] * symCovY[idx++];
            for (size_t j = i + 1; j < n; ++j)
                quad += 2.0 * loading[i] * loading[j] * symCovY[idx++];
        }
        return std::exp(initLogRatio - lin - 0.5 * quad);
    }

    void GsrSlvPathEngine_::GenerateChunk(size_t localPathOffset, size_t chunkPaths, GsrSlvPathChunk_* chunk) const {
        const size_t nDates = simDates_.size();
        const size_t nF = numFactors_;
        const size_t symSz = (nF * (nF + 1)) / 2;
        chunk->Resize(settings_.pathOffset_ + localPathOffset, chunkPaths, nF, nDates);
        const size_t dim = SimDim();
        auto gen = dim > 0 ? CreateSlvBasisGenerator(settings_, dim, settings_.pathOffset_ + localPathOffset) : nullptr;
        const Matrix_<> driverLower = AAD::CovarianceFactor(model_.DriverCorrelation());
        Vector_<> draw(dim), x(nF), lev(nF), deltaM(nF);
        Matrix_<> y(static_cast<int>(nF), static_cast<int>(nF), 0.0);

        for (size_t p = 0; p < chunkPaths; ++p) {
            if (gen)
                gen->FillNormal(&draw);
            std::fill(x.begin(), x.end(), 0.0);
            y.Fill(0.0);
            double v = 1.0, latentV = 1.0, logN = 0.0;
            size_t nextOut = 0;
            const auto recordIfDue = [&](size_t stepIdx) {
                while (nextOut < nDates && simDateStepIdx_[nextOut] == stepIdx) {
                    const size_t dOff = p * nDates + nextOut;
                    std::copy(x.begin(), x.end(), chunk->states_.begin() + static_cast<ptrdiff_t>(dOff * nF));
                    PackSymMatrix(y, &chunk->covariances_[dOff * symSz]);
                    chunk->variances_[dOff] = v;
                    chunk->logNumeraires_[dOff] = logN;
                    ++nextOut;
                }
            };
            recordIfDue(0);
            for (size_t k = 0; k < steps_.size(); ++k) {
                const auto& st = steps_[k];
                double shift = 0.0, vBar = 1.0;
                ComputeStepLeverageVec(model_.leverage_, st.from_, st.h_, x, &shift, &lev);
                const double* z = &draw[k * (nF + 2)];
                AdvanceSlvStepIncrements(model_, condRateLower_, driverLower, rhoV_, st.dt_, st.sqrtDt_, z, &v, &latentV, &vBar, &deltaM);
                UpdateSlvXYL(rateCorr_, st.g_, st.h_, lev, st.bankBase_, st.dt_, shift, vBar, deltaM, z[nF + 1], &x, &y, &logN);
                recordIfDue(k + 1);
            }
        }
    }

    // -------------------- GsrBasisPathEngine_ --------------------

    GsrBasisPathEngine_::GsrBasisPathEngine_(const GSRBasisModelData_& model,
                                             const Vector_<Date_>& requiredDates,
                                             const XvaSimulationSettings_& settings,
                                             PaymentBoundary_ boundary)
        : kernel_(model), tenors_(model.tenors_), evaluationDate_(*kernel_.EvaluationDate()), settings_(settings) {
        REQUIRE(settings_.nPaths_ > 0 && settings_.chunkSize_ > 0, "InvalidGsrBasisPathEngine: nPaths and chunkSize must be positive");
        const auto& names = model.gaussian_->vol_->factorNames_;
        basisFactorIndices_.Resize(model.basisFactors_.size());
        for (size_t i = 0; i < model.basisFactors_.size(); ++i) {
            const auto it = std::find(names.begin(), names.end(), model.basisFactors_[i]);
            REQUIRE(it != names.end(), "InvalidGsrBasisPathEngine: unknown basis factor " + model.basisFactors_[i]);
            basisFactorIndices_[i] = static_cast<size_t>(it - names.begin());
        }
        simDates_ = BuildRequiredDateTimeline(kernel_, evaluationDate_, requiredDates);
        simTimes_.Resize(simDates_.size());
        for (size_t i = 0; i < simDates_.size(); ++i)
            simTimes_[i] = (simDates_[i] - evaluationDate_) / DAYS_PER_YEAR;
        corrLower_ = AAD::CovarianceFactor(kernel_.FactorCorrelations());
        const size_t nF = kernel_.NumFactors();
        steps_.Resize(simDates_.size());
        for (size_t i = 1; i < simDates_.size(); ++i) {
            const double from = simTimes_[i - 1], to = simTimes_[i], dt = to - from;
            Step_& st = steps_[i];
            st.loading_ = kernel_.GaussianBondLoading(from, to);
            st.stateVol_ = kernel_.FactorVolatilities(from);
            st.normals_.Resize(nF);
            for (size_t f = 0; f < nF; ++f) {
                st.stateVol_[f] *= std::sqrt(dt);
                st.normals_[f] = 0.5 * st.loading_[f] * st.stateVol_[f];
            }
            const double var = QuadMat(st.normals_, kernel_.FactorCorrelations());
            st.bridgeVol_ = var > 0.0 ? std::sqrt(var / 3.0) : 0.0;
            st.drift_ = kernel_.InitialLogDiscount(from) - kernel_.InitialLogDiscount(to) - DotVec(st.loading_, DiscountedStateMean(from)) +
                        0.5 * QuadMat(st.loading_, StateVariance(0.0, from)) + (2.0 / 3.0) * var;
            st.advances_ = true;
        }
        identity_.modelDigest_ = ComputeBasisModelDigest(model, kernel_);
        identity_.numeraireCcy_ = kernel_.Currency();
        identity_.simGrid_ = simDates_;
        identity_.rngSignature_ = CanonicalRsgTagLocal(settings_);
        identity_.pathOffset_ = settings_.pathOffset_;
        identity_.pathCount_ = settings_.nPaths_;
        identity_.boundary_ = boundary;
    }

    Vector_<> GsrBasisPathEngine_::DiscountedStateMean(double time) const {
        const size_t nF = kernel_.NumFactors();
        Vector_<> mean(nF, 0.0);
        if (time <= 0.0)
            return mean;
        const Vector_<> knots = kernel_.RateKnots(time);
        const Matrix_<>& corr = kernel_.FactorCorrelations();
        for (size_t k = 1; k < knots.size(); ++k) {
            const double a = knots[k - 1], b = knots[k], dt = b - a;
            const Vector_<> g = kernel_.FactorVolatilities(a);
            const Vector_<> h = kernel_.ShortRateLoadings(a);
            const Vector_<> bEnd = kernel_.GaussianBondLoading(b, time);
            Vector_<> avgLoad(nF);
            for (size_t j = 0; j < nF; ++j)
                avgLoad[j] = bEnd[j] + 0.5 * h[j] * dt;
            for (size_t i = 0; i < nF; ++i)
                for (size_t j = 0; j < nF; ++j)
                    mean[i] -= dt * g[i] * corr(static_cast<int>(i), static_cast<int>(j)) * g[j] * avgLoad[j];
        }
        return mean;
    }

    size_t GsrBasisPathEngine_::SimDim() const {
        size_t active = 0;
        for (size_t i = 1; i < steps_.size(); ++i)
            if (steps_[i].advances_)
                ++active;
        return active * (kernel_.NumFactors() + 1);
    }

    double GsrBasisPathEngine_::Time(const Date_& date) const {
        REQUIRE(date >= evaluationDate_, "InvalidGsrBasisDate: date precedes evaluation date");
        return (date - evaluationDate_) / DAYS_PER_YEAR;
    }

    size_t GsrBasisPathEngine_::DateIndex(const Date_& date) const {
        const auto it = std::lower_bound(simDates_.begin(), simDates_.end(), date);
        REQUIRE(it != simDates_.end() && *it == date, "InvalidGsrBasisDate: date not present on simulation timeline");
        return static_cast<size_t>(it - simDates_.begin());
    }

    double GsrBasisPathEngine_::ProjectionScale(const Date_& start, const Date_& end, const String_& tenor) const {
        if (tenor.empty() || String::Equivalent(tenor, "OIS"))
            return 1.0;
        const double tS = Time(start), tE = Time(end);
        const double lp = kernel_.InitialLogProjection(tS, tenor) - kernel_.InitialLogProjection(tE, tenor);
        const double ld = kernel_.InitialLogDiscount(tS) - kernel_.InitialLogDiscount(tE);
        return std::exp(lp - ld);
    }

    int GsrBasisPathEngine_::BasisFactorSlot(const String_& tenor) const {
        if (tenor.empty() || String::Equivalent(tenor, "OIS"))
            return -1;
        for (size_t i = 0; i < tenors_.size(); ++i)
            if (String::Equivalent(tenors_[i], tenor.c_str()))
                return static_cast<int>(basisFactorIndices_[i]);
        return -1;
    }

    Matrix_<> GsrBasisPathEngine_::StateVariance(double from, double to) const {
        return SubMat(kernel_.GaussianVariance(to), kernel_.GaussianVariance(from));
    }

    PreparedBond_ GsrBasisPathEngine_::PrepareBond(const Date_& obsDate, const Date_& maturity, int basisSlot) const {
        const double t0 = Time(obsDate), t1 = Time(maturity);
        REQUIRE(t1 >= t0, "InvalidGsrBasisBond: maturity precedes observation date");
        Vector_<> loading = kernel_.GaussianBondLoading(t0, t1);
        if (basisSlot >= 0)
            loading[static_cast<size_t>(basisSlot)] -= 1.0;
        const Vector_<> mean = DiscountedStateMean(t0);
        const Matrix_<> var = StateVariance(0.0, t0);
        const double intercept = kernel_.InitialLogDiscount(t1) - kernel_.InitialLogDiscount(t0) + DotVec(loading, mean) - 0.5 * QuadMat(loading, var);
        return {std::move(loading), intercept};
    }

    namespace {
        void ApplyCorrelatedLower(const Matrix_<>& lower, const double* zIn, Vector_<>* corrZ) {
            const size_t n = corrZ->size();
            for (size_t i = 0; i < n; ++i) {
                double c = 0.0;
                for (size_t j = 0; j <= i; ++j)
                    c += lower(static_cast<int>(i), static_cast<int>(j)) * zIn[j];
                (*corrZ)[i] = c;
            }
        }
    } // namespace

    void GsrBasisPathEngine_::GenerateChunk(size_t localPathOffset, size_t chunkPaths, GsrPathChunk_* chunk) const {
        const size_t nDates = simDates_.size();
        const size_t nF = kernel_.NumFactors();
        chunk->Resize(settings_.pathOffset_ + localPathOffset, chunkPaths, nF, nDates);
        const size_t dim = SimDim();
        auto gen = dim > 0 ? CreateSlvBasisGenerator(settings_, dim, settings_.pathOffset_ + localPathOffset) : nullptr;
        Vector_<> draw(dim), corrZ(nF), state(nF);
        for (size_t p = 0; p < chunkPaths; ++p) {
            if (gen)
                gen->FillNormal(&draw);
            std::fill(state.begin(), state.end(), 0.0);
            double logN = 0.0;
            size_t zOff = 0;
            std::fill_n(chunk->MutableState(p, 0), nF, 0.0);
            chunk->logNumeraires_[p * nDates] = 0.0;
            for (size_t s = 1; s < nDates; ++s) {
                const auto& st = steps_[s];
                if (st.advances_) {
                    ApplyCorrelatedLower(corrLower_, &draw[zOff], &corrZ);
                    double dLogN = st.drift_ + st.bridgeVol_ * draw[zOff + nF];
                    for (size_t i = 0; i < nF; ++i) {
                        dLogN += st.loading_[i] * state[i] + st.normals_[i] * corrZ[i];
                        state[i] += st.stateVol_[i] * corrZ[i];
                    }
                    logN += dLogN;
                    zOff += nF + 1;
                }
                std::copy(state.begin(), state.end(), chunk->MutableState(p, s));
                chunk->logNumeraires_[p * nDates + s] = logN;
            }
        }
    }

    // -------------------- Portfolio Evaluators --------------------

    namespace {
        struct PreparedSlvFixed_ {
            double amount_ = 0.0;
            SlvBondTerm_ payBond_;
        };

        struct PreparedSlvFloat_ {
            SlvBondTerm_ payBond_;
            SlvBondTerm_ bS_;
            SlvBondTerm_ bE_;
            double notional_ = 0.0;
            double rateAcc_ = 1.0;
            double payAcc_ = 1.0;
            double spread_ = 0.0;
            double scale_ = 1.0;
            double lagQuadCoeff_ = 0.0;
            double histVal_ = 0.0;
            size_t fixIdx_ = 0;
            bool isHist_ = false;
            bool isFixed_ = false;
            bool hasLag_ = false;
        };

        struct PreparedSlvTradeObs_ {
            Vector_<PreparedSlvFixed_> fixed_;
            Vector_<PreparedSlvFloat_> floats_;
            bool hasOther_ = false;
        };

        PreparedSlvFloat_ MakePreparedSlvFloat(const GsrSlvPathEngine_& eng, const Date_& obsDate, const FloatCouponSpec_& c) {
            PreparedSlvFloat_ out;
            out.payBond_ = MakeSlvBond(eng, obsDate, c.paymentDate_);
            out.notional_ = c.notional_;
            out.rateAcc_ = c.rateAccrual_;
            out.payAcc_ = c.payAccrual_;
            out.spread_ = c.spread_;
            if (c.historicalFixing_.has_value()) {
                out.isHist_ = true;
                out.histVal_ = *c.historicalFixing_;
                return out;
            }
            out.scale_ = eng.ProjectionScale(c.accrualStart_, c.accrualEnd_, c.projectionTenor_);
            if (c.fixingDate_ <= obsDate) {
                out.isFixed_ = true;
                out.fixIdx_ = eng.DateIndex(c.fixingDate_);
                out.bS_ = MakeSlvBond(eng, c.fixingDate_, c.accrualStart_);
                out.bE_ = MakeSlvBond(eng, c.fixingDate_, c.accrualEnd_);
                return out;
            }
            out.bS_ = MakeSlvBond(eng, obsDate, c.accrualStart_);
            out.bE_ = MakeSlvBond(eng, obsDate, c.accrualEnd_);
            if (c.paymentDate_ != c.accrualEnd_) {
                const double tObs = eng.Time(obsDate), tFix = eng.Time(c.fixingDate_), tE = eng.Time(c.accrualEnd_);
                const Vector_<> q = SubVec(eng.BondLoading(tFix, tE), eng.BondLoading(tFix, eng.Time(c.accrualStart_)));
                out.hasLag_ = true;
                out.lagQuadCoeff_ = BilinearMat(q, eng.BondLoading(tE, eng.Time(c.paymentDate_)), eng.BaseStateVariance(tObs, tFix));
            }
            return out;
        }

        Vector_<PreparedSlvTradeObs_> BuildSlvPlan(const GsrSlvPathEngine_& eng,
                                                   const Vector_<XvaTrade_>& trades,
                                                   const Vector_<Date_>& obsDates,
                                                   PaymentBoundary_ boundary) {
            const size_t nObs = obsDates.size(), nT = trades.size();
            Vector_<PreparedSlvTradeObs_> plan(nObs * nT);
            for (size_t o = 0; o < nObs; ++o) {
                const Date_& d = obsDates[o];
                for (size_t t = 0; t < nT; ++t) {
                    auto& cell = plan[o * nT + t];
                    cell.hasOther_ = !trades[t].fras_.empty() || !trades[t].oisCoupons_.empty();
                    for (const auto& fc : trades[t].fixedCoupons_)
                        if (IsLiveCoupon(fc.paymentDate_, d, boundary))
                            cell.fixed_.push_back({fc.amount_, MakeSlvBond(eng, d, fc.paymentDate_)});
                    for (const auto& fl : trades[t].floatCoupons_)
                        if (IsLiveCoupon(fl.paymentDate_, d, boundary))
                            cell.floats_.push_back(MakePreparedSlvFloat(eng, d, fl));
                }
            }
            return plan;
        }

        double EvalPreparedSlvFloat(const GsrSlvPathChunk_& chunk, size_t p, size_t obsSimIdx, const PreparedSlvFloat_& f) {
            const double* xObs = chunk.State(p, obsSimIdx);
            const double* yObs = chunk.Covariance(p, obsSimIdx);
            const double dfPay = GsrSlvPathEngine_::EvaluateSlvBond(f.payBond_.initLogRatio_, f.payBond_.loading_, xObs, yObs);
            if (f.isHist_)
                return f.notional_ * f.payAcc_ * (f.histVal_ + f.spread_) * dfPay;
            const size_t rIdx = f.isFixed_ ? f.fixIdx_ : obsSimIdx;
            const double* xR = chunk.State(p, rIdx);
            const double* yR = chunk.Covariance(p, rIdx);
            const double pS = GsrSlvPathEngine_::EvaluateSlvBond(f.bS_.initLogRatio_, f.bS_.loading_, xR, yR);
            const double pE = GsrSlvPathEngine_::EvaluateSlvBond(f.bE_.initLogRatio_, f.bE_.loading_, xR, yR);
            const double conv = f.hasLag_ ? std::exp(-std::max(0.0, chunk.Variance(p, obsSimIdx)) * f.lagQuadCoeff_) : 1.0;
            const double rate = (f.scale_ * conv * (pS / pE) - 1.0) / f.rateAcc_;
            return f.notional_ * f.payAcc_ * (rate + f.spread_) * dfPay;
        }

        double EvalPreparedSlvTrade(const GsrSlvPathEngine_& eng,
                                    const GsrSlvPathChunk_& chunk,
                                    size_t p,
                                    const Date_& obsDate,
                                    size_t obsSimIdx,
                                    const XvaTrade_& tr,
                                    const PreparedSlvTradeObs_& cell,
                                    PaymentBoundary_ boundary) {
            const double* xObs = chunk.State(p, obsSimIdx);
            const double* yObs = chunk.Covariance(p, obsSimIdx);
            double v = 0.0;
            for (const auto& fc : cell.fixed_)
                v += fc.amount_ * GsrSlvPathEngine_::EvaluateSlvBond(fc.payBond_.initLogRatio_, fc.payBond_.loading_, xObs, yObs);
            for (const auto& fl : cell.floats_)
                v += EvalPreparedSlvFloat(chunk, p, obsSimIdx, fl);
            if (cell.hasOther_) {
                for (const auto& fr : tr.fras_)
                    if (IsLiveCoupon(fr.paymentDate_, obsDate, boundary))
                        v += EvalSlvFraOne(eng, chunk, p, obsDate, obsSimIdx, fr);
                for (const auto& oi : tr.oisCoupons_)
                    if (IsLiveCoupon(oi.paymentDate_, obsDate, boundary))
                        v += EvalSlvOisOne(eng, chunk, p, obsDate, obsSimIdx, oi);
            }
            return v;
        }

        struct PreparedBasisFixed_ {
            double amount_ = 0.0;
            PreparedBond_ payBond_;
        };

        struct PreparedBasisFloat_ {
            PreparedBond_ payBond_;
            PreparedBond_ bS_;
            PreparedBond_ bE_;
            double notional_ = 0.0;
            double rateAcc_ = 1.0;
            double payAcc_ = 1.0;
            double spread_ = 0.0;
            double scaleConv_ = 1.0;
            double histVal_ = 0.0;
            size_t fixIdx_ = 0;
            bool isHist_ = false;
            bool isFixed_ = false;
        };

        struct PreparedBasisTradeObs_ {
            Vector_<PreparedBasisFixed_> fixed_;
            Vector_<PreparedBasisFloat_> floats_;
            bool hasOther_ = false;
        };

        PreparedBasisFloat_ MakePreparedBasisFloat(const GsrBasisPathEngine_& eng, const Date_& obsDate, const FloatCouponSpec_& c) {
            PreparedBasisFloat_ out;
            out.payBond_ = eng.PrepareBond(obsDate, c.paymentDate_, -1);
            out.notional_ = c.notional_;
            out.rateAcc_ = c.rateAccrual_;
            out.payAcc_ = c.payAccrual_;
            out.spread_ = c.spread_;
            if (c.historicalFixing_.has_value()) {
                out.isHist_ = true;
                out.histVal_ = *c.historicalFixing_;
                return out;
            }
            const double scale = eng.ProjectionScale(c.accrualStart_, c.accrualEnd_, c.projectionTenor_);
            const int bSlot = eng.BasisFactorSlot(c.projectionTenor_);
            if (c.fixingDate_ <= obsDate) {
                out.isFixed_ = true;
                out.fixIdx_ = eng.DateIndex(c.fixingDate_);
                out.bS_ = eng.PrepareBond(c.fixingDate_, c.accrualStart_, bSlot);
                out.bE_ = eng.PrepareBond(c.fixingDate_, c.accrualEnd_, -1);
                out.scaleConv_ = scale;
                return out;
            }
            out.bS_ = eng.PrepareBond(obsDate, c.accrualStart_, bSlot);
            out.bE_ = eng.PrepareBond(obsDate, c.accrualEnd_, -1);
            double conv = 1.0;
            if (c.paymentDate_ != c.accrualEnd_) {
                const double tObs = eng.Time(obsDate), tFix = eng.Time(c.fixingDate_), tE = eng.Time(c.accrualEnd_);
                Vector_<> q = SubVec(eng.BondLoading(tFix, tE), eng.BondLoading(tFix, eng.Time(c.accrualStart_)));
                if (bSlot >= 0)
                    q[static_cast<size_t>(bSlot)] += 1.0;
                conv = std::exp(-BilinearMat(q, eng.BondLoading(tE, eng.Time(c.paymentDate_)), eng.StateVariance(tObs, tFix)));
            }
            out.scaleConv_ = scale * conv;
            return out;
        }

        Vector_<PreparedBasisTradeObs_> BuildBasisPlan(const GsrBasisPathEngine_& eng,
                                                       const Vector_<XvaTrade_>& trades,
                                                       const Vector_<Date_>& obsDates,
                                                       PaymentBoundary_ boundary) {
            const size_t nObs = obsDates.size(), nT = trades.size();
            Vector_<PreparedBasisTradeObs_> plan(nObs * nT);
            for (size_t o = 0; o < nObs; ++o) {
                const Date_& d = obsDates[o];
                for (size_t t = 0; t < nT; ++t) {
                    auto& cell = plan[o * nT + t];
                    cell.hasOther_ = !trades[t].fras_.empty() || !trades[t].oisCoupons_.empty();
                    for (const auto& fc : trades[t].fixedCoupons_)
                        if (IsLiveCoupon(fc.paymentDate_, d, boundary))
                            cell.fixed_.push_back({fc.amount_, eng.PrepareBond(d, fc.paymentDate_, -1)});
                    for (const auto& fl : trades[t].floatCoupons_)
                        if (IsLiveCoupon(fl.paymentDate_, d, boundary))
                            cell.floats_.push_back(MakePreparedBasisFloat(eng, d, fl));
                }
            }
            return plan;
        }

        double EvalPreparedBasisFloat(const GsrPathChunk_& chunk, size_t p, size_t obsSimIdx, const PreparedBasisFloat_& fl) {
            const double dfPay = GsrPathEngine_::EvaluateBond(fl.payBond_, chunk.State(p, obsSimIdx));
            if (fl.isHist_)
                return fl.notional_ * fl.payAcc_ * (fl.histVal_ + fl.spread_) * dfPay;
            const double* xR = chunk.State(p, fl.isFixed_ ? fl.fixIdx_ : obsSimIdx);
            const double rate =
                (fl.scaleConv_ * (GsrPathEngine_::EvaluateBond(fl.bS_, xR) / GsrPathEngine_::EvaluateBond(fl.bE_, xR)) - 1.0) / fl.rateAcc_;
            return fl.notional_ * fl.payAcc_ * (rate + fl.spread_) * dfPay;
        }

        double EvalPreparedBasisTrade(const GsrBasisPathEngine_& eng,
                                      const GsrPathChunk_& chunk,
                                      size_t p,
                                      const Date_& obsDate,
                                      size_t obsSimIdx,
                                      const XvaTrade_& tr,
                                      const PreparedBasisTradeObs_& cell,
                                      PaymentBoundary_ boundary) {
            const double* xObs = chunk.State(p, obsSimIdx);
            double v = 0.0;
            for (const auto& fc : cell.fixed_)
                v += fc.amount_ * GsrPathEngine_::EvaluateBond(fc.payBond_, xObs);
            for (const auto& fl : cell.floats_)
                v += EvalPreparedBasisFloat(chunk, p, obsSimIdx, fl);
            if (cell.hasOther_) {
                for (const auto& fr : tr.fras_)
                    if (IsLiveCoupon(fr.paymentDate_, obsDate, boundary))
                        v += EvalBasisFraOne(eng, chunk, p, obsDate, obsSimIdx, fr);
                for (const auto& oi : tr.oisCoupons_)
                    if (IsLiveCoupon(oi.paymentDate_, obsDate, boundary))
                        v += EvalBasisOisOne(eng, chunk, p, obsDate, obsSimIdx, oi);
            }
            return v;
        }

        void FillSlvChunkMtm(const GsrSlvPathEngine_& eng,
                             const GsrSlvPathChunk_& chunk,
                             const Vector_<XvaTrade_>& trades,
                             const Vector_<PreparedSlvTradeObs_>& plan,
                             const Vector_<Date_>& obsDates,
                             const Vector_<size_t>& obsIdx,
                             PaymentBoundary_ boundary,
                             Vector_<>* mtmBuf) {
            const size_t nObs = obsDates.size(), nT = trades.size();
            mtmBuf->Resize(chunk.pathCount_ * nObs * nT);
            for (size_t p = 0; p < chunk.pathCount_; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    for (size_t t = 0; t < nT; ++t)
                        (*mtmBuf)[(p * nObs + o) * nT + t] =
                            EvalPreparedSlvTrade(eng, chunk, p, obsDates[o], obsIdx[o], trades[t], plan[o * nT + t], boundary);
        }

        void FillBasisChunkMtm(const GsrBasisPathEngine_& eng,
                               const GsrPathChunk_& chunk,
                               const Vector_<XvaTrade_>& trades,
                               const Vector_<PreparedBasisTradeObs_>& plan,
                               const Vector_<Date_>& obsDates,
                               const Vector_<size_t>& obsIdx,
                               PaymentBoundary_ boundary,
                               Vector_<>* mtmBuf) {
            const size_t nObs = obsDates.size(), nT = trades.size();
            mtmBuf->Resize(chunk.pathCount_ * nObs * nT);
            for (size_t p = 0; p < chunk.pathCount_; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    for (size_t t = 0; t < nT; ++t)
                        (*mtmBuf)[(p * nObs + o) * nT + t] =
                            EvalPreparedBasisTrade(eng, chunk, p, obsDates[o], obsIdx[o], trades[t], plan[o * nT + t], boundary);
        }

        void FinalizeSlvDiagnostics(const GsrSlvPathEngine_& eng,
                                    const Vector_<Date_>& obsDates,
                                    const std::vector<SlvDiagAccum_>& parts,
                                    size_t nPaths,
                                    GsrSlvXvaDiagnostics_* out) {
            if (out == nullptr)
                return;
            const size_t nObs = obsDates.size();
            const double invN = 1.0 / static_cast<double>(nPaths);
            out->observationDates_ = obsDates;
            out->meanDiscountFactor_ = Vector_<>(nObs, 0.0);
            out->initialDiscountFactor_.Resize(nObs);
            out->meanVariance_ = Vector_<>(nObs, 0.0);
            out->maxNumeraireMartingaleError_ = 0.0;
            for (const auto& pt : parts)
                for (size_t o = 0; o < nObs; ++o) {
                    out->meanDiscountFactor_[o] += pt.sumDf_[o];
                    out->meanVariance_[o] += pt.sumVar_[o];
                }
            for (size_t o = 0; o < nObs; ++o) {
                out->meanDiscountFactor_[o] *= invN;
                out->meanVariance_[o] *= invN;
                out->initialDiscountFactor_[o] = eng.InitialDiscount(obsDates[o]);
                out->maxNumeraireMartingaleError_ =
                    std::max(out->maxNumeraireMartingaleError_, std::abs(out->meanDiscountFactor_[o] - out->initialDiscountFactor_[o]));
            }
        }
        struct SlvRunCtx_ {
            const GsrSlvPathEngine_& engine_;
            const Vector_<XvaTrade_>& trades_;
            const XvaEvaluationConfig_& config_;
            const Vector_<size_t>& obsIdx_;
            const Vector_<PreparedSlvTradeObs_>& expPlan_;
            const Vector_<PreparedSlvTradeObs_>* mgnPlan_ = nullptr;
            std::optional<PaymentBoundary_> distMargin_;
            const Vector_<const Vector_<>*>& noFx_;
            const PathwiseCreditWeights_* pathwiseWeights_ = nullptr;
            size_t nInt_ = 0;
        };

        void ExtractSlvDiscAndDiag(const GsrSlvPathChunk_& chunk,
                                   const Vector_<size_t>& obsIdx,
                                   Vector_<>* discBuf,
                                   SlvDiagAccum_* diag) {
            const size_t cnt = chunk.pathCount_, nObs = obsIdx.size();
            discBuf->Resize(cnt * nObs);
            for (size_t p = 0; p < cnt; ++p)
                for (size_t o = 0; o < nObs; ++o) {
                    (*discBuf)[p * nObs + o] = chunk.LogNumeraire(p, obsIdx[o]);
                    diag->sumVar_[o] += chunk.Variance(p, obsIdx[o]);
                }
            BatchNegExp(discBuf->data(), discBuf->data(), cnt * nObs);
            for (size_t p = 0; p < cnt; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    diag->sumDf_[o] += (*discBuf)[p * nObs + o];
        }

        void RunSlvSubChunk(const SlvRunCtx_& ctx,
                            size_t pStart,
                            size_t cnt,
                            GsrSlvPathChunk_* chunk,
                            Vector_<>* mtmBuf,
                            Vector_<>* mgnBuf,
                            Vector_<>* discBuf,
                            SlvDiagAccum_* diag,
                            StreamingXvaAggregator_* part) {
            const auto& obsDates = ctx.config_.clockGrid_.observationDates_;
            ctx.engine_.GenerateChunk(pStart, cnt, chunk);
            ExtractSlvDiscAndDiag(*chunk, ctx.obsIdx_, discBuf, diag);
            FillSlvChunkMtm(ctx.engine_, *chunk, ctx.trades_, ctx.expPlan_, obsDates, ctx.obsIdx_, ctx.config_.paymentBoundary_, mtmBuf);
            if (ctx.distMargin_.has_value())
                FillSlvChunkMtm(ctx.engine_, *chunk, ctx.trades_, *ctx.mgnPlan_, obsDates, ctx.obsIdx_, *ctx.distMargin_, mgnBuf);
            std::optional<PathwiseCreditWeights_> subPw;
            if (ctx.pathwiseWeights_ != nullptr)
                subPw = SlicePathwiseWeights(*ctx.pathwiseWeights_, pStart, cnt, ctx.nInt_);
            part->ConsumeChunk(cnt, ctx.trades_.size(), *mtmBuf, ctx.distMargin_.has_value() ? *mgnBuf : *mtmBuf, *discBuf, ctx.noFx_, nullptr,
                               nullptr, nullptr, nullptr, subPw.has_value() ? &(*subPw) : nullptr);
        }

        struct BasisRunCtx_ {
            const GsrBasisPathEngine_& engine_;
            const Vector_<XvaTrade_>& trades_;
            const XvaEvaluationConfig_& config_;
            const Vector_<size_t>& obsIdx_;
            const Vector_<PreparedBasisTradeObs_>& expPlan_;
            const Vector_<PreparedBasisTradeObs_>* mgnPlan_ = nullptr;
            std::optional<PaymentBoundary_> distMargin_;
            const Vector_<const Vector_<>*>& noFx_;
            const PathwiseCreditWeights_* pathwiseWeights_ = nullptr;
            size_t nInt_ = 0;
        };

        void RunBasisSubChunk(const BasisRunCtx_& ctx,
                              size_t pStart,
                              size_t cnt,
                              GsrPathChunk_* chunk,
                              Vector_<>* mtmBuf,
                              Vector_<>* mgnBuf,
                              Vector_<>* discBuf,
                              StreamingXvaAggregator_* part) {
            const auto& obsDates = ctx.config_.clockGrid_.observationDates_;
            const size_t nObs = obsDates.size();
            ctx.engine_.GenerateChunk(pStart, cnt, chunk);
            discBuf->Resize(cnt * nObs);
            for (size_t p = 0; p < cnt; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    (*discBuf)[p * nObs + o] = chunk->LogNumeraire(p, ctx.obsIdx_[o]);
            BatchNegExp(discBuf->data(), discBuf->data(), cnt * nObs);
            FillBasisChunkMtm(ctx.engine_, *chunk, ctx.trades_, ctx.expPlan_, obsDates, ctx.obsIdx_, ctx.config_.paymentBoundary_, mtmBuf);
            if (ctx.distMargin_.has_value())
                FillBasisChunkMtm(ctx.engine_, *chunk, ctx.trades_, *ctx.mgnPlan_, obsDates, ctx.obsIdx_, *ctx.distMargin_, mgnBuf);
            std::optional<PathwiseCreditWeights_> subPw;
            if (ctx.pathwiseWeights_ != nullptr)
                subPw = SlicePathwiseWeights(*ctx.pathwiseWeights_, pStart, cnt, ctx.nInt_);
            part->ConsumeChunk(cnt, ctx.trades_.size(), *mtmBuf, ctx.distMargin_.has_value() ? *mgnBuf : *mtmBuf, *discBuf, ctx.noFx_, nullptr,
                               nullptr, nullptr, nullptr, subPw.has_value() ? &(*subPw) : nullptr);
        }

        void MergePartialAggregators(const std::vector<std::unique_ptr<StreamingXvaAggregator_>>& partials,
                                     const std::vector<size_t>& offsets,
                                     StreamingXvaAggregator_* master) {
            for (size_t t = 0; t < partials.size(); ++t)
                if (partials[t])
                    master->MergeFrom(*partials[t], offsets[t]);
        }
        void ExecuteSlvTasks(const SlvRunCtx_& ctx,
                             const Vector_<NettingSetGrouping_>& groupings,
                             const Vector_<std::optional<Date_>>& nsMats,
                             size_t nPaths,
                             size_t subChunk,
                             size_t taskPaths,
                             std::vector<std::unique_ptr<StreamingXvaAggregator_>>* partials,
                             std::vector<size_t>* taskOffsets,
                             std::vector<SlvDiagAccum_>* diagParts) {
            const size_t nTasks = partials->size();
            const auto runRange = [&](size_t begin, size_t end) {
                GsrSlvPathChunk_ chunk;
                Vector_<> mtmBuf, mgnBuf, discBuf;
                for (size_t t = begin; t < end; ++t) {
                    const size_t tStart = t * taskPaths;
                    if (tStart >= nPaths)
                        continue;
                    const size_t tCount = std::min(taskPaths, nPaths - tStart);
                    (*taskOffsets)[t] = tStart;
                    auto part = std::make_unique<StreamingXvaAggregator_>(ctx.config_, groupings, tCount, ctx.trades_.size(), nsMats, nPaths);
                    for (size_t off = 0; off < tCount; off += subChunk)
                        RunSlvSubChunk(ctx, tStart + off, std::min(subChunk, tCount - off), &chunk, &mtmBuf, &mgnBuf, &discBuf, &(*diagParts)[t],
                                       part.get());
                    (*partials)[t] = std::move(part);
                }
            };
            if (ShouldUseXvaParallel(nTasks))
                ThreadPool_::GetInstance()->ParallelFor(nTasks, runRange, 1U);
            else
                runRange(0, nTasks);
        }

        void ExecuteBasisTasks(const BasisRunCtx_& ctx,
                               const Vector_<NettingSetGrouping_>& groupings,
                               const Vector_<std::optional<Date_>>& nsMats,
                               size_t nPaths,
                               size_t subChunk,
                               size_t taskPaths,
                               std::vector<std::unique_ptr<StreamingXvaAggregator_>>* partials,
                               std::vector<size_t>* taskOffsets) {
            const size_t nTasks = partials->size();
            const auto runRange = [&](size_t begin, size_t end) {
                GsrPathChunk_ chunk;
                Vector_<> mtmBuf, mgnBuf, discBuf;
                for (size_t t = begin; t < end; ++t) {
                    const size_t tStart = t * taskPaths;
                    if (tStart >= nPaths)
                        continue;
                    const size_t tCount = std::min(taskPaths, nPaths - tStart);
                    (*taskOffsets)[t] = tStart;
                    auto part = std::make_unique<StreamingXvaAggregator_>(ctx.config_, groupings, tCount, ctx.trades_.size(), nsMats, nPaths);
                    for (size_t off = 0; off < tCount; off += subChunk)
                        RunBasisSubChunk(ctx, tStart + off, std::min(subChunk, tCount - off), &chunk, &mtmBuf, &mgnBuf, &discBuf, part.get());
                    (*partials)[t] = std::move(part);
                }
            };
            if (ShouldUseXvaParallel(nTasks))
                ThreadPool_::GetInstance()->ParallelFor(nTasks, runRange, 1U);
            else
                runRange(0, nTasks);
        }
    } // namespace

    PortfolioXvaResult_ EvaluateGsrSlvPortfolioXva(const GSRSLVEnhancedModelData_& model,
                                                   const Vector_<XvaTrade_>& trades,
                                                   const XvaEvaluationConfig_& config,
                                                   GsrSlvXvaDiagnostics_* diagnostics,
                                                   const PathwiseCreditWeights_* pathwiseWeights) {
        config.Validate();
        const auto& obsDates = config.clockGrid_.observationDates_;
        const size_t nPaths = config.simulation_.nPaths_, nObs = obsDates.size();
        const size_t nInt = config.clockGrid_.defaultGrid_.size() > 1 ? config.clockGrid_.defaultGrid_.size() - 1 : 0;
        if (pathwiseWeights != nullptr)
            pathwiseWeights->Validate(nPaths, nInt);
        const GsrSlvPathEngine_ engine(model, CollectRequiredSimulationDates(trades, obsDates, config.clockGrid_.valuationDate_), config.simulation_,
                                       config.paymentBoundary_);
        const auto groupings = BuildNettingSetGroupings(trades);
        const auto nsMats = InferNsMaturitiesLocal(trades, groupings);
        Vector_<size_t> obsIdx(nObs);
        for (size_t o = 0; o < nObs; ++o)
            obsIdx[o] = engine.DateIndex(obsDates[o]);
        const Vector_<const Vector_<>*> noFx(groupings.size(), nullptr);
        const auto distMargin = ResolveDistinctMarginBoundaryLocal(config);
        const auto expPlan = BuildSlvPlan(engine, trades, obsDates, config.paymentBoundary_);
        const auto mgnPlan = distMargin.has_value() ? BuildSlvPlan(engine, trades, obsDates, *distMargin) : Vector_<PreparedSlvTradeObs_>();
        const SlvRunCtx_ ctx{engine, trades, config, obsIdx, expPlan, distMargin.has_value() ? &mgnPlan : nullptr, distMargin, noFx, pathwiseWeights,
                             nInt};

        const size_t subChunk = ComputeSubChunkSize(config.simulation_.chunkSize_, nObs, trades.size());
        const size_t nTasks = std::max<size_t>(1, std::min<size_t>(ThreadPool_::GetInstance()->NumThreads() * 2, std::max<size_t>(1, nPaths / 128)));
        const size_t taskPaths = (nPaths + nTasks - 1) / nTasks;
        std::vector<std::unique_ptr<StreamingXvaAggregator_>> partials(nTasks);
        std::vector<size_t> taskOffsets(nTasks, 0);
        std::vector<SlvDiagAccum_> diagParts(nTasks, {Vector_<>(nObs, 0.0), Vector_<>(nObs, 0.0)});
        ExecuteSlvTasks(ctx, groupings, nsMats, nPaths, subChunk, taskPaths, &partials, &taskOffsets, &diagParts);

        StreamingXvaAggregator_ master(config, groupings, nPaths, trades.size(), nsMats);
        MergePartialAggregators(partials, taskOffsets, &master);
        FinalizeSlvDiagnostics(engine, obsDates, diagParts, nPaths, diagnostics);
        return master.Finalize(engine.Identity(), ExtractTradeIdsLocal(trades));
    }

    PortfolioXvaResult_ EvaluateGsrBasisPortfolioXva(const GSRBasisModelData_& model,
                                                     const Vector_<XvaTrade_>& trades,
                                                     const XvaEvaluationConfig_& config,
                                                     const PathwiseCreditWeights_* pathwiseWeights) {
        config.Validate();
        const auto& obsDates = config.clockGrid_.observationDates_;
        const size_t nPaths = config.simulation_.nPaths_, nObs = obsDates.size();
        const size_t nInt = config.clockGrid_.defaultGrid_.size() > 1 ? config.clockGrid_.defaultGrid_.size() - 1 : 0;
        if (pathwiseWeights != nullptr)
            pathwiseWeights->Validate(nPaths, nInt);
        const GsrBasisPathEngine_ engine(model, CollectRequiredSimulationDates(trades, obsDates, config.clockGrid_.valuationDate_),
                                         config.simulation_, config.paymentBoundary_);
        const auto groupings = BuildNettingSetGroupings(trades);
        const auto nsMats = InferNsMaturitiesLocal(trades, groupings);
        Vector_<size_t> obsIdx(nObs);
        for (size_t o = 0; o < nObs; ++o)
            obsIdx[o] = engine.DateIndex(obsDates[o]);
        const Vector_<const Vector_<>*> noFx(groupings.size(), nullptr);
        const auto distMargin = ResolveDistinctMarginBoundaryLocal(config);
        const auto expPlan = BuildBasisPlan(engine, trades, obsDates, config.paymentBoundary_);
        const auto mgnPlan = distMargin.has_value() ? BuildBasisPlan(engine, trades, obsDates, *distMargin) : Vector_<PreparedBasisTradeObs_>();
        const BasisRunCtx_ ctx{engine, trades, config, obsIdx, expPlan, distMargin.has_value() ? &mgnPlan : nullptr, distMargin, noFx,
                               pathwiseWeights, nInt};

        const size_t subChunk = ComputeSubChunkSize(config.simulation_.chunkSize_, nObs, trades.size());
        const size_t nTasks = std::max<size_t>(1, std::min<size_t>(ThreadPool_::GetInstance()->NumThreads() * 2, std::max<size_t>(1, nPaths / 128)));
        const size_t taskPaths = (nPaths + nTasks - 1) / nTasks;
        std::vector<std::unique_ptr<StreamingXvaAggregator_>> partials(nTasks);
        std::vector<size_t> taskOffsets(nTasks, 0);
        ExecuteBasisTasks(ctx, groupings, nsMats, nPaths, subChunk, taskPaths, &partials, &taskOffsets);

        StreamingXvaAggregator_ master(config, groupings, nPaths, trades.size(), nsMats);
        MergePartialAggregators(partials, taskOffsets, &master);
        return master.Finalize(engine.Identity(), ExtractTradeIdsLocal(trades));
    }
} // namespace Dal::Xva
