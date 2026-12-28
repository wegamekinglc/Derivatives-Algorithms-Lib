#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

#include <dal/concurrency/threadpool.hpp>
#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>
#include <dal/script/lsmc.hpp>
#include <dal/script/regressionqr.hpp>

namespace Dal::Script {
    namespace {
        constexpr size_t MAX_BASIS = 20;
        constexpr size_t PATHS_PER_BASIS = 10;
        constexpr double RANK_TOLERANCE = 1e-10;

        Vector_<std::array<unsigned char, 3>> BasisPowers(size_t features, int degree) {
            Vector_<std::array<unsigned char, 3>> powers;
            for (int total = 0; total <= degree; ++total)
                for (int first = total; first >= 0; --first) {
                    if (features == 2) {
                        powers.push_back({static_cast<unsigned char>(first), static_cast<unsigned char>(total - first), 0});
                    } else {
                        for (int second = total - first; second >= 0; --second)
                            powers.push_back({static_cast<unsigned char>(first), static_cast<unsigned char>(second),
                                              static_cast<unsigned char>(total - first - second)});
                    }
                }
            REQUIRE2(powers.size() <= MAX_BASIS, "InvalidLsmcFeatureBudget: too many multivariate basis terms", ScriptError_);
            return powers;
        }

        void ConstantFit(ExerciseRegression_* fit, double target, const char* reason) {
            fit->coefficients_ = {target};
            fit->basisDegree_ = 0;
            fit->effectiveRank_ = fit->numCondTrue_ > 0 ? 1 : 0;
            fit->degenerate_ = true;
            fit->degenerateReason_ = reason;
            fit->fallbackReason_ = reason;
            fit->solver_ = "Constant";
        }

        using QrWorkspace_ = RegressionQR::Workspace_<MAX_BASIS>;

        struct CompactRows_ {
            Vector_<double> targets_;
            std::array<Vector_<double>, 3> features_;
            size_t nFeatures_ = 0;
            size_t rows_ = 0;
        };

        constexpr size_t TSQR_CHUNK_ROWS = 512;

        struct FeaturePowers_ {
            std::array<std::array<Vector_<double>, 4>, 3> data_;
        };

        void BuildFeaturePowersRange(const CompactRows_& compact,
                                     const ExerciseRegression_& fit,
                                     size_t first,
                                     size_t n,
                                     FeaturePowers_* powers) {
            for (size_t f = 0; f < compact.nFeatures_; ++f) {
                const double mean = fit.means_[f];
                const double invSigma = 1.0 / fit.sigmas_[f];
                const double* src = compact.features_[f].data() + first;
                powers->data_[f][1].Resize(n);
                double* z1 = powers->data_[f][1].data();
                for (size_t i = 0; i < n; ++i)
                    z1[i] = (src[i] - mean) * invSigma;
                for (int p = 2; p <= fit.basisDegree_; ++p) {
                    powers->data_[f][p].Resize(n);
                    const double* prev = powers->data_[f][p - 1].data();
                    double* cur = powers->data_[f][p].data();
                    for (size_t i = 0; i < n; ++i)
                        cur[i] = prev[i] * z1[i];
                }
            }
        }

        void MultiplyFactors(const double* const* factors, size_t count, size_t n, double* out) {
            if (count == 0) {
                std::fill(out, out + n, 1.0);
                return;
            }
            if (count == 1) {
                std::copy(factors[0], factors[0] + n, out);
                return;
            }
            const double *a = factors[0], *b = factors[1];
            if (count == 2) {
                for (size_t i = 0; i < n; ++i)
                    out[i] = a[i] * b[i];
                return;
            }
            const double* c = factors[2];
            for (size_t i = 0; i < n; ++i)
                out[i] = a[i] * b[i] * c[i];
        }

        void FillTermColumn(const FeaturePowers_& powers,
                            const std::array<unsigned char, 3>& termPower,
                            size_t nFeatures,
                            size_t n,
                            double* out) {
            const double* factors[3]{};
            size_t count = 0;
            for (size_t f = 0; f < nFeatures; ++f)
                if (const unsigned char p = termPower[f]; p > 0)
                    factors[count++] = powers.data_[f][p].data();
            MultiplyFactors(factors, count, n, out);
            for (size_t i = 0; i < n; ++i)
                REQUIRE2(std::isfinite(out[i]), "InvalidRegressionInput: multivariate basis overflow", ScriptError_);
        }

        QrWorkspace_ MakeDirectWorkspace(const CompactRows_& compact, const ExerciseRegression_& fit) {
            QrWorkspace_ ws;
            ws.rows_ = compact.rows_;
            ws.basis_ = fit.powers_.size();
            ws.targets_ = compact.targets_;
            for (size_t term = 0; term < ws.basis_; ++term) {
                ws.columns_[term].Resize(ws.rows_);
                ws.permutation_[term] = term;
            }
            FeaturePowers_ powers;
            BuildFeaturePowersRange(compact, fit, 0, ws.rows_, &powers);
            for (size_t term = 0; term < ws.basis_; ++term)
                FillTermColumn(powers, fit.powers_[term], compact.nFeatures_, ws.rows_, ws.columns_[term].data());
            return ws;
        }

        struct TsqrBlock_ {
            size_t rows_ = 0;
            std::array<std::array<double, MAX_BASIS>, MAX_BASIS> upper_{};
            std::array<double, MAX_BASIS> rhs_{};
        };

        std::array<double, MAX_BASIS> ComputeColumnMaxAbs(const CompactRows_& compact, const ExerciseRegression_& fit) {
            const size_t basis = fit.powers_.size();
            std::array<double, MAX_BASIS> maxAbs{};
            FeaturePowers_ powers;
            Vector_<double> colBuf(TSQR_CHUNK_ROWS);
            for (size_t first = 0; first < compact.rows_; first += TSQR_CHUNK_ROWS) {
                const size_t n = std::min(TSQR_CHUNK_ROWS, compact.rows_ - first);
                BuildFeaturePowersRange(compact, fit, first, n, &powers);
                for (size_t term = 0; term < basis; ++term) {
                    FillTermColumn(powers, fit.powers_[term], compact.nFeatures_, n, colBuf.data());
                    double localMax = maxAbs[term];
                    for (size_t i = 0; i < n; ++i)
                        localMax = std::max(localMax, std::abs(colBuf[i]));
                    maxAbs[term] = localMax;
                }
            }
            return maxAbs;
        }

        void ApplyHouseholderStep(size_t col,
                                  size_t n,
                                  size_t basis,
                                  std::array<Vector_<double>, MAX_BASIS>* cols,
                                  double* rhs) {
            const size_t len = n - col;
            double* x = (*cols)[col].data() + col;
            const double normSq = Math::Dot(x, x, len);
            if (normSq == 0.0)
                return;
            const double norm = std::sqrt(normSq);
            const double alpha = x[0] >= 0.0 ? -norm : norm;
            const double v0 = x[0] - alpha;
            const double vNormSq = v0 * v0 + Math::Dot(x + 1, x + 1, len - 1);
            if (vNormSq == 0.0)
                return;
            x[0] = v0;
            const double beta = 2.0 / vNormSq;
            for (size_t j = col + 1; j < basis; ++j) {
                double* cj = (*cols)[j].data() + col;
                Math::Axpy(-beta * Math::Dot(x, cj, len), x, cj, len);
            }
            Math::Axpy(-beta * Math::Dot(x, rhs + col, len), x, rhs + col, len);
            x[0] = alpha;
        }

        TsqrBlock_ ReduceTsqrChunk(const CompactRows_& compact,
                                   const ExerciseRegression_& fit,
                                   const std::array<double, MAX_BASIS>& maxAbs,
                                   size_t first,
                                   size_t n) {
            const size_t basis = fit.powers_.size();
            FeaturePowers_ powers;
            BuildFeaturePowersRange(compact, fit, first, n, &powers);
            std::array<Vector_<double>, MAX_BASIS> cols;
            for (size_t term = 0; term < basis; ++term) {
                cols[term].Resize(n);
                double* dst = cols[term].data();
                FillTermColumn(powers, fit.powers_[term], compact.nFeatures_, n, dst);
                if (maxAbs[term] > 0.0)
                    for (size_t i = 0; i < n; ++i)
                        dst[i] /= maxAbs[term];
            }
            Vector_<double> rhs(n);
            std::copy(compact.targets_.data() + first, compact.targets_.data() + first + n, rhs.data());
            const size_t kMax = std::min(n, basis);
            for (size_t col = 0; col < kMax; ++col)
                ApplyHouseholderStep(col, n, basis, &cols, rhs.data());
            TsqrBlock_ out;
            out.rows_ = kMax;
            for (size_t row = 0; row < kMax; ++row) {
                out.rhs_[row] = rhs[row];
                for (size_t term = row; term < basis; ++term)
                    out.upper_[row][term] = cols[term][row];
            }
            return out;
        }

        QrWorkspace_ StackTsqrBlocks(const Vector_<TsqrBlock_>& blocks, size_t basis) {
            size_t totalRows = 0;
            for (const auto& block : blocks)
                totalRows += block.rows_;
            QrWorkspace_ ws;
            ws.rows_ = totalRows;
            ws.basis_ = basis;
            ws.targets_.Resize(totalRows);
            for (size_t term = 0; term < basis; ++term) {
                ws.columns_[term] = Vector_<double>(totalRows, 0.0);
                ws.permutation_[term] = term;
            }
            size_t dstRow = 0;
            for (const auto& block : blocks) {
                for (size_t row = 0; row < block.rows_; ++row) {
                    ws.targets_[dstRow] = block.rhs_[row];
                    for (size_t term = row; term < basis; ++term)
                        ws.columns_[term][dstRow] = block.upper_[row][term];
                    ++dstRow;
                }
            }
            return ws;
        }

        QrWorkspace_ MakeTsqrWorkspace(const CompactRows_& compact,
                                       const ExerciseRegression_& fit,
                                       std::array<double, MAX_BASIS>* preScales) {
            const size_t basis = fit.powers_.size();
            *preScales = ComputeColumnMaxAbs(compact, fit);
            const size_t nChunks = (compact.rows_ + TSQR_CHUNK_ROWS - 1) / TSQR_CHUNK_ROWS;
            Vector_<TsqrBlock_> blocks(nChunks);
            ThreadPool_* pool = ThreadPool_::GetInstance();
            if (nChunks >= 4 && pool->NumThreads() > 1) {
                Vector_<TaskHandle_> handles;
                handles.reserve(nChunks);
                for (size_t c = 0; c < nChunks; ++c) {
                    const size_t first = c * TSQR_CHUNK_ROWS;
                    const size_t n = std::min(TSQR_CHUNK_ROWS, compact.rows_ - first);
                    handles.push_back(pool->SpawnTask([&, c, first, n]() {
                        blocks[c] = ReduceTsqrChunk(compact, fit, *preScales, first, n);
                        return true;
                    }));
                }
                for (auto& h : handles)
                    pool->ActiveWait(h);
            } else {
                for (size_t c = 0; c < nChunks; ++c) {
                    const size_t first = c * TSQR_CHUNK_ROWS;
                    const size_t n = std::min(TSQR_CHUNK_ROWS, compact.rows_ - first);
                    blocks[c] = ReduceTsqrChunk(compact, fit, *preScales, first, n);
                }
            }
            return StackTsqrBlocks(blocks, basis);
        }

        void ValidateRows(const MultivariateRegressionRows_& rows, int degree) {
            REQUIRE2(rows.nFeatures_ >= 2 && rows.nFeatures_ <= 3, "InvalidLsmcFeatureBudget: multivariate regression requires two or three features",
                     ScriptError_);
            REQUIRE2(degree >= 1 && degree <= 3, "InvalidLsmcFeatureBudget: multivariate basis degree must be in 1..3", ScriptError_);
            REQUIRE2(rows.targets_ && rows.included_, "InvalidRegressionInput: null multivariate target or mask", ScriptError_);
            for (size_t feature = 0; feature < rows.nFeatures_; ++feature)
                REQUIRE2(rows.features_[feature], "InvalidRegressionInput: null multivariate feature", ScriptError_);
        }

        CompactRows_ CompactIncludedRows(const MultivariateRegressionRows_& rows) {
            CompactRows_ compact;
            compact.nFeatures_ = rows.nFeatures_;
            size_t count = 0;
            for (size_t path = 0; path < rows.n_; ++path)
                count += rows.included_[path] != 0 ? 1U : 0U;
            compact.rows_ = count;
            compact.targets_.Resize(count);
            for (size_t f = 0; f < rows.nFeatures_; ++f)
                compact.features_[f].Resize(count);
            size_t out = 0;
            for (size_t path = 0; path < rows.n_; ++path) {
                if (!rows.included_[path])
                    continue;
                const double target = rows.targets_[path];
                REQUIRE2(std::isfinite(target), "InvalidRegressionInput: non-finite included target", ScriptError_);
                compact.targets_[out] = target;
                for (size_t f = 0; f < rows.nFeatures_; ++f) {
                    const double val = rows.features_[f][path];
                    REQUIRE2(std::isfinite(val), "InvalidRegressionInput: non-finite included feature", ScriptError_);
                    compact.features_[f][out] = val;
                }
                ++out;
            }
            return compact;
        }

        double CollectMoments(const CompactRows_& compact, ExerciseRegression_* fit, Vector_<>* m2) {
            fit->numCondTrue_ = compact.rows_;
            if (compact.rows_ == 0)
                return 0.0;
            const double invCount = 1.0 / static_cast<double>(compact.rows_);
            const double targetMean = Math::Sum(compact.targets_.data(), compact.rows_) * invCount;
            REQUIRE2(std::isfinite(targetMean), "InvalidRegressionInput: multivariate target mean overflow", ScriptError_);
            for (size_t f = 0; f < compact.nFeatures_; ++f) {
                const double* src = compact.features_[f].data();
                const double mean = Math::Sum(src, compact.rows_) * invCount;
                fit->means_[f] = mean;
                double sumSq = 0.0;
                for (size_t i = 0; i < compact.rows_; ++i) {
                    const double d = src[i] - mean;
                    sumSq += d * d;
                }
                (*m2)[f] = sumSq;
            }
            return targetMean;
        }

        bool NormalizeFeatures(const Vector_<>& m2, ExerciseRegression_* fit) {
            bool sigmaFloor = false;
            for (size_t feature = 0; feature < fit->means_.size(); ++feature) {
                const double sigma = std::sqrt(std::max(0.0, m2[feature] / static_cast<double>(fit->numCondTrue_)));
                REQUIRE2(std::isfinite(fit->means_[feature]) && std::isfinite(sigma), "InvalidRegressionInput: multivariate feature moments overflow",
                         ScriptError_);
                const double floor = 1e-10 * std::max(1.0, std::fabs(fit->means_[feature]));
                sigmaFloor |= sigma < floor;
                fit->sigmas_[feature] = sigma < floor ? 1.0 : sigma;
            }
            return sigmaFloor;
        }

        QrWorkspace_ BuildNormalizedWorkspace(const CompactRows_& compact, const ExerciseRegression_& fit) {
            if (compact.rows_ <= 2 * TSQR_CHUNK_ROWS) {
                auto ws = MakeDirectWorkspace(compact, fit);
                REQUIRE2(RegressionQR::Normalize(&ws, true) == ws.basis_, "InvalidRegressionInput: multivariate basis norm overflow", ScriptError_);
                return ws;
            }
            std::array<double, MAX_BASIS> preScales{};
            auto ws = MakeTsqrWorkspace(compact, fit, &preScales);
            REQUIRE2(RegressionQR::Normalize(&ws, true) == ws.basis_, "InvalidRegressionInput: multivariate basis norm overflow", ScriptError_);
            for (size_t term = 0; term < ws.basis_; ++term) {
                if (preScales[term] > 0.0)
                    ws.scales_[term] *= preScales[term];
                REQUIRE2(std::isfinite(ws.scales_[term]), "InvalidRegressionInput: multivariate basis norm overflow", ScriptError_);
            }
            return ws;
        }

        bool TryPolynomialFit(const CompactRows_& compact, int degree, bool sigmaFloor, ExerciseRegression_* fit) {
            for (int candidate = degree; candidate >= 1; --candidate) {
                const auto powers = BasisPowers(compact.nFeatures_, candidate);
                if (fit->numCondTrue_ < PATHS_PER_BASIS * powers.size())
                    continue;
                fit->basisDegree_ = candidate;
                fit->powers_ = powers;
                auto ws = BuildNormalizedWorkspace(compact, *fit);
                const size_t rank = RegressionQR::Factorize(&ws, RANK_TOLERANCE);
                if (rank <= 1)
                    continue;
                fit->coefficients_ = RegressionQR::Recover(ws, rank);
                for (double value : fit->coefficients_)
                    REQUIRE2(std::isfinite(value), "InvalidRegressionInput: non-finite multivariate coefficients", ScriptError_);
                fit->effectiveRank_ = rank;
                fit->solver_ = "PivotedQR";
                if (rank < powers.size())
                    fit->fallbackReason_ = sigmaFloor ? "SigmaFloor" : "RankDeficient";
                else if (candidate < degree)
                    fit->fallbackReason_ = "ConditionPathsBelowMin";
                return true;
            }
            return false;
        }
    } // namespace

    ExerciseRegression_ SolveMultivariateExerciseRegression(const MultivariateRegressionRows_& rows, int degree) {
        ValidateRows(rows, degree);
        ExerciseRegression_ fit;
        fit.means_.Resize(rows.nFeatures_);
        fit.sigmas_ = Vector_<>(rows.nFeatures_, 1.0);
        Vector_<> m2(rows.nFeatures_, 0.0);
        const auto compact = CompactIncludedRows(rows);
        const double targetMean = CollectMoments(compact, &fit, &m2);
        if (!fit.numCondTrue_) {
            ConstantFit(&fit, 0.0, "ConditionPathsBelowMin");
            return fit;
        }
        const bool sigmaFloor = NormalizeFeatures(m2, &fit);
        if (TryPolynomialFit(compact, degree, sigmaFloor, &fit))
            return fit;
        fit.powers_.clear();
        ConstantFit(&fit, targetMean,
                    fit.numCondTrue_ < PATHS_PER_BASIS * BasisPowers(rows.nFeatures_, 1).size() ? "ConditionPathsBelowMin"
                                                                                                : (sigmaFloor ? "SigmaFloor" : "IllConditioned"));
        return fit;
    }
} // namespace Dal::Script
