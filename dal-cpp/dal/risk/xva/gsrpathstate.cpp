#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <sstream>

#include <dal/math/matrix/matrixutils.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobol.hpp>
#include <dal/platform/consts.hpp>
#include <dal/risk/xva/gsrpathstate.hpp>
#include <dal/risk/xva/simdaccel.hpp>
#include <dal/utilities/exceptions.hpp>

namespace Dal::Xva {
    namespace {
        double Dot(const Vector_<>& lhs, const Vector_<>& rhs) {
            double result = 0.0;
            for (size_t i = 0; i < lhs.size(); ++i)
                result += lhs[i] * rhs[i];
            return result;
        }

        double Quadratic(const Vector_<>& v, const Matrix_<>& m) {
            double result = 0.0;
            for (int i = 0; i < m.Rows(); ++i)
                for (int j = 0; j < m.Cols(); ++j)
                    result += v[static_cast<size_t>(i)] * m(i, j) * v[static_cast<size_t>(j)];
            return result;
        }

        String_ LowerAscii(const String_& input) {
            std::string out(input.begin(), input.end());
            for (char& ch : out)
                if (ch >= 'A' && ch <= 'Z')
                    ch = static_cast<char>(ch - 'A' + 'a');
            return String_(out);
        }

        String_ CanonicalRsgTag(const XvaSimulationSettings_& settings) {
            const String_ rsg = LowerAscii(settings.rsg_);
            REQUIRE(rsg == "mrg32" || rsg == "irn" || rsg == "sobol" || rsg == "rqmc",
                    "InvalidXvaSimulationSettings: unsupported rsg '" + settings.rsg_ + "'");
            std::ostringstream os;
            os << rsg << ":seed=" << settings.seed_;
            return String_(os.str());
        }

        std::unique_ptr<Random_> CreateGenerator(const XvaSimulationSettings_& settings, size_t dim, size_t absolutePathOffset) {
            const String_ rsg = LowerAscii(settings.rsg_);
            if (rsg == "mrg32") {
                auto gen = New(RNGType_("MRG32"), settings.seed_, dim, true);
                if (absolutePathOffset > 0)
                    gen->SkipNormalTo(absolutePathOffset);
                return gen;
            }
            if (rsg == "irn") {
                auto gen = New(RNGType_("IRN"), settings.seed_, dim, true);
                if (absolutePathOffset > 0)
                    gen->SkipNormalTo(absolutePathOffset);
                return gen;
            }
            if (rsg == "sobol")
                return NewSobol(static_cast<int>(dim), absolutePathOffset, true, false);
            if (rsg == "rqmc")
                return NewDigitallyShiftedSobol(static_cast<int>(dim), absolutePathOffset, static_cast<std::uint64_t>(settings.seed_), true, false);
            THROW("InvalidXvaSimulationSettings: unsupported rsg '" + settings.rsg_ + "'");
        }
        Vector_<Date_> BuildGsrTimeline(const AAD::GSR_<double>& kernel, const Date_& evaluationDate, const Vector_<Date_>& requiredDates) {
            Date_ maxDate = evaluationDate;
            for (const auto& d : requiredDates) {
                REQUIRE(d.IsValid() && d >= evaluationDate, "InvalidGsrPathEngine: required date precedes evaluation date");
                if (d > maxDate)
                    maxDate = d;
            }
            Vector_<Date_> simDates;
            simDates.push_back(evaluationDate);
            for (const auto& d : requiredDates)
                simDates.push_back(d);
            const double maxTime = (maxDate - evaluationDate) / DAYS_PER_YEAR;
            for (const double knot : kernel.RateKnots(maxTime)) {
                const int days = static_cast<int>(std::llround(knot * DAYS_PER_YEAR));
                REQUIRE(std::abs(knot * DAYS_PER_YEAR - days) <= 1e-7, "InvalidGsrPathEngine: GSR knot must align to whole ACT/365 calendar days");
                const Date_ knotDate = evaluationDate.AddDays(days);
                if (knotDate > evaluationDate && knotDate < maxDate)
                    simDates.push_back(knotDate);
            }
            std::sort(simDates.begin(), simDates.end());
            simDates.erase(std::unique(simDates.begin(), simDates.end()), simDates.end());
            return simDates;
        }

        double ComputeNormalQuadratic(const Vector_<>& normals, const Matrix_<>& corrLower) {
            const size_t n = normals.size();
            double variance = 0.0;
            for (size_t col = 0; col < n; ++col) {
                double proj = 0.0;
                for (size_t row = col; row < n; ++row)
                    proj += normals[row] * corrLower(static_cast<int>(row), static_cast<int>(col));
                variance += proj * proj;
            }
            return variance;
        }

        void CorrelateStepNormals(const Matrix_<>& corrLower, const double* z, Vector_<>* correlated) {
            const size_t n = correlated->size();
            for (size_t i = 0; i < n; ++i) {
                double w = 0.0;
                for (size_t j = 0; j <= i; ++j)
                    w += corrLower(static_cast<int>(i), static_cast<int>(j)) * z[j];
                (*correlated)[i] = w;
            }
        }
    } // namespace

    struct GsrPathEngine_::Detail_ {
        static void AdvanceSinglePathSteps(const Vector_<Step_>& steps,
                                           const Matrix_<>& corrLower,
                                           size_t n,
                                           size_t m,
                                           size_t p,
                                           const double* stepNorms,
                                           Vector_<>* correlated,
                                           Vector_<>* state,
                                           GsrPathChunk_* chunk) {
            std::fill(state->begin(), state->end(), 0.0);
            double logNumeraire = 0.0;
            std::fill_n(chunk->MutableState(p, 0), n, 0.0);
            chunk->logNumeraires_[p * m] = 0.0;
            size_t slot = 0;
            for (size_t k = 1; k < m; ++k) {
                const auto& step = steps[k];
                CorrelateStepNormals(corrLower, stepNorms + slot, correlated);
                const double zBridge = stepNorms[slot + n];
                slot += n + 1;
                double dLogN = step.drift_ + step.bridgeVol_ * zBridge;
                for (size_t i = 0; i < n; ++i) {
                    dLogN += step.loading_[i] * (*state)[i] + step.normals_[i] * (*correlated)[i];
                    (*state)[i] += step.stateVol_[i] * (*correlated)[i];
                }
                logNumeraire += dLogN;
                std::copy(state->begin(), state->end(), chunk->MutableState(p, k));
                chunk->logNumeraires_[p * m + k] = logNumeraire;
            }
        }

        template <class PackT_>
        static void AdvancePackedTileSteps(const Vector_<Step_>& steps,
                                           const Matrix_<>& corrLower,
                                           const std::vector<PackT_>& tile,
                                           size_t dim,
                                           size_t packs,
                                           size_t basePath,
                                           size_t n,
                                           size_t m,
                                           Vector_<>* correlated,
                                           Vector_<>* state,
                                           Vector_<>* laneNorms,
                                           GsrPathChunk_* chunk) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            for (size_t pk = 0; pk < packs; ++pk) {
                for (size_t l = 0; l < LANES; ++l) {
                    for (size_t d = 0; d < dim; ++d)
                        (*laneNorms)[d] = tile[pk * dim + d][l];
                    AdvanceSinglePathSteps(steps, corrLower, n, m, basePath + pk * LANES + l, laneNorms->data(), correlated, state, chunk);
                }
            }
        }
    };

    Vector_<> GsrPathEngine_::DiscountedStateMean(double time) const {
        const size_t n = kernel_.NumFactors();
        Vector_<> result(n, 0.0);
        if (time <= 0.0)
            return result;
        const auto knots = kernel_.RateKnots(time);
        const auto& corr = kernel_.FactorCorrelations();
        Vector_<> loading(n, 0.0);
        for (size_t piece = knots.size(); piece-- > 1;) {
            const double width = knots[piece] - knots[piece - 1];
            const auto g = kernel_.FactorVolatilities(knots[piece - 1]);
            const auto h = kernel_.ShortRateLoadings(knots[piece - 1]);
            for (size_t i = 0; i < n; ++i)
                for (size_t j = 0; j < n; ++j)
                    result[i] -= g[i] * g[j] * corr(static_cast<int>(i), static_cast<int>(j)) * (width * loading[j] + 0.5 * width * width * h[j]);
            for (size_t i = 0; i < n; ++i)
                loading[i] += width * h[i];
        }
        return result;
    }

    GsrPathEngine_::GsrPathEngine_(AAD::GSR_<double> kernel,
                                   const String_& modelDigest,
                                   const Vector_<Date_>& requiredDates,
                                   const XvaSimulationSettings_& settings,
                                   PaymentBoundary_ boundary)
        : kernel_(std::move(kernel)), evaluationDate_(*kernel_.EvaluationDate()), settings_(settings) {
        REQUIRE(settings_.nPaths_ > 0 && settings_.chunkSize_ > 0, "InvalidXvaSimulationSettings: nPaths and chunkSize must be positive");
        REQUIRE(boundary != PaymentBoundary_::Value_::_NOT_SET, "InvalidXvaSimulationSettings: payment boundary must be set");
        REQUIRE(!requiredDates.empty(), "InvalidGsrPathEngine: required dates must be non-empty");

        simDates_ = BuildGsrTimeline(kernel_, evaluationDate_, requiredDates);
        simTimes_.Resize(simDates_.size());
        for (size_t i = 0; i < simDates_.size(); ++i)
            simTimes_[i] = Time(simDates_[i]);

        corrLower_ = AAD::CovarianceFactor(kernel_.FactorCorrelations());
        const size_t n = kernel_.NumFactors();
        steps_.Resize(simDates_.size());
        for (size_t k = 1; k < simDates_.size(); ++k) {
            const double from = simTimes_[k - 1];
            const double to = simTimes_[k];
            const double dt = to - from;
            REQUIRE(dt > 0.0, "InvalidGsrPathEngine: non-increasing simulation timeline");

            Step_ step;
            step.advances_ = true;
            step.loading_ = kernel_.GaussianBondLoading(from, to);
            step.stateVol_.Resize(n);
            step.normals_.Resize(n);
            const auto g = kernel_.FactorVolatilities(from);
            const double sqrtDt = std::sqrt(dt);
            for (size_t i = 0; i < n; ++i) {
                step.stateVol_[i] = g[i] * sqrtDt;
                step.normals_[i] = 0.5 * step.loading_[i] * step.stateVol_[i];
            }
            const double variance = ComputeNormalQuadratic(step.normals_, corrLower_);
            step.bridgeVol_ = variance > 0.0 ? std::sqrt(variance / 3.0) : 0.0;
            step.drift_ = kernel_.InitialLogDiscount(from) - kernel_.InitialLogDiscount(to) - Dot(step.loading_, DiscountedStateMean(from)) +
                          0.5 * Quadratic(step.loading_, kernel_.GaussianVariance(from)) + (2.0 / 3.0) * variance;
            steps_[k] = std::move(step);
        }

        identity_.modelDigest_ = modelDigest;
        identity_.numeraireCcy_ = kernel_.Currency();
        identity_.simGrid_ = simDates_;
        identity_.rngSignature_ = CanonicalRsgTag(settings_);
        identity_.pathOffset_ = settings_.pathOffset_;
        identity_.pathCount_ = settings_.nPaths_;
        identity_.boundary_ = boundary;
    }

    GsrPathEngine_::GsrPathEngine_(const GSRModelData_& model,
                                   const Vector_<Date_>& requiredDates,
                                   const XvaSimulationSettings_& settings,
                                   PaymentBoundary_ boundary)
        : GsrPathEngine_(AAD::GSR_<double>(model), ComputeModelDigest(model), requiredDates, settings, boundary) {}

    GsrPathEngine_::GsrPathEngine_(const MultiFactorGSRModelData_& model,
                                   const Vector_<Date_>& requiredDates,
                                   const XvaSimulationSettings_& settings,
                                   PaymentBoundary_ boundary)
        : GsrPathEngine_(AAD::GSR_<double>(model), ComputeModelDigest(model), requiredDates, settings, boundary) {}

    size_t GsrPathEngine_::SimDim() const {
        if (simDates_.size() <= 1)
            return 0;
        return (simDates_.size() - 1) * (kernel_.NumFactors() + 1);
    }

    double GsrPathEngine_::Time(const Date_& date) const {
        REQUIRE(date.IsValid() && date >= evaluationDate_, "InvalidGsrPathDate: date precedes evaluation date");
        return (date - evaluationDate_) / DAYS_PER_YEAR;
    }

    size_t GsrPathEngine_::DateIndex(const Date_& date) const {
        const auto it = std::lower_bound(simDates_.begin(), simDates_.end(), date);
        REQUIRE(it != simDates_.end() && *it == date, "InvalidGsrPathDate: requested date is not on simulation timeline");
        return static_cast<size_t>(it - simDates_.begin());
    }

    bool GsrPathEngine_::HasDate(const Date_& date) const { return std::binary_search(simDates_.begin(), simDates_.end(), date); }

    double GsrPathEngine_::ProjectionScale(const Date_& start, const Date_& end, const String_& projectionTenor) const {
        if (projectionTenor.empty() || String::Equivalent(projectionTenor, "OIS"))
            return 1.0;
        const double ts = Time(start);
        const double te = Time(end);
        const double logProj = kernel_.InitialLogProjection(ts, projectionTenor) - kernel_.InitialLogProjection(te, projectionTenor);
        const double logDisc = kernel_.InitialLogDiscount(ts) - kernel_.InitialLogDiscount(te);
        return std::exp(logProj - logDisc);
    }

    Matrix_<> GsrPathEngine_::StateVariance(double from, double to) const {
        REQUIRE(from <= to, "InvalidGsrInterval: state variance requires from <= to");
        const auto vTo = kernel_.GaussianVariance(to);
        if (from <= 0.0)
            return vTo;
        const auto vFrom = kernel_.GaussianVariance(from);
        Matrix_<> diff(vTo.Rows(), vTo.Cols(), 0.0);
        for (int i = 0; i < vTo.Rows(); ++i)
            for (int j = 0; j < vTo.Cols(); ++j)
                diff(i, j) = vTo(i, j) - vFrom(i, j);
        return diff;
    }

    PreparedBond_ GsrPathEngine_::PrepareBond(const Date_& obsDate, const Date_& maturity) const {
        const double tObs = Time(obsDate);
        const double tMat = Time(maturity);
        REQUIRE(tMat >= tObs, "InvalidGsrBond: maturity precedes observation date");
        if (tMat == tObs)
            return {Vector_<>(kernel_.NumFactors(), 0.0), 0.0};
        auto loading = kernel_.GaussianBondLoading(tObs, tMat);
        const auto mean = DiscountedStateMean(tObs);
        const auto var = kernel_.GaussianVariance(tObs);
        const double intercept =
            kernel_.InitialLogDiscount(tMat) - kernel_.InitialLogDiscount(tObs) + Dot(loading, mean) - 0.5 * Quadratic(loading, var);
        return {std::move(loading), intercept};
    }

    double GsrPathEngine_::EvaluateBond(const PreparedBond_& bond, const double* state) {
        double exponent = bond.intercept_;
        for (size_t i = 0; i < bond.loading_.size(); ++i)
            exponent -= bond.loading_[i] * state[i];
        return std::exp(exponent);
    }

    void GsrPathEngine_::GenerateChunk(size_t localPathOffset, size_t chunkPaths, GsrPathChunk_* chunk) const {
        REQUIRE(chunk != nullptr, "InvalidGsrPathChunk: null chunk output");
        REQUIRE(localPathOffset + chunkPaths <= settings_.nPaths_, "InvalidGsrPathChunk: chunk exceeds configured path count");
        const size_t n = kernel_.NumFactors();
        const size_t m = simDates_.size();
        const size_t absOffset = settings_.pathOffset_ + localPathOffset;
        chunk->Resize(absOffset, chunkPaths, n, m);
        if (chunkPaths == 0 || m == 0)
            return;

        const size_t dim = SimDim();
        if (dim == 0) {
            std::fill(chunk->states_.begin(), chunk->states_.end(), 0.0);
            std::fill(chunk->logNumeraires_.begin(), chunk->logNumeraires_.end(), 0.0);
            return;
        }

        auto gen = CreateGenerator(settings_, dim, absOffset);
        Vector_<> normals(dim);
        Vector_<> correlated(n);
        Vector_<> state(n);
        constexpr size_t LANES = 4;
        constexpr size_t TILE_PACKS = 16;
        const size_t fullPacks = chunkPaths / LANES;
        if (fullPacks > 0) {
            std::vector<AAD::Jit::Pack_> tile(std::min(TILE_PACKS, fullPacks) * dim);
            for (size_t done = 0; done < fullPacks; done += TILE_PACKS) {
                const size_t packs = std::min(TILE_PACKS, fullPacks - done);
                FillSimdNormalsTile(gen.get(), dim, packs, &normals, &tile);
                Detail_::AdvancePackedTileSteps(steps_, corrLower_, tile, dim, packs, done * LANES, n, m, &correlated, &state, &normals, chunk);
            }
        }
        for (size_t p = fullPacks * LANES; p < chunkPaths; ++p) {
            gen->FillNormal(&normals);
            Detail_::AdvanceSinglePathSteps(steps_, corrLower_, n, m, p, normals.data(), &correlated, &state, chunk);
        }
    }
} // namespace Dal::Xva
