#include <dal/platform/platform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numeric>
#include <optional>
#include <type_traits>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/creditadvanced.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        using Rec_ = AAD::Jit::RecordNumber_;

        double ExpM1RatioLocal(double x) { return std::abs(x) < 1e-12 ? 1.0 : std::expm1(x) / x; }

        double NormCdfLocal(double x) { return 0.5 * std::erfc(-x * 0.70710678118654752440); }

        String_ LowerAsciiCred(const String_& s) {
            std::string out(s.begin(), s.end());
            for (char& ch : out)
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            return String_(out);
        }

        std::unique_ptr<Random_> CreateCredGenerator(const XvaSimulationSettings_& sim, int seedOffset, size_t dim, size_t absOffset) {
            const String_ rsg = LowerAsciiCred(sim.rsg_);
            const int seed = sim.seed_ + seedOffset;
            if (rsg == "mrg32" || rsg == "irn") {
                auto gen = New(RNGType_(rsg == "mrg32" ? "MRG32" : "IRN"), seed, dim, true);
                if (absOffset > 0)
                    gen->SkipNormalTo(absOffset);
                return gen;
            }
            if (rsg == "sobol")
                return NewSobol(static_cast<int>(dim), absOffset, true, false);
            if (rsg == "rqmc")
                return NewDigitallyShiftedSobol(static_cast<int>(dim), absOffset, static_cast<std::uint64_t>(seed), true, false);
            THROW("InvalidCirWwrSettings: unsupported rsg '" + sim.rsg_ + "'");
        }

        template <class T_> T_ CirAnalyticLogSurvivalT(const T_& y0, const T_& kappa, const T_& theta, const T_& xi, double t) {
            if (t <= 0.0)
                return T_(0.0);
            const T_ xi2 = xi * xi;
            const T_ h = Dal::sqrt(kappa * kappa + T_(2.0) * xi2);
            const T_ ht = h * T_(t);
            const T_ eht = Dal::exp(ht);
            const T_ denom = T_(2.0) * h + (kappa + h) * (eht - T_(1.0));
            const T_ b = T_(2.0) * (eht - T_(1.0)) / denom;
            const T_ logRatio = Dal::log(T_(2.0) * h) + T_(0.5 * t) * (kappa + h) - Dal::log(denom);
            const T_ logDet = -y0 * b;
            if constexpr (std::is_same_v<T_, Rec_>) {
                const T_ safeXi2 = AAD::Jit::Select(xi2 > Rec_(1e-14), xi2, Rec_(1.0));
                const T_ logA = (T_(2.0) * kappa * theta / safeXi2) * logRatio;
                const T_ detFallback = -theta * T_(t) - (y0 - theta) * (T_(1.0) - Dal::exp(-kappa * T_(t))) /
                                                            AAD::Jit::Select(kappa > Rec_(1e-10), kappa, Rec_(1.0));
                return AAD::Jit::Select(xi2 > Rec_(1e-14), logA + logDet, detFallback);
            } else {
                if (AAD::Value(xi2) > 1e-14)
                    return (T_(2.0) * kappa * theta / xi2) * logRatio + logDet;
                if (AAD::Value(kappa) > 1e-10)
                    return -theta * T_(t) - (y0 - theta) * (T_(1.0) - Dal::exp(-kappa * T_(t))) / kappa;
                return -y0 * T_(t);
            }
        }

        double AdvanceCirQeDouble(double y, double kappa, double theta, double xi, double dt, double z) {
            const double yPos = std::max(0.0, y);
            const double e = std::exp(-kappa * dt);
            const double m = theta + (yPos - theta) * e;
            if (xi <= 1e-15)
                return std::max(0.0, m);
            const double sw = dt * ExpM1RatioLocal(-kappa * dt);
            const double s2 = yPos * xi * xi * e * sw + 0.5 * theta * xi * xi * kappa * sw * sw;
            if (s2 <= 1e-30 || m <= 1e-15)
                return std::max(0.0, m);
            const double psi = s2 / (m * m);
            if (psi <= 1.5) {
                const double invPsi = 2.0 / psi;
                const double b2 = invPsi - 1.0 + std::sqrt(invPsi) * std::sqrt(std::max(0.0, invPsi - 1.0));
                const double term = std::sqrt(std::max(0.0, b2)) + z;
                return (m / (1.0 + b2)) * term * term;
            }
            const double p = (psi - 1.0) / (psi + 1.0);
            const double u = NormCdfLocal(z);
            if (u <= p)
                return 0.0;
            const double beta = (1.0 - p) / m;
            return std::log(std::max(1.0, (1.0 - p) / std::max(1e-15, 1.0 - u))) / beta;
        }

        Number_ AdvanceCirQeTape(const Number_& y, const Number_& kappa, const Number_& theta, const Number_& xi, double dt, const Number_& z) {
            const Number_ yPos = Dal::max(y, Number_(0.0));
            const Number_ kdt = kappa * Number_(dt);
            const Number_ e = Dal::exp(-kdt);
            const Number_ m = theta + (yPos - theta) * e;
            const Number_ xi2 = xi * xi;
            const Number_ sw =
                AAD::Value(kappa) > 1e-10 ? Number_((Number_(1.0) - e) / kappa) : Number_(Number_(dt) * (Number_(1.0) - Number_(0.5) * kdt));
            const Number_ s2 = yPos * xi2 * e * sw + Number_(0.5) * theta * xi2 * kappa * sw * sw;
            if (AAD::Value(xi) <= 1e-15 || AAD::Value(s2) <= 1e-30 || AAD::Value(m) <= 1e-15)
                return Dal::max(m, Number_(0.0));
            const Number_ psi = s2 / (m * m);
            if (AAD::Value(psi) <= 1.5) {
                const Number_ invPsi = Number_(2.0) / psi;
                const Number_ b2 = invPsi - Number_(1.0) + Dal::sqrt(invPsi) * Dal::sqrt(Dal::max(invPsi - Number_(1.0), Number_(0.0)));
                const Number_ term = Dal::sqrt(Dal::max(b2, Number_(0.0))) + z;
                return (m / (Number_(1.0) + b2)) * term * term;
            }
            const Number_ p = (psi - Number_(1.0)) / (psi + Number_(1.0));
            const Number_ u = Dal::NCDF(z);
            if (AAD::Value(u) <= AAD::Value(p))
                return Number_(0.0);
            return Dal::log(Dal::max((Number_(1.0) - p) / Dal::max(Number_(1.0) - u, Number_(1e-15)), Number_(1.0))) / ((Number_(1.0) - p) / m);
        }

        Rec_ AdvanceCirQeRec(const Rec_& y, const Rec_& kappa, const Rec_& theta, const Rec_& xi, double dt, const Rec_& z) {
            const Rec_ zero(0.0), one(1.0);
            const Rec_ yPos = Dal::max(y, zero), kdt = kappa * Rec_(dt), e = Dal::exp(-kdt), m = theta + (yPos - theta) * e;
            const Rec_ safeK = AAD::Jit::Select(kappa > Rec_(1e-10), kappa, one);
            const Rec_ sw = AAD::Jit::Select(kappa > Rec_(1e-10), (one - e) / safeK, Rec_(dt) * (one - Rec_(0.5) * kdt));
            const Rec_ xi2 = xi * xi;
            const Rec_ s2 = yPos * xi2 * e * sw + Rec_(0.5) * theta * xi2 * kappa * sw * sw;
            const Rec_ psi = s2 / AAD::Jit::Select(m > Rec_(1e-15), m * m, one);
            const Rec_ invPsi = Rec_(2.0) / AAD::Jit::Select(psi > Rec_(1e-15), psi, one);
            const Rec_ b2 = invPsi - one + Dal::sqrt(Dal::max(invPsi, zero)) * Dal::sqrt(Dal::max(invPsi - one, zero));
            const Rec_ term = Dal::sqrt(Dal::max(b2, zero)) + z;
            const Rec_ vQuad = (m / (one + b2)) * term * term;
            const Rec_ p = (psi - one) / (psi + one), u = Dal::NCDF(z);
            const Rec_ beta = (one - p) / AAD::Jit::Select(m > Rec_(1e-15), m, one);
            const Rec_ vExp = AAD::Jit::Select(u <= p, zero,
                                               Dal::log(Dal::max((one - p) / Dal::max(one - u, Rec_(1e-15)), one)) /
                                                   AAD::Jit::Select(beta > Rec_(1e-15), beta, one));
            const auto deg = (xi <= Rec_(1e-15)) || (s2 <= Rec_(1e-30)) || (m <= Rec_(1e-15));
            return AAD::Jit::Select(deg, Dal::max(m, zero), AAD::Jit::Select(psi <= Rec_(1.5), vQuad, vExp));
        }

        template <class T_> T_ AdvanceCirQeActive(const T_& y, const T_& kappa, const T_& theta, const T_& xi, double dt, const T_& z) {
            if constexpr (std::is_same_v<T_, Rec_>)
                return AdvanceCirQeRec(y, kappa, theta, xi, dt, z);
            else
                return AdvanceCirQeTape(y, kappa, theta, xi, dt, z);
        }

        struct CirSubGrid_ {
            Vector_<double> times_;
            Vector_<size_t> defStepIdx_;
            Vector_<double> analyticPsiInt_; // Integral of deterministic shift psi(u) on [times_[k], times_[k+1]]
        };

        CirSubGrid_ BuildCirSubGrid(const Date_& valDate, const Vector_<Date_>& defaultGrid, const CirPlusPlusCreditSpec_& spec) {
            CirSubGrid_ g;
            Vector_<double> dTimes(defaultGrid.size());
            for (size_t i = 0; i < defaultGrid.size(); ++i)
                dTimes[i] = (defaultGrid[i] - valDate) / DAYS_PER_YEAR;
            g.times_.push_back(0.0);
            g.defStepIdx_.Resize(defaultGrid.size());
            g.defStepIdx_[0] = 0;
            for (size_t k = 1; k < dTimes.size(); ++k) {
                const double span = dTimes[k] - dTimes[k - 1];
                const size_t nDiv = std::max<size_t>(1, static_cast<size_t>(std::ceil(span / spec.maxStepYears_ - 1e-12)));
                for (size_t j = 1; j <= nDiv; ++j)
                    g.times_.push_back(j == nDiv ? dTimes[k] : dTimes[k - 1] + span * static_cast<double>(j) / static_cast<double>(nDiv));
                g.defStepIdx_[k] = g.times_.size() - 1;
            }
            const size_t nSteps = g.times_.size() > 1 ? g.times_.size() - 1 : 0;
            g.analyticPsiInt_.Resize(nSteps);
            auto targetCumLogS = [&](double t) {
                const Date_ d = valDate.AddDays(static_cast<int>(std::llround(t * DAYS_PER_YEAR)));
                return -std::log(std::max(1e-300, spec.targetSurvival_.Survival(d)));
            };
            double prevTarget = 0.0, prevCir = 0.0;
            for (size_t k = 0; k < nSteps; ++k) {
                const double curTarget = targetCumLogS(g.times_[k + 1]);
                const double curCir = -std::log(std::max(1e-300, CirAnalyticSurvival(spec.y0_, spec.kappa_, spec.theta_, spec.xi_, g.times_[k + 1])));
                g.analyticPsiInt_[k] = (curTarget - prevTarget) - (curCir - prevCir);
                prevTarget = curTarget;
                prevCir = curCir;
            }
            return g;
        }

        double ComputeMarketProxyNormal(const GsrPathEngine_& eng,
                                        const GsrPathChunk_& chunk,
                                        size_t p,
                                        double t0,
                                        double t1,
                                        const Vector_<>& rhoMkt) {
            const auto& simT = eng.SimTimes();
            const auto it0 = std::lower_bound(simT.begin(), simT.end(), t0 - 1e-12);
            const auto it1 = std::lower_bound(simT.begin(), simT.end(), t1 - 1e-12);
            const size_t i0 = static_cast<size_t>(std::min<ptrdiff_t>(it0 - simT.begin(), static_cast<ptrdiff_t>(simT.size() - 1)));
            const size_t i1 = static_cast<size_t>(std::min<ptrdiff_t>(it1 - simT.begin(), static_cast<ptrdiff_t>(simT.size() - 1)));
            if (i1 <= i0)
                return 0.0;
            const auto cov = eng.StateVariance(simT[i0], simT[i1]);
            const double* x0 = chunk.State(p, i0);
            const double* x1 = chunk.State(p, i1);
            double zProj = 0.0;
            for (size_t f = 0; f < rhoMkt.size() && f < eng.NumFactors(); ++f) {
                const double sd = std::sqrt(std::max(0.0, cov(static_cast<int>(f), static_cast<int>(f))));
                if (sd > 1e-14)
                    zProj += rhoMkt[f] * ((x1[f] - x0[f]) / sd);
            }
            return zProj;
        }

        double ComputeOrthogonalScale(const Vector_<>& rhoMkt, const Matrix_<>& factorCorr) {
            double quad = 0.0;
            for (size_t i = 0; i < rhoMkt.size(); ++i)
                for (size_t j = 0; j < rhoMkt.size(); ++j)
                    quad += rhoMkt[i] * factorCorr(static_cast<int>(i), static_cast<int>(j)) * rhoMkt[j];
            REQUIRE(quad <= 1.0 + 1e-10, "InvalidCirWwrSpec: marketCorrelations quadratic form exceeds 1");
            return std::sqrt(std::max(0.0, 1.0 - quad));
        }

        void CalibrateEmpiricalCirSurvival(size_t nPaths, size_t nGrid, const Vector_<>& targetSurv, Vector_<>* rawSurv) {
            for (size_t g = 1; g < nGrid; ++g) {
                double emp = 0.0;
                for (size_t p = 0; p < nPaths; ++p)
                    emp += (*rawSurv)[p * nGrid + g];
                emp /= static_cast<double>(nPaths);
                const double scale = emp > 1e-15 ? (targetSurv[g] / emp) : 1.0;
                for (size_t p = 0; p < nPaths; ++p)
                    (*rawSurv)[p * nGrid + g] = std::min((*rawSurv)[p * nGrid + g - 1], (*rawSurv)[p * nGrid + g] * scale);
            }
        }

        void FinalizeCirPartyOutputs(size_t nPaths,
                                     size_t nGrid,
                                     const Vector_<>& rawSurv,
                                     const Vector_<>& targetSurv,
                                     Vector_<>* intervalProbs,
                                     Vector_<>* meanSurv,
                                     double* maxErr) {
            const size_t nInt = nGrid - 1;
            meanSurv->Resize(nGrid);
            intervalProbs->Resize(nPaths * nInt);
            *maxErr = 0.0;
            for (size_t g = 0; g < nGrid; ++g) {
                double sMean = 0.0;
                for (size_t p = 0; p < nPaths; ++p)
                    sMean += rawSurv[p * nGrid + g];
                (*meanSurv)[g] = sMean / static_cast<double>(nPaths);
                *maxErr = std::max(*maxErr, std::abs((*meanSurv)[g] - targetSurv[g]));
            }
            for (size_t p = 0; p < nPaths; ++p)
                for (size_t k = 0; k < nInt; ++k)
                    (*intervalProbs)[p * nInt + k] = std::max(0.0, rawSurv[p * nGrid + k] - rawSurv[p * nGrid + k + 1]);
        }

        void SimulateOneCirPath(const GsrPathEngine_& engine,
                                const GsrPathChunk_& fullChunk,
                                const CirSubGrid_& grid,
                                const CirPlusPlusCreditSpec_& spec,
                                double orthScale,
                                const Vector_<>& draw,
                                size_t p,
                                size_t nGrid,
                                Vector_<>* rawSurv,
                                Vector_<>* hazSum) {
            const size_t nSteps = grid.times_.size() - 1;
            double y = spec.y0_, cumInt = 0.0;
            (*hazSum)[0] += y;
            size_t gIdx = 1;
            for (size_t k = 0; k < nSteps; ++k) {
                const double dt = grid.times_[k + 1] - grid.times_[k];
                const double zTot =
                    ComputeMarketProxyNormal(engine, fullChunk, p, grid.times_[k], grid.times_[k + 1], spec.marketCorrelations_) +
                    orthScale * draw[k];
                const double yNext = AdvanceCirQeDouble(y, spec.kappa_, spec.theta_, spec.xi_, dt, zTot);
                cumInt += std::max(0.0, 0.5 * (y + yNext) * dt + grid.analyticPsiInt_[k]);
                y = yNext;
                while (gIdx < nGrid && grid.defStepIdx_[gIdx] == k + 1) {
                    (*rawSurv)[p * nGrid + gIdx] = std::exp(-cumInt);
                    (*hazSum)[gIdx] += y;
                    ++gIdx;
                }
            }
        }

        void SimulateCirPartyWeights(const GsrPathEngine_& engine,
                                     const GsrPathChunk_& fullChunk,
                                     const Vector_<Date_>& defaultGrid,
                                     const CirPlusPlusCreditSpec_& spec,
                                     Vector_<>* intervalProbs,
                                     Vector_<>* meanSurv,
                                     Vector_<>* targetSurv,
                                     Vector_<>* meanHaz,
                                     double* maxErr) {
            const size_t nPaths = fullChunk.pathCount_, nGrid = defaultGrid.size();
            const auto grid = BuildCirSubGrid(engine.EvaluationDate(), defaultGrid, spec);
            const size_t nSteps = grid.times_.size() - 1;
            const double orthScale = ComputeOrthogonalScale(spec.marketCorrelations_, engine.FactorCorrelations());
            auto gen = nSteps > 0 ? CreateCredGenerator(engine.Settings(), spec.seedOffset_, nSteps, engine.Settings().pathOffset_) : nullptr;

            Vector_<> rawSurv(nPaths * nGrid, 1.0), hazSum(nGrid, 0.0), draw(nSteps);
            for (size_t p = 0; p < nPaths; ++p) {
                if (gen)
                    gen->FillNormal(&draw);
                SimulateOneCirPath(engine, fullChunk, grid, spec, orthScale, draw, p, nGrid, &rawSurv, &hazSum);
            }
            targetSurv->Resize(nGrid);
            meanHaz->Resize(nGrid);
            for (size_t g = 0; g < nGrid; ++g) {
                (*targetSurv)[g] = spec.targetSurvival_.Survival(defaultGrid[g]);
                (*meanHaz)[g] = hazSum[g] / static_cast<double>(nPaths);
            }
            if (spec.calibrateEmpiricalSurvival_)
                CalibrateEmpiricalCirSurvival(nPaths, nGrid, *targetSurv, &rawSurv);
            FinalizeCirPartyOutputs(nPaths, nGrid, rawSurv, *targetSurv, intervalProbs, meanSurv, maxErr);
        }

        void ExtractCirChunkDiscFactors(const GsrPathChunk_& chunk, const Vector_<size_t>& obsIdx, Vector_<>* discBuf) {
            const size_t cnt = chunk.pathCount_, nObs = obsIdx.size();
            discBuf->Resize(cnt * nObs);
            for (size_t p = 0; p < cnt; ++p)
                for (size_t o = 0; o < nObs; ++o)
                    (*discBuf)[p * nObs + o] = chunk.LogNumeraire(p, obsIdx[o]);
            BatchNegExp(discBuf->data(), discBuf->data(), cnt * nObs);
        }

        PathwiseCreditWeights_ SliceCirWeights(const PathwiseCreditWeights_& src, size_t off, size_t cnt, size_t nInt) {
            PathwiseCreditWeights_ sub;
            if (!src.counterpartyIntervalProb_.empty()) {
                sub.counterpartyIntervalProb_.Resize(cnt * nInt);
                std::copy_n(src.counterpartyIntervalProb_.begin() + static_cast<ptrdiff_t>(off * nInt), cnt * nInt,
                            sub.counterpartyIntervalProb_.begin());
            }
            if (!src.ownIntervalProb_.empty()) {
                sub.ownIntervalProb_.Resize(cnt * nInt);
                std::copy_n(src.ownIntervalProb_.begin() + static_cast<ptrdiff_t>(off * nInt), cnt * nInt, sub.ownIntervalProb_.begin());
            }
            return sub;
        }

        template <class ModelDataT_>
        PortfolioXvaResult_ EvaluateGsrPortfolioCirWwrImpl(const ModelDataT_& model,
                                                           const Vector_<XvaTrade_>& trades,
                                                           const XvaEvaluationConfig_& config,
                                                           const std::optional<CirPlusPlusCreditSpec_>& cptySpec,
                                                           const std::optional<CirPlusPlusCreditSpec_>& ownSpec,
                                                           CirPlusPlusWwrResult_* diagOut) {
            config.Validate();
            const auto& obsDates = config.clockGrid_.observationDates_;
            const GsrPathEngine_ engine(model, CollectRequiredSimulationDates(trades, obsDates, config.clockGrid_.valuationDate_),
                                        config.simulation_, config.paymentBoundary_);
            auto wwr = BuildCirPlusPlusWwrWeights(engine, config.clockGrid_.defaultGrid_, cptySpec, ownSpec);
            const auto groupings = BuildNettingSetGroupings(trades);
            Vector_<std::optional<Date_>> nsMats(groupings.size());
            for (size_t g = 0; g < groupings.size(); ++g)
                if (const Date_ m = InferNettingSetFinalMaturity(trades, groupings[g].tradeIndices_); m.IsValid())
                    nsMats[g] = m;
            const LinearRevaluator_ reval(engine, trades, obsDates, config.paymentBoundary_);
            StreamingXvaAggregator_ agg(config, groupings, config.simulation_.nPaths_, trades.size(), nsMats);
            Vector_<size_t> obsIdx(obsDates.size());
            for (size_t o = 0; o < obsDates.size(); ++o)
                obsIdx[o] = engine.DateIndex(obsDates[o]);

            const size_t nPaths = config.simulation_.nPaths_;
            const size_t nInt = config.clockGrid_.defaultGrid_.size() > 1 ? config.clockGrid_.defaultGrid_.size() - 1 : 0;
            const Vector_<const Vector_<>*> noFx(groupings.size(), nullptr);
            GsrPathChunk_ chunk;
            Vector_<> mtmBuf, discBuf;
            for (size_t off = 0; off < nPaths; off += config.simulation_.chunkSize_) {
                const size_t cnt = std::min(config.simulation_.chunkSize_, nPaths - off);
                engine.GenerateChunk(off, cnt, &chunk);
                ExtractCirChunkDiscFactors(chunk, obsIdx, &discBuf);
                reval.EvaluateChunk(chunk, &mtmBuf);
                const auto sub = SliceCirWeights(wwr.weights_, off, cnt, nInt);
                agg.ConsumeChunk(cnt, trades.size(), mtmBuf, mtmBuf, discBuf, noFx, nullptr, nullptr, nullptr, nullptr, &sub);
            }
            if (diagOut != nullptr)
                *diagOut = std::move(wwr);
            Vector_<String_> ids;
            ids.reserve(trades.size());
            for (const auto& t : trades)
                ids.push_back(t.tradeId_);
            return agg.Finalize(engine.Identity(), ids);
        }

        // -------------------- CIR++ Compiled JIT AAD Credit Risk --------------------

        struct CirRiskPartyCtx_ {
            bool active_ = false;
            String_ prefix_;
            CirPlusPlusCreditSpec_ spec_;
            CirSubGrid_ grid_;
            size_t nSteps_ = 0;
            size_t nHaz_ = 0;
            double signScale_ = -1.0;
        };

        template <class T_>
        T_ EvalCirPartyRiskPath(const CirRiskPartyCtx_& pc,
                                const Vector_<size_t>& coIdx,
                                double rhoInt,
                                const T_& y0,
                                const T_& kappa,
                                const T_& theta,
                                const T_& xi,
                                const T_& rhoMkt0,
                                const T_& rec,
                                const Vector_<T_>& hazRates,
                                const Vector_<double>& hazDt,
                                const T_* zMktArr,
                                const T_* zOrthArr,
                                const T_* discExpArr) {
            const T_ orth = Dal::sqrt(Dal::max(T_(1.0) - rhoMkt0 * rhoMkt0, T_(1e-12)));
            T_ y = y0;
            T_ cumInt(0.0);
            T_ prevSurv(1.0);
            T_ prevCirLog(0.0);
            T_ prevTargetLog(0.0);
            T_ cvaAcc(0.0);
            size_t gIdx = 1;
            const size_t nGrid = pc.grid_.defStepIdx_.size();
            for (size_t k = 0; k < pc.nSteps_; ++k) {
                const double dt = pc.grid_.times_[k + 1] - pc.grid_.times_[k];
                const T_ zTot = rhoMkt0 * zMktArr[k] + orth * zOrthArr[k];
                const T_ yNext = AdvanceCirQeActive(y, kappa, theta, xi, dt, zTot);
                const T_ curCirLog = -CirAnalyticLogSurvivalT(y0, kappa, theta, xi, pc.grid_.times_[k + 1]);
                const size_t hSlot = std::min(k, hazRates.size() - 1);
                const T_ curTargetLog = prevTargetLog + hazRates[hSlot] * T_(hazDt[k]);
                const T_ psiStep = (curTargetLog - prevTargetLog) - (curCirLog - prevCirLog);
                const T_ stepInt = Dal::max(T_(0.5 * dt) * (y + yNext) + psiStep, T_(0.0));
                cumInt += stepInt;
                y = yNext;
                prevCirLog = curCirLog;
                prevTargetLog = curTargetLog;
                while (gIdx < nGrid && pc.grid_.defStepIdx_[gIdx] == k + 1) {
                    const T_ curSurv = Dal::exp(-cumInt);
                    const T_ pDef = Dal::max(prevSurv - curSurv, T_(0.0));
                    const T_ avgExp = T_(1.0 - rhoInt) * discExpArr[coIdx[gIdx - 1]] + T_(rhoInt) * discExpArr[coIdx[gIdx]];
                    cvaAcc += T_(pc.signScale_) * (T_(1.0) - rec) * pDef * avgExp;
                    prevSurv = curSurv;
                    ++gIdx;
                }
            }
            return cvaAcc;
        }

        void BuildPortfolioDiscExposuresFromResult(const PortfolioXvaResult_& res,
                                                   size_t nPaths,
                                                   size_t nObs,
                                                   Vector_<double>* discPos,
                                                   Vector_<double>* discNeg) {
            REQUIRE(!res.retainedDiscountFactors_.empty(),
                    "InvalidCirRiskInput: PortfolioXvaResult must be evaluated with CubeRetentionPolicy_::NettingSetOnly or FullTradeCube");
            discPos->Resize(nPaths * nObs);
            discNeg->Resize(nPaths * nObs);
            std::fill(discPos->begin(), discPos->end(), 0.0);
            std::fill(discNeg->begin(), discNeg->end(), 0.0);
            for (const auto& ns : res.nettingSets_) {
                REQUIRE(ns.retainedNettingSetMtm_.size() == nPaths * nObs,
                        "InvalidCirRiskInput: missing retainedNettingSetMtm_ in PortfolioXvaResult");
                const bool hasColl = !ns.retainedCollateralBalance_.empty();
                for (size_t i = 0; i < nPaths * nObs; ++i) {
                    const double u = ns.retainedNettingSetMtm_[i] - (hasColl ? ns.retainedCollateralBalance_[i] : 0.0);
                    const double df = res.retainedDiscountFactors_[i];
                    (*discPos)[i] += df * std::max(u, 0.0);
                    (*discNeg)[i] += df * std::min(u, 0.0);
                }
            }
        }

        void CollectPartyRiskActiveParams(const CirRiskPartyCtx_& pc, Vector_<double>* pVals, Vector_<String_>* labels) {
            if (!pc.active_)
                return;
            const double r0 = pc.spec_.marketCorrelations_.empty() ? 0.0 : pc.spec_.marketCorrelations_[0];
            pVals->push_back(pc.spec_.y0_);
            labels->push_back(pc.prefix_ + ":y0");
            pVals->push_back(pc.spec_.kappa_);
            labels->push_back(pc.prefix_ + ":kappa");
            pVals->push_back(pc.spec_.theta_);
            labels->push_back(pc.prefix_ + ":theta");
            pVals->push_back(pc.spec_.xi_);
            labels->push_back(pc.prefix_ + ":xi");
            pVals->push_back(r0);
            labels->push_back(pc.prefix_ + ":rho_mkt0");
            pVals->push_back(pc.spec_.recoveryRate_);
            labels->push_back(pc.prefix_ + ":recovery");
            const auto& hr = pc.spec_.targetSurvival_.Hazards();
            for (size_t i = 0; i < hr.size(); ++i) {
                pVals->push_back(hr[i]);
                labels->push_back(pc.prefix_ + ":hazard:" + String_(std::to_string(i)));
            }
        }

        void BuildCirPartyNormals(const GsrPathEngine_& eng,
                                  const GsrPathChunk_& fullChunk,
                                  const CirRiskPartyCtx_& pc,
                                  Vector_<double>* allZMkt,
                                  Vector_<double>* allZOrth) {
            const size_t nPaths = fullChunk.pathCount_, nSteps = pc.nSteps_;
            allZMkt->Resize(nPaths * nSteps);
            allZOrth->Resize(nPaths * nSteps);
            auto gen = nSteps > 0 ? CreateCredGenerator(eng.Settings(), pc.spec_.seedOffset_, nSteps, eng.Settings().pathOffset_) : nullptr;
            Vector_<double> draw(nSteps);
            const Vector_<> unitRho{1.0};
            for (size_t p = 0; p < nPaths; ++p) {
                if (gen)
                    gen->FillNormal(&draw);
                for (size_t k = 0; k < nSteps; ++k) {
                    (*allZMkt)[p * nSteps + k] = ComputeMarketProxyNormal(eng, fullChunk, p, pc.grid_.times_[k], pc.grid_.times_[k + 1], unitRho);
                    (*allZOrth)[p * nSteps + k] = draw[k];
                }
            }
        }

        template <class PackT_>
        void LoadCirPackInputs(size_t nAct,
                               size_t nSteps,
                               size_t nObs,
                               size_t p0,
                               size_t live,
                               const Vector_<double>& allZMkt,
                               const Vector_<double>& allZOrth,
                               const Vector_<double>& discExp,
                               std::vector<PackT_>* sp) {
            for (size_t k = 0; k < nSteps; ++k) {
                (*sp)[nAct + k].fill(0.0);
                (*sp)[nAct + nSteps + k].fill(0.0);
                for (size_t l = 0; l < live; ++l) {
                    (*sp)[nAct + k][l] = allZMkt[(p0 + l) * nSteps + k];
                    (*sp)[nAct + nSteps + k][l] = allZOrth[(p0 + l) * nSteps + k];
                }
            }
            for (size_t o = 0; o < nObs; ++o) {
                (*sp)[nAct + 2 * nSteps + o].fill(0.0);
                for (size_t l = 0; l < live; ++l)
                    (*sp)[nAct + 2 * nSteps + o][l] = discExp[(p0 + l) * nObs + o];
            }
        }

        template <class PackT_>
        void RunCirJitPacks(const AAD::Jit::Kernel_& kernel,
                            const Vector_<double>& pVals,
                            const Vector_<double>& allZMkt,
                            const Vector_<double>& allZOrth,
                            const Vector_<double>& discExp,
                            size_t nPaths,
                            size_t nSteps,
                            size_t nObs,
                            double* sumV,
                            Vector_<double>* sumG) {
            constexpr size_t L = sizeof(PackT_) / sizeof(double);
            const size_t nAct = pVals.size();
            std::vector<PackT_> sp(kernel.workspacePacks_);
            for (size_t i = 0; i < nAct; ++i)
                sp[i].fill(pVals[i]);
            kernel.Prepare(sp.data());
            *sumV = 0.0;
            *sumG = Vector_<double>(nAct, 0.0);
            for (size_t p0 = 0; p0 < nPaths; p0 += L) {
                const size_t live = std::min(L, nPaths - p0);
                LoadCirPackInputs(nAct, nSteps, nObs, p0, live, allZMkt, allZOrth, discExp, &sp);
                kernel.Forward(sp.data());
                kernel.ClearSeeds(sp.data());
                for (size_t l = 0; l < live; ++l)
                    sp[kernel.outputSeeds_[0]][l] = 1.0;
                kernel.ClearAdjoints(sp.data());
                kernel.Reverse(sp.data());
                for (size_t l = 0; l < live; ++l) {
                    *sumV += sp[kernel.outputs_[0]][l];
                    for (size_t i = 0; i < nAct; ++i)
                        (*sumG)[i] += sp[kernel.primalPacks_ + i][l];
                }
            }
        }

        AAD::Jit::Kernel_ CompileCirRiskPartyKernel(const CirRiskPartyCtx_& pc,
                                                    const XvaEvaluationConfig_& cfg,
                                                    const Vector_<double>& pVals,
                                                    const Vector_<double>& hazDt) {
            const size_t nAct = pVals.size(), nSteps = pc.nSteps_, nObs = cfg.clockGrid_.observationDates_.size();
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            Vector_<Rec_> act(nAct), zMkt(nSteps), zOrth(nSteps), dExp(nObs);
            for (size_t i = 0; i < nAct; ++i)
                act[i] = scope.MarkInput(pVals[i]);
            for (size_t k = 0; k < nSteps; ++k)
                zMkt[k] = scope.MarkInputNoDiff(0.0);
            for (size_t k = 0; k < nSteps; ++k)
                zOrth[k] = scope.MarkInputNoDiff(0.0);
            for (size_t o = 0; o < nObs; ++o)
                dExp[o] = scope.MarkInputNoDiff(0.0);
            Vector_<Rec_> haz(act.begin() + 6, act.end());
            scope.MarkOutput(EvalCirPartyRiskPath(pc, cfg.clockGrid_.closeoutDateIndex_, cfg.integrationRightWeight_, act[0], act[1], act[2], act[3],
                                                  act[4], act[5], haz, hazDt, zMkt.data(), zOrth.data(), dExp.data()));
            return scope.CompileWide();
        }

        void RunCirRiskOnePartyTape(const CirRiskPartyCtx_& pc,
                                    const XvaEvaluationConfig_& cfg,
                                    const Vector_<double>& pVals,
                                    const Vector_<double>& hazDt,
                                    const Vector_<double>& allZMkt,
                                    const Vector_<double>& allZOrth,
                                    const Vector_<double>& discExp,
                                    size_t nPaths,
                                    double* sumV,
                                    Vector_<double>* sumG) {
            const size_t nAct = pVals.size(), nSteps = pc.nSteps_, nObs = cfg.clockGrid_.observationDates_.size();
            *sumV = 0.0;
            *sumG = Vector_<double>(nAct, 0.0);
            for (size_t p = 0; p < nPaths; ++p) {
                AAD::Clear(*AAD::Tape());
                AAD::NewRecording(*AAD::Tape());
                Vector_<AAD::Number_> act(nAct), zM(nSteps), zO(nSteps), dE(nObs);
                for (size_t i = 0; i < nAct; ++i) {
                    act[i] = AAD::Number_(pVals[i]);
                    AAD::PutOnTape(act[i]);
                }
                for (size_t k = 0; k < nSteps; ++k) {
                    zM[k] = AAD::Number_(allZMkt[p * nSteps + k]);
                    zO[k] = AAD::Number_(allZOrth[p * nSteps + k]);
                }
                for (size_t o = 0; o < nObs; ++o)
                    dE[o] = AAD::Number_(discExp[p * nObs + o]);
                Vector_<AAD::Number_> haz(act.begin() + 6, act.end());
                AAD::Number_ out = EvalCirPartyRiskPath(pc, cfg.clockGrid_.closeoutDateIndex_, cfg.integrationRightWeight_, act[0], act[1], act[2],
                                                        act[3], act[4], act[5], haz, hazDt, zM.data(), zO.data(), dE.data());
                AAD::Adjoint(out) = 1.0;
                AAD::PropagateToStart(*AAD::Tape());
                *sumV += AAD::Value(out);
                for (size_t i = 0; i < nAct; ++i)
                    (*sumG)[i] += AAD::Adjoint(act[i]);
            }
        }

        void WriteScaledPartySens(double sumV,
                                  const Vector_<double>& sumG,
                                  size_t nPaths,
                                  size_t paramBase,
                                  size_t totalParams,
                                  double* valOut,
                                  Vector_<double>* sensOut) {
            const double invN = 1.0 / static_cast<double>(nPaths);
            *valOut = sumV * invN;
            *sensOut = Vector_<double>(totalParams, 0.0);
            for (size_t i = 0; i < sumG.size(); ++i)
                (*sensOut)[paramBase + i] = sumG[i] * invN;
        }

        void RunCirRiskOnePartyJit(const GsrPathEngine_& eng,
                                   const GsrPathChunk_& fullChunk,
                                   const CirRiskPartyCtx_& pc,
                                   const XvaEvaluationConfig_& cfg,
                                   const Vector_<double>& discExp,
                                   size_t paramBase,
                                   size_t totalParams,
                                   double* valOut,
                                   Vector_<double>* sensOut,
                                   XvaAadDiagnostics_* diag) {
            const size_t nPaths = fullChunk.pathCount_, nObs = cfg.clockGrid_.observationDates_.size(), nSteps = pc.nSteps_;
            Vector_<double> hazDt(nSteps), pVals, allZMkt, allZOrth;
            for (size_t k = 0; k < nSteps; ++k)
                hazDt[k] = pc.grid_.times_[k + 1] - pc.grid_.times_[k];
            Vector_<String_> dummyLabels;
            CollectPartyRiskActiveParams(pc, &pVals, &dummyLabels);
            BuildCirPartyNormals(eng, fullChunk, pc, &allZMkt, &allZOrth);

            double sumV = 0.0;
            Vector_<double> sumG;
            if (AAD::Jit::Available() && AAD::CurrentEngine() == "JIT") {
                try {
                    const auto t0 = std::chrono::steady_clock::now();
                    const auto kernel = CompileCirRiskPartyKernel(pc, cfg, pVals, hazDt);
                    const double cSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                    if (kernel.lanes_ == 8)
                        RunCirJitPacks<AAD::Jit::Pack512_>(kernel, pVals, allZMkt, allZOrth, discExp, nPaths, nSteps, nObs, &sumV, &sumG);
                    else
                        RunCirJitPacks<AAD::Jit::Pack_>(kernel, pVals, allZMkt, allZOrth, discExp, nPaths, nSteps, nObs, &sumV, &sumG);
                    AAD::Jit::CountSweep(true);
                    AAD::Jit::RecordExecutionHit();
                    diag->usedCompiledJit_ = true;
                    diag->jitLanes_ = kernel.lanes_;
                    diag->jitCodeBytes_ += kernel.codeBytes_;
                    diag->jitCompileSeconds_ += cSec;
                    diag->aadEngine_ = AAD::CurrentEngine();
                    diag->jitSegments_ += 1;
                    WriteScaledPartySens(sumV, sumG, nPaths, paramBase, totalParams, valOut, sensOut);
                    return;
                } catch (const AAD::Jit::Unsupported_& e) {
                    diag->fallbackReason_ = e.reason_;
                }
            }
            RunCirRiskOnePartyTape(pc, cfg, pVals, hazDt, allZMkt, allZOrth, discExp, nPaths, &sumV, &sumG);
            WriteScaledPartySens(sumV, sumG, nPaths, paramBase, totalParams, valOut, sensOut);
            diag->aadEngine_ = AAD::CurrentEngine();
        }
    } // namespace

    // -------------------- Public Implementations --------------------

    void CirPlusPlusCreditSpec_::Validate() const {
        REQUIRE(recoveryRate_ >= 0.0 && recoveryRate_ <= 1.0, "InvalidCirWwrSpec: recoveryRate must lie in [0, 1]");
        REQUIRE(y0_ >= 0.0 && kappa_ >= 0.0 && theta_ >= 0.0 && xi_ >= 0.0, "InvalidCirWwrSpec: CIR parameters must be non-negative");
        REQUIRE(maxStepYears_ > 0.0, "InvalidCirWwrSpec: maxStepYears must be positive");
    }

    double CirAnalyticSurvival(double y0, double kappa, double theta, double xi, double t) {
        return std::exp(CirAnalyticLogSurvivalT<double>(y0, kappa, theta, xi, t));
    }

    CirPlusPlusWwrResult_ BuildCirPlusPlusWwrWeights(const GsrPathEngine_& engine,
                                                     const Vector_<Date_>& defaultGrid,
                                                     const std::optional<CirPlusPlusCreditSpec_>& counterpartySpec,
                                                     const std::optional<CirPlusPlusCreditSpec_>& ownSpec) {
        REQUIRE(defaultGrid.size() >= 2, "InvalidCirWwrGrid: defaultGrid must contain at least 2 dates");
        CirPlusPlusWwrResult_ res;
        res.defaultGrid_ = defaultGrid;
        GsrPathChunk_ fullChunk;
        engine.GenerateChunk(0, engine.Settings().nPaths_, &fullChunk);
        if (counterpartySpec.has_value()) {
            counterpartySpec->Validate();
            SimulateCirPartyWeights(engine, fullChunk, defaultGrid, *counterpartySpec, &res.weights_.counterpartyIntervalProb_,
                                    &res.meanCounterpartySurvival_, &res.targetCounterpartySurvival_, &res.meanCounterpartyHazard_,
                                    &res.maxCounterpartySurvivalError_);
        }
        if (ownSpec.has_value()) {
            ownSpec->Validate();
            SimulateCirPartyWeights(engine, fullChunk, defaultGrid, *ownSpec, &res.weights_.ownIntervalProb_, &res.meanOwnSurvival_,
                                    &res.targetOwnSurvival_, &res.meanOwnHazard_, &res.maxOwnSurvivalError_);
        }
        return res;
    }

    PortfolioXvaResult_ EvaluateGsrPortfolioCirWwrXva(const GSRModelData_& model,
                                                      const Vector_<XvaTrade_>& trades,
                                                      const XvaEvaluationConfig_& config,
                                                      const std::optional<CirPlusPlusCreditSpec_>& counterpartySpec,
                                                      const std::optional<CirPlusPlusCreditSpec_>& ownSpec,
                                                      CirPlusPlusWwrResult_* wwrDiagnostics) {
        return EvaluateGsrPortfolioCirWwrImpl(model, trades, config, counterpartySpec, ownSpec, wwrDiagnostics);
    }

    PortfolioXvaResult_ EvaluateGsrPortfolioCirWwrXva(const MultiFactorGSRModelData_& model,
                                                      const Vector_<XvaTrade_>& trades,
                                                      const XvaEvaluationConfig_& config,
                                                      const std::optional<CirPlusPlusCreditSpec_>& counterpartySpec,
                                                      const std::optional<CirPlusPlusCreditSpec_>& ownSpec,
                                                      CirPlusPlusWwrResult_* wwrDiagnostics) {
        return EvaluateGsrPortfolioCirWwrImpl(model, trades, config, counterpartySpec, ownSpec, wwrDiagnostics);
    }

    CirPlusPlusRiskResult_ EvaluateCirPlusPlusWwrCreditRisk(const GsrPathEngine_& engine,
                                                            const PortfolioXvaResult_& baseResultWithCube,
                                                            const XvaEvaluationConfig_& config,
                                                            const std::optional<CirPlusPlusCreditSpec_>& counterpartySpec,
                                                            const std::optional<CirPlusPlusCreditSpec_>& ownSpec) {
        config.Validate();
        const size_t nPaths = engine.Settings().nPaths_;
        const size_t nObs = config.clockGrid_.observationDates_.size();
        const double signScale = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;

        GsrPathChunk_ fullChunk;
        engine.GenerateChunk(0, nPaths, &fullChunk);
        Vector_<double> discPos, discNeg;
        BuildPortfolioDiscExposuresFromResult(baseResultWithCube, nPaths, nObs, &discPos, &discNeg);

        CirRiskPartyCtx_ cCtx, oCtx;
        if (counterpartySpec.has_value()) {
            counterpartySpec->Validate();
            cCtx = {true, "cpty", *counterpartySpec, BuildCirSubGrid(engine.EvaluationDate(), config.clockGrid_.defaultGrid_, *counterpartySpec), 0,
                    counterpartySpec->targetSurvival_.Hazards().size(), signScale};
            cCtx.nSteps_ = cCtx.grid_.times_.size() - 1;
        }
        if (ownSpec.has_value()) {
            ownSpec->Validate();
            oCtx = {true, "own", *ownSpec, BuildCirSubGrid(engine.EvaluationDate(), config.clockGrid_.defaultGrid_, *ownSpec), 0,
                    ownSpec->targetSurvival_.Hazards().size(), signScale};
            oCtx.nSteps_ = oCtx.grid_.times_.size() - 1;
        }

        Vector_<double> allPVals;
        CirPlusPlusRiskResult_ res;
        CollectPartyRiskActiveParams(cCtx, &allPVals, &res.parameterLabels_);
        const size_t ownBase = allPVals.size();
        CollectPartyRiskActiveParams(oCtx, &allPVals, &res.parameterLabels_);
        const size_t totalP = allPVals.size();
        res.cvaSensitivities_ = Vector_<>(totalP, 0.0);
        res.dvaSensitivities_ = Vector_<>(totalP, 0.0);
        if (cCtx.active_)
            RunCirRiskOnePartyJit(engine, fullChunk, cCtx, config, discPos, 0, totalP, &res.cva_, &res.cvaSensitivities_, &res.aadDiagnostics_);
        if (oCtx.active_)
            RunCirRiskOnePartyJit(engine, fullChunk, oCtx, config, discNeg, ownBase, totalP, &res.dva_, &res.dvaSensitivities_,
                                  &res.aadDiagnostics_);
        return res;
    }

    // -------------------- Correlated Common-Shock Bilateral Default --------------------

    void CorrelatedBilateralDefaultSpec_::Validate() const {
        REQUIRE(commonShockHazard_ >= 0.0, "InvalidCorrelatedBilateralSpec: commonShockHazard must be non-negative");
        REQUIRE(commonShockFraction_ >= 0.0 && commonShockFraction_ <= 1.0,
                "InvalidCorrelatedBilateralSpec: commonShockFraction must lie in [0, 1]");
    }

    CorrelatedBilateralProbs_ ComputeCorrelatedBilateralDefaultProbs(const SurvivalCurve_& counterparty,
                                                                     const SurvivalCurve_& own,
                                                                     const Vector_<Date_>& defaultGrid,
                                                                     const CorrelatedBilateralDefaultSpec_& spec) {
        spec.Validate();
        REQUIRE(defaultGrid.size() >= 2, "InvalidCorrelatedBilateralGrid: need at least 2 dates");
        const size_t nInt = defaultGrid.size() - 1;
        CorrelatedBilateralProbs_ out;
        out.counterpartyFirstProb_ = Vector_<>(nInt, 0.0);
        out.ownFirstProb_ = Vector_<>(nInt, 0.0);
        out.simultaneousProb_ = Vector_<>(nInt, 0.0);
        out.effectiveCvaProb_ = Vector_<>(nInt, 0.0);
        out.effectiveDvaProb_ = Vector_<>(nInt, 0.0);
        out.jointSurvival_ = Vector_<>(defaultGrid.size(), 1.0);

        double curJointSurv = 1.0;
        for (size_t k = 0; k < nInt; ++k) {
            const auto knots =
                CreditWeightsDetail::CollectSubIntervalKnots(defaultGrid[k], defaultGrid[k + 1], counterparty.PillarDates(), own.PillarDates());
            for (size_t s = 1; s < knots.size(); ++s) {
                const double dt = (knots[s] - knots[s - 1]) / DAYS_PER_YEAR;
                const double hC = counterparty.HazardRate(knots[s]);
                const double hB = own.HazardRate(knots[s]);
                const double hMin = std::min(hC, hB);
                const double hJoint = std::min(hMin, std::max(spec.commonShockHazard_, spec.commonShockFraction_ * hMin));
                const double hTot = hC + hB - hJoint;
                const double nextJointSurv = curJointSurv * std::exp(-hTot * dt);
                const double dJoint = curJointSurv - nextJointSurv;
                const double factor = hTot > 1e-14 ? (dJoint / hTot) : (curJointSurv * dt);
                out.counterpartyFirstProb_[k] += (hC - hJoint) * factor;
                out.ownFirstProb_[k] += (hB - hJoint) * factor;
                out.simultaneousProb_[k] += hJoint * factor;
                curJointSurv = nextJointSurv;
            }
            out.jointSurvival_[k + 1] = curJointSurv;
            double simC = 0.0, simB = 0.0;
            if (spec.simultaneousConvention_ == SimultaneousDefaultConvention_::Proportional) {
                simC = 0.5 * out.simultaneousProb_[k];
                simB = 0.5 * out.simultaneousProb_[k];
            } else if (spec.simultaneousConvention_ == SimultaneousDefaultConvention_::CounterpartyFirst) {
                simC = out.simultaneousProb_[k];
            } else if (spec.simultaneousConvention_ == SimultaneousDefaultConvention_::OwnFirst) {
                simB = out.simultaneousProb_[k];
            }
            out.effectiveCvaProb_[k] = out.counterpartyFirstProb_[k] + simC;
            out.effectiveDvaProb_[k] = out.ownFirstProb_[k] + simB;
        }
        return out;
    }

    CorrelatedBilateralXvaResult_ EvaluateCorrelatedBilateralXva(const PortfolioXvaResult_& baseResult,
                                                                 const XvaEvaluationConfig_& config,
                                                                 const CorrelatedBilateralDefaultSpec_& spec) {
        config.Validate();
        REQUIRE(config.counterpartyCredit_.has_value() && config.ownCredit_.has_value(),
                "InvalidCorrelatedBilateralXva: both counterpartyCredit_ and ownCredit_ are required");
        CorrelatedBilateralXvaResult_ out;
        out.probabilities_ = ComputeCorrelatedBilateralDefaultProbs(config.counterpartyCredit_->survivalCurve_, config.ownCredit_->survivalCurve_,
                                                                    config.clockGrid_.defaultGrid_, spec);
        const auto& co = config.clockGrid_.closeoutDateIndex_;
        const double rho = config.integrationRightWeight_;
        const double signScale = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;
        const double lgdC = 1.0 - config.counterpartyCredit_->recoveryRate_;
        const double lgdB = 1.0 - config.ownCredit_->recoveryRate_;
        for (size_t k = 0; k < out.probabilities_.effectiveCvaProb_.size(); ++k) {
            const double ee = (1.0 - rho) * baseResult.portfolioDiscountedEe_[co[k]] + rho * baseResult.portfolioDiscountedEe_[co[k + 1]];
            const double ene = (1.0 - rho) * baseResult.portfolioDiscountedEne_[co[k]] + rho * baseResult.portfolioDiscountedEne_[co[k + 1]];
            out.cva_ += signScale * lgdC * out.probabilities_.effectiveCvaProb_[k] * ee;
            out.dva_ += signScale * lgdB * out.probabilities_.effectiveDvaProb_[k] * ene;
            out.simultaneousCvaComponent_ +=
                signScale * lgdC * (out.probabilities_.effectiveCvaProb_[k] - out.probabilities_.counterpartyFirstProb_[k]) * ee;
            out.simultaneousDvaComponent_ +=
                signScale * lgdB * (out.probabilities_.effectiveDvaProb_[k] - out.probabilities_.ownFirstProb_[k]) * ene;
        }
        out.totalBilateralImpact_ =
            config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? (out.cva_ + out.dva_) : -(out.cva_ + out.dva_);
        return out;
    }

    // -------------------- ISDA Replacement-Cost Closeout --------------------

    namespace {
        void ComputeResidualCloseoutProfiles(const PortfolioXvaResult_& baseResult,
                                             const XvaEvaluationConfig_& config,
                                             const SurvivalCurve_* cC,
                                             const SurvivalCurve_* cB,
                                             double lgdC,
                                             double lgdB,
                                             Vector_<>* resOwnDva,
                                             Vector_<>* resCptyCva) {
            const auto& grid = config.clockGrid_.defaultGrid_;
            const auto& co = config.clockGrid_.closeoutDateIndex_;
            const double rho = config.integrationRightWeight_;
            const size_t nInt = grid.size() - 1;
            Vector_<> cumDva0(nInt + 1, 0.0), cumCva0(nInt + 1, 0.0);
            for (size_t k = nInt; k-- > 0;) {
                const double ee = (1.0 - rho) * baseResult.portfolioDiscountedEe_[co[k]] + rho * baseResult.portfolioDiscountedEe_[co[k + 1]];
                const double ene = (1.0 - rho) * baseResult.portfolioDiscountedEne_[co[k]] + rho * baseResult.portfolioDiscountedEne_[co[k + 1]];
                cumDva0[k] = cumDva0[k + 1] + (cB != nullptr ? lgdB * cB->DefaultProbability(grid[k], grid[k + 1]) * (-ene) : 0.0);
                cumCva0[k] = cumCva0[k + 1] + (cC != nullptr ? -lgdC * cC->DefaultProbability(grid[k], grid[k + 1]) * ee : 0.0);
            }
            for (size_t k = 0; k <= nInt; ++k) {
                const size_t o = co[k];
                const double df = std::max(1e-12, baseResult.meanDiscountFactors_[o]);
                const double sB = cB != nullptr ? std::max(1e-12, cB->Survival(grid[k])) : 1.0;
                const double sC = cC != nullptr ? std::max(1e-12, cC->Survival(grid[k])) : 1.0;
                (*resOwnDva)[o] = cumDva0[k] / (df * sB);
                (*resCptyCva)[o] = cumCva0[k] / (df * sC);
            }
        }

        double SumUncollAtIdx(const PortfolioXvaResult_& baseResult, size_t idx) {
            double uncoll = 0.0;
            for (const auto& ns : baseResult.nettingSets_)
                uncoll += ns.retainedNettingSetMtm_[idx] - (ns.retainedCollateralBalance_.empty() ? 0.0 : ns.retainedCollateralBalance_[idx]);
            return uncoll;
        }

        void ComputeReplacementDiscountedExposures(const PortfolioXvaResult_& baseResult,
                                                   const Vector_<>& resOwnDva,
                                                   const Vector_<>& resCptyCva,
                                                   Vector_<>* replDiscEe,
                                                   Vector_<>* replDiscEne) {
            const size_t nObs = baseResult.observationDates_.size();
            *replDiscEe = Vector_<>(nObs, 0.0);
            *replDiscEne = Vector_<>(nObs, 0.0);
            const bool hasCube = !baseResult.retainedDiscountFactors_.empty() && !baseResult.nettingSets_.empty() &&
                                 !baseResult.nettingSets_[0].retainedNettingSetMtm_.empty();
            if (!hasCube) {
                for (size_t o = 0; o < nObs; ++o) {
                    const double df = baseResult.meanDiscountFactors_[o];
                    (*replDiscEe)[o] = std::max(0.0, baseResult.portfolioDiscountedEe_[o] + df * resOwnDva[o]);
                    (*replDiscEne)[o] = std::min(0.0, baseResult.portfolioDiscountedEne_[o] + df * resCptyCva[o]);
                }
                return;
            }
            const size_t nPaths = baseResult.retainedDiscountFactors_.size() / nObs;
            const double invN = 1.0 / static_cast<double>(nPaths);
            for (size_t p = 0; p < nPaths; ++p)
                for (size_t o = 0; o < nObs; ++o) {
                    const size_t idx = p * nObs + o;
                    const double uncoll = SumUncollAtIdx(baseResult, idx);
                    const double df = baseResult.retainedDiscountFactors_[idx];
                    (*replDiscEe)[o] += invN * df * std::max(uncoll + resOwnDva[o], 0.0);
                    (*replDiscEne)[o] += invN * df * std::min(uncoll + resCptyCva[o], 0.0);
                }
        }

        double IntegrateReplacementParty(const Vector_<>& probs,
                                         double signScale,
                                         double lgd,
                                         const Vector_<size_t>& co,
                                         double rho,
                                         const Vector_<>& replDiscExp) {
            double total = 0.0;
            for (size_t k = 0; k < probs.size(); ++k)
                total += signScale * lgd * probs[k] * ((1.0 - rho) * replDiscExp[co[k]] + rho * replDiscExp[co[k + 1]]);
            return total;
        }
        void PopulateReplacementLegs(const PortfolioXvaResult_& baseResult,
                                     const XvaEvaluationConfig_& config,
                                     double signScale,
                                     ReplacementCloseoutResult_* out) {
            const auto& grid = config.clockGrid_.defaultGrid_;
            const SurvivalCurve_* cC = config.counterpartyCredit_.has_value() ? &config.counterpartyCredit_->survivalCurve_ : nullptr;
            const SurvivalCurve_* cB = config.ownCredit_.has_value() ? &config.ownCredit_->survivalCurve_ : nullptr;
            const double lgdC = config.counterpartyCredit_.has_value() ? (1.0 - config.counterpartyCredit_->recoveryRate_) : 0.0;
            const double lgdB = config.ownCredit_.has_value() ? (1.0 - config.ownCredit_->recoveryRate_) : 0.0;
            ComputeResidualCloseoutProfiles(baseResult, config, cC, cB, lgdC, lgdB, &out->residualOwnDvaProfile_, &out->residualCptyCvaProfile_);
            Vector_<> replDiscEe, replDiscEne;
            ComputeReplacementDiscountedExposures(baseResult, out->residualOwnDvaProfile_, out->residualCptyCvaProfile_, &replDiscEe, &replDiscEne);
            if (cC != nullptr)
                out->replacementCva_ = IntegrateReplacementParty(ComputeIntervalDefaultProbabilities(*cC, cB, grid, config.defaultWeightMode_),
                                                                 signScale, lgdC, config.clockGrid_.closeoutDateIndex_,
                                                                 config.integrationRightWeight_, replDiscEe);
            if (cB != nullptr)
                out->replacementDva_ = IntegrateReplacementParty(ComputeIntervalDefaultProbabilities(*cB, cC, grid, config.defaultWeightMode_),
                                                                 signScale, lgdB, config.clockGrid_.closeoutDateIndex_,
                                                                 config.integrationRightWeight_, replDiscEne);
        }
    } // namespace

    ReplacementCloseoutResult_ EvaluateReplacementCloseoutXva(const PortfolioXvaResult_& baseResult,
                                                              const XvaEvaluationConfig_& config,
                                                              CloseoutValuationMode_ mode) {
        config.Validate();
        const size_t nObs = baseResult.observationDates_.size();
        const double signScale = config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0;

        ReplacementCloseoutResult_ out;
        out.mode_ = mode;
        out.riskFreeCva_ = baseResult.totalCva_;
        out.riskFreeDva_ = baseResult.totalDva_;
        out.residualOwnDvaProfile_ = Vector_<>(nObs, 0.0);
        out.residualCptyCvaProfile_ = Vector_<>(nObs, 0.0);
        if (mode == CloseoutValuationMode_::RiskFreeCloseout || config.clockGrid_.defaultGrid_.size() < 2) {
            out.replacementCva_ = out.riskFreeCva_;
            out.replacementDva_ = out.riskFreeDva_;
            return out;
        }
        PopulateReplacementLegs(baseResult, config, signScale, &out);
        out.cvaCloseoutAdjustment_ = out.replacementCva_ - out.riskFreeCva_;
        out.dvaCloseoutAdjustment_ = out.replacementDva_ - out.riskFreeDva_;
        return out;
    }
} // namespace Dal::Xva
