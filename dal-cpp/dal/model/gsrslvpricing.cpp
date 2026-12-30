#include <dal/platform/platform.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <mutex>
#include <optional>
#include <set>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/curve/tapeguard.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/random/pseudorandom.hpp>
#include <dal/math/random/sobolbatch_internal.hpp>
#include <dal/model/gsrslv.hpp>
#include <dal/model/gsrslvpricinginternal.hpp>

namespace Dal {
    namespace {
        struct Term_ {
            double coefficient_;
            struct Observation_ {
                size_t sample_, slot_;
                int power_;
            };
            Vector_<Observation_> powers_;
            size_t discountFrom_ = std::numeric_limits<size_t>::max();

            template <class T_> T_ Value(const AAD::Scenario_<T_>& path, size_t exercise) const {
                T_ amount(coefficient_);
                for (const auto& observation : powers_)
                    if (observation.slot_ != std::numeric_limits<size_t>::max()) {
                        const auto& value = path[observation.sample_].observations_[observation.slot_];
                        amount = observation.power_ == 1 ? T_(amount * value) : T_(amount / value);
                    }
                if (discountFrom_ != std::numeric_limits<size_t>::max())
                    amount *= path[exercise].numeraire_ / path[discountFrom_].numeraire_;
                return amount;
            }
        };

        struct Payoff_ {
            size_t sample_;
            Vector_<Term_> terms_;
            Vector_<Term_> conditional_;

            template <class T_> T_ Sum(const Vector_<Term_>& terms, const AAD::Scenario_<T_>& path) const {
                T_ value(0.0);
                for (const auto& term : terms)
                    value += term.Value(path, sample_);
                return value;
            }

            template <class T_> T_ Positive(const T_& value, const AAD::Scenario_<T_>& path) const {
                if constexpr (std::is_same_v<T_, AAD::Jit::RecordNumber_>)
                    return Dal::max(T_(0.0), value) / path[sample_].numeraire_;
                REQUIRE(std::isfinite(AAD::Value(value)), "InvalidGSRSLVPricing: payoff overflow");
                const T_ price = AAD::Value(value) > 0.0 ? T_(value / path[sample_].numeraire_) : T_(0.0);
                REQUIRE(std::isfinite(AAD::Value(price)), "InvalidGSRSLVPricing: payoff overflow");
                return price;
            }
        };

        Vector_<GSRMonteCarloPrice_> SamplingPrices(const Vector_<>& means, const Vector_<>& squares, const Vector_<>& conditional, int pairs) {
            Vector_<GSRMonteCarloPrice_> result;
            for (size_t i = 0; i < means.size(); ++i) {
                const double error = std::sqrt(std::max(0.0, squares[i]) / (pairs * static_cast<double>(pairs - 1)));
                REQUIRE(std::isfinite(means[i]) && std::isfinite(squares[i]) && std::isfinite(error),
                        "InvalidGSRSLVPricing: sampling moments overflow");
                REQUIRE(std::isfinite(conditional[i]), "InvalidGSRSLVPricing: conditional refinement overflow");
                result.push_back({means[i], error, std::max(0.0, conditional[i])});
            }
            return result;
        }

        class PayoffBuilder_ {
            const GSRSLVModelData_& data_;
            AAD::GSR_<> rates_;
            Vector_<Date_> expiries_;
            Vector_<AAD::SampleDef_> definitions_;
            Date_ lastExercise_;

            double Time(const Date_& date) const {
                REQUIRE(date.IsValid() && date >= data_.gaussian_->curve_->evaluationDate_ && date <= data_.gaussian_->curve_->nodeDates_.back(),
                        "InvalidGSRSLVPricing: date outside curve horizon");
                return (date - data_.gaussian_->curve_->evaluationDate_) / DAYS_PER_YEAR;
            }

            size_t Slot(size_t sample, const Date_& maturity) {
                REQUIRE(maturity >= expiries_[sample], "InvalidGSRSLVPricing: maturity precedes exercise");
                static_cast<void>(Time(maturity));
                if (maturity == expiries_[sample])
                    return std::numeric_limits<size_t>::max();
                const String_ name = "IR[" + data_.gaussian_->curve_->currency_ + ",DF," + Date::ToString(maturity) + "]";
                auto& names = definitions_[sample].indexNames_;
                const auto found = std::find(names.begin(), names.end(), name);
                if (found != names.end())
                    return static_cast<size_t>(found - names.begin());
                names.push_back(name);
                return names.size() - 1;
            }

            size_t Sample(const Date_& date) const {
                return static_cast<size_t>(std::lower_bound(expiries_.begin(), expiries_.end(), date) - expiries_.begin());
            }

            Term_::Observation_ Observation(size_t sample, const Date_& date, int power = 1) { return {sample, Slot(sample, date), power}; }

            double ProjectionScale(const FloatingCoupon_& coupon) const {
                REQUIRE(coupon.fixing_.IsValid() && coupon.fixing_ <= coupon.start_ && coupon.start_ < coupon.end_ && coupon.end_ <= coupon.payment_,
                        "InvalidGSRSLVPricing: invalid floating coupon schedule");
                REQUIRE(std::isfinite(coupon.indexAccrual_) && coupon.indexAccrual_ > 0.0 && std::isfinite(coupon.couponAccrual_) &&
                            coupon.couponAccrual_ > 0.0,
                        "InvalidGSRSLVPricing: accruals must be finite and positive");
                const double start = Time(coupon.start_), end = Time(coupon.end_);
                const double scale = std::exp(rates_.InitialLogProjection(start, coupon.tenor_) - rates_.InitialLogProjection(end, coupon.tenor_) -
                                              rates_.InitialLogDiscount(start) + rates_.InitialLogDiscount(end));
                REQUIRE(std::isfinite(scale) && scale > 0.0, "InvalidGSRSLVPricing: projection scale overflow or underflow");
                return scale;
            }

            static bool NeedsContinuation(const FloatingCoupon_& coupon, const Date_& exercise) {
                return coupon.fixing_ > exercise && (coupon.fixing_ != coupon.start_ || coupon.payment_ != coupon.end_);
            }

            void Floating(Payoff_* payoff, const FloatingCoupon_& coupon, double sign) {
                static_cast<void>(Time(coupon.fixing_));
                const double scale = ProjectionScale(coupon);
                const double accrual = sign * coupon.couponAccrual_ / coupon.indexAccrual_;
                REQUIRE(std::isfinite(accrual), "InvalidGSRSLVPricing: coupon accrual ratio overflow");
                const auto exercise = expiries_[payoff->sample_];
                const bool conditional = NeedsContinuation(coupon, exercise);
                const size_t fixing = conditional || coupon.fixing_ < exercise ? Sample(coupon.fixing_) : payoff->sample_;
                const size_t paySample = conditional ? fixing : payoff->sample_;
                const auto start = Observation(fixing, coupon.start_), end = Observation(fixing, coupon.end_, -1),
                           pay = Observation(paySample, coupon.payment_);
                auto& terms = conditional ? payoff->conditional_ : payoff->terms_;
                const size_t discount = conditional ? fixing : std::numeric_limits<size_t>::max();
                terms.push_back({accrual * scale, {start, end, pay}, discount});
                terms.push_back({-accrual, {pay}, discount});
            }

            void Build(Payoff_* payoff, const BondOption_& option, double sign) {
                REQUIRE(option.strike_ >= 0.0, "InvalidGSRSLVPricing: bond strike must be nonnegative");
                payoff->terms_ = {{sign, {Observation(payoff->sample_, option.maturity_)}}, {-sign * option.strike_, {}}};
            }

            void Build(Payoff_* payoff, const Caplet_& option, double sign) {
                Floating(payoff,
                         {option.expiry_, option.start_, option.end_, option.payment_, option.indexAccrual_, option.couponAccrual_, option.tenor_},
                         sign);
                payoff->terms_.push_back({-sign * option.couponAccrual_ * option.strike_, {Observation(payoff->sample_, option.payment_)}});
            }

            void Build(Payoff_* payoff, const Swaption_& option, double sign) {
                REQUIRE(!option.fixed_.empty() && !option.floating_.empty(), "InvalidGSRSLVPricing: swap legs must be nonempty");
                for (const auto& coupon : option.floating_)
                    Floating(payoff, coupon, sign);
                for (const auto& coupon : option.fixed_) {
                    REQUIRE(std::isfinite(coupon.accrual_) && coupon.accrual_ > 0.0,
                            "InvalidGSRSLVPricing: fixed accrual must be finite and positive");
                    payoff->terms_.push_back({-sign * option.strike_ * coupon.accrual_, {Observation(payoff->sample_, coupon.payment_)}});
                }
            }

        public:
            PayoffBuilder_(const GSRSLVModelData_& data, const Vector_<EuropeanRateOption_>& options) : data_(data), rates_(*data.gaussian_) {
                REQUIRE(!options.empty(), "InvalidGSRSLVPricing: options must be nonempty");
                for (const auto& option : options)
                    std::visit([&](const auto& input) { expiries_.push_back(input.expiry_); }, option);
                lastExercise_ = *std::max_element(expiries_.begin(), expiries_.end());
                for (const auto& option : options)
                    if (const auto* swaption = std::get_if<Swaption_>(&option))
                        for (const auto& coupon : swaption->floating_)
                            if (coupon.fixing_ < swaption->expiry_ || NeedsContinuation(coupon, swaption->expiry_))
                                expiries_.push_back(coupon.fixing_);
                std::sort(expiries_.begin(), expiries_.end());
                expiries_.erase(std::unique(expiries_.begin(), expiries_.end()), expiries_.end());
                definitions_.Resize(expiries_.size());
            }

            Payoff_ Build(const EuropeanRateOption_& option) {
                return std::visit(
                    [&](const auto& input) {
                        REQUIRE(std::isfinite(input.strike_), "InvalidGSRSLVPricing: strike must be finite");
                        REQUIRE(input.type_ == OptionType_("CALL") || input.type_ == OptionType_("PUT"),
                                "InvalidGSRSLVPricing: option type must be CALL or PUT");
                        static_cast<void>(Time(input.expiry_));
                        Payoff_ payoff{Sample(input.expiry_), {}, {}};
                        Build(&payoff, input, input.type_ == OptionType_("CALL") ? 1.0 : -1.0);
                        return payoff;
                    },
                    option);
            }

            Vector_<> Timeline() const {
                Vector_<> times;
                for (const auto& expiry : expiries_)
                    times.push_back(Time(expiry));
                return times;
            }
            const Vector_<AAD::SampleDef_>& Definitions() const { return definitions_; }
            size_t OuterSamples() const { return Sample(lastExercise_) + 1; }
        };

        void Negate(Vector_<>* normals) {
            for (auto& value : *normals)
                value = -value;
        }

        std::unique_ptr<PseudoRandom_> Generator(int seed, size_t dimension, size_t firstPair) {
            auto generator = New(RNGType_("MRG32"), seed, dimension, true);
            if (firstPair)
                generator->SkipNormalTo(firstPair);
            return generator;
        }

        size_t InnerOffset(int firstPair, int conditionalPaths) {
            const size_t draws = conditionalPaths / 2;
            REQUIRE(static_cast<size_t>(firstPair) <= std::numeric_limits<size_t>::max() / draws,
                    "InvalidGSRSLVPricing: inner random offset overflows");
            return firstPair * draws;
        }

        using SelectedParameters_ = Vector_<Vector_<AAD::Number_*>>;

        void RegisterParameters(AAD::GSRSLV_<AAD::Number_>* outer,
                                AAD::GSRSLV_<AAD::Number_>* inner,
                                const Vector_<String_>& labels,
                                SelectedParameters_* selected) {
            for (auto* model : {outer, inner}) {
                if (!model)
                    continue;
                const auto& names = model->ParameterLabels();
                const size_t firstSLV = std::find(names.begin(), names.end(), String_("kappa")) - names.begin();
                for (size_t col = 0; col < labels.size(); ++col) {
                    const auto found = std::find(names.begin(), names.end(), labels[col]);
                    REQUIRE(found != names.end(), "InvalidGSRSLVPricing: unknown Jacobian parameter " + labels[col]);
                    REQUIRE(static_cast<size_t>(found - names.begin()) >= firstSLV,
                            "InvalidGSRSLVPricing: Jacobian supports SLV calibration parameters only");
                    auto* parameter = model->Parameters()[found - names.begin()];
                    AAD::PutOnTape(*parameter);
                    (*selected)[col].push_back(parameter);
                }
            }
            AAD::NewRecording(*AAD::Tape());
        }

        void AccumulateJacobian(Vector_<AAD::Number_>* values, const SelectedParameters_& selected, int paths, Matrix_<>* result) {
            for (size_t row = 0; row < values->size(); ++row) {
                AAD::Adjoint((*values)[row]) = 1.0;
                AAD::PropagateToStart(*AAD::Tape());
                for (size_t col = 0; col < selected.size(); ++col)
                    for (auto* parameter : selected[col]) {
                        (*result)(row, col) += AAD::AdjointValue(*parameter) / paths;
                        AAD::Adjoint(*parameter) = 0.0;
                    }
            }
        }

        template <class T_> struct PathBuffer_ {
            AAD::Scenario_<T_> path_, continuation_;
            Vector_<typename AAD::GSRSLV_<T_>::State_> states_;
            Vector_<T_> values_;
            Vector_<> errors_;

            PathBuffer_(const Vector_<AAD::SampleDef_>& outer, const Vector_<AAD::SampleDef_>& all, size_t payoffs)
                : values_(payoffs), errors_(payoffs) {
                AAD::AllocatePath(outer, path_);
                AAD::AllocatePath(all, continuation_);
            }
        };

        template <class T_>
        std::pair<T_, double> Value(const Payoff_& payoff,
                                    const AAD::Scenario_<T_>& outer,
                                    const Vector_<typename AAD::GSRSLV_<T_>::State_>& states,
                                    const AAD::GSRSLV_<T_>* inner,
                                    const Vector_<Vector_<>>& draws,
                                    AAD::Scenario_<T_>* path) {
            const T_ direct = payoff.Sum(payoff.terms_, outer);
            if (payoff.conditional_.empty())
                return {payoff.Positive(direct, outer), 0.0};
            std::copy(outer.begin(), outer.end(), path->begin());
            T_ halves[2]{T_(0.0), T_(0.0)};
            const size_t dimension = inner->SimDimFrom(payoff.sample_), offset = inner->SimDim() - dimension;
            Vector_<> normal(dimension);
            for (size_t pair = 0; pair < draws.size(); ++pair) {
                std::copy(draws[pair].begin() + offset, draws[pair].end(), normal.begin());
                for (int sign : {1, -1}) {
                    inner->GeneratePathFrom(payoff.sample_, states[payoff.sample_], normal, path);
                    halves[pair < draws.size() / 2 ? 0 : 1] += payoff.Sum(payoff.conditional_, *path) / static_cast<double>(draws.size());
                    if (sign == 1)
                        Negate(&normal);
                }
            }
            const T_ fine = payoff.Positive(T_(direct + 0.5 * (halves[0] + halves[1])), outer);
            const T_ coarse = 0.5 * (payoff.Positive(T_(direct + halves[0]), outer) + payoff.Positive(T_(direct + halves[1]), outer));
            return {fine, std::max(0.0, AAD::Value(coarse) - AAD::Value(fine))};
        }

        template <class PackT_> struct SlvTlsWorkspace_ {
            std::vector<PackT_> space_;
            std::vector<PackT_> normalsBuf_;
            std::vector<PackT_> outBuf_;
            std::vector<double> rawPacks_;
            Vector_<> draw_;
        };

        template <class PackT_> SlvTlsWorkspace_<PackT_>& SlvWorkspace(size_t spacePacks, size_t normPacks, size_t outPacks, size_t dim) {
            thread_local SlvTlsWorkspace_<PackT_> ws;
            if (ws.space_.size() < spacePacks)
                ws.space_.resize(spacePacks);
            if (ws.normalsBuf_.size() < normPacks)
                ws.normalsBuf_.resize(normPacks);
            if (ws.outBuf_.size() < outPacks)
                ws.outBuf_.resize(outPacks);
            ws.draw_.Resize(dim);
            return ws;
        }

        void CopySlvParameters(const GSRSLVModelData_& data, Vector_<>* out) {
            out->clear();
            out->reserve(2 + static_cast<size_t>(data.leverage_->values_.Rows() * data.leverage_->values_.Cols()));
            out->push_back(data.kappa_);
            out->push_back(data.volOfVol_);
            for (int r = 0; r < data.leverage_->values_.Rows(); ++r)
                for (int c = 0; c < data.leverage_->values_.Cols(); ++c)
                    out->push_back(data.leverage_->values_(r, c));
        }

        template <class PackT_>
        void PackAntitheticPairs(size_t dim,
                                 int pairBase,
                                 int packPairs,
                                 const Vector_<>& flatNormals,
                                 PseudoRandom_* generator,
                                 Vector_<>* draw,
                                 PackT_* dst) {
            for (size_t d = 0; d < dim; ++d)
                dst[d].fill(0.0);
            for (int k = 0; k < packPairs; ++k) {
                const double* src = nullptr;
                if (generator) {
                    generator->FillNormal(draw);
                    src = draw->data();
                } else {
                    src = flatNormals.data() + static_cast<size_t>(pairBase + k) * dim;
                }
                for (size_t d = 0; d < dim; ++d) {
                    const double z = src[d];
                    dst[d][2 * k] = z;
                    dst[d][2 * k + 1] = -z;
                }
            }
        }

        template <class PackT_>
        void ScatterAntitheticQuad(const double* r, size_t q, size_t d, size_t dim, PackT_* dst) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            if constexpr (LANES == 4) {
                PackT_& p0 = dst[(2U * q) * dim + d];
                p0[0] = r[0];
                p0[1] = -r[0];
                p0[2] = r[1];
                p0[3] = -r[1];
                PackT_& p1 = dst[(2U * q + 1U) * dim + d];
                p1[0] = r[2];
                p1[1] = -r[2];
                p1[2] = r[3];
                p1[3] = -r[3];
            } else {
                PackT_& p0 = dst[q * dim + d];
                p0[0] = r[0];
                p0[1] = -r[0];
                p0[2] = r[1];
                p0[3] = -r[1];
                p0[4] = r[2];
                p0[5] = -r[2];
                p0[6] = r[3];
                p0[7] = -r[3];
            }
        }

        template <class PackT_>
        size_t PackAntitheticFullQuads(size_t dim, size_t fullQuads, PseudoRandom_* generator, std::vector<double>* rawBuf, PackT_* dst) {
            if (fullQuads == 0)
                return 0;
            const size_t need = fullQuads * dim * 4U;
            if (rawBuf->size() < need)
                rawBuf->resize(need);
            if (!Detail::TryFillNormalPacks(generator, rawBuf->data(), fullQuads))
                return 0;
            for (size_t q = 0; q < fullQuads; ++q)
                for (size_t d = 0; d < dim; ++d)
                    ScatterAntitheticQuad(rawBuf->data() + (q * dim + d) * 4U, q, d, dim, dst);
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            return LANES == 4 ? (2U * fullQuads) : fullQuads;
        }

        template <class PackT_>
        void PackAntitheticTileFromGenerator(size_t dim,
                                             int pairCount,
                                             PseudoRandom_* generator,
                                             Vector_<>* draw,
                                             std::vector<double>* rawBuf,
                                             PackT_* dst) {
            if (dim == 0 || pairCount <= 0)
                return;
            constexpr int PAIRS_PER_PACK = static_cast<int>((sizeof(PackT_) / sizeof(double)) / 2);
            size_t packCursor = PackAntitheticFullQuads(dim, static_cast<size_t>(pairCount / 4), generator, rawBuf, dst);
            int donePairs = static_cast<int>(packCursor * static_cast<size_t>(PAIRS_PER_PACK));
            static const Vector_<> emptyFlat;
            while (donePairs < pairCount) {
                const int count = std::min(PAIRS_PER_PACK, pairCount - donePairs);
                PackAntitheticPairs(dim, 0, count, emptyFlat, generator, draw, dst + packCursor * dim);
                donePairs += count;
                ++packCursor;
            }
        }

        template <class PackT_>
        void FillPrepackedAntithetic(int seed, size_t dim, size_t pairs, std::vector<PackT_>* out) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            constexpr size_t PAIRS_PER_PACK = LANES / 2;
            const size_t totalPacks = (pairs + PAIRS_PER_PACK - 1) / PAIRS_PER_PACK;
            out->resize(totalPacks * std::max<size_t>(1, dim));
            if (dim == 0 || pairs == 0)
                return;
            auto* pool = ThreadPool_::GetInstance();
            const size_t nThreads = pool->NumThreads();
            const auto fillRange = [&](size_t firstPair, size_t lastPair) {
                auto generator = Generator(seed, dim, firstPair);
                Vector_<> draw(dim);
                std::vector<double> rawBuf;
                const size_t packStart = firstPair / PAIRS_PER_PACK;
                PackAntitheticTileFromGenerator(dim, static_cast<int>(lastPair - firstPair), generator.get(), &draw, &rawBuf,
                                                out->data() + packStart * dim);
            };
            if (pairs < 512 || nThreads <= 1) {
                fillRange(0, pairs);
                return;
            }
            // Align chunk boundaries to 4 pairs (exact multiple of both AVX2 and AVX-512 antithetic packs).
            const size_t rawChunk = std::max<size_t>(128, (pairs + 4 * nThreads - 1) / (4 * nThreads));
            const size_t chunkPairs = ((rawChunk + 3U) / 4U) * 4U;
            const size_t nChunks = (pairs + chunkPairs - 1) / chunkPairs;
            pool->ParallelFor(nChunks, [&](size_t begin, size_t end) {
                for (size_t c = begin; c < end; ++c) {
                    const size_t p0 = c * chunkPairs;
                    const size_t p1 = std::min(pairs, p0 + chunkPairs);
                    fillRange(p0, p1);
                }
            });
        }

        template <class PackT_>
        void FillPriceTileNormals(size_t dim,
                                  int pairIdx,
                                  int endPair,
                                  size_t packs,
                                  const Vector_<>& flatNormals,
                                  PseudoRandom_* generator,
                                  Vector_<>* draw,
                                  std::vector<double>* rawBuf,
                                  PackT_* dst) {
            if (generator) {
                PackAntitheticTileFromGenerator(dim, endPair - pairIdx, generator, draw, rawBuf, dst);
                return;
            }
            constexpr int PAIRS_PER_PACK = static_cast<int>((sizeof(PackT_) / sizeof(double)) / 2);
            for (size_t p = 0; p < packs; ++p) {
                const int base = pairIdx + static_cast<int>(p) * PAIRS_PER_PACK;
                const int count = std::min(PAIRS_PER_PACK, endPair - base);
                PackAntitheticPairs(dim, base, count, flatNormals, nullptr, draw, dst + p * dim);
            }
        }

        template <class PackT_>
        bool ScanRowOutputs(const PackT_& outPack, size_t liveLanes, bool* anyNonZero) {
            *anyNonZero = false;
            for (size_t lane = 0; lane < liveLanes; ++lane) {
                const double v = outPack[lane];
                if (!std::isfinite(v))
                    return false;
                if (v != 0.0)
                    *anyNonZero = true;
            }
            return true;
        }

        template <class PackT_>
        bool AccumulateRowGrads(
            const AAD::Jit::Kernel_& kernel, size_t row, size_t liveLanes, const Vector_<size_t>& cols, const PackT_* space, Matrix_<>* acc) {
            for (size_t c = 0; c < cols.size(); ++c) {
                const auto& grad = space[kernel.primalPacks_ + cols[c]];
                double sum = 0.0;
                for (size_t lane = 0; lane < liveLanes; ++lane)
                    sum += grad[lane];
                if (!std::isfinite(sum))
                    return false;
                (*acc)(static_cast<int>(row), static_cast<int>(c)) += sum;
            }
            return true;
        }

        template <class PackT_>
        bool AccumulateJacobianTileGrads(
            const PackT_* adjoints, const PackT_& payoffAcc, size_t lanes, const Vector_<size_t>& cols, Matrix_<>* acc) {
            for (size_t lane = 0; lane < lanes; ++lane)
                if (!std::isfinite(payoffAcc[lane]))
                    return false;
            for (size_t c = 0; c < cols.size(); ++c) {
                double sum = 0.0;
                for (size_t lane = 0; lane < lanes; ++lane)
                    sum += adjoints[cols[c]][lane];
                if (!std::isfinite(sum))
                    return false;
                (*acc)(0, static_cast<int>(c)) += sum;
            }
            return true;
        }

        template <class PackT_>
        void LoadPackNormals(size_t dim,
                             size_t slvCount,
                             int pairIdx,
                             int count,
                             size_t packIdx,
                             const PackT_* prepacked,
                             const Vector_<>& flatNormals,
                             PseudoRandom_* generator,
                             Vector_<>* draw,
                             PackT_* space) {
            if (prepacked) {
                const PackT_* src = prepacked + packIdx * dim;
                for (size_t d = 0; d < dim; ++d)
                    space[slvCount + d] = src[d];
                return;
            }
            PackAntitheticPairs(dim, pairIdx, count, flatNormals, generator, draw, space + slvCount);
        }

        struct CompiledSlvKernel_ {
            struct LazyAad_ {
                std::mutex mutex_;
                std::optional<AAD::Jit::Kernel_> kernel_;
                bool failed_ = false;
            };

            AAD::Jit::Graph_ graph_;
            AAD::Jit::Kernel_ fwdKernel_;
            std::shared_ptr<LazyAad_> aad_;
            size_t slvCount_ = 0;
            size_t dim_ = 0;
            size_t payoffs_ = 0;
            Vector_<String_> slvLabels_;
            Handle_<MultiFactorGSRModelData_> gaussian_;
            Vector_<> rateShifts_;
            Vector_<> leverageTimes_;
            Vector_<> varianceCorrelations_;
            double maxStep_ = 0.0;

            [[nodiscard]] bool MatchesGeometry(const GSRSLVModelData_& data) const {
                return data.gaussian_.get() == gaussian_.get() && data.leverage_->rateShifts_ == rateShifts_ &&
                       data.leverage_->times_ == leverageTimes_ && data.varianceCorrelations_ == varianceCorrelations_ &&
                       data.maxStep_ == maxStep_;
            }

            [[nodiscard]] bool ResolveLabelColumns(const Vector_<String_>& labels, Vector_<size_t>* cols) const {
                cols->clear();
                cols->reserve(labels.size());
                for (const auto& label : labels) {
                    const auto it = std::find(slvLabels_.begin(), slvLabels_.end(), label);
                    if (it == slvLabels_.end())
                        return false;
                    cols->push_back(static_cast<size_t>(it - slvLabels_.begin()));
                }
                return true;
            }

            [[nodiscard]] const AAD::Jit::Kernel_* EnsureAadKernel() const {
                std::lock_guard<std::mutex> lock(aad_->mutex_);
                if (aad_->kernel_)
                    return &*aad_->kernel_;
                if (aad_->failed_)
                    return nullptr;
                try {
                    const auto start = std::chrono::steady_clock::now();
                    auto kernel = AAD::Jit::CompileWide(graph_);
                    if (!kernel.cacheHit_)
                        AAD::Jit::CountCompile(kernel.codeBytes_,
                                               std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
                    aad_->kernel_.emplace(std::move(kernel));
                    return &*aad_->kernel_;
                } catch (const AAD::Jit::Unsupported_&) {
                    aad_->failed_ = true;
                    return nullptr;
                } catch (const Exception_&) {
                    aad_->failed_ = true;
                    return nullptr;
                }
            }

            static std::optional<CompiledSlvKernel_> BuildKernel(const GSRSLVModelData_& data,
                                                                 const Vector_<>& outerTimeline,
                                                                 const Vector_<AAD::SampleDef_>& outerDefinitions,
                                                                 const Vector_<Payoff_>& payoffs) {
                const auto start = std::chrono::steady_clock::now();
                AAD::GSRSLV_<AAD::Jit::RecordNumber_> model(data);
                model.Allocate(outerTimeline, outerDefinitions);
                const auto& names = model.ParameterLabels();
                const size_t firstSLV = static_cast<size_t>(std::find(names.begin(), names.end(), String_("kappa")) - names.begin());
                const size_t totalParams = model.Parameters().size();
                if (firstSLV >= totalParams)
                    return std::nullopt;
                AAD::Jit::RecordScope_ scope;
                for (size_t p = firstSLV; p < totalParams; ++p)
                    *model.Parameters()[p] = scope.MarkInput(AAD::Value(*model.Parameters()[p]));
                model.Init(outerTimeline, outerDefinitions);
                const size_t dim = model.SimDim();
                Vector_<AAD::Jit::RecordNumber_> recNormals(dim);
                for (size_t d = 0; d < dim; ++d)
                    recNormals[d] = scope.MarkInputNoDiff(0.0);
                AAD::Scenario_<AAD::Jit::RecordNumber_> path;
                AAD::AllocatePath(outerDefinitions, path);
                model.GenerateRecordedPath(recNormals, &path);
                for (const auto& payoff : payoffs)
                    scope.MarkOutput(payoff.Positive(payoff.Sum(payoff.terms_, path), path));
                auto graph = scope.BuildGraph();
                auto fwdKernel = AAD::Jit::CompileWide(graph, AAD::Jit::EntryProfile_::FORWARD_BATCH);
                if (!fwdKernel.cacheHit_)
                    AAD::Jit::CountCompile(fwdKernel.codeBytes_, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
                CompiledSlvKernel_ out;
                out.graph_ = std::move(graph);
                out.fwdKernel_ = std::move(fwdKernel);
                out.aad_ = std::make_shared<LazyAad_>();
                out.slvCount_ = totalParams - firstSLV;
                out.dim_ = dim;
                out.payoffs_ = payoffs.size();
                out.slvLabels_ = Vector_<String_>(names.begin() + firstSLV, names.end());
                out.gaussian_ = data.gaussian_;
                out.rateShifts_ = data.leverage_->rateShifts_;
                out.leverageTimes_ = data.leverage_->times_;
                out.varianceCorrelations_ = data.varianceCorrelations_;
                out.maxStep_ = data.maxStep_;
                return out;
            }

            static std::optional<CompiledSlvKernel_> TryBuild(const GSRSLVModelData_& data,
                                                              const Vector_<>& outerTimeline,
                                                              const Vector_<AAD::SampleDef_>& outerDefinitions,
                                                              const Vector_<Payoff_>& payoffs) {
                if (!AAD::CaptureEngine().jit_ || !AAD::Jit::Available() || payoffs.empty())
                    return std::nullopt;
                try {
                    return BuildKernel(data, outerTimeline, outerDefinitions, payoffs);
                } catch (const AAD::Jit::Unsupported_&) {
                    return std::nullopt;
                } catch (const Exception_&) {
                    return std::nullopt;
                }
            }

            template <class PackT_>
            bool AccumulatePricePack(const PackT_* packOut, int count, int* pairIdx, Vector_<>* means, Vector_<>* squares) const {
                for (int k = 0; k < count; ++k, ++(*pairIdx)) {
                    for (size_t i = 0; i < payoffs_; ++i) {
                        const double v0 = packOut[i][2 * k], v1 = packOut[i][2 * k + 1];
                        if (!std::isfinite(v0) || !std::isfinite(v1))
                            return false;
                        const double avg = 0.5 * (v0 + v1);
                        const double delta = avg - (*means)[i];
                        (*means)[i] += delta / static_cast<double>(*pairIdx + 1);
                        (*squares)[i] += delta * (avg - (*means)[i]);
                    }
                }
                return true;
            }

            template <class PackT_>
            bool AccumulatePriceTile(const PackT_* outBuf, size_t packs, int pairs, int* pairIdx, Vector_<>* means, Vector_<>* squares) const {
                constexpr int PAIRS_PER_PACK = static_cast<int>((sizeof(PackT_) / sizeof(double)) / 2);
                for (size_t p = 0; p < packs; ++p) {
                    const int count = std::min(PAIRS_PER_PACK, pairs - *pairIdx);
                    if (!AccumulatePricePack(outBuf + p * payoffs_, count, pairIdx, means, squares))
                        return false;
                }
                return true;
            }

            struct PriceChunkResult_ {
                bool ok_ = false;
                int count_ = 0;
                Vector_<> means_;
                Vector_<> squares_;
            };

            template <class PackT_>
            PriceChunkResult_ EvalPriceChunkTyped(const Vector_<>& params,
                                                  int firstPair,
                                                  int lastPair,
                                                  int seed,
                                                  const PackT_* prepacked,
                                                  const Vector_<>& flatNormals) const {
                constexpr int PAIRS_PER_PACK = static_cast<int>((sizeof(PackT_) / sizeof(double)) / 2);
                const size_t tilePacks = 32;
                auto& ws = SlvWorkspace<PackT_>(fwdKernel_.workspacePacks_, tilePacks * std::max<size_t>(1, dim_), tilePacks * payoffs_, dim_);
                for (size_t i = 0; i < slvCount_; ++i)
                    ws.space_[i].fill(params[i]);
                fwdKernel_.Prepare(ws.space_.data());
                auto generator = (!prepacked && flatNormals.empty()) ? Generator(seed, dim_, static_cast<size_t>(firstPair)) : nullptr;
                PriceChunkResult_ res{true, 0, Vector_<>(payoffs_, 0.0), Vector_<>(payoffs_, 0.0)};
                int pairIdx = firstPair;
                size_t packCursor = static_cast<size_t>(firstPair / PAIRS_PER_PACK);
                while (pairIdx < lastPair) {
                    const int batchPairs = std::min(lastPair - pairIdx, static_cast<int>(tilePacks) * PAIRS_PER_PACK);
                    const size_t packs = static_cast<size_t>((batchPairs + PAIRS_PER_PACK - 1) / PAIRS_PER_PACK);
                    const PackT_* normalsPtr = prepacked ? (prepacked + packCursor * dim_) : ws.normalsBuf_.data();
                    if (!prepacked)
                        FillPriceTileNormals(dim_, pairIdx, pairIdx + batchPairs, packs, flatNormals, generator.get(), &ws.draw_, &ws.rawPacks_,
                                             ws.normalsBuf_.data());
                    fwdKernel_.ForwardBatch(ws.space_.data(), normalsPtr, packs, ws.outBuf_.data());
                    packCursor += packs;
                    if (!AccumulatePriceTile(ws.outBuf_.data(), packs, lastPair - firstPair, &res.count_, &res.means_, &res.squares_)) {
                        res.ok_ = false;
                        return res;
                    }
                    pairIdx += batchPairs;
                }
                return res;
            }

            static bool MergePricePartials(const std::vector<PriceChunkResult_>& partials,
                                           size_t payoffs,
                                           Vector_<>* means,
                                           Vector_<>* squares) {
                int totalCount = 0;
                for (const auto& part : partials) {
                    if (!part.ok_)
                        return false;
                    if (totalCount == 0) {
                        *means = part.means_;
                        *squares = part.squares_;
                        totalCount = part.count_;
                        continue;
                    }
                    const double nA = static_cast<double>(totalCount);
                    const double nB = static_cast<double>(part.count_);
                    const double nAB = nA + nB;
                    for (size_t i = 0; i < payoffs; ++i) {
                        const double delta = part.means_[i] - (*means)[i];
                        (*means)[i] += delta * (nB / nAB);
                        (*squares)[i] += part.squares_[i] + delta * delta * (nA * nB / nAB);
                    }
                    totalCount += part.count_;
                }
                return true;
            }

            template <class PackT_>
            std::vector<PriceChunkResult_> EvalPriceParallelChunks(const Vector_<>& params,
                                                                   int pairs,
                                                                   int chunkPairs,
                                                                   int seed,
                                                                   const PackT_* prepacked,
                                                                   const Vector_<>& flatNormals) const {
                const size_t nChunks = static_cast<size_t>((pairs + chunkPairs - 1) / chunkPairs);
                std::vector<PriceChunkResult_> partials(nChunks);
                ThreadPool_::GetInstance()->ParallelFor(nChunks, [&](size_t begin, size_t end) {
                    for (size_t c = begin; c < end; ++c) {
                        const int p0 = static_cast<int>(c) * chunkPairs;
                        const int p1 = std::min(pairs, p0 + chunkPairs);
                        partials[c] = EvalPriceChunkTyped<PackT_>(params, p0, p1, seed, prepacked, flatNormals);
                    }
                });
                return partials;
            }

            template <class PackT_>
            bool EvalPriceTyped(const GSRSLVModelData_& data,
                                int pairs,
                                int seed,
                                const PackT_* prepacked,
                                const Vector_<>& flatNormals,
                                Vector_<GSRMonteCarloPrice_>* out) const {
                constexpr int PAIRS_PER_PACK = static_cast<int>((sizeof(PackT_) / sizeof(double)) / 2);
                Vector_<> params;
                CopySlvParameters(data, &params);
                const size_t totalPacks = static_cast<size_t>((pairs + PAIRS_PER_PACK - 1) / PAIRS_PER_PACK);
                const size_t nThreads = ThreadPool_::GetInstance()->NumThreads();
                Vector_<> conditional(payoffs_, 0.0);
                if (totalPacks < 32 || nThreads <= 1) {
                    const auto res = EvalPriceChunkTyped<PackT_>(params, 0, pairs, seed, prepacked, flatNormals);
                    if (!res.ok_)
                        return false;
                    *out = SamplingPrices(res.means_, res.squares_, conditional, pairs);
                    return true;
                }
                const size_t rawChunk = std::max<size_t>(16, (totalPacks + 4 * nThreads - 1) / (4 * nThreads));
                const int chunkPairs = static_cast<int>((rawChunk + 1U) & ~size_t{1}) * PAIRS_PER_PACK;
                const auto partials = EvalPriceParallelChunks(params, pairs, chunkPairs, seed, prepacked, flatNormals);
                Vector_<> means(payoffs_, 0.0), squares(payoffs_, 0.0);
                if (!MergePricePartials(partials, payoffs_, &means, &squares))
                    return false;
                *out = SamplingPrices(means, squares, conditional, pairs);
                return true;
            }

            template <class PackT_>
            bool AccumulateJacobianRow(const AAD::Jit::Kernel_& kernel,
                                       size_t row,
                                       size_t liveLanes,
                                       const Vector_<size_t>& cols,
                                       PackT_* space,
                                       Matrix_<>* acc,
                                       size_t* sweeps) const {
                bool anyNonZero = false;
                if (!ScanRowOutputs(space[kernel.outputs_[row]], liveLanes, &anyNonZero))
                    return false;
                if (!anyNonZero)
                    return true;
                auto& seedPack = space[kernel.outputSeeds_[row]];
                for (size_t lane = 0; lane < liveLanes; ++lane)
                    seedPack[lane] = 1.0;
                kernel.ClearAdjoints(space);
                kernel.Reverse(space);
                seedPack.fill(0.0);
                ++(*sweeps);
                AAD::Jit::CountSweep(true);
                return AccumulateRowGrads(kernel, row, liveLanes, cols, space, acc);
            }

            template <class PackT_>
            bool RunSinglePayoffFullPacks(const AAD::Jit::Kernel_& kernel,
                                          const Vector_<size_t>& cols,
                                          int firstPair,
                                          int fullPacks,
                                          const PackT_* prepacked,
                                          const Vector_<>& flatNormals,
                                          PseudoRandom_* generator,
                                          SlvTlsWorkspace_<PackT_>* ws,
                                          Matrix_<>* acc) const {
                constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
                constexpr int PAIRS_PER_PACK = static_cast<int>(LANES / 2);
                const size_t tilePacks = 32;
                const size_t packBase = static_cast<size_t>(firstPair / PAIRS_PER_PACK);
                kernel.ClearAdjoints(ws->space_.data());
                auto& payoffAcc = ws->outBuf_[0];
                payoffAcc.fill(0.0);
                for (int done = 0; done < fullPacks; done += static_cast<int>(tilePacks)) {
                    const size_t packs = static_cast<size_t>(std::min<int>(static_cast<int>(tilePacks), fullPacks - done));
                    const PackT_* normalsPtr = prepacked ? (prepacked + (packBase + static_cast<size_t>(done)) * dim_) : ws->normalsBuf_.data();
                    if (!prepacked) {
                        const int p0 = firstPair + done * PAIRS_PER_PACK;
                        const int p1 = p0 + static_cast<int>(packs) * PAIRS_PER_PACK;
                        FillPriceTileNormals(dim_, p0, p1, packs, flatNormals, generator, &ws->draw_, &ws->rawPacks_, ws->normalsBuf_.data());
                    }
                    if (kernel.RunBatch(ws->space_.data(), normalsPtr, packs, ws->outBuf_.data()) != 0)
                        return false;
                }
                return AccumulateJacobianTileGrads(ws->space_.data() + kernel.primalPacks_, payoffAcc, LANES, cols, acc);
            }

            template <class PackT_>
            bool EvalSinglePayoffChunkTyped(const AAD::Jit::Kernel_& kernel,
                                            const Vector_<size_t>& cols,
                                            int firstPair,
                                            int lastPair,
                                            int seed,
                                            const PackT_* prepacked,
                                            const Vector_<>& flatNormals,
                                            SlvTlsWorkspace_<PackT_>* ws,
                                            Matrix_<>* acc) const {
                constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
                constexpr int PAIRS_PER_PACK = static_cast<int>(LANES / 2);
                auto generator = (!prepacked && flatNormals.empty()) ? Generator(seed, dim_, static_cast<size_t>(firstPair)) : nullptr;
                ws->space_[kernel.outputSeeds_[0]].fill(1.0);
                const int localPairs = lastPair - firstPair;
                const int fullPacks = localPairs / PAIRS_PER_PACK;
                if (fullPacks > 0 &&
                    !RunSinglePayoffFullPacks(kernel, cols, firstPair, fullPacks, prepacked, flatNormals, generator.get(), ws, acc))
                    return false;
                if (const int remPairs = localPairs % PAIRS_PER_PACK; remPairs > 0) {
                    const size_t tailPack = static_cast<size_t>((firstPair / PAIRS_PER_PACK) + fullPacks);
                    LoadPackNormals(dim_, slvCount_, firstPair + fullPacks * PAIRS_PER_PACK, remPairs, tailPack, prepacked, flatNormals,
                                    generator.get(), &ws->draw_, ws->space_.data());
                    kernel.Forward(ws->space_.data());
                    kernel.ClearSeeds(ws->space_.data());
                    size_t tailSweeps = 0;
                    if (!AccumulateJacobianRow(kernel, 0, static_cast<size_t>(2 * remPairs), cols, ws->space_.data(), acc, &tailSweeps))
                        return false;
                }
                AAD::Jit::CountSweep(true);
                return true;
            }

            static std::unique_ptr<PseudoRandom_> MakeChunkGenerator(bool hasPrepacked,
                                                                     const Vector_<>& flatNormals,
                                                                     int seed,
                                                                     size_t dim,
                                                                     int firstPair) {
                if (hasPrepacked || !flatNormals.empty())
                    return nullptr;
                return Generator(seed, dim, static_cast<size_t>(firstPair));
            }

            template <class PackT_>
            bool EvalMultiPayoffPack(const AAD::Jit::Kernel_& kernel,
                                     const Vector_<size_t>& cols,
                                     const PackT_* src,
                                     int count,
                                     SlvTlsWorkspace_<PackT_>* ws,
                                     Matrix_<>* acc,
                                     size_t* sweeps) const {
                for (size_t d = 0; d < dim_; ++d)
                    ws->space_[slvCount_ + d] = src[d];
                kernel.Forward(ws->space_.data());
                for (size_t row = 0; row < payoffs_; ++row)
                    if (!AccumulateJacobianRow(kernel, row, static_cast<size_t>(2 * count), cols, ws->space_.data(), acc, sweeps))
                        return false;
                return true;
            }

            template <class PackT_>
            bool EvalMultiPayoffTile(const AAD::Jit::Kernel_& kernel,
                                     const Vector_<size_t>& cols,
                                     const PackT_* normalsPtr,
                                     size_t packs,
                                     int lastPair,
                                     int* pairIdx,
                                     SlvTlsWorkspace_<PackT_>* ws,
                                     Matrix_<>* acc,
                                     size_t* sweeps) const {
                constexpr int PAIRS_PER_PACK = static_cast<int>((sizeof(PackT_) / sizeof(double)) / 2);
                for (size_t p = 0; p < packs; ++p) {
                    const int count = std::min(PAIRS_PER_PACK, lastPair - *pairIdx);
                    if (!EvalMultiPayoffPack(kernel, cols, normalsPtr + p * dim_, count, ws, acc, sweeps))
                        return false;
                    *pairIdx += count;
                }
                return true;
            }

            template <class PackT_>
            bool EvalMultiPayoffChunkTyped(const AAD::Jit::Kernel_& kernel,
                                           const Vector_<size_t>& cols,
                                           int firstPair,
                                           int lastPair,
                                           int seed,
                                           const PackT_* prepacked,
                                           const Vector_<>& flatNormals,
                                           SlvTlsWorkspace_<PackT_>* ws,
                                           Matrix_<>* acc) const {
                constexpr int PAIRS_PER_PACK = static_cast<int>((sizeof(PackT_) / sizeof(double)) / 2);
                const size_t tilePacks = 32;
                auto generator = MakeChunkGenerator(prepacked != nullptr, flatNormals, seed, dim_, firstPair);
                kernel.ClearSeeds(ws->space_.data());
                size_t sweeps = 0;
                int pairIdx = firstPair;
                size_t packIdx = static_cast<size_t>(firstPair / PAIRS_PER_PACK);
                while (pairIdx < lastPair) {
                    const int batchPairs = std::min(lastPair - pairIdx, static_cast<int>(tilePacks) * PAIRS_PER_PACK);
                    const size_t packs = static_cast<size_t>((batchPairs + PAIRS_PER_PACK - 1) / PAIRS_PER_PACK);
                    const PackT_* normalsPtr = ws->normalsBuf_.data();
                    if (prepacked)
                        normalsPtr = prepacked + packIdx * dim_;
                    else
                        FillPriceTileNormals(dim_, pairIdx, pairIdx + batchPairs, packs, flatNormals, generator.get(), &ws->draw_, &ws->rawPacks_,
                                             ws->normalsBuf_.data());
                    if (!EvalMultiPayoffTile(kernel, cols, normalsPtr, packs, lastPair, &pairIdx, ws, acc, &sweeps))
                        return false;
                    packIdx += packs;
                }
                if (sweeps == 0)
                    AAD::Jit::CountSweep(true);
                return true;
            }

            template <class PackT_>
            bool EvalJacobianChunkTyped(const AAD::Jit::Kernel_& kernel,
                                        const Vector_<>& params,
                                        const Vector_<size_t>& cols,
                                        int firstPair,
                                        int lastPair,
                                        int seed,
                                        const PackT_* prepacked,
                                        const Vector_<>& flatNormals,
                                        Matrix_<>* acc) const {
                const size_t tilePacks = 32;
                auto& ws = SlvWorkspace<PackT_>(kernel.workspacePacks_, tilePacks * std::max<size_t>(1, dim_), payoffs_, dim_);
                for (size_t i = 0; i < slvCount_; ++i)
                    ws.space_[i].fill(params[i]);
                kernel.Prepare(ws.space_.data());
                return payoffs_ == 1
                           ? EvalSinglePayoffChunkTyped(kernel, cols, firstPair, lastPair, seed, prepacked, flatNormals, &ws, acc)
                           : EvalMultiPayoffChunkTyped(kernel, cols, firstPair, lastPair, seed, prepacked, flatNormals, &ws, acc);
            }

            static void AddMatrixInPlace(const Matrix_<>& src, Matrix_<>* dst) {
                for (int r = 0; r < dst->Rows(); ++r)
                    for (int k = 0; k < dst->Cols(); ++k)
                        (*dst)(r, k) += src(r, k);
            }

            static void ScaleMatrixInPlace(double scale, Matrix_<>* dst) {
                for (int r = 0; r < dst->Rows(); ++r)
                    for (int c = 0; c < dst->Cols(); ++c)
                        (*dst)(r, c) *= scale;
            }

            template <class PackT_>
            bool EvalJacobianParallelChunks(const AAD::Jit::Kernel_& kernel,
                                            const Vector_<>& params,
                                            const Vector_<size_t>& cols,
                                            int pairs,
                                            int chunkPairs,
                                            int seed,
                                            const PackT_* prepacked,
                                            const Vector_<>& flatNormals,
                                            Matrix_<>* acc) const {
                const size_t nChunks = static_cast<size_t>((pairs + chunkPairs - 1) / chunkPairs);
                std::vector<Matrix_<>> partials(nChunks, Matrix_<>(static_cast<int>(payoffs_), static_cast<int>(cols.size()), 0.0));
                std::vector<std::uint8_t> okFlags(nChunks, 0);
                ThreadPool_::GetInstance()->ParallelFor(nChunks, [&](size_t begin, size_t end) {
                    for (size_t c = begin; c < end; ++c) {
                        const int p0 = static_cast<int>(c) * chunkPairs;
                        const int p1 = std::min(pairs, p0 + chunkPairs);
                        okFlags[c] =
                            EvalJacobianChunkTyped<PackT_>(kernel, params, cols, p0, p1, seed, prepacked, flatNormals, &partials[c]) ? 1 : 0;
                    }
                });
                for (size_t c = 0; c < nChunks; ++c) {
                    if (!okFlags[c])
                        return false;
                    AddMatrixInPlace(partials[c], acc);
                }
                return true;
            }

            template <class PackT_>
            bool EvalJacobianTyped(const GSRSLVModelData_& data,
                                   const Vector_<size_t>& cols,
                                   int pairs,
                                   int seed,
                                   const PackT_* prepacked,
                                   const Vector_<>& flatNormals,
                                   Matrix_<>* result) const {
                const auto* kernel = EnsureAadKernel();
                if (!kernel)
                    return false;
                constexpr int PAIRS_PER_PACK = static_cast<int>((sizeof(PackT_) / sizeof(double)) / 2);
                Vector_<> params;
                CopySlvParameters(data, &params);
                Matrix_<> acc(static_cast<int>(payoffs_), static_cast<int>(cols.size()), 0.0);
                const size_t totalPacks = static_cast<size_t>((pairs + PAIRS_PER_PACK - 1) / PAIRS_PER_PACK);
                const size_t nThreads = ThreadPool_::GetInstance()->NumThreads();
                bool ok = false;
                if (totalPacks < 32 || nThreads <= 1) {
                    ok = EvalJacobianChunkTyped<PackT_>(*kernel, params, cols, 0, pairs, seed, prepacked, flatNormals, &acc);
                } else {
                    const size_t rawChunk = std::max<size_t>(16, (totalPacks + 4 * nThreads - 1) / (4 * nThreads));
                    const int chunkPairs = static_cast<int>((rawChunk + 1U) & ~size_t{1}) * PAIRS_PER_PACK;
                    ok = EvalJacobianParallelChunks(*kernel, params, cols, pairs, chunkPairs, seed, prepacked, flatNormals, &acc);
                }
                if (!ok)
                    return false;
                // Record at least one JIT sweep on the caller thread so thread-local SweepStatistics observes parallel chunks.
                AAD::Jit::CountSweep(true);
                ScaleMatrixInPlace(1.0 / static_cast<double>(2 * pairs), &acc);
                *result = std::move(acc);
                return true;
            }
        };
    } // namespace

    namespace GSRSLVPricingInternal {
        struct PreparedPricer_::Data_ {
            Vector_<Payoff_> payoffs_;
            Vector_<> timeline_;
            Vector_<AAD::SampleDef_> definitions_;
            size_t outerSamples_;
            bool conditional_;
            Vector_<> flatNormals_;
            std::vector<AAD::Jit::Pack_> packed4_;
            std::vector<AAD::Jit::Pack512_> packed8_;
            size_t dimension_;
            GSRMonteCarloSettings_ settings_;
            std::optional<CompiledSlvKernel_> compiled_;

            [[nodiscard]] bool HasCachedNormals() const { return !flatNormals_.empty() || !packed4_.empty() || !packed8_.empty(); }

            template <class PackT_> void UnpackPair(const std::vector<PackT_>& packed, int pair, Vector_<>* normals) const {
                constexpr size_t PAIRS_PER_PACK = (sizeof(PackT_) / sizeof(double)) / 2;
                const size_t pack = static_cast<size_t>(pair) / PAIRS_PER_PACK;
                const size_t lane = 2U * (static_cast<size_t>(pair) % PAIRS_PER_PACK);
                const PackT_* src = packed.data() + pack * dimension_;
                for (size_t d = 0; d < dimension_; ++d)
                    (*normals)[d] = src[d][lane];
            }

            void FillNormals(PseudoRandom_* generator, int pair, Vector_<>* normals) const {
                if (generator) {
                    generator->FillNormal(normals);
                } else if (!flatNormals_.empty()) {
                    const double* src = flatNormals_.data() + static_cast<size_t>(pair) * dimension_;
                    std::copy(src, src + dimension_, normals->begin());
                } else if (!packed8_.empty()) {
                    UnpackPair(packed8_, pair, normals);
                } else {
                    UnpackPair(packed4_, pair, normals);
                }
            }

            template <class T_>
            void Draw(const AAD::GSRSLV_<T_>& model,
                      const AAD::GSRSLV_<T_>* inner,
                      const Vector_<>& normals,
                      const Vector_<Vector_<>>& draws,
                      PathBuffer_<T_>* buffer) const {
                if (inner)
                    model.GeneratePathWithStates(normals, &buffer->path_, &buffer->states_);
                else
                    model.GeneratePath(normals, &buffer->path_);
                for (size_t i = 0; i < payoffs_.size(); ++i) {
                    const auto value = Value(payoffs_[i], buffer->path_, buffer->states_, inner, draws, &buffer->continuation_);
                    buffer->values_[i] = value.first;
                    buffer->errors_[i] = value.second;
                }
            }

            template <class T_, class M_, class R_, class F_>
            void Paths(const AAD::GSRSLV_<T_>& model,
                       const AAD::GSRSLV_<T_>* inner,
                       const Vector_<AAD::SampleDef_>& outerDefinitions,
                       M_ mark,
                       R_ reset,
                       F_ consume,
                       int firstPair,
                       int lastPair) const {
                auto generator = HasCachedNormals() ? nullptr : Generator(settings_.seed_, dimension_, firstPair);
                auto innerGenerator = inner ? Generator(static_cast<int>((static_cast<uint64_t>(settings_.seed_) + 104729) % 2147483647),
                                                        inner->SimDim(), InnerOffset(firstPair, settings_.conditionalPaths_))
                                            : nullptr;
                Vector_<Vector_<>> draws;
                if (inner)
                    draws = Vector_<Vector_<>>(settings_.conditionalPaths_ / 2, Vector_<>(inner->SimDim()));
                Vector_<> normals(dimension_);
                PathBuffer_<T_> buffer(outerDefinitions, definitions_, payoffs_.size());
                mark();
                for (int pair = firstPair; pair < lastPair; ++pair) {
                    FillNormals(generator.get(), pair, &normals);
                    for (auto& draw : draws)
                        innerGenerator->FillNormal(&draw);
                    for (int sign : {1, -1}) {
                        reset();
                        Draw(model, inner, normals, draws, &buffer);
                        consume(&buffer.values_, buffer.errors_, pair, sign);
                        if (sign == 1)
                            Negate(&normals);
                    }
                }
            }

            template <class T_, class I_, class M_, class R_, class F_>
            void Samples(const GSRSLVModelData_& data, I_ initialize, M_ mark, R_ reset, F_ consume, int firstPair, int lastPair) const {
                AAD::GSRSLV_<T_> model(data);
                const Vector_<> outerTimeline(timeline_.begin(), timeline_.begin() + outerSamples_);
                const Vector_<AAD::SampleDef_> outerDefinitions(definitions_.begin(), definitions_.begin() + outerSamples_);
                model.Allocate(outerTimeline, outerDefinitions);
                std::unique_ptr<AAD::GSRSLV_<T_>> inner;
                if (conditional_) {
                    inner = std::make_unique<AAD::GSRSLV_<T_>>(data);
                    inner->Allocate(timeline_, definitions_);
                }
                initialize(&model, inner.get());
                model.Init(outerTimeline, outerDefinitions);
                if (inner)
                    inner->Init(timeline_, definitions_);
                REQUIRE(model.SimDim() == dimension_, "InvalidGSRSLVPricing: prepared integration grid changed");
                Paths(model, inner.get(), outerDefinitions, mark, reset, consume, firstPair, lastPair);
            }
            void PopulateCachedNormals(bool cacheNormals) {
                const size_t pairs = settings_.paths_ / 2;
                const size_t dim = std::max(size_t(1), dimension_);
                if (!cacheNormals || pairs > 16777216 / dim)
                    return;
                const size_t packedBytes = 2U * pairs * dimension_ * sizeof(double);
                if (compiled_ && packedBytes <= 64U * 1024U * 1024U) {
                    if (compiled_->fwdKernel_.lanes_ == 8)
                        FillPrepackedAntithetic(settings_.seed_, dimension_, pairs, &packed8_);
                    else
                        FillPrepackedAntithetic(settings_.seed_, dimension_, pairs, &packed4_);
                    return;
                }
                flatNormals_.Resize(pairs * dimension_);
                auto* pool = ThreadPool_::GetInstance();
                const size_t nThreads = pool->NumThreads();
                if (pairs < 512 || nThreads <= 1) {
                    auto generator = New(RNGType_("MRG32"), settings_.seed_, dimension_, true);
                    Vector_<> draw(dimension_);
                    for (size_t p = 0; p < pairs; ++p) {
                        generator->FillNormal(&draw);
                        std::copy(draw.begin(), draw.end(), flatNormals_.begin() + static_cast<std::ptrdiff_t>(p * dimension_));
                    }
                    return;
                }
                const size_t chunkPairs = std::max<size_t>(128, (pairs + 4 * nThreads - 1) / (4 * nThreads));
                const size_t nChunks = (pairs + chunkPairs - 1) / chunkPairs;
                pool->ParallelFor(nChunks, [&](size_t begin, size_t end) {
                    for (size_t c = begin; c < end; ++c) {
                        const size_t p0 = c * chunkPairs;
                        const size_t p1 = std::min(pairs, p0 + chunkPairs);
                        auto generator = Generator(settings_.seed_, dimension_, p0);
                        Vector_<> draw(dimension_);
                        for (size_t p = p0; p < p1; ++p) {
                            generator->FillNormal(&draw);
                            std::copy(draw.begin(), draw.end(), flatNormals_.begin() + static_cast<std::ptrdiff_t>(p * dimension_));
                        }
                    }
                });
            }

            bool TryCompiledPrice(const GSRSLVModelData_& data, Vector_<GSRMonteCarloPrice_>* out) const {
                if (!compiled_ || !AAD::CaptureEngine().jit_ || !compiled_->MatchesGeometry(data))
                    return false;
                const int pairs = settings_.paths_ / 2;
                if (compiled_->fwdKernel_.lanes_ == 8)
                    return compiled_->EvalPriceTyped<AAD::Jit::Pack512_>(
                        data, pairs, settings_.seed_, packed8_.empty() ? nullptr : packed8_.data(), flatNormals_, out);
                return compiled_->EvalPriceTyped<AAD::Jit::Pack_>(
                    data, pairs, settings_.seed_, packed4_.empty() ? nullptr : packed4_.data(), flatNormals_, out);
            }

            bool TryCompiledJacobian(const GSRSLVModelData_& data, const Vector_<String_>& labels, Matrix_<>* out) const {
                if (!compiled_ || !AAD::CaptureEngine().jit_ || !compiled_->MatchesGeometry(data))
                    return false;
                Vector_<size_t> cols;
                if (!compiled_->ResolveLabelColumns(labels, &cols))
                    return false;
                const int pairs = settings_.paths_ / 2;
                if (compiled_->fwdKernel_.lanes_ == 8)
                    return compiled_->EvalJacobianTyped<AAD::Jit::Pack512_>(
                        data, cols, pairs, settings_.seed_, packed8_.empty() ? nullptr : packed8_.data(), flatNormals_, out);
                return compiled_->EvalJacobianTyped<AAD::Jit::Pack_>(
                    data, cols, pairs, settings_.seed_, packed4_.empty() ? nullptr : packed4_.data(), flatNormals_, out);
            }
        };

        PreparedPricer_::PreparedPricer_(const GSRSLVModelData_& data,
                                         const Vector_<EuropeanRateOption_>& options,
                                         const GSRMonteCarloSettings_& settings,
                                         bool cacheNormals) {
            REQUIRE(settings.paths_ >= 4 && settings.paths_ % 2 == 0, "InvalidGSRSLVPricing: paths must be even and at least four");
            REQUIRE(settings.seed_ >= 0, "InvalidGSRSLVPricing: seed must be nonnegative");
            REQUIRE(settings.conditionalPaths_ >= 4 && settings.conditionalPaths_ % 4 == 0,
                    "InvalidGSRSLVPricing: conditional paths must be divisible by four and at least four");
            auto prepared = std::make_shared<Data_>();
            PayoffBuilder_ builder(data, options);
            for (const auto& option : options)
                prepared->payoffs_.push_back(builder.Build(option));
            prepared->timeline_ = builder.Timeline();
            prepared->definitions_ = builder.Definitions();
            prepared->outerSamples_ = builder.OuterSamples();
            prepared->conditional_ =
                std::any_of(prepared->payoffs_.begin(), prepared->payoffs_.end(), [](const auto& payoff) { return !payoff.conditional_.empty(); });
            prepared->settings_ = settings;
            AAD::GSRSLV_<> model(data);
            const Vector_<> outerTimeline(prepared->timeline_.begin(), prepared->timeline_.begin() + prepared->outerSamples_);
            const Vector_<AAD::SampleDef_> outerDefinitions(prepared->definitions_.begin(), prepared->definitions_.begin() + prepared->outerSamples_);
            model.Allocate(outerTimeline, outerDefinitions);
            prepared->dimension_ = model.SimDim();
            if (!prepared->conditional_)
                prepared->compiled_ = CompiledSlvKernel_::TryBuild(data, outerTimeline, outerDefinitions, prepared->payoffs_);
            prepared->PopulateCachedNormals(cacheNormals);
            data_ = std::move(prepared);
        }

        Vector_<GSRMonteCarloPrice_> PreparedPricer_::Price(const GSRSLVModelData_& data) const {
            Vector_<GSRMonteCarloPrice_> compiledOut;
            if (data_->TryCompiledPrice(data, &compiledOut))
                return compiledOut;
            const size_t count = data_->payoffs_.size();
            const int pairs = data_->settings_.paths_ / 2;
            const auto runRange = [&](int firstPair, int lastPair, Vector_<>* means, Vector_<>* squares, Vector_<>* conditional) {
                *means = Vector_<>(count, 0.0);
                *squares = Vector_<>(count, 0.0);
                *conditional = Vector_<>(count, 0.0);
                Vector_<> first(count), firstConditional(count);
                int localCount = 0;
                data_->Samples<double>(
                    data, [](auto*, auto*) {}, [] {}, [] {},
                    [&](auto* values, const auto& errors, int, int sign) {
                        if (sign == 1) {
                            first = *values;
                            firstConditional = errors;
                            return;
                        }
                        ++localCount;
                        for (size_t i = 0; i < count; ++i) {
                            const double value = 0.5 * first[i] + 0.5 * (*values)[i];
                            const double delta = value - (*means)[i];
                            (*means)[i] += delta / localCount;
                            (*squares)[i] += delta * (value - (*means)[i]);
                            (*conditional)[i] += (0.5 * (firstConditional[i] + errors[i]) - (*conditional)[i]) / localCount;
                        }
                    },
                    firstPair, lastPair);
            };
            auto* pool = ThreadPool_::GetInstance();
            const size_t nThreads = pool->NumThreads();
            if (pairs < 64 || nThreads <= 1) {
                Vector_<> means, squares, conditional;
                runRange(0, pairs, &means, &squares, &conditional);
                return SamplingPrices(means, squares, conditional, pairs);
            }
            const int chunkPairs = std::max(16, (pairs + static_cast<int>(4 * nThreads) - 1) / static_cast<int>(4 * nThreads));
            const size_t nChunks = static_cast<size_t>((pairs + chunkPairs - 1) / chunkPairs);
            std::vector<Vector_<>> chunkMeans(nChunks), chunkSquares(nChunks), chunkCond(nChunks);
            std::vector<int> chunkCounts(nChunks, 0);
            pool->ParallelFor(nChunks, [&](size_t begin, size_t end) {
                for (size_t c = begin; c < end; ++c) {
                    const int p0 = static_cast<int>(c) * chunkPairs;
                    const int p1 = std::min(pairs, p0 + chunkPairs);
                    chunkCounts[c] = p1 - p0;
                    runRange(p0, p1, &chunkMeans[c], &chunkSquares[c], &chunkCond[c]);
                }
            });
            Vector_<> means(count, 0.0), squares(count, 0.0), conditional(count, 0.0);
            int totalCount = 0;
            for (size_t c = 0; c < nChunks; ++c) {
                if (totalCount == 0) {
                    means = chunkMeans[c];
                    squares = chunkSquares[c];
                    conditional = chunkCond[c];
                    totalCount = chunkCounts[c];
                    continue;
                }
                const double nA = static_cast<double>(totalCount);
                const double nB = static_cast<double>(chunkCounts[c]);
                const double nAB = nA + nB;
                for (size_t i = 0; i < count; ++i) {
                    const double delta = chunkMeans[c][i] - means[i];
                    means[i] += delta * (nB / nAB);
                    squares[i] += chunkSquares[c][i] + delta * delta * (nA * nB / nAB);
                    conditional[i] += (chunkCond[c][i] - conditional[i]) * (nB / nAB);
                }
                totalCount += chunkCounts[c];
            }
            return SamplingPrices(means, squares, conditional, pairs);
        }

        Matrix_<> PreparedPricer_::Jacobian(const GSRSLVModelData_& data, const Vector_<String_>& labels) const {
            std::set<String_> unique;
            for (const auto& label : labels)
                REQUIRE(unique.insert(label).second, "InvalidGSRSLVPricing: duplicate Jacobian parameter " + label);
            Matrix_<> compiledJac;
            if (data_->TryCompiledJacobian(data, labels, &compiledJac))
                return compiledJac;
            TapeGuard_ guard(AAD::Tape());
            Matrix_<> result(data_->payoffs_.size(), labels.size(), 0.0);
            const int pairs = data_->settings_.paths_ / 2;
            SelectedParameters_ selected(labels.size());
            const auto initialize = [&](auto* outer, auto* inner) { RegisterParameters(outer, inner, labels, &selected); };
            data_->Samples<AAD::Number_>(
                data, initialize, [] { AAD::Mark(*AAD::Tape()); }, [] { AAD::RewindToMark(*AAD::Tape()); },
                [&](auto* values, const auto&, int, int) { AccumulateJacobian(values, selected, data_->settings_.paths_, &result); }, 0, pairs);
            guard.Close();
            return result;
        }

    } // namespace GSRSLVPricingInternal

    Vector_<GSRMonteCarloPrice_>
    PriceGSRSLVEuropeanOptions(const GSRSLVModelData_& data, const Vector_<EuropeanRateOption_>& options, const GSRMonteCarloSettings_& settings) {
        return GSRSLVPricingInternal::PreparedPricer_(data, options, settings, false).Price(data);
    }
} // namespace Dal
