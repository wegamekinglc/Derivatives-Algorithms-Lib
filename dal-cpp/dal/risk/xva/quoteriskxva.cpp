#include <dal/platform/platform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <map>
#include <optional>
#include <utility>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/curve/quoteriskmapping.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/matrix/covariance.hpp>
#include <dal/math/matrix/linearsolveaccuracy.hpp>
#include <dal/model/gsr.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/creditweights.hpp>
#include <dal/risk/xva/csaaad_internal.hpp>
#include <dal/risk/xva/gsractivemodel_internal.hpp>
#include <dal/risk/xva/quoteriskxva.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        using Dal::AAD::Adjoint;
        using Dal::AAD::Clear;
        using Dal::AAD::Mark;
        using Dal::AAD::NewRecording;
        using Dal::AAD::Number_;
        using Dal::AAD::PropagateMarkToStart;
        using Dal::AAD::PropagateToMark;
        using Dal::AAD::PropagateToStart;
        using Dal::AAD::PutOnTape;
        using Dal::AAD::RewindToMark;
        using Dal::AAD::Tape;
        using Dal::AAD::Value;
        using Rec_ = Dal::AAD::Jit::RecordNumber_;

        // C^2 convex quintic ramp on [-eps, eps]: f(x) = 2*eps*(u^3 - 0.5*u^4), u = (x + eps)/(2*eps).
        template <class T_> T_ SmoothC2PosPart(const T_& x, double eps) {
            if (eps <= 0.0)
                return Detail::SmoothPosPart<T_>(x, 0.0);
            const T_ u = (x + T_(eps)) / T_(2.0 * eps);
            const T_ u2 = u * u;
            const T_ poly = T_(eps) * u2 * u * (T_(2.0) - u);
            return Detail::SelectActive<T_>(x, T_(eps), true, x, Detail::SelectActive<T_>(x, T_(-eps), true, poly, T_(0.0)));
        }

        template <class T_> T_ SmoothC2NegPart(const T_& x, double eps) {
            const T_ negX = -x;
            return -SmoothC2PosPart<T_>(negX, eps);
        }

        // -------------------- Par Swap Curve Jacobian --------------------

        template <class T_> T_ InterpLogDfLinear(const Vector_<>& nodeTimes, const Vector_<T_>& logDfs, double t) {
            if (t <= nodeTimes.front())
                return logDfs.front();
            if (t >= nodeTimes.back()) {
                if (nodeTimes.size() < 2)
                    return logDfs.back();
                const size_t n = nodeTimes.size();
                const double dt = nodeTimes[n - 1] - nodeTimes[n - 2];
                const T_ slope = (logDfs[n - 1] - logDfs[n - 2]) / T_(dt);
                return logDfs[n - 1] + slope * T_(t - nodeTimes[n - 1]);
            }
            const auto it = std::upper_bound(nodeTimes.begin(), nodeTimes.end(), t);
            const size_t hi = static_cast<size_t>(it - nodeTimes.begin());
            const size_t lo = hi - 1;
            const double w = (t - nodeTimes[lo]) / (nodeTimes[hi] - nodeTimes[lo]);
            return T_(1.0 - w) * logDfs[lo] + T_(w) * logDfs[hi];
        }

        template <class T_>
        T_ EvalParInstrumentRate(const Date_& evalDate,
                                 const Vector_<>& nodeTimes,
                                 const Vector_<T_>& discLogDfs,
                                 const ParRateQuoteInstrument_& inst) {
            const Date_ sDate = inst.startDate_.IsValid() ? inst.startDate_ : evalDate;
            const double tStart = (sDate - evalDate) / DAYS_PER_YEAR;
            const double tMat = (inst.maturityDate_ - evalDate) / DAYS_PER_YEAR;
            const T_ pStart = Dal::exp(InterpLogDfLinear(nodeTimes, discLogDfs, tStart));
            const T_ pMat = Dal::exp(InterpLogDfLinear(nodeTimes, discLogDfs, tMat));
            if (!inst.isSwap_ || inst.paymentDates_.empty()) {
                const double alpha = !inst.accruals_.empty() ? inst.accruals_[0] : std::max(1e-8, tMat - tStart);
                return (pStart / pMat - T_(1.0)) / T_(alpha);
            }
            REQUIRE(inst.accruals_.size() == inst.paymentDates_.size(), "InvalidParRateInstrument: accruals/paymentDates size mismatch");
            T_ annuity(0.0);
            for (size_t k = 0; k < inst.paymentDates_.size(); ++k) {
                const double tk = (inst.paymentDates_[k] - evalDate) / DAYS_PER_YEAR;
                annuity += T_(inst.accruals_[k]) * Dal::exp(InterpLogDfLinear(nodeTimes, discLogDfs, tk));
            }
            return (pStart - pMat) / annuity;
        }

        int FindPivotRow(const Matrix_<>& aug, int col, int n, double* maxAbsOut) {
            int pivot = col;
            double maxAbs = std::abs(aug(col, col));
            for (int r = col + 1; r < n; ++r) {
                if (std::abs(aug(r, col)) > maxAbs) {
                    maxAbs = std::abs(aug(r, col));
                    pivot = r;
                }
            }
            *maxAbsOut = maxAbs;
            return pivot;
        }

        void EliminateColumn(Matrix_<>* aug, int col, int n) {
            const double diag = (*aug)(col, col);
            for (int j = 0; j < 2 * n; ++j)
                (*aug)(col, j) /= diag;
            for (int r = 0; r < n; ++r) {
                if (r == col || (*aug)(r, col) == 0.0)
                    continue;
                const double factor = (*aug)(r, col);
                for (int j = 0; j < 2 * n; ++j)
                    (*aug)(r, j) -= factor * (*aug)(col, j);
            }
        }

        Matrix_<> BuildAugmentedIdentity(const Matrix_<>& a, int n) {
            Matrix_<> aug(n, 2 * n, 0.0);
            for (int i = 0; i < n; ++i) {
                for (int j = 0; j < n; ++j)
                    aug(i, j) = a(i, j);
                aug(i, n + i) = 1.0;
            }
            return aug;
        }

        Matrix_<> ExtractRightSquare(const Matrix_<>& aug, int n) {
            Matrix_<> inv(n, n, 0.0);
            for (int i = 0; i < n; ++i)
                for (int j = 0; j < n; ++j)
                    inv(i, j) = aug(i, n + j);
            return inv;
        }

        bool InvertSquareMatrixGaussJordan(const Matrix_<>& a, Matrix_<>* invOut) {
            const int n = a.Rows();
            if (n == 0 || a.Cols() != n)
                return false;
            Matrix_<> aug = BuildAugmentedIdentity(a, n);
            for (int col = 0; col < n; ++col) {
                double maxAbs = 0.0;
                const int pivot = FindPivotRow(aug, col, n, &maxAbs);
                if (maxAbs < 1e-14)
                    return false;
                if (pivot != col)
                    for (int j = 0; j < 2 * n; ++j)
                        std::swap(aug(col, j), aug(pivot, j));
                EliminateColumn(&aug, col, n);
            }
            *invOut = ExtractRightSquare(aug, n);
            return true;
        }

        template <class PackT_>
        void EvalParCurveKernelTyped(const AAD::Jit::Kernel_& kernel,
                                     const Vector_<>& freeVals,
                                     size_t nInst,
                                     Vector_<>* parRates,
                                     Matrix_<>* jac) {
            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < freeVals.size(); ++i)
                space[i].fill(freeVals[i]);
            kernel.Prepare(space.data());
            kernel.Forward(space.data());
            parRates->Resize(nInst);
            *jac = Matrix_<>(static_cast<int>(nInst), static_cast<int>(freeVals.size()), 0.0);
            for (size_t m = 0; m < nInst; ++m) {
                (*parRates)[m] = space[kernel.outputs_[m]][0];
                kernel.ClearSeeds(space.data());
                space[kernel.outputSeeds_[m]][0] = 1.0;
                kernel.ClearAdjoints(space.data());
                kernel.Reverse(space.data());
                for (size_t j = 0; j < freeVals.size(); ++j)
                    (*jac)(static_cast<int>(m), static_cast<int>(j)) = space[kernel.primalPacks_ + j][0];
            }
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
        }

        bool StartsWithPrefix(const String_& s, const String_& prefix) {
            if (prefix.empty())
                return true;
            return s.size() >= prefix.size() && s.substr(0, prefix.size()) == prefix;
        }

        Vector_<> FilterSensByLabelPrefix(const Vector_<String_>& labels, const Vector_<>& sens, const String_& key) {
            Vector_<> out;
            for (size_t i = 0; i < labels.size() && i < sens.size(); ++i)
                if (StartsWithPrefix(labels[i], key))
                    out.push_back(sens[i]);
            return out;
        }

        Vector_<> ExtractDiscountLogDfGrad(const Vector_<String_>& labels,
                                           const Vector_<>& sens,
                                           const String_& prefix,
                                           size_t expectedCount) {
            if (sens.empty())
                return {};
            Vector_<> out = FilterSensByLabelPrefix(labels, sens, prefix + "logdf:OIS:");
            if (out.empty() && prefix.empty())
                out = FilterSensByLabelPrefix(labels, sens, "dom:logdf:OIS:");
            REQUIRE(out.size() == expectedCount, "InvalidQuoteRiskPullback: discount logdf sensitivity count mismatch");
            return out;
        }

        Vector_<> MultiplyTransposeRect(const Matrix_<>& dLogDfDPar, const Vector_<>& dValDLogDf) {
            const int nInst = dLogDfDPar.Cols();
            const int nKnots = dLogDfDPar.Rows();
            Vector_<> out(static_cast<size_t>(nInst), 0.0);
            for (int c = 0; c < nInst; ++c) {
                double s = 0.0;
                for (int r = 0; r < nKnots; ++r)
                    s += dValDLogDf[static_cast<size_t>(r)] * dLogDfDPar(r, c);
                out[static_cast<size_t>(c)] = s;
            }
            return out;
        }

        double SafeSensAt(const Vector_<>& v, size_t i) { return i < v.size() ? v[i] : 0.0; }

        void PopulateCdsQuoteRiskInto(const std::optional<CreditRiskResult_>& creditRisk, XvaQuoteRiskResult_* out) {
            if (!creditRisk.has_value())
                return;
            for (size_t i = 0; i < creditRisk->cvaCounterpartyCs01_.size(); ++i) {
                out->counterpartyCdsLabels_.push_back("cpty:cds:" + String_(std::to_string(i)));
                out->cvaCounterpartyCs01_.push_back(creditRisk->cvaCounterpartyCs01_[i]);
            }
            for (size_t i = 0; i < creditRisk->dvaOwnCs01_.size(); ++i) {
                out->ownCdsLabels_.push_back("own:cds:" + String_(std::to_string(i)));
                out->dvaOwnCs01_.push_back(creditRisk->dvaOwnCs01_[i]);
            }
        }

        void PopulateFxAndCdsQuoteRisk(const XvaMarketRiskResult_& mr,
                                       const std::optional<CreditRiskResult_>& creditRisk,
                                       const Vector_<std::pair<String_, double>>& fxSpots,
                                       XvaQuoteRiskResult_* out) {
            std::map<String_, double> spotByLbl(fxSpots.begin(), fxSpots.end());
            for (size_t i = 0; i < mr.parameterLabels_.size(); ++i) {
                const String_& lbl = mr.parameterLabels_[i];
                if (!StartsWithPrefix(lbl, "fx:") && !StartsWithPrefix(lbl, "csa_fx:"))
                    continue;
                if (lbl.find(":spot") != std::string::npos) {
                    const auto it = spotByLbl.find(lbl);
                    const double sc = it != spotByLbl.end() ? (0.01 * it->second) : 0.01;
                    out->fxSpotLabels_.push_back(lbl);
                    out->cvaFxDelta1Pct_.push_back(sc * SafeSensAt(mr.cvaSensitivities_, i));
                    out->totalXvaFxDelta1Pct_.push_back(sc * SafeSensAt(mr.totalXvaSensitivities_, i));
                } else if (lbl.find(":vol") != std::string::npos) {
                    out->fxVolLabels_.push_back(lbl);
                    out->cvaFxVega1VolPt_.push_back(0.01 * SafeSensAt(mr.cvaSensitivities_, i));
                    out->totalXvaFxVega1VolPt_.push_back(0.01 * SafeSensAt(mr.totalXvaSensitivities_, i));
                }
            }
            PopulateCdsQuoteRiskInto(creditRisk, out);
        }

        Vector_<> GatherCurveGradientByIndices(const Vector_<String_>& labels,
                                               const Vector_<>& sens,
                                               const String_& prefix,
                                               const Vector_<size_t>& explicitIdx,
                                               size_t expectedSize) {
            if (sens.empty())
                return {};
            if (!explicitIdx.empty()) {
                REQUIRE(explicitIdx.size() == expectedSize, "InvalidQuoteRiskPullback: explicit marketParamIndices size mismatch");
                Vector_<> grad(expectedSize);
                for (size_t i = 0; i < expectedSize; ++i) {
                    REQUIRE(explicitIdx[i] < sens.size(), "InvalidQuoteRiskPullback: marketParamIndices out of range");
                    grad[i] = sens[explicitIdx[i]];
                }
                return grad;
            }
            Vector_<> grad = FilterSensByLabelPrefix(labels, sens, prefix + "logdf:");
            if (grad.empty() && prefix.empty())
                grad = FilterSensByLabelPrefix(labels, sens, "dom:logdf:");
            REQUIRE(grad.size() == expectedSize, "InvalidQuoteRiskPullback: curve sensitivity count does not match provenance parameter axis");
            return grad;
        }

        // -------------------- 2nd-Order FoR Cross-Gamma via AAD::Jit::BuildTangentGraph --------------------

        template <class T_>
        Vector_<T_> ComputeActiveObsCreditW(const XvaEvaluationConfig_& cfg,
                                            const std::optional<Tape::SurvivalCurve_<T_>>& cC,
                                            const std::optional<Tape::SurvivalCurve_<T_>>& cO,
                                            const T_& cRec,
                                            const T_& oRec,
                                            bool isCva) {
            const size_t nObs = cfg.clockGrid_.observationDates_.size();
            Vector_<T_> w(nObs, T_(0.0));
            const auto& primary = isCva ? cC : cO;
            const auto& other = isCva ? cO : cC;
            if (!primary.has_value() || cfg.clockGrid_.defaultGrid_.size() < 2)
                return w;
            const auto probs = ComputeIntervalDefaultProbabilities<T_>(*primary, other ? &(*other) : nullptr, cfg.clockGrid_.defaultGrid_,
                                                                       cfg.defaultWeightMode_);
            const T_ lgd = T_(1.0) - (isCva ? cRec : oRec);
            const double rho = cfg.integrationRightWeight_;
            const auto& co = cfg.clockGrid_.closeoutDateIndex_;
            for (size_t k = 0; k < probs.size(); ++k) {
                const T_ term = lgd * probs[k];
                w[co[k]] += T_(1.0 - rho) * term;
                w[co[k + 1]] += T_(rho) * term;
            }
            return w;
        }

        void MarkCreditInputsRec(const XvaEvaluationConfig_& cfg,
                                 AAD::Jit::RecordScope_* scope,
                                 Vector_<>* paramVals,
                                 Vector_<String_>* labels,
                                 std::vector<size_t>* defaultTangentDirs,
                                 Vector_<Rec_>* cHaz,
                                 Rec_* cRec,
                                 Vector_<Rec_>* oHaz,
                                 Rec_* oRec) {
            auto addParty = [&](const std::optional<CreditPartyInput_>& party, const String_& pfx, Vector_<Rec_>* haz, Rec_* rec) {
                if (!party.has_value())
                    return;
                const auto& hv = party->survivalCurve_.Hazards();
                haz->Resize(hv.size());
                for (size_t i = 0; i < hv.size(); ++i) {
                    defaultTangentDirs->push_back(paramVals->size());
                    paramVals->push_back(hv[i]);
                    labels->push_back(pfx + ":hazard:" + String_(std::to_string(i)));
                    (*haz)[i] = scope->MarkInput(hv[i]);
                }
                paramVals->push_back(party->recoveryRate_);
                labels->push_back(pfx + ":recovery");
                *rec = scope->MarkInput(party->recoveryRate_);
            };
            addParty(cfg.counterpartyCredit_, "cpty", cHaz, cRec);
            addParty(cfg.ownCredit_, "own", oHaz, oRec);
        }

        struct SecondOrderChunkAcc_ {
            double primalSum_ = 0.0;
            Vector_<> gradSum_;
            Matrix_<> hessSum_;
        };

        template <class PackT_>
        bool RunTangentOutputBothSlices(const AAD::Jit::Kernel_& kernel,
                                        size_t outIdx,
                                        size_t nParams,
                                        size_t fullPacks,
                                        size_t remPaths,
                                        const std::vector<PackT_>& tile,
                                        const std::vector<PackT_>& tailTile,
                                        std::vector<PackT_>* space,
                                        double* sumOut,
                                        Vector_<>* adjOut) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nOut = kernel.outputs_.size();
            if (fullPacks > 0 &&
                !Detail::RunBatchSliceGeneric(kernel, outIdx, nParams, fullPacks, LANES, nOut, tile.data(), space, sumOut, adjOut))
                return false;
            if (remPaths > 0 &&
                !Detail::RunBatchSliceGeneric(kernel, outIdx, nParams, 1, remPaths, nOut, tailTile.data(), space, sumOut, adjOut))
                return false;
            return true;
        }

        template <class PackT_, class FillTileFn_>
        bool ExecuteTangentChunk(const AAD::Jit::Kernel_& kernel,
                                 const Vector_<>& paramVals,
                                 size_t dim,
                                 size_t nDirs,
                                 size_t pathStart,
                                 size_t pathCount,
                                 const FillTileFn_& fillTiles,
                                 SecondOrderChunkAcc_* acc) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t nParams = paramVals.size();
            acc->primalSum_ = 0.0;
            acc->gradSum_ = Vector_<>(nParams, 0.0);
            acc->hessSum_ = Matrix_<>(static_cast<int>(nDirs), static_cast<int>(nParams), 0.0);

            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < nParams; ++i)
                space[i].fill(paramVals[i]);
            kernel.Prepare(space.data());

            const size_t fullPacks = pathCount / LANES;
            const size_t remPaths = pathCount % LANES;
            std::vector<PackT_> tile(fullPacks * dim), tailTile(remPaths > 0 ? dim : 0);
            fillTiles(pathStart, fullPacks, remPaths, &tile, &tailTile);
            if (!RunTangentOutputBothSlices(kernel, 0, nParams, fullPacks, remPaths, tile, tailTile, &space, &acc->primalSum_, &acc->gradSum_))
                return false;
            Vector_<> rowAdj(nParams, 0.0);
            for (size_t d = 0; d < nDirs; ++d) {
                double tanSum = 0.0;
                std::fill(rowAdj.begin(), rowAdj.end(), 0.0);
                if (!RunTangentOutputBothSlices(kernel, 1 + d, nParams, fullPacks, remPaths, tile, tailTile, &space, &tanSum, &rowAdj))
                    return false;
                for (size_t j = 0; j < nParams; ++j)
                    acc->hessSum_(static_cast<int>(d), static_cast<int>(j)) = rowAdj[j];
            }
            return true;
        }

        template <class PackT_>
        void EvalTangentDeterministicTyped(const AAD::Jit::Kernel_& kernel,
                                           const Vector_<>& paramVals,
                                           size_t nPaths,
                                           size_t nDirs,
                                           double seedWeight,
                                           XvaSecondOrderRiskResult_* res) {
            const size_t nParams = paramVals.size();
            std::vector<PackT_> space(kernel.workspacePacks_);
            for (size_t i = 0; i < nParams; ++i)
                space[i].fill(paramVals[i]);
            kernel.Prepare(space.data());
            kernel.Forward(space.data());
            const double scale = seedWeight * static_cast<double>(nPaths);
            res->value_ = scale * space[kernel.outputs_[0]][0];
            res->firstOrderSensitivities_.Resize(nParams);
            res->crossGamma_ = Matrix_<>(static_cast<int>(nDirs), static_cast<int>(nParams), 0.0);
            auto harvestRow = [&](size_t outIdx, auto storeFn) {
                kernel.ClearSeeds(space.data());
                space[kernel.outputSeeds_[outIdx]][0] = 1.0;
                kernel.ClearAdjoints(space.data());
                kernel.Reverse(space.data());
                for (size_t j = 0; j < nParams; ++j)
                    storeFn(j, scale * space[kernel.primalPacks_ + j][0]);
            };
            harvestRow(0, [&](size_t j, double v) { res->firstOrderSensitivities_[j] = v; });
            for (size_t d = 0; d < nDirs; ++d)
                harvestRow(1 + d, [&](size_t j, double v) { res->crossGamma_(static_cast<int>(d), static_cast<int>(j)) = v; });
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
        }

        void MergeSecondOrderChunks(const std::vector<SecondOrderChunkAcc_>& chunks,
                                    size_t nParams,
                                    size_t nDirs,
                                    double seedWeight,
                                    XvaSecondOrderRiskResult_* res) {
            res->value_ = 0.0;
            res->firstOrderSensitivities_ = Vector_<>(nParams, 0.0);
            res->crossGamma_ = Matrix_<>(static_cast<int>(nDirs), static_cast<int>(nParams), 0.0);
            for (const auto& c : chunks) {
                res->value_ += c.primalSum_;
                for (size_t j = 0; j < nParams; ++j)
                    res->firstOrderSensitivities_[j] += c.gradSum_[j];
                for (size_t d = 0; d < nDirs; ++d)
                    for (size_t j = 0; j < nParams; ++j)
                        res->crossGamma_(static_cast<int>(d), static_cast<int>(j)) += c.hessSum_(static_cast<int>(d), static_cast<int>(j));
            }
            res->value_ *= seedWeight;
            for (double& v : res->firstOrderSensitivities_)
                v *= seedWeight;
            for (int d = 0; d < res->crossGamma_.Rows(); ++d)
                for (int j = 0; j < res->crossGamma_.Cols(); ++j)
                    res->crossGamma_(d, j) *= seedWeight;
        }

        template <class PackT_, class FillTileFn_>
        bool ExecuteTangentJitTyped(const AAD::Jit::Kernel_& kernel,
                                    const Vector_<>& paramVals,
                                    size_t dim,
                                    size_t nPaths,
                                    size_t nDirs,
                                    double seedWeight,
                                    const FillTileFn_& fillTiles,
                                    XvaSecondOrderRiskResult_* res) {
            if (dim == 0) {
                EvalTangentDeterministicTyped<PackT_>(kernel, paramVals, nPaths, nDirs, seedWeight, res);
                return true;
            }
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const auto [chunkPaths, nChunks] = Detail::PlanParallelAadChunks(nPaths, LANES);
            std::vector<SecondOrderChunkAcc_> chunks(nChunks);
            std::vector<uint8_t> okFlags(nChunks, 0);
            const auto runRange = [&](size_t begin, size_t end) {
                for (size_t c = begin; c < end; ++c) {
                    const size_t start = c * chunkPaths;
                    okFlags[c] = ExecuteTangentChunk<PackT_>(kernel, paramVals, dim, nDirs, start, std::min(chunkPaths, nPaths - start), fillTiles,
                                                             &chunks[c])
                                     ? 1
                                     : 0;
                }
            };
            if (ShouldUseXvaParallel(nChunks))
                ThreadPool_::GetInstance()->ParallelFor(nChunks, runRange, 1U);
            else
                runRange(0, nChunks);
            if (std::any_of(okFlags.begin(), okFlags.end(), [](uint8_t ok) { return !ok; }))
                return false;
            MergeSecondOrderChunks(chunks, paramVals.size(), nDirs, seedWeight, res);
            AAD::Jit::CountSweep(true);
            AAD::Jit::RecordExecutionHit();
            return true;
        }

        bool BuildSingleGsrSoObsPlan(const AAD::GSR_<Rec_>& kernel,
                                     Detail::ActGsrMemo_<Rec_>& memo,
                                     const GsrPathEngine_& refEngine,
                                     const Vector_<XvaTrade_>& trades,
                                     const Vector_<size_t>& tradeToNs,
                                     const Vector_<Detail::NsCsaRiskInfo_>& csaInfos,
                                     const XvaEvaluationConfig_& config,
                                     size_t o,
                                     Detail::ActObsPlan_<Rec_>* closePlan,
                                     Detail::ActObsPlan_<Rec_>* marginPlan) {
            const Date_ evalDate = config.clockGrid_.valuationDate_;
            const Date_ obsDate = config.clockGrid_.observationDates_[o];
            const auto dateIdx = [&](const Date_& d) { return refEngine.DateIndex(d); };
            closePlan->obsSimIdx_ = dateIdx(obsDate);
            Detail::ActFoldBuilder_<Rec_> fb(kernel, memo, evalDate, obsDate, closePlan);
            for (size_t t = 0; t < trades.size(); ++t)
                Detail::AddActTradeToPlan(kernel, dateIdx, refEngine.SimTimes(), evalDate, obsDate, config.paymentBoundary_, tradeToNs[t], trades[t],
                                          &fb);
            fb.Finalize();
            const bool needM = std::any_of(csaInfos.begin(), csaInfos.end(),
                                           [o](const auto& i) { return i.hasCsa_ && i.distinctMarginBoundary_ && i.schedule_.isMarginCallObs_[o]; });
            if (!needM)
                return false;
            marginPlan->obsSimIdx_ = closePlan->obsSimIdx_;
            Detail::ActFoldBuilder_<Rec_> mfb(kernel, memo, evalDate, obsDate, marginPlan);
            for (size_t t = 0; t < trades.size(); ++t)
                if (csaInfos[tradeToNs[t]].hasCsa_ && csaInfos[tradeToNs[t]].distinctMarginBoundary_)
                    Detail::AddActTradeToPlan(kernel, dateIdx, refEngine.SimTimes(), evalDate, obsDate,
                                              csaInfos[tradeToNs[t]].terms_.marginCallBoundary_, tradeToNs[t], trades[t], &mfb);
            mfb.Finalize();
            return true;
        }

        void BuildGsrSoObsPlans(const AAD::GSR_<Rec_>& kernel,
                                Detail::ActGsrMemo_<Rec_>& memo,
                                const GsrPathEngine_& refEngine,
                                const Vector_<XvaTrade_>& trades,
                                const Vector_<size_t>& tradeToNs,
                                const Vector_<Detail::NsCsaRiskInfo_>& csaInfos,
                                const XvaEvaluationConfig_& config,
                                Vector_<Detail::ActObsPlan_<Rec_>>* closePlans,
                                Vector_<Detail::ActObsPlan_<Rec_>>* marginPlans,
                                Vector_<bool>* hasDistMargin) {
            const size_t nObs = config.clockGrid_.observationDates_.size();
            closePlans->Resize(nObs);
            marginPlans->Resize(nObs);
            *hasDistMargin = Vector_<bool>(nObs, false);
            for (size_t o = 0; o < nObs; ++o)
                (*hasDistMargin)[o] =
                    BuildSingleGsrSoObsPlan(kernel, memo, refEngine, trades, tradeToNs, csaInfos, config, o, &(*closePlans)[o], &(*marginPlans)[o]);
        }

        Rec_ UpdateGsrSoNsCollateral(const Detail::NsCsaRiskInfo_& info,
                                     size_t o,
                                     const Rec_& marginMtm,
                                     double csaEps,
                                     Rec_* curCsa,
                                     Vector_<Rec_>* settledRow) {
            if (!info.hasCsa_)
                return Rec_(0.0);
            if (info.schedule_.isMarginCallObs_[o])
                *curCsa = Detail::AdvanceCollateralActive<Rec_>(marginMtm, *curCsa, info.terms_, info.schedule_.isPostMaturityCall_[o], csaEps);
            (*settledRow)[o] = *curCsa;
            const auto effIdx = info.schedule_.effectiveCallObsIndex_[o];
            return effIdx.has_value() ? (*settledRow)[*effIdx] : Rec_(info.terms_.initialBalance_);
        }

        void EvalGsrSoObsMtmPair(const Detail::ActObsPlan_<Rec_>& closePlan,
                                 const Detail::ActObsPlan_<Rec_>& marginPlan,
                                 bool hasDist,
                                 const Vector_<Detail::NsCsaRiskInfo_>& csaInfos,
                                 const Vector_<Vector_<Rec_>>& states,
                                 const Vector_<Rec_>& logN,
                                 Vector_<Rec_>* closeMtm,
                                 Vector_<Rec_>* marginMtm) {
            Detail::EvalActPlanMtm(closePlan, states, logN, closeMtm);
            *marginMtm = *closeMtm;
            if (!hasDist)
                return;
            Vector_<Rec_> mTmp(csaInfos.size(), Rec_(0.0));
            Detail::EvalActPlanMtm(marginPlan, states, logN, &mTmp);
            for (size_t g = 0; g < csaInfos.size(); ++g)
                if (csaInfos[g].hasCsa_ && csaInfos[g].distinctMarginBoundary_)
                    (*marginMtm)[g] = mTmp[g];
        }

        Rec_ EvalGsrSoPathTarget(const Vector_<Detail::ActObsPlan_<Rec_>>& closePlans,
                                 const Vector_<Detail::ActObsPlan_<Rec_>>& marginPlans,
                                 const Vector_<bool>& hasDistMargin,
                                 const Vector_<Detail::NsCsaRiskInfo_>& csaInfos,
                                 const Vector_<Rec_>& obsCreditW,
                                 const Vector_<Vector_<Rec_>>& states,
                                 const Vector_<Rec_>& logN,
                                 const XvaSecondOrderRiskSettings_& settings) {
            const size_t nObs = closePlans.size();
            const size_t nNs = csaInfos.size();
            Vector_<Rec_> closeMtm(nNs, Rec_(0.0)), marginMtm(nNs, Rec_(0.0)), curCsa(nNs, Rec_(0.0));
            Vector_<Vector_<Rec_>> settled(nNs, Vector_<Rec_>(nObs, Rec_(0.0)));
            for (size_t g = 0; g < nNs; ++g)
                if (csaInfos[g].hasCsa_)
                    curCsa[g] = Rec_(csaInfos[g].terms_.initialBalance_);
            Rec_ targetOut(0.0);
            for (size_t o = 0; o < nObs; ++o) {
                EvalGsrSoObsMtmPair(closePlans[o], marginPlans[o], hasDistMargin[o], csaInfos, states, logN, &closeMtm, &marginMtm);
                const Rec_ dfObs = Dal::exp(-logN[closePlans[o].obsSimIdx_]);
                Rec_ portExp(0.0);
                for (size_t g = 0; g < nNs; ++g) {
                    const Rec_ effColl =
                        UpdateGsrSoNsCollateral(csaInfos[g], o, marginMtm[g], settings.csaSmoothEpsilon_, &curCsa[g], &settled[g]);
                    const Rec_ u = closeMtm[g] - effColl;
                    portExp += dfObs * (settings.computeDva_ ? SmoothC2NegPart<Rec_>(u, settings.smoothEpsilon_)
                                                             : SmoothC2PosPart<Rec_>(u, settings.smoothEpsilon_));
                }
                targetOut += obsCreditW[o] * portExp;
            }
            return targetOut;
        }

        template <class ModelDataT_>
        AAD::Jit::Graph_ BuildGsrSecondOrderPrimalGraph(const ModelDataT_& model,
                                                        const GsrPathEngine_& refEngine,
                                                        const Vector_<XvaTrade_>& trades,
                                                        const Vector_<size_t>& tradeToNs,
                                                        const Vector_<Detail::NsCsaRiskInfo_>& csaInfos,
                                                        const XvaEvaluationConfig_& config,
                                                        const XvaSecondOrderRiskSettings_& settings,
                                                        size_t totalDim,
                                                        Vector_<>* paramVals,
                                                        Vector_<String_>* labels,
                                                        std::vector<size_t>* defaultDirs) {
            const size_t nSim = refEngine.SimDates().size();
            const size_t nF = refEngine.NumFactors();
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            AAD::GSR_<Rec_> kernel(model);
            paramVals->clear();
            *labels = kernel.ParameterLabels();
            for (Rec_* p : kernel.Parameters()) {
                paramVals->push_back(p->PrimalValue());
                *p = scope.MarkInput(p->PrimalValue());
            }
            kernel.ResetAnchorsForRecording();

            Vector_<Rec_> cHaz, oHaz;
            Rec_ cRec(0.0), oRec(0.0);
            MarkCreditInputsRec(config, &scope, paramVals, labels, defaultDirs, &cHaz, &cRec, &oHaz, &oRec);
            std::optional<Tape::SurvivalCurve_<Rec_>> cCurve, oCurve;
            if (config.counterpartyCredit_)
                cCurve.emplace(config.counterpartyCredit_->survivalCurve_.ValuationDate(), config.counterpartyCredit_->survivalCurve_.PillarDates(),
                               cHaz);
            if (config.ownCredit_)
                oCurve.emplace(config.ownCredit_->survivalCurve_.ValuationDate(), config.ownCredit_->survivalCurve_.PillarDates(), oHaz);
            const auto obsCreditW = ComputeActiveObsCreditW<Rec_>(config, cCurve, oCurve, cRec, oRec, !settings.computeDva_);

            Detail::ActGsrMemo_<Rec_> memo(kernel);
            const auto steps = Detail::BuildActStepsRange(kernel, memo, refEngine.SimTimes(), 0, nSim > 0 ? nSim - 1 : 0);
            Vector_<Detail::ActObsPlan_<Rec_>> closePlans, marginPlans;
            Vector_<bool> hasDistMargin;
            BuildGsrSoObsPlans(kernel, memo, refEngine, trades, tradeToNs, csaInfos, config, &closePlans, &marginPlans, &hasDistMargin);

            Vector_<Rec_> zVars;
            zVars.reserve(totalDim);
            for (size_t d = 0; d < totalDim; ++d)
                zVars.push_back(scope.MarkInputNoDiff(0.0));
            const Matrix_<> corrLower = AAD::CovarianceFactor(refEngine.FactorCorrelations());
            Vector_<Vector_<Rec_>> states(nSim, Vector_<Rec_>(nF, Rec_(0.0)));
            Vector_<Rec_> logN(nSim, Rec_(0.0));
            for (size_t k = 1; k < nSim; ++k)
                Detail::EvolveActGsrStep(steps[k], corrLower, nF, [&](size_t idx) -> const Rec_& { return zVars[idx]; }, (k - 1) * (nF + 1),
                                         states[k - 1], logN[k - 1], &states[k], &logN[k]);
            scope.MarkOutput(EvalGsrSoPathTarget(closePlans, marginPlans, hasDistMargin, csaInfos, obsCreditW, states, logN, settings));
            return scope.BuildGraph();
        }

        bool EvalScalarArithOrMath(AAD::Jit::Op_ op, double a, double b, double lit, double* out) {
            using AAD::Jit::Op_;
            if (op == Op_::CONSTANT) { *out = lit; return true; }
            if (op == Op_::ADD) { *out = a + b; return true; }
            if (op == Op_::SUB) { *out = a - b; return true; }
            if (op == Op_::MUL) { *out = a * b; return true; }
            if (op == Op_::DIV) { *out = a / b; return true; }
            if (op == Op_::NEG) { *out = -a; return true; }
            if (op == Op_::MAX) { *out = std::max(a, b); return true; }
            return false;
        }

        bool EvalScalarTranscendental(AAD::Jit::Op_ op, double a, double b, double* out) {
            using AAD::Jit::Op_;
            if (op == Op_::MIN) { *out = std::min(a, b); return true; }
            if (op == Op_::EXP) { *out = std::exp(a); return true; }
            if (op == Op_::LOG) { *out = std::log(a); return true; }
            if (op == Op_::SQRT) { *out = std::sqrt(a); return true; }
            if (op == Op_::ABS) { *out = std::abs(a); return true; }
            if (op == Op_::POW) { *out = std::pow(a, b); return true; }
            return false;
        }

        bool EvalScalarCmpOp(AAD::Jit::Op_ op, double a, double b, double* out) {
            using AAD::Jit::Op_;
            if (op == Op_::CMP_LT) { *out = static_cast<double>(a < b); return true; }
            if (op == Op_::CMP_LE) { *out = static_cast<double>(a <= b); return true; }
            if (op == Op_::CMP_GT) { *out = static_cast<double>(a > b); return true; }
            if (op == Op_::CMP_GE) { *out = static_cast<double>(a >= b); return true; }
            if (op == Op_::CMP_EQ) { *out = static_cast<double>(a == b); return true; }
            if (op == Op_::CMP_NE) { *out = static_cast<double>(a != b); return true; }
            return false;
        }

        bool EvalScalarMaskOrSelect(const AAD::Jit::Node_& n, double a, double b, const std::vector<double>& vals, double* out) {
            using AAD::Jit::Op_;
            if (n.op_ == Op_::MASK_AND) { *out = static_cast<double>(a != 0.0 && b != 0.0); return true; }
            if (n.op_ == Op_::MASK_OR) { *out = static_cast<double>(a != 0.0 || b != 0.0); return true; }
            if (n.op_ == Op_::MASK_NOT) { *out = static_cast<double>(a == 0.0); return true; }
            if (n.op_ == Op_::SELECT) { *out = a != 0.0 ? b : vals[n.third_]; return true; }
            return false;
        }

        double EvalScalarNode(const AAD::Jit::Node_& n, const std::vector<double>& vals) {
            const double a = n.left_ != AAD::Jit::NO_SLOT ? vals[n.left_] : 0.0;
            const double b = n.right_ != AAD::Jit::NO_SLOT ? vals[n.right_] : 0.0;
            double y = 0.0;
            if (EvalScalarArithOrMath(n.op_, a, b, n.literal_, &y))
                return y;
            if (EvalScalarTranscendental(n.op_, a, b, &y))
                return y;
            if (EvalScalarCmpOp(n.op_, a, b, &y))
                return y;
            if (EvalScalarMaskOrSelect(n, a, b, vals, &y))
                return y;
            THROW("UnsupportedPortableGraphOp");
        }

        void EvalScalarGraphForward(const AAD::Jit::Graph_& g,
                                    const Vector_<>& activeVals,
                                    const Vector_<>& normalVals,
                                    std::vector<double>* vals) {
            vals->assign(g.Slots(), 0.0);
            for (size_t i = 0; i < g.active_; ++i)
                (*vals)[i] = activeVals[i];
            for (size_t i = 0; i < g.normals_; ++i)
                (*vals)[g.active_ + i] = normalVals[i];
            const size_t base = g.Inputs();
            for (size_t k = 0; k < g.nodes_.size(); ++k)
                (*vals)[base + k] = EvalScalarNode(g.nodes_[k], *vals);
        }

        void BackpropScalarArithNode(const AAD::Jit::Node_& n, double w, double a, double b, double y, std::vector<double>* adj) {
            using AAD::Jit::Op_;
            if (n.op_ == Op_::ADD) { (*adj)[n.left_] += w; (*adj)[n.right_] += w; }
            else if (n.op_ == Op_::SUB) { (*adj)[n.left_] += w; (*adj)[n.right_] -= w; }
            else if (n.op_ == Op_::MUL) { (*adj)[n.left_] += w * b; (*adj)[n.right_] += w * a; }
            else if (n.op_ == Op_::DIV) { (*adj)[n.left_] += w / b; (*adj)[n.right_] -= w * y / b; }
        }

        void BackpropScalarExtremumNode(const AAD::Jit::Node_& n, double w, double a, double b, std::vector<double>* adj) {
            using AAD::Jit::Op_;
            if (n.op_ == Op_::MAX)
                (*adj)[a >= b ? n.left_ : n.right_] += w;
            else if (n.op_ == Op_::MIN)
                (*adj)[a <= b ? n.left_ : n.right_] += w;
            else if (n.op_ == Op_::SELECT)
                (*adj)[a != 0.0 ? n.right_ : n.third_] += w;
        }

        void BackpropScalarUnaryNode(const AAD::Jit::Node_& n, double w, double a, double y, std::vector<double>* adj) {
            using AAD::Jit::Op_;
            if (n.op_ == Op_::NEG) { (*adj)[n.left_] -= w; }
            else if (n.op_ == Op_::EXP) { (*adj)[n.left_] += w * y; }
            else if (n.op_ == Op_::LOG) { (*adj)[n.left_] += w / a; }
            else if (n.op_ == Op_::SQRT) { (*adj)[n.left_] += (y > 0.0) ? (w / (2.0 * y)) : 0.0; }
            else if (n.op_ == Op_::ABS) { (*adj)[n.left_] += (a >= 0.0 ? w : -w); }
        }

        void EvalScalarGraphReverse(const AAD::Jit::Graph_& g,
                                    const std::vector<double>& vals,
                                    size_t outputSlot,
                                    Vector_<>* gradAcc) {
            std::vector<double> adj(g.Slots(), 0.0);
            adj[outputSlot] = 1.0;
            const size_t base = g.Inputs();
            for (size_t k = g.nodes_.size(); k-- > 0;) {
                const double w = adj[base + k];
                if (w == 0.0)
                    continue;
                const auto& n = g.nodes_[k];
                const double a = n.left_ != AAD::Jit::NO_SLOT ? vals[n.left_] : 0.0;
                const double b = n.right_ != AAD::Jit::NO_SLOT ? vals[n.right_] : 0.0;
                const double y = vals[base + k];
                BackpropScalarArithNode(n, w, a, b, y, &adj);
                BackpropScalarExtremumNode(n, w, a, b, &adj);
                BackpropScalarUnaryNode(n, w, a, y, &adj);
            }
            for (size_t i = 0; i < g.active_; ++i)
                (*gradAcc)[i] += adj[i];
        }

        void ScaleSecondOrderResult(double seedWeight, XvaSecondOrderRiskResult_* res) {
            res->value_ *= seedWeight;
            for (double& v : res->firstOrderSensitivities_)
                v *= seedWeight;
            for (int d = 0; d < res->crossGamma_.Rows(); ++d)
                for (int j = 0; j < res->crossGamma_.Cols(); ++j)
                    res->crossGamma_(d, j) *= seedWeight;
        }

        void RunPortableTangentGraph(const AAD::Jit::Graph_& tanGraph,
                                     const Vector_<>& paramVals,
                                     const XvaSimulationSettings_& sim,
                                     size_t dim,
                                     size_t nDirs,
                                     double seedWeight,
                                     XvaSecondOrderRiskResult_* res) {
            const size_t nP = paramVals.size();
            res->value_ = 0.0;
            res->firstOrderSensitivities_ = Vector_<>(nP, 0.0);
            res->crossGamma_ = Matrix_<>(static_cast<int>(nDirs), static_cast<int>(nP), 0.0);
            auto gen = dim > 0 ? Detail::CreateGsrRiskGenerator(sim, dim, sim.pathOffset_) : nullptr;
            Vector_<> normals(dim, 0.0), rowAcc(nP, 0.0);
            std::vector<double> vals;
            for (size_t p = 0; p < sim.nPaths_; ++p) {
                if (gen)
                    gen->FillNormal(&normals);
                EvalScalarGraphForward(tanGraph, paramVals, normals, &vals);
                res->value_ += vals[tanGraph.OutputAt(0)];
                EvalScalarGraphReverse(tanGraph, vals, tanGraph.OutputAt(0), &res->firstOrderSensitivities_);
                for (size_t d = 0; d < nDirs; ++d) {
                    std::fill(rowAcc.begin(), rowAcc.end(), 0.0);
                    EvalScalarGraphReverse(tanGraph, vals, tanGraph.OutputAt(1 + d), &rowAcc);
                    for (size_t j = 0; j < nP; ++j)
                        res->crossGamma_(static_cast<int>(d), static_cast<int>(j)) += rowAcc[j];
                }
            }
            ScaleSecondOrderResult(seedWeight, res);
            res->aadDiagnostics_.usedCompiledJit_ = false;
            res->aadDiagnostics_.aadEngine_ = AAD::CurrentEngine();
        }

        Vector_<> EvalPrimalGradPortableScalar(const AAD::Jit::Graph_& primalGraph,
                                               const Vector_<>& paramVals,
                                               const XvaSimulationSettings_& sim,
                                               size_t dim,
                                               double seedWeight) {
            auto gen = dim > 0 ? Detail::CreateGsrRiskGenerator(sim, dim, sim.pathOffset_) : nullptr;
            Vector_<> normals(dim, 0.0);
            Vector_<> grad(paramVals.size(), 0.0);
            std::vector<double> vals;
            for (size_t p = 0; p < sim.nPaths_; ++p) {
                if (gen)
                    gen->FillNormal(&normals);
                EvalScalarGraphForward(primalGraph, paramVals, normals, &vals);
                EvalScalarGraphReverse(primalGraph, vals, primalGraph.OutputAt(0), &grad);
            }
            for (double& v : grad)
                v *= seedWeight;
            return grad;
        }

        template <class EvalGradFn_>
        void VerifySecondOrderFd(const Vector_<>& baseParams,
                                 const std::vector<size_t>& dirs,
                                 const XvaSecondOrderRiskSettings_& settings,
                                 const EvalGradFn_& evalGrad,
                                 XvaSecondOrderRiskResult_* res) {
            if (!settings.verifyWithFiniteDiff_)
                return;
            const double h = settings.fdBump_;
            const size_t nP = baseParams.size();
            for (size_t d = 0; d < dirs.size(); ++d) {
                const size_t i = dirs[d];
                Vector_<> pUp = baseParams, pDn = baseParams;
                pUp[i] += h;
                pDn[i] -= h;
                const Vector_<> gUp = evalGrad(pUp);
                const Vector_<> gDn = evalGrad(pDn);
                for (size_t j = 0; j < nP; ++j) {
                    const double cg = res->crossGamma_(static_cast<int>(d), static_cast<int>(j));
                    if (std::abs(cg) < 1e-8)
                        continue;
                    const double fd = (gUp[j] - gDn[j]) / (2.0 * h);
                    const double absErr = std::abs(cg - fd);
                    res->maxFdAbsError_ = std::max(res->maxFdAbsError_, absErr);
                    res->maxFdRelError_ = std::max(res->maxFdRelError_, absErr / std::max(1.0, std::abs(fd)));
                }
            }
        }

        std::vector<size_t> ResolveTangentDirs(const XvaSecondOrderRiskSettings_& settings,
                                               size_t nParams,
                                               const std::vector<size_t>& defaultDirs) {
            if (!settings.tangentParameterIndices_.empty()) {
                std::vector<size_t> dirs;
                for (const size_t idx : settings.tangentParameterIndices_) {
                    REQUIRE(idx < nParams, "InvalidSecondOrderRisk: tangentParameterIndices out of range");
                    dirs.push_back(idx);
                }
                return dirs;
            }
            return defaultDirs.empty() ? std::vector<size_t>{0U} : defaultDirs;
        }

        template <class FillTileFn_>
        bool DispatchTangentJitKernel(const AAD::Jit::Kernel_& compiled,
                                      const Vector_<>& paramVals,
                                      size_t dim,
                                      size_t nPaths,
                                      size_t nDirs,
                                      double seedWeight,
                                      const FillTileFn_& fillTiles,
                                      XvaSecondOrderRiskResult_* res) {
            return compiled.lanes_ == 8
                       ? ExecuteTangentJitTyped<AAD::Jit::Pack512_>(compiled, paramVals, dim, nPaths, nDirs, seedWeight, fillTiles, res)
                       : ExecuteTangentJitTyped<AAD::Jit::Pack_>(compiled, paramVals, dim, nPaths, nDirs, seedWeight, fillTiles, res);
        }

        template <class FillTileFn_>
        std::optional<AAD::Jit::Kernel_> TryRunSecondOrderJit(const AAD::Jit::Graph_& tanGraph,
                                                              const Vector_<>& paramVals,
                                                              size_t dim,
                                                              size_t nPaths,
                                                              size_t nDirs,
                                                              double seedWeight,
                                                              const FillTileFn_& fillTiles,
                                                              XvaSecondOrderRiskResult_* res) {
            if (!AAD::Jit::Available() || AAD::CurrentEngine() != "JIT") {
                res->aadDiagnostics_.fallbackReason_ = !AAD::Jit::Available() ? "JIT unavailable on host" : "AAD engine set to AADET";
                return std::nullopt;
            }
            try {
                const auto t0 = std::chrono::steady_clock::now();
                const AAD::Jit::Kernel_ compiled =
                    AAD::Jit::CompileWide(tanGraph, dim > 0 ? AAD::Jit::EntryProfile_::AAD_BATCH : AAD::Jit::EntryProfile_::ALL);
                const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                if (DispatchTangentJitKernel(compiled, paramVals, dim, nPaths, nDirs, seedWeight, fillTiles, res)) {
                    res->aadDiagnostics_ = {true, compiled.lanes_, compiled.codeBytes_, compileSec, AAD::CurrentEngine(), String_(), 1};
                    return compiled;
                }
            } catch (const AAD::Jit::Unsupported_& e) {
                res->aadDiagnostics_.fallbackReason_ = e.reason_;
            } catch (...) {
                res->aadDiagnostics_.fallbackReason_ = "Second-order JIT compilation exception";
            }
            return std::nullopt;
        }

        template <class FillTileFn_>
        Vector_<> EvalSecondOrderPrimalGrad(const std::optional<AAD::Jit::Kernel_>& compiledOpt,
                                            const AAD::Jit::Graph_& primalGraph,
                                            const Vector_<>& pv,
                                            const XvaSimulationSettings_& sim,
                                            size_t dim,
                                            double seedWeight,
                                            const FillTileFn_& fillTiles) {
            if (!compiledOpt.has_value())
                return EvalPrimalGradPortableScalar(primalGraph, pv, sim, dim, seedWeight);
            XvaSecondOrderRiskResult_ tmp;
            if (compiledOpt->lanes_ == 8)
                ExecuteTangentJitTyped<AAD::Jit::Pack512_>(*compiledOpt, pv, dim, sim.nPaths_, 0, seedWeight, fillTiles, &tmp);
            else
                ExecuteTangentJitTyped<AAD::Jit::Pack_>(*compiledOpt, pv, dim, sim.nPaths_, 0, seedWeight, fillTiles, &tmp);
            return tmp.firstOrderSensitivities_;
        }

        XvaSecondOrderRiskResult_ ExecuteSecondOrderTangentDriver(const AAD::Jit::Graph_& primalGraph,
                                                                  const Vector_<>& paramVals,
                                                                  const Vector_<String_>& labels,
                                                                  const std::vector<size_t>& defaultDirs,
                                                                  const XvaEvaluationConfig_& config,
                                                                  const XvaSecondOrderRiskSettings_& settings,
                                                                  size_t dim) {
            const auto dirs = ResolveTangentDirs(settings, paramVals.size(), defaultDirs);
            const double seedWeight =
                (config.signConvention_ == XvaSignConvention_::Value_::ValueImpact ? -1.0 : 1.0) / static_cast<double>(config.simulation_.nPaths_);
            XvaSecondOrderRiskResult_ res;
            res.allParameterLabels_ = labels;
            res.tangentParameterIndices_.Resize(dirs.size());
            res.tangentParameterLabels_.Resize(dirs.size());
            for (size_t d = 0; d < dirs.size(); ++d) {
                res.tangentParameterIndices_[d] = dirs[d];
                res.tangentParameterLabels_[d] = labels[dirs[d]];
            }
            auto fillTiles = [&](size_t pathStart, size_t fullPacks, size_t remPaths, auto* tile, auto* tailTile) {
                if (dim == 0)
                    return;
                auto gen = Detail::CreateGsrRiskGenerator(config.simulation_, dim, config.simulation_.pathOffset_ + pathStart);
                Vector_<> draw(dim);
                if (fullPacks > 0)
                    FillSimdNormalsTile(gen.get(), dim, fullPacks, &draw, tile);
                if (remPaths > 0)
                    Detail::FillMaskedTailGeneric(gen.get(), dim, remPaths, &draw, tailTile->data());
            };
            const AAD::Jit::Graph_ tanGraph = AAD::Jit::BuildTangentGraph(primalGraph, dirs);
            const auto compiledOpt = TryRunSecondOrderJit(tanGraph, paramVals, dim, config.simulation_.nPaths_, dirs.size(), seedWeight, fillTiles, &res);
            if (!compiledOpt.has_value())
                RunPortableTangentGraph(tanGraph, paramVals, config.simulation_, dim, dirs.size(), seedWeight, &res);
            if (settings.verifyWithFiniteDiff_) {
                VerifySecondOrderFd(
                    paramVals, dirs, settings,
                    [&](const Vector_<>& pv) {
                        return EvalSecondOrderPrimalGrad(compiledOpt, primalGraph, pv, config.simulation_, dim, seedWeight, fillTiles);
                    },
                    &res);
            }
            return res;
        }

        template <class ModelDataT_>
        XvaSecondOrderRiskResult_ EvaluateGsrSecondOrderImpl(const ModelDataT_& model,
                                                             const Vector_<XvaTrade_>& trades,
                                                             const XvaEvaluationConfig_& config,
                                                             const XvaSecondOrderRiskSettings_& settings) {
            config.Validate();
            REQUIRE(!trades.empty(), "InvalidSecondOrderRisk: trades must be non-empty");
            REQUIRE(settings.smoothEpsilon_ >= 0.0 && settings.csaSmoothEpsilon_ >= 0.0 && settings.fdBump_ > 0.0,
                    "InvalidSecondOrderRiskSettings");
            REQUIRE(settings.computeDva_ ? config.ownCredit_.has_value() : config.counterpartyCredit_.has_value(),
                    "InvalidSecondOrderRisk: required credit curve missing");
            const auto groupings = BuildNettingSetGroupings(trades);
            Vector_<size_t> tradeToNs(trades.size(), 0);
            for (size_t g = 0; g < groupings.size(); ++g)
                for (const size_t idx : groupings[g].tradeIndices_)
                    tradeToNs[idx] = g;
            const GsrPathEngine_ refEngine(model, CollectRequiredSimulationDates(trades, config.clockGrid_.observationDates_, config.clockGrid_.valuationDate_),
                                           config.simulation_, config.paymentBoundary_);
            size_t totalDim = 0;
            const auto csaInfos = Detail::BuildNsCsaRiskInfos(config, groupings, trades, refEngine.FactorCorrelations(),
                                                              refEngine.SimDates().size() > 1 ? refEngine.SimDates().size() - 1 : 0,
                                                              refEngine.SimDim(), &totalDim);
            for (const auto& info : csaInfos)
                REQUIRE(!info.hasForeignFx_, "UnsupportedSecondOrderRisk: use EvaluateMultiCcyPortfolioXvaSecondOrderRisk for FX CSA cross-Gamma");
            Vector_<> paramVals;
            Vector_<String_> labels;
            std::vector<size_t> defaultDirs;
            const auto primalGraph = BuildGsrSecondOrderPrimalGraph(model, refEngine, trades, tradeToNs, csaInfos, config, settings,
                                                                    refEngine.SimDim(), &paramVals, &labels, &defaultDirs);
            return ExecuteSecondOrderTangentDriver(primalGraph, paramVals, labels, defaultDirs, config, settings, refEngine.SimDim());
        }

        template <class T_> AAD::GSR_<T_> BuildMcGsrKernelForSo(const Handle_<ModelData_>& model) {
            if (const auto* g1 = dynamic_cast<const GSRModelData_*>(model.get()))
                return AAD::GSR_<T_>(*g1);
            if (const auto* gm = dynamic_cast<const MultiFactorGSRModelData_*>(model.get()))
                return AAD::GSR_<T_>(*gm);
            THROW("UnsupportedMultiCcyModel");
        }

        struct McSoLayout_ {
            size_t nCcy_ = 0, cursor_ = 0;
            Vector_<size_t> ccyNF_, rateOff_, fxIdx_;
        };

        void MarkMcSoSingleCcyRateInputs(const MultiCcyGsrFxModel_& model,
                                         size_t c,
                                         AAD::Jit::RecordScope_* scope,
                                         AAD::GSR_<Rec_>* kernel,
                                         Vector_<>* paramVals,
                                         Vector_<String_>* labels) {
            const String_ pfx = c == 0 ? String_("dom:") : ("for:" + model.foreignCurrencies_[c - 1].currency_ + ":");
            const auto kLbl = kernel->ParameterLabels();
            const auto& kP = kernel->Parameters();
            const bool hasBasis = c > 0 && !model.foreignCurrencies_[c - 1].xccyBasisLogDf_.empty();
            const size_t nDisc = hasBasis ? (model.foreignCurrencies_[c - 1].xccyBasisLogDf_.size() - 1) : 0;
            for (size_t i = 0; i < kP.size(); ++i) {
                const double v = kP[i]->PrimalValue();
                paramVals->push_back(v);
                labels->push_back(pfx + kLbl[i]);
                const Rec_ raw = scope->MarkInput(v);
                if (hasBasis && i < nDisc) {
                    const double bv = model.foreignCurrencies_[c - 1].xccyBasisLogDf_[1 + i];
                    paramVals->push_back(bv);
                    labels->push_back("xccy_basis:" + model.foreignCurrencies_[c - 1].currency_ + ":log_df:" + String_(std::to_string(1 + i)));
                    *kP[i] = raw - scope->MarkInput(bv);
                } else {
                    *kP[i] = raw;
                }
            }
            kernel->ResetAnchorsForRecording();
        }

        void MarkMcSoFxInputs(const MultiCcyGsrFxModel_& model,
                              AAD::Jit::RecordScope_* scope,
                              Vector_<Rec_>* fxSpots,
                              Vector_<Vector_<Rec_>>* fxVols,
                              Vector_<>* paramVals,
                              Vector_<String_>* labels,
                              std::vector<size_t>* defaultDirs) {
            const size_t nFor = model.foreignCurrencies_.size();
            fxSpots->Resize(nFor);
            fxVols->Resize(nFor);
            for (size_t m = 0; m < nFor; ++m) {
                const auto& fc = model.foreignCurrencies_[m];
                defaultDirs->push_back(paramVals->size());
                paramVals->push_back(fc.fxSpot_);
                labels->push_back("fx:" + fc.currency_ + ":spot");
                (*fxSpots)[m] = scope->MarkInput(fc.fxSpot_);
                (*fxVols)[m].Resize(fc.fxVolValues_.size());
                for (size_t k = 0; k < fc.fxVolValues_.size(); ++k) {
                    paramVals->push_back(fc.fxVolValues_[k]);
                    labels->push_back("fx:" + fc.currency_ + ":vol:" + String_(std::to_string(k)));
                    (*fxVols)[m][k] = scope->MarkInput(fc.fxVolValues_[k]);
                }
            }
        }

        McSoLayout_ MarkMcSoRateAndFxInputs(const MultiCcyGsrFxModel_& model,
                                            AAD::Jit::RecordScope_* scope,
                                            Vector_<AAD::GSR_<Rec_>>* kernels,
                                            Vector_<Rec_>* fxSpots,
                                            Vector_<Vector_<Rec_>>* fxVols,
                                            Vector_<>* paramVals,
                                            Vector_<String_>* labels,
                                            std::vector<size_t>* defaultDirs) {
            const size_t nCcy = 1 + model.foreignCurrencies_.size();
            kernels->reserve(nCcy);
            kernels->push_back(BuildMcGsrKernelForSo<Rec_>(model.domesticModel_));
            for (const auto& fc : model.foreignCurrencies_)
                kernels->push_back(BuildMcGsrKernelForSo<Rec_>(fc.ratesModel_));
            McSoLayout_ lay{nCcy, 0, Vector_<size_t>(nCcy), Vector_<size_t>(nCcy), Vector_<size_t>(nCcy, 0)};
            for (size_t c = 0; c < nCcy; ++c) {
                lay.ccyNF_[c] = (*kernels)[c].NumFactors();
                lay.rateOff_[c] = lay.cursor_;
                lay.cursor_ += lay.ccyNF_[c];
                if (c > 0)
                    lay.fxIdx_[c] = lay.cursor_++;
                MarkMcSoSingleCcyRateInputs(model, c, scope, &(*kernels)[c], paramVals, labels);
            }
            MarkMcSoFxInputs(model, scope, fxSpots, fxVols, paramVals, labels, defaultDirs);
            return lay;
        }

        Matrix_<Rec_> ComputeMcSoBridgeCov(const McSoLayout_& lay, const Vector_<Vector_<Rec_>>& halfLV, const Matrix_<>& jointCorr) {
            const size_t nCcy = lay.nCcy_;
            Matrix_<Rec_> brCov(static_cast<int>(nCcy), static_cast<int>(nCcy), Rec_(0.0));
            for (size_t a = 0; a < nCcy; ++a)
                for (size_t b = 0; b <= a; ++b) {
                    Rec_ s(0.0);
                    for (size_t i = 0; i < lay.ccyNF_[a]; ++i)
                        for (size_t j = 0; j < lay.ccyNF_[b]; ++j)
                            s += halfLV[a][i] * halfLV[b][j] *
                                 jointCorr(static_cast<int>(lay.rateOff_[a] + i), static_cast<int>(lay.rateOff_[b] + j));
                    brCov(static_cast<int>(a), static_cast<int>(b)) = brCov(static_cast<int>(b), static_cast<int>(a)) = s * Rec_(1.0 / 3.0);
                }
            return brCov;
        }

        Matrix_<Rec_> BuildMcSoBridgeLower(const McSoLayout_& lay, const Vector_<Vector_<Rec_>>& halfLV, const Matrix_<>& jointCorr) {
            const size_t nCcy = lay.nCcy_;
            const Matrix_<Rec_> brCov = ComputeMcSoBridgeCov(lay, halfLV, jointCorr);
            Matrix_<Rec_> brLow(static_cast<int>(nCcy), static_cast<int>(nCcy), Rec_(0.0));
            for (size_t i = 0; i < nCcy; ++i)
                for (size_t j = 0; j <= i; ++j) {
                    Rec_ s = brCov(static_cast<int>(i), static_cast<int>(j));
                    for (size_t r = 0; r < j; ++r)
                        s -= brLow(static_cast<int>(i), static_cast<int>(r)) * brLow(static_cast<int>(j), static_cast<int>(r));
                    const Rec_ dg = brLow(static_cast<int>(j), static_cast<int>(j));
                    brLow(static_cast<int>(i), static_cast<int>(j)) =
                        i == j ? AAD::Jit::Select(s > 1e-24, Dal::sqrt(Dal::max(s, Rec_(1e-300))), Rec_(0.0))
                               : AAD::Jit::Select(dg > 1e-15, s / AAD::Jit::Select(dg > 1e-15, dg, Rec_(1.0)), Rec_(0.0));
                }
            return brLow;
        }

        struct McSoStepCoeffs_ {
            Vector_<Vector_<Rec_>> load_, sVol_, qDrift_, halfLV_;
            Vector_<Rec_> rDrift_, stepFxVol_;
        };

        McSoStepCoeffs_ BuildMcSoStepCoeffs(const MultiCcyGsrFxModel_& model,
                                            const McSoLayout_& lay,
                                            const Vector_<AAD::GSR_<Rec_>>& kernels,
                                            Vector_<Detail::ActGsrMemo_<Rec_>>& memos,
                                            const Vector_<Vector_<Rec_>>& fxVols,
                                            double from,
                                            double to,
                                            const Date_& fromDate) {
            const double dt = to - from, sqrtDt = std::sqrt(dt);
            McSoStepCoeffs_ sc{Vector_<Vector_<Rec_>>(lay.nCcy_), Vector_<Vector_<Rec_>>(lay.nCcy_), Vector_<Vector_<Rec_>>(lay.nCcy_),
                               Vector_<Vector_<Rec_>>(lay.nCcy_), Vector_<Rec_>(lay.nCcy_, Rec_(0.0)), Vector_<Rec_>(lay.nCcy_ - 1, Rec_(0.0))};
            for (size_t m = 0; m + 1 < lay.nCcy_; ++m) {
                const auto& knots = model.foreignCurrencies_[m].fxVolKnotDates_;
                auto it = std::upper_bound(knots.begin(), knots.end(), fromDate);
                sc.stepFxVol_[m] = it == knots.begin() ? fxVols[m].front() : fxVols[m][static_cast<size_t>((it - knots.begin()) - 1)];
            }
            for (size_t c = 0; c < lay.nCcy_; ++c) {
                sc.load_[c] = kernels[c].GaussianBondLoading(from, to);
                const auto g = kernels[c].FactorVolatilities(from);
                sc.sVol_[c].Resize(lay.ccyNF_[c]);
                sc.halfLV_[c].Resize(lay.ccyNF_[c]);
                sc.qDrift_[c] = Vector_<Rec_>(lay.ccyNF_[c], Rec_(0.0));
                for (size_t i = 0; i < lay.ccyNF_[c]; ++i) {
                    sc.sVol_[c][i] = g[i] * Rec_(sqrtDt);
                    sc.halfLV_[c][i] = Rec_(0.5) * sc.load_[c][i] * sc.sVol_[c][i];
                    if (c > 0)
                        sc.qDrift_[c][i] =
                            -g[i] * Rec_(model.jointCorrelation_(static_cast<int>(lay.rateOff_[c] + i), static_cast<int>(lay.fxIdx_[c])) * dt) *
                            sc.stepFxVol_[c - 1];
                }
                const Rec_ hv = Detail::QuadAct(sc.halfLV_[c], kernels[c].FactorCorrelations());
                sc.rDrift_[c] = memos[c].LogDf(from) - memos[c].LogDf(to) - Detail::DotAct(sc.load_[c], memos[c].Mean(from)) +
                                Rec_(0.5) * Detail::QuadAct(sc.load_[c], memos[c].Var(from)) + Rec_(2.0 / 3.0) * hv;
            }
            return sc;
        }

        void EvolveMcSoStep(const MultiCcyGsrFxModel_& model,
                            const McSoLayout_& lay,
                            const Vector_<AAD::GSR_<Rec_>>& kernels,
                            Vector_<Detail::ActGsrMemo_<Rec_>>& memos,
                            const Vector_<Vector_<Rec_>>& fxVols,
                            const Matrix_<>& endLower,
                            const Vector_<Rec_>& zVars,
                            const Vector_<>& simTimes,
                            const Vector_<Date_>& simDates,
                            size_t k,
                            size_t* slot,
                            Vector_<Vector_<Vector_<Rec_>>>* states,
                            Vector_<Vector_<Rec_>>* logN,
                            Vector_<Vector_<Rec_>>* logFx) {
            const double from = simTimes[k - 1], to = simTimes[k], dt = to - from, sqrtDt = std::sqrt(dt);
            const McSoStepCoeffs_ sc = BuildMcSoStepCoeffs(model, lay, kernels, memos, fxVols, from, to, simDates[k - 1]);
            const Matrix_<Rec_> brLow = BuildMcSoBridgeLower(lay, sc.halfLV_, model.jointCorrelation_);
            Vector_<Rec_> endCorr(lay.cursor_, Rec_(0.0)), brCorr(lay.nCcy_, Rec_(0.0)), dLogN(lay.nCcy_, Rec_(0.0));
            for (size_t i = 0; i < lay.cursor_; ++i)
                for (size_t j = 0; j <= i; ++j)
                    endCorr[i] += Rec_(endLower(static_cast<int>(i), static_cast<int>(j))) * zVars[*slot + j];
            for (size_t i = 0; i < lay.nCcy_; ++i)
                for (size_t j = 0; j <= i; ++j)
                    brCorr[i] += brLow(static_cast<int>(i), static_cast<int>(j)) * zVars[*slot + lay.cursor_ + j];
            *slot += lay.cursor_ + lay.nCcy_;
            for (size_t c = 0; c < lay.nCcy_; ++c) {
                Rec_ inc = sc.rDrift_[c] + brCorr[c];
                for (size_t i = 0; i < lay.ccyNF_[c]; ++i) {
                    const Rec_ dx = sc.qDrift_[c][i] + sc.sVol_[c][i] * endCorr[lay.rateOff_[c] + i];
                    inc += sc.load_[c][i] * ((*states)[c][k - 1][i] + Rec_(0.5) * dx);
                    (*states)[c][k][i] = (*states)[c][k - 1][i] + dx;
                }
                dLogN[c] = inc;
                (*logN)[c][k] = (*logN)[c][k - 1] + inc;
                if (c > 0)
                    (*logFx)[c - 1][k] = (*logFx)[c - 1][k - 1] + dLogN[0] - inc - Rec_(0.5 * dt) * sc.stepFxVol_[c - 1] * sc.stepFxVol_[c - 1] +
                                         sc.stepFxVol_[c - 1] * Rec_(sqrtDt) * endCorr[lay.fxIdx_[c]];
            }
        }

        void AddMcSoFxFwdsAtObs(const MultiCcyPathEngine_& refEngine,
                                const Vector_<AAD::GSR_<Rec_>>& kernels,
                                Vector_<Detail::ActGsrMemo_<Rec_>>& memos,
                                const Vector_<MultiCcyXvaTrade_>& trades,
                                const Vector_<size_t>& tradeToNs,
                                const XvaEvaluationConfig_& config,
                                const Date_& obsDate,
                                size_t sIdx,
                                const Vector_<Vector_<Vector_<Rec_>>>& states,
                                const Vector_<Rec_>& fxObs,
                                Vector_<Rec_>* nsMtm) {
            const Date_ evalDate = config.clockGrid_.valuationDate_;
            for (size_t t = 0; t < trades.size(); ++t)
                for (const auto& fwd : trades[t].fxForwards_) {
                    if (!Detail::IsCashflowAlive(fwd.maturityDate_, obsDate, config.paymentBoundary_))
                        continue;
                    const size_t fIdx = refEngine.CurrencyIndex(fwd.foreignCurrency_) - 1;
                    const auto bF = Detail::PrepareActBond(kernels[fIdx + 1], memos[fIdx + 1], evalDate, obsDate, fwd.maturityDate_);
                    const auto bD = Detail::PrepareActBond(kernels[0], memos[0], evalDate, obsDate, fwd.maturityDate_);
                    (*nsMtm)[tradeToNs[t]] += Rec_(fwd.foreignNotional_) * Detail::EvalActBond(bF, states[fIdx + 1][sIdx]) * fxObs[fIdx] +
                                              Rec_(fwd.domesticNotional_) * Detail::EvalActBond(bD, states[0][sIdx]);
                }
        }

        void EvalMcSoObsMtm(const MultiCcyPathEngine_& refEngine,
                            const Vector_<AAD::GSR_<Rec_>>& kernels,
                            Vector_<Detail::ActGsrMemo_<Rec_>>& memos,
                            const Vector_<MultiCcyXvaTrade_>& trades,
                            const Vector_<size_t>& tradeToNs,
                            const XvaEvaluationConfig_& config,
                            const Date_& obsDate,
                            size_t sIdx,
                            const Vector_<Vector_<Vector_<Rec_>>>& states,
                            const Vector_<Vector_<Rec_>>& logN,
                            const Vector_<Rec_>& fxObs,
                            Vector_<Rec_>* nsMtm) {
            const size_t nCcy = kernels.size();
            const Date_ evalDate = config.clockGrid_.valuationDate_;
            const auto dateIdx = [&](const Date_& d) { return refEngine.DateIndex(d); };
            std::fill(nsMtm->begin(), nsMtm->end(), Rec_(0.0));
            Vector_<Rec_> ccyMtm(nsMtm->size(), Rec_(0.0));
            for (size_t c = 0; c < nCcy; ++c) {
                Detail::ActObsPlan_<Rec_> plan;
                plan.obsSimIdx_ = sIdx;
                Detail::ActFoldBuilder_<Rec_> fb(kernels[c], memos[c], evalDate, obsDate, &plan);
                for (size_t t = 0; t < trades.size(); ++t)
                    for (const auto& [ccy, leg] : trades[t].currencyLegs_)
                        if (refEngine.CurrencyIndex(ccy) == c)
                            Detail::AddActTradeToPlan(kernels[c], dateIdx, refEngine.SimTimes(), evalDate, obsDate, config.paymentBoundary_,
                                                      tradeToNs[t], leg, &fb);
                fb.Finalize();
                Detail::EvalActPlanMtm(plan, states[c], logN[c], &ccyMtm);
                const Rec_ fx = c == 0 ? Rec_(1.0) : fxObs[c - 1];
                for (size_t g = 0; g < nsMtm->size(); ++g)
                    (*nsMtm)[g] += ccyMtm[g] * fx;
            }
            AddMcSoFxFwdsAtObs(refEngine, kernels, memos, trades, tradeToNs, config, obsDate, sIdx, states, fxObs, nsMtm);
        }

        Rec_ EvalMcSoObsTarget(const MultiCcyPathEngine_& refEngine,
                               const Vector_<AAD::GSR_<Rec_>>& kernels,
                               Vector_<Detail::ActGsrMemo_<Rec_>>& memos,
                               const Vector_<MultiCcyXvaTrade_>& trades,
                               const Vector_<size_t>& tradeToNs,
                               size_t nNs,
                               const XvaEvaluationConfig_& config,
                               const XvaSecondOrderRiskSettings_& settings,
                               const Vector_<Rec_>& obsCreditW,
                               const Vector_<Vector_<Vector_<Rec_>>>& states,
                               const Vector_<Vector_<Rec_>>& logN,
                               const Vector_<Vector_<Rec_>>& logFx) {
            const size_t nCcy = kernels.size();
            const auto& obsDates = config.clockGrid_.observationDates_;
            Rec_ targetOut(0.0);
            Vector_<Rec_> nsMtm(nNs, Rec_(0.0)), fxObs(nCcy - 1, Rec_(1.0));
            for (size_t o = 0; o < obsDates.size(); ++o) {
                const size_t sIdx = refEngine.DateIndex(obsDates[o]);
                for (size_t m = 0; m + 1 < nCcy; ++m)
                    fxObs[m] = Dal::exp(logFx[m][sIdx]);
                EvalMcSoObsMtm(refEngine, kernels, memos, trades, tradeToNs, config, obsDates[o], sIdx, states, logN, fxObs, &nsMtm);
                const Rec_ dfObs = Dal::exp(-logN[0][sIdx]);
                Rec_ portExp(0.0);
                for (size_t g = 0; g < nNs; ++g)
                    portExp += dfObs * (settings.computeDva_ ? SmoothC2NegPart<Rec_>(nsMtm[g], settings.smoothEpsilon_)
                                                             : SmoothC2PosPart<Rec_>(nsMtm[g], settings.smoothEpsilon_));
                targetOut += obsCreditW[o] * portExp;
            }
            return targetOut;
        }

        AAD::Jit::Graph_ BuildMultiCcySecondOrderPrimalGraph(const MultiCcyGsrFxModel_& model,
                                                             const MultiCcyPathEngine_& refEngine,
                                                             const Vector_<MultiCcyXvaTrade_>& trades,
                                                             const Vector_<NettingSetGrouping_>& groupings,
                                                             const Vector_<size_t>& tradeToNs,
                                                             const XvaEvaluationConfig_& config,
                                                             const XvaSecondOrderRiskSettings_& settings,
                                                             Vector_<>* paramVals,
                                                             Vector_<String_>* labels,
                                                             std::vector<size_t>* defaultDirs) {
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            paramVals->clear();
            labels->clear();
            Vector_<AAD::GSR_<Rec_>> kernels;
            Vector_<Rec_> fxSpots;
            Vector_<Vector_<Rec_>> fxVols;
            const McSoLayout_ lay = MarkMcSoRateAndFxInputs(model, &scope, &kernels, &fxSpots, &fxVols, paramVals, labels, defaultDirs);

            Vector_<Rec_> cHaz, oHaz;
            Rec_ cRec(0.0), oRec(0.0);
            MarkCreditInputsRec(config, &scope, paramVals, labels, defaultDirs, &cHaz, &cRec, &oHaz, &oRec);
            std::optional<Tape::SurvivalCurve_<Rec_>> cCurve, oCurve;
            if (config.counterpartyCredit_)
                cCurve.emplace(config.counterpartyCredit_->survivalCurve_.ValuationDate(), config.counterpartyCredit_->survivalCurve_.PillarDates(),
                               cHaz);
            if (config.ownCredit_)
                oCurve.emplace(config.ownCredit_->survivalCurve_.ValuationDate(), config.ownCredit_->survivalCurve_.PillarDates(), oHaz);
            const auto obsCreditW = ComputeActiveObsCreditW<Rec_>(config, cCurve, oCurve, cRec, oRec, !settings.computeDva_);

            Vector_<Detail::ActGsrMemo_<Rec_>> memos;
            memos.reserve(lay.nCcy_);
            for (size_t c = 0; c < lay.nCcy_; ++c)
                memos.emplace_back(kernels[c]);
            Vector_<Rec_> zVars;
            zVars.reserve(refEngine.SimDim());
            for (size_t d = 0; d < refEngine.SimDim(); ++d)
                zVars.push_back(scope.MarkInputNoDiff(0.0));
            const size_t nSim = refEngine.SimDates().size();
            Vector_<Vector_<Vector_<Rec_>>> states(lay.nCcy_);
            for (size_t c = 0; c < lay.nCcy_; ++c)
                states[c] = Vector_<Vector_<Rec_>>(nSim, Vector_<Rec_>(lay.ccyNF_[c], Rec_(0.0)));
            Vector_<Vector_<Rec_>> logN(lay.nCcy_, Vector_<Rec_>(nSim, Rec_(0.0)));
            Vector_<Vector_<Rec_>> logFx(lay.nCcy_ - 1, Vector_<Rec_>(nSim, Rec_(0.0)));
            for (size_t m = 0; m + 1 < lay.nCcy_; ++m)
                logFx[m][0] = Dal::log(fxSpots[m]);
            const Matrix_<> endLower = AAD::CovarianceFactor(model.jointCorrelation_);
            size_t slot = 0;
            for (size_t k = 1; k < nSim; ++k)
                EvolveMcSoStep(model, lay, kernels, memos, fxVols, endLower, zVars, refEngine.SimTimes(), refEngine.SimDates(), k, &slot, &states,
                               &logN, &logFx);
            scope.MarkOutput(EvalMcSoObsTarget(refEngine, kernels, memos, trades, tradeToNs, groupings.size(), config, settings, obsCreditW, states,
                                               logN, logFx));
            return scope.BuildGraph();
        }

        AAD::Jit::Kernel_ CompileParCurveJitKernel(const GSRCurveData_& curve,
                                                   const Vector_<>& nodeTimes,
                                                   const Vector_<>& freeVals,
                                                   const Vector_<ParRateQuoteInstrument_>& instruments) {
            AAD::Jit::RecordScope_ scope;
            scope.ShareOperations();
            Vector_<Rec_> actLogDfs(curve.nodeDates_.size(), Rec_(0.0));
            for (size_t i = 0; i < freeVals.size(); ++i)
                actLogDfs[1 + i] = scope.MarkInput(freeVals[i]);
            for (const auto& inst : instruments)
                scope.MarkOutput(EvalParInstrumentRate(curve.evaluationDate_, nodeTimes, actLogDfs, inst));
            return scope.CompileWide();
        }

        bool TryBootstrapParCurveJit(const GSRCurveData_& curve,
                                     const Vector_<>& nodeTimes,
                                     const Vector_<>& freeVals,
                                     const Vector_<ParRateQuoteInstrument_>& instruments,
                                     ParCurveJacobianResult_* res) {
            if (!AAD::Jit::Available() || AAD::CurrentEngine() != "JIT") {
                res->aadDiagnostics_.fallbackReason_ = !AAD::Jit::Available() ? "JIT unavailable on host" : "AAD engine set to AADET";
                return false;
            }
            try {
                const auto t0 = std::chrono::steady_clock::now();
                const AAD::Jit::Kernel_ compiled = CompileParCurveJitKernel(curve, nodeTimes, freeVals, instruments);
                const double compileSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                if (compiled.lanes_ == 8)
                    EvalParCurveKernelTyped<AAD::Jit::Pack512_>(compiled, freeVals, instruments.size(), &res->parRates_, &res->dParRateDLogDf_);
                else
                    EvalParCurveKernelTyped<AAD::Jit::Pack_>(compiled, freeVals, instruments.size(), &res->parRates_, &res->dParRateDLogDf_);
                res->aadDiagnostics_ = {true, compiled.lanes_, compiled.codeBytes_, compileSec, AAD::CurrentEngine(), String_(), 1};
                return true;
            } catch (const AAD::Jit::Unsupported_& e) {
                res->aadDiagnostics_.fallbackReason_ = e.reason_;
            } catch (...) {
                res->aadDiagnostics_.fallbackReason_ = "ParCurve JIT compilation exception";
            }
            return false;
        }

        void RunBootstrapParCurveTapeFallback(const GSRCurveData_& curve,
                                              const Vector_<>& nodeTimes,
                                              const Vector_<>& freeVals,
                                              const Vector_<ParRateQuoteInstrument_>& instruments,
                                              ParCurveJacobianResult_* res) {
            const size_t nFree = freeVals.size();
            res->parRates_.Resize(instruments.size());
            res->dParRateDLogDf_ = Matrix_<>(static_cast<int>(instruments.size()), static_cast<int>(nFree), 0.0);
            for (size_t m = 0; m < instruments.size(); ++m) {
                Clear(*Tape());
                Vector_<Number_> actLogDfs(curve.nodeDates_.size(), Number_(0.0));
                for (size_t i = 0; i < nFree; ++i) {
                    actLogDfs[1 + i] = Number_(freeVals[i]);
                    PutOnTape(actLogDfs[1 + i]);
                }
                NewRecording(*Tape());
                const Number_ r = EvalParInstrumentRate(curve.evaluationDate_, nodeTimes, actLogDfs, instruments[m]);
                res->parRates_[m] = Value(r);
                if (!r.IsPassive()) {
                    Adjoint(r) = 1.0;
                    PropagateToStart(*Tape());
                }
                for (size_t j = 0; j < nFree; ++j)
                    res->dParRateDLogDf_(static_cast<int>(m), static_cast<int>(j)) = Adjoint(actLogDfs[1 + j]);
            }
            res->aadDiagnostics_.usedCompiledJit_ = false;
            res->aadDiagnostics_.aadEngine_ = AAD::CurrentEngine();
        }
    } // namespace

    ParCurveJacobianResult_ BootstrapParSwapCurveJacobian(const GSRCurveData_& curve, const Vector_<ParRateQuoteInstrument_>& instruments) {
        REQUIRE(!instruments.empty(), "InvalidParCurveJacobian: instruments must be non-empty");
        REQUIRE(curve.nodeDates_.size() >= 2 && curve.discountLogDF_.size() == curve.nodeDates_.size(),
                "InvalidParCurveJacobian: curve must have at least 2 nodes");
        const size_t nFree = curve.nodeDates_.size() - 1;
        Vector_<> nodeTimes(curve.nodeDates_.size()), freeVals(nFree);
        for (size_t i = 0; i < nodeTimes.size(); ++i)
            nodeTimes[i] = (curve.nodeDates_[i] - curve.evaluationDate_) / DAYS_PER_YEAR;
        for (size_t i = 0; i < nFree; ++i)
            freeVals[i] = curve.discountLogDF_[1 + i];

        ParCurveJacobianResult_ res;
        res.instrumentIds_.Resize(instruments.size());
        for (size_t m = 0; m < instruments.size(); ++m)
            res.instrumentIds_[m] = instruments[m].instrumentId_;
        if (!TryBootstrapParCurveJit(curve, nodeTimes, freeVals, instruments, &res))
            RunBootstrapParCurveTapeFallback(curve, nodeTimes, freeVals, instruments, &res);
        if (instruments.size() == nFree)
            res.invertible_ = InvertSquareMatrixGaussJordan(res.dParRateDLogDf_, &res.dLogDfDParRate_);
        return res;
    }

    XvaQuoteRiskResult_ PullbackXvaMarketRiskToQuotes(const XvaMarketRiskResult_& marketRisk,
                                                      const GSRCurveData_& discountCurve,
                                                      const Vector_<ParRateQuoteInstrument_>& rateInstruments,
                                                      const std::optional<CreditRiskResult_>& creditRisk,
                                                      const Vector_<std::pair<String_, double>>& fxSpotValues,
                                                      const String_& curveLabelPrefix) {
        const auto jac = BootstrapParSwapCurveJacobian(discountCurve, rateInstruments);
        REQUIRE(jac.invertible_, "InvalidQuoteRiskPullback: par-rate curve Jacobian is not square/invertible");
        const size_t nFree = discountCurve.nodeDates_.size() - 1;

        XvaQuoteRiskResult_ out;
        out.baseCva_ = marketRisk.cva_;
        out.baseDva_ = marketRisk.dva_;
        out.baseFva_ = marketRisk.fva_;
        out.baseColva_ = marketRisk.colva_;
        out.baseTotalXvaValueImpact_ = marketRisk.totalXvaValueImpact_;
        out.rateInstrumentIds_ = jac.instrumentIds_;
        out.aadDiagnostics_ = jac.aadDiagnostics_;

        auto pullbackDv01 = [&](const Vector_<>& sens, Vector_<>* quoteSens, Vector_<>* dv01) {
            if (sens.empty())
                return;
            const auto logDfGrad = ExtractDiscountLogDfGrad(marketRisk.parameterLabels_, sens, curveLabelPrefix, nFree);
            const auto qs = MultiplyTransposeRect(jac.dLogDfDParRate_, logDfGrad);
            if (quoteSens != nullptr)
                *quoteSens = qs;
            dv01->Resize(qs.size());
            for (size_t i = 0; i < qs.size(); ++i)
                (*dv01)[i] = qs[i] * 1e-4;
        };
        pullbackDv01(marketRisk.cvaSensitivities_, &out.cvaRateQuoteSensitivity_, &out.cvaDv01_);
        pullbackDv01(marketRisk.dvaSensitivities_, nullptr, &out.dvaDv01_);
        pullbackDv01(marketRisk.fvaSensitivities_, nullptr, &out.fvaDv01_);
        pullbackDv01(marketRisk.totalXvaSensitivities_, nullptr, &out.totalXvaDv01_);
        PopulateFxAndCdsQuoteRisk(marketRisk, creditRisk, fxSpotValues, &out);
        return out;
    }

    XvaQuoteRiskResult_ PullbackXvaMarketRiskWithProvenance(const XvaMarketRiskResult_& marketRisk,
                                                            const RateQuoteRiskProvenance_& provenance,
                                                            const String_& curveLabelPrefix,
                                                            const Vector_<size_t>& marketParamIndices) {
        REQUIRE(provenance.Available(), "InvalidQuoteRiskProvenance: " + provenance.Reason());
        const size_t nParams = provenance.Axis().parameters_.size();
        const size_t nQuotes = provenance.Axis().quotes_.size();
        XvaQuoteRiskResult_ out;
        out.baseCva_ = marketRisk.cva_;
        out.baseDva_ = marketRisk.dva_;
        out.baseFva_ = marketRisk.fva_;
        out.baseColva_ = marketRisk.colva_;
        out.baseTotalXvaValueImpact_ = marketRisk.totalXvaValueImpact_;
        out.aadDiagnostics_ = marketRisk.aadDiagnostics_;
        out.rateInstrumentIds_.Resize(nQuotes);
        for (size_t i = 0; i < nQuotes; ++i)
            out.rateInstrumentIds_[i] = provenance.Axis().quotes_[i].displayName_;

        auto applyOne = [&](const Vector_<>& sens, Vector_<>* quoteSens, Vector_<>* dv01) {
            if (sens.empty())
                return;
            const auto grad = GatherCurveGradientByIndices(marketRisk.parameterLabels_, sens, curveLabelPrefix, marketParamIndices, nParams);
            if (quoteSens != nullptr)
                quoteSens->Resize(nQuotes);
            dv01->Resize(nQuotes);
            RateQuoteRiskInternal::ForEachQuoteAdjoint(provenance, grad, [&](int i, double s, double d) {
                if (quoteSens != nullptr)
                    (*quoteSens)[static_cast<size_t>(i)] = s;
                (*dv01)[static_cast<size_t>(i)] = d;
            });
        };
        applyOne(marketRisk.cvaSensitivities_, &out.cvaRateQuoteSensitivity_, &out.cvaDv01_);
        applyOne(marketRisk.dvaSensitivities_, nullptr, &out.dvaDv01_);
        applyOne(marketRisk.fvaSensitivities_, nullptr, &out.fvaDv01_);
        applyOne(marketRisk.totalXvaSensitivities_, nullptr, &out.totalXvaDv01_);
        return out;
    }

    XvaQuoteRiskResult_ PullbackXvaMarketRiskWithStagedRecord(const XvaMarketRiskResult_& marketRisk,
                                                              const StagedMultiCurveCalibrationRecord_& record,
                                                              const String_& curveLabelPrefix,
                                                              const Vector_<size_t>& marketParamIndices) {
        size_t totalFree = 0;
        Vector_<String_> quoteNames;
        for (const auto& st : record.stages_) {
            totalFree += st.freeParameters_.size();
            for (size_t i = 0; i < st.spec_.instruments_.size(); ++i)
                quoteNames.push_back(st.spec_.curveName_ + ":inst:" + String_(std::to_string(i)));
        }
        XvaQuoteRiskResult_ out;
        out.baseCva_ = marketRisk.cva_;
        out.baseDva_ = marketRisk.dva_;
        out.baseFva_ = marketRisk.fva_;
        out.baseColva_ = marketRisk.colva_;
        out.baseTotalXvaValueImpact_ = marketRisk.totalXvaValueImpact_;
        out.rateInstrumentIds_ = std::move(quoteNames);
        out.aadDiagnostics_ = marketRisk.aadDiagnostics_;

        auto applyStaged = [&](const Vector_<>& sens, Vector_<>* quoteSens, Vector_<>* dv01) {
            if (sens.empty())
                return;
            const auto grad = GatherCurveGradientByIndices(marketRisk.parameterLabels_, sens, curveLabelPrefix, marketParamIndices, totalFree);
            const auto mapped = MapStagedQuoteRisk(record, grad);
            REQUIRE(mapped.unavailableReason_.empty(), "StagedQuoteRiskUnavailable: " + mapped.unavailableReason_);
            if (quoteSens != nullptr)
                *quoteSens = mapped.sensitivities_;
            dv01->Resize(mapped.sensitivities_.size());
            for (size_t i = 0; i < mapped.sensitivities_.size(); ++i)
                (*dv01)[i] = mapped.sensitivities_[i] * 1e-4;
        };
        applyStaged(marketRisk.cvaSensitivities_, &out.cvaRateQuoteSensitivity_, &out.cvaDv01_);
        applyStaged(marketRisk.dvaSensitivities_, nullptr, &out.dvaDv01_);
        applyStaged(marketRisk.fvaSensitivities_, nullptr, &out.fvaDv01_);
        applyStaged(marketRisk.totalXvaSensitivities_, nullptr, &out.totalXvaDv01_);
        return out;
    }

    XvaSecondOrderRiskResult_ EvaluateGsrPortfolioXvaSecondOrderRisk(const GSRModelData_& model,
                                                                     const Vector_<XvaTrade_>& trades,
                                                                     const XvaEvaluationConfig_& config,
                                                                     const XvaSecondOrderRiskSettings_& settings) {
        return EvaluateGsrSecondOrderImpl(model, trades, config, settings);
    }

    XvaSecondOrderRiskResult_ EvaluateGsrPortfolioXvaSecondOrderRisk(const MultiFactorGSRModelData_& model,
                                                                     const Vector_<XvaTrade_>& trades,
                                                                     const XvaEvaluationConfig_& config,
                                                                     const XvaSecondOrderRiskSettings_& settings) {
        return EvaluateGsrSecondOrderImpl(model, trades, config, settings);
    }

    XvaSecondOrderRiskResult_ EvaluateMultiCcyPortfolioXvaSecondOrderRisk(const MultiCcyGsrFxModel_& model,
                                                                          const Vector_<MultiCcyXvaTrade_>& trades,
                                                                          const XvaEvaluationConfig_& config,
                                                                          const XvaSecondOrderRiskSettings_& settings) {
        config.Validate();
        model.Validate();
        REQUIRE(!trades.empty(), "InvalidMultiCcySecondOrderRisk: trades must be non-empty");
        REQUIRE(settings.smoothEpsilon_ >= 0.0 && settings.fdBump_ > 0.0, "InvalidSecondOrderRiskSettings");
        REQUIRE(settings.computeDva_ ? config.ownCredit_.has_value() : config.counterpartyCredit_.has_value(),
                "InvalidSecondOrderRisk: required credit curve missing");
        for (const auto& tr : trades)
            REQUIRE(tr.resettingDomesticCoupons_.empty(), "UnsupportedMultiCcySecondOrderRisk: resetting coupons unsupported");

        Vector_<String_> tradeIds, nsIds;
        for (const auto& tr : trades) {
            tradeIds.push_back(tr.tradeId_);
            nsIds.push_back(tr.nettingSetId_);
        }
        const auto groupings = BuildNettingSetGroupings(tradeIds, nsIds);
        Vector_<size_t> tradeToNs(trades.size(), 0);
        for (size_t g = 0; g < groupings.size(); ++g)
            for (const size_t idx : groupings[g].tradeIndices_)
                tradeToNs[idx] = g;
        const MultiCcyPathEngine_ refEngine(
            model, CollectRequiredMultiCcyDates(trades, config.clockGrid_.observationDates_, config.clockGrid_.valuationDate_), config.simulation_,
            config.paymentBoundary_);

        Vector_<> paramVals;
        Vector_<String_> labels;
        std::vector<size_t> defaultDirs;
        const auto primalGraph = BuildMultiCcySecondOrderPrimalGraph(model, refEngine, trades, groupings, tradeToNs, config, settings, &paramVals,
                                                                     &labels, &defaultDirs);
        return ExecuteSecondOrderTangentDriver(primalGraph, paramVals, labels, defaultDirs, config, settings, refEngine.SimDim());
    }
} // namespace Dal::Xva
