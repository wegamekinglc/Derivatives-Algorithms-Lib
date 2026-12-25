#include <array>
#include <limits>
#include <map>

#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/model/dupire.hpp>
#include <dal/model/dupirerisk.hpp>
#include <dal/model/detail/dupirequoteplan.hpp>
#include <dal/platform/platform.hpp>

namespace Dal {
    namespace {
        using SamplePoint_ = std::pair<double, double>;
        using BaseSamples_ = std::map<SamplePoint_, double>;
        using Band_ = std::pair<size_t, size_t>;

        struct StencilBaseEntry_ {
            size_t row_ = 0;
            size_t col_ = 0;
            std::array<double, 5> baseVols_{};
        };

        struct FrozenBase_ {
            double spot_;
            double rate_;
            double dividend_;
            BaseSamples_ samples_;
            Vector_<Band_> bands_;
            Vector_<StencilBaseEntry_> flatEntries_;
        };

        class FrozenIVS_ final : public AAD::IVS_ {
            const BaseSamples_& samples_;

        public:
            explicit FrozenIVS_(const FrozenBase_& base) : IVS_(base.spot_, base.rate_, base.dividend_), samples_(base.samples_) {}
            [[nodiscard]] double ImpliedVol(double strike, double maturity) const override {
                const auto found = samples_.find({strike, maturity});
                REQUIRE(found != samples_.end(), "InvalidDupireCalibration: replay requested an unsampled base coordinate");
                return found->second;
            }
        };

        void ValidateAxis(const Vector_<>& axis, const String_& field) {
            REQUIRE(!axis.empty() && axis.size() <= static_cast<size_t>(std::numeric_limits<int>::max()),
                    "InvalidDupireQuote: empty or oversized axis; field=" + field);
            for (size_t ordinal = 0; ordinal < axis.size(); ++ordinal)
                REQUIRE(std::isfinite(axis[ordinal]) && axis[ordinal] > 0.0 && (ordinal == 0 || axis[ordinal] > axis[ordinal - 1]),
                        "InvalidDupireQuote: axis must be finite, positive and strictly increasing; field=" + field);
        }

        void ValidateSpacing(const Vector_<>& axis, double spacing, bool addSpacing) {
            REQUIRE(std::isfinite(spacing) && spacing > 0.0, "InvalidDupireCalibration: grid spacing must be finite and positive");
            const double low = addSpacing ? std::min(axis.front(), spacing) : axis.front();
            const double high = addSpacing ? std::max(axis.back(), spacing) : axis.back();
            REQUIRE(high == low || spacing >= high - std::nextafter(high, 0.0),
                    "InvalidDupireCalibration: grid spacing is below coordinate precision");
            REQUIRE((high - low) / spacing < std::numeric_limits<int>::max() - 2.0,
                    "InvalidDupireCalibration: grid spacing exceeds the supported fill extent");
        }

        void ValidateInputs(const DupireRiskInputs_& inputs) {
            ValidateAxis(inputs.quoteStrikes_, "quoteStrikes");
            ValidateAxis(inputs.quoteMaturities_, "quoteMaturities");
            ValidateAxis(inputs.inclusionSpots_, "inclusionSpots");
            ValidateAxis(inputs.inclusionTimes_, "inclusionTimes");
            REQUIRE(inputs.quoteSpreads_.Rows() == static_cast<int>(inputs.quoteStrikes_.size()) &&
                        inputs.quoteSpreads_.Cols() == static_cast<int>(inputs.quoteMaturities_.size()),
                    "InvalidDupireQuote: spread matrix must match strike/maturity axes");
            for (double spread : inputs.quoteSpreads_)
                REQUIRE(std::isfinite(spread), "InvalidDupireQuote: non-finite spread");
            ValidateSpacing(inputs.inclusionSpots_, inputs.maxSpotSpacing_, false);
            ValidateSpacing(inputs.inclusionTimes_, inputs.maxTimeSpacing_, true);
        }

        std::array<SamplePoint_, 5> StencilPoints(double strike, double maturity) {
            const double dt = 1e-4 * maturity;
            const double ds = 1e-4 * strike;
            return {{{strike, maturity}, {strike, maturity - dt}, {strike, maturity + dt}, {strike - ds, maturity}, {strike + ds, maturity}}};
        }

        double SampleBase(const AAD::IVS_& source, const SamplePoint_& point, BaseSamples_* samples) {
            const auto found = samples->find(point);
            if (found != samples->end())
                return found->second;
            const double vol = source.ImpliedVol(point.first, point.second);
            REQUIRE(std::isfinite(vol) && vol >= 0.0, "InvalidDupireCalibration: base implied volatility must be finite and nonnegative");
            samples->emplace(point, vol);
            return vol;
        }

        Band_ StableBand(const FrozenIVS_& ivs, const Vector_<>& spots, double maturity) {
            const double atmCall = ivs.Call(ivs.Spot(), maturity);
            const double width = 2.5 * atmCall * M_SQRT_2_PI;
            REQUIRE(std::isfinite(width) && width >= 0.0, "InvalidDupireCalibration: non-finite or negative base ATM call band");
            const auto low = std::lower_bound(spots.begin(), spots.end(), ivs.Spot() - width);
            const auto high = std::upper_bound(spots.begin(), spots.end(), ivs.Spot() + width);
            REQUIRE(low < high, "InvalidDupireCalibration: no spot nodes inside stable calibration band");
            return {static_cast<size_t>(low - spots.begin()), static_cast<size_t>(high - spots.begin())};
        }

        FrozenBase_ FreezeBase(const AAD::IVS_& source, const Vector_<>& spots, const Vector_<>& times) {
            FrozenBase_ base{source.Spot(), source.Rate(), source.DividendYield(), {}, {}, {}};
            REQUIRE(std::isfinite(base.spot_) && base.spot_ > 0.0 && std::isfinite(base.rate_) && std::isfinite(base.dividend_),
                    "InvalidDupireCalibration: spot and deterministic carry must be finite with positive spot");
            const FrozenIVS_ frozen(base);
            for (size_t col = 0; col < times.size(); ++col) {
                const double maturity = times[col];
                SampleBase(source, {base.spot_, maturity}, &base.samples_);
                const auto band = StableBand(frozen, spots, maturity);
                base.bands_.push_back(band);
                for (size_t row = band.first; row < band.second; ++row) {
                    const auto pts = StencilPoints(spots[row], maturity);
                    StencilBaseEntry_ entry{row, col, {}};
                    for (size_t m = 0; m < 5; ++m)
                        entry.baseVols_[m] = SampleBase(source, pts[m], &base.samples_);
                    base.flatEntries_.push_back(entry);
                }
            }
            return base;
        }

        struct AxisBracket_ {
            int lo_ = 0, hi_ = 0;
            double w_ = 0.0;
        };

        AxisBracket_ TimeBracket(const Vector_<>& mats, double t) {
            const auto upper = LowerBound(mats, t);
            const int col = upper == mats.end() ? static_cast<int>(mats.size()) - 1 : static_cast<int>(upper - mats.begin());
            const bool single = upper == mats.end() || col == 0 || IsZero(t - *upper);
            const int lo = single ? col : col - 1;
            return {lo, col, single ? 0.0 : (t - mats[lo]) / (mats[col] - mats[lo])};
        }

        AxisBracket_ StrikeBracket(const Vector_<>& strikes, double k) {
            const int row = static_cast<int>(UpperBound(strikes, k) - strikes.begin());
            if (row == 0)
                return {0, 0, 0.0};
            if (row == static_cast<int>(strikes.size()))
                return {row - 1, row - 1, 0.0};
            return {row - 1, row, (k - strikes[row - 1]) / (strikes[row] - strikes[row - 1])};
        }

        double EvalBilinear(const Matrix_<>& grid, const AxisBracket_& rb, const AxisBracket_& cb) {
            const double lo = cb.lo_ == cb.hi_ ? grid(rb.lo_, cb.lo_) : grid(rb.lo_, cb.lo_) + cb.w_ * (grid(rb.lo_, cb.hi_) - grid(rb.lo_, cb.lo_));
            if (rb.lo_ == rb.hi_)
                return lo;
            const double hi = cb.lo_ == cb.hi_ ? grid(rb.hi_, cb.lo_) : grid(rb.hi_, cb.lo_) + cb.w_ * (grid(rb.hi_, cb.hi_) - grid(rb.hi_, cb.lo_));
            return lo + rb.w_ * (hi - lo);
        }

        void ScatterBilinear(Matrix_<>* adj, const AxisBracket_& rb, const AxisBracket_& cb, double weight) {
            if (weight == 0.0)
                return;
            const double wr0 = 1.0 - rb.w_, wc0 = 1.0 - cb.w_;
            (*adj)(rb.lo_, cb.lo_) += weight * wr0 * wc0;
            if (cb.lo_ != cb.hi_)
                (*adj)(rb.lo_, cb.hi_) += weight * wr0 * cb.w_;
            if (rb.lo_ != rb.hi_) {
                (*adj)(rb.hi_, cb.lo_) += weight * rb.w_ * wc0;
                if (cb.lo_ != cb.hi_)
                    (*adj)(rb.hi_, cb.hi_) += weight * rb.w_ * cb.w_;
            }
        }

        struct MaturityPrecomp_ {
            double t_, inv2Dt_;
            double f0_, df0_, sqrtT0_;
            double f1_, df1_, sqrtT1_;
            double f2_, df2_, sqrtT2_;
            AxisBracket_ cb0_, cb1_, cb2_;
        };

        Vector_<MaturityPrecomp_> PrecomputeMaturities(const FrozenBase_& base, const Vector_<>& times, const Vector_<>& quoteMats) {
            Vector_<MaturityPrecomp_> out;
            out.reserve(times.size());
            const double carry = base.rate_ - base.dividend_;
            for (double t : times) {
                const double dt = 1e-4 * t;
                const double t1 = t - dt, t2 = t + dt;
                out.push_back({t,
                               0.5 / dt,
                               base.spot_ * std::exp(carry * t),
                               std::exp(-base.rate_ * t),
                               std::sqrt(t),
                               base.spot_ * std::exp(carry * t1),
                               std::exp(-base.rate_ * t1),
                               std::sqrt(t1),
                               base.spot_ * std::exp(carry * t2),
                               std::exp(-base.rate_ * t2),
                               std::sqrt(t2),
                               TimeBracket(quoteMats, t),
                               TimeBracket(quoteMats, t1),
                               TimeBracket(quoteMats, t2)});
            }
            return out;
        }

        struct StrikePrecomp_ {
            double k_, kMinus_, kPlus_, inv2Ds_, invDs2_;
            AxisBracket_ rb0_, rbM_, rbP_;
        };

        Vector_<StrikePrecomp_> PrecomputeStrikes(const Vector_<>& spots, const Vector_<>& quoteStrikes) {
            Vector_<StrikePrecomp_> out;
            out.reserve(spots.size());
            for (double k : spots) {
                const double ds = 1e-4 * k;
                out.push_back({k,
                               k - ds,
                               k + ds,
                               0.5 / ds,
                               1.0 / (ds * ds),
                               StrikeBracket(quoteStrikes, k),
                               StrikeBracket(quoteStrikes, k - ds),
                               StrikeBracket(quoteStrikes, k + ds)});
            }
            return out;
        }

        AAD::Jit::Scalar_ JitCallOption(AAD::Jit::Scalar_ f,
                                        AAD::Jit::Scalar_ df,
                                        AAD::Jit::Scalar_ k,
                                        AAD::Jit::Scalar_ sqrtT,
                                        AAD::Jit::Scalar_ sigma) {
            const auto stdDev = sigma * sqrtT;
            const auto dMinus = AAD::Jit::Log(f / k) / stdDev - 0.5 * stdDev;
            const auto dPlus = dMinus + stdDev;
            return df * (f * AAD::Jit::Ncdf(dPlus) - k * AAD::Jit::Ncdf(dMinus));
        }

        AAD::Jit::Graph_ BuildDupireStencilGraph() {
            AAD::Jit::Graph_ g;
            g.active_ = 5;
            g.normals_ = 16;
            std::array<AAD::Jit::Scalar_, 5> s{g.Input(0), g.Input(1), g.Input(2), g.Input(3), g.Input(4)};
            const auto k = g.Input(5), kM = g.Input(6), kP = g.Input(7);
            const auto inv2Dt = g.Input(8), inv2Ds = g.Input(9), invDs2 = g.Input(10);
            const auto f0 = g.Input(11), df0 = g.Input(12), sq0 = g.Input(13);
            const auto f1 = g.Input(14), df1 = g.Input(15), sq1 = g.Input(16);
            const auto f2 = g.Input(17), df2 = g.Input(18), sq2 = g.Input(19);
            const auto carryK = g.Input(20);
            const auto q = g.Param();
            const auto c0 = JitCallOption(f0, df0, k, sq0, s[0]);
            const auto c1 = JitCallOption(f1, df1, k, sq1, s[1]);
            const auto c2 = JitCallOption(f2, df2, k, sq2, s[2]);
            const auto c3 = JitCallOption(f0, df0, kM, sq0, s[3]);
            const auto c4 = JitCallOption(f0, df0, kP, sq0, s[4]);
            const auto ct = (c2 - c1) * inv2Dt;
            const auto ck = (c4 - c3) * inv2Ds;
            const auto ckk = (c3 + c4 - 2.0 * c0) * invDs2;
            const auto lvol = AAD::Jit::Sqrt(2.0 * (ct + q * c0 + carryK * ck) / ckk) / k;
            g.AddOutput(lvol.slot_);
            return g;
        }

        const AAD::Jit::Kernel_& DupireStencilKernel() {
            static const AAD::Jit::Kernel_ rev = AAD::Jit::CompileWide(BuildDupireStencilGraph());
            return rev;
        }

        template <class PackT_>
        void LoadDupireLane(PackT_* space,
                            size_t lane,
                            const StencilBaseEntry_& entry,
                            const StrikePrecomp_& sp,
                            const MaturityPrecomp_& mp,
                            const Matrix_<>& spreads,
                            double carry) {
            const std::array<double, 5> sigmas{entry.baseVols_[0] + EvalBilinear(spreads, sp.rb0_, mp.cb0_),
                                               entry.baseVols_[1] + EvalBilinear(spreads, sp.rb0_, mp.cb1_),
                                               entry.baseVols_[2] + EvalBilinear(spreads, sp.rb0_, mp.cb2_),
                                               entry.baseVols_[3] + EvalBilinear(spreads, sp.rbM_, mp.cb0_),
                                               entry.baseVols_[4] + EvalBilinear(spreads, sp.rbP_, mp.cb0_)};
            for (size_t m = 0; m < 5; ++m) {
                REQUIRE(std::isfinite(sigmas[m]) && sigmas[m] > 0.0,
                        "InvalidDupireQuote: bumped implied volatility must be finite and positive");
                space[m][lane] = sigmas[m];
            }
            space[5][lane] = sp.k_;
            space[6][lane] = sp.kMinus_;
            space[7][lane] = sp.kPlus_;
            space[8][lane] = mp.inv2Dt_;
            space[9][lane] = sp.inv2Ds_;
            space[10][lane] = sp.invDs2_;
            space[11][lane] = mp.f0_;
            space[12][lane] = mp.df0_;
            space[13][lane] = mp.sqrtT0_;
            space[14][lane] = mp.f1_;
            space[15][lane] = mp.df1_;
            space[16][lane] = mp.sqrtT1_;
            space[17][lane] = mp.f2_;
            space[18][lane] = mp.df2_;
            space[19][lane] = mp.sqrtT2_;
            space[20][lane] = carry * sp.k_;
        }

        template <class PackT_> void PadDupireLanes(PackT_* space, size_t count, size_t lanes) {
            for (size_t l = count; l < lanes; ++l)
                for (size_t slot = 0; slot < 21; ++slot)
                    space[slot][l] = space[slot][0];
        }

        double ExactCallAt(double forward, double discount, double strike, double sigma, double sqrtT) {
            const double stdDev = sigma * sqrtT;
            return discount * Distribution::BlackOpt<double>(forward, stdDev, strike, OptionType_("CALL"));
        }

        void FillDupireBandEdges(const FrozenBase_& base, size_t nSpots, Matrix_<>* lVols) {
            for (size_t col = 0; col < base.bands_.size(); ++col) {
                const auto band = base.bands_[col];
                const double loVal = (*lVols)(static_cast<int>(band.first), static_cast<int>(col));
                const double hiVal = (*lVols)(static_cast<int>(band.second - 1), static_cast<int>(col));
                for (size_t row = 0; row < band.first; ++row)
                    (*lVols)(static_cast<int>(row), static_cast<int>(col)) = loVal;
                for (size_t row = band.second; row < nSpots; ++row)
                    (*lVols)(static_cast<int>(row), static_cast<int>(col)) = hiVal;
            }
        }

        double EvaluateAndValidateExactNode(
            const StencilBaseEntry_& e, const StrikePrecomp_& sp, const MaturityPrecomp_& mp, const Matrix_<>& spreads, double rate, double div) {
            const std::array<double, 5> sigmas{e.baseVols_[0] + EvalBilinear(spreads, sp.rb0_, mp.cb0_),
                                               e.baseVols_[1] + EvalBilinear(spreads, sp.rb0_, mp.cb1_),
                                               e.baseVols_[2] + EvalBilinear(spreads, sp.rb0_, mp.cb2_),
                                               e.baseVols_[3] + EvalBilinear(spreads, sp.rbM_, mp.cb0_),
                                               e.baseVols_[4] + EvalBilinear(spreads, sp.rbP_, mp.cb0_)};
            for (double s : sigmas)
                REQUIRE(std::isfinite(s) && s > 0.0, "InvalidDupireQuote: bumped implied volatility must be finite and positive");
            const std::array<double, 5> calls{ExactCallAt(mp.f0_, mp.df0_, sp.k_, sigmas[0], mp.sqrtT0_),
                                              ExactCallAt(mp.f1_, mp.df1_, sp.k_, sigmas[1], mp.sqrtT1_),
                                              ExactCallAt(mp.f2_, mp.df2_, sp.k_, sigmas[2], mp.sqrtT2_),
                                              ExactCallAt(mp.f0_, mp.df0_, sp.kMinus_, sigmas[3], mp.sqrtT0_),
                                              ExactCallAt(mp.f0_, mp.df0_, sp.kPlus_, sigmas[4], mp.sqrtT0_)};
            for (double c : calls)
                REQUIRE(std::isfinite(c), "InvalidDupireCalibration: non-finite stencil call");
            const double dt = 1e-4 * mp.t_, ds = 1e-4 * sp.k_;
            const double centered = calls[3] + calls[4] - 2.0 * calls[0];
            const double scale = std::abs(calls[3]) + std::abs(calls[4]) + 2.0 * std::abs(calls[0]);
            REQUIRE(centered > 8.0 * std::numeric_limits<double>::epsilon() * scale,
                    "InvalidDupireCalibration: discrete call curvature is nonpositive or numerically unresolved");
            const double curvature = centered / ds / ds;
            const double ct = (calls[2] - calls[1]) * 0.5 / dt;
            const double ck = (calls[4] - calls[3]) * 0.5 / ds;
            const double variance = 2.0 * (ct + div * calls[0] + (rate - div) * sp.k_ * ck) / curvature;
            REQUIRE(std::isfinite(curvature) && std::isfinite(ct) && std::isfinite(ck) && std::isfinite(variance) && variance > 0.0,
                    "InvalidDupireCalibration: local variance is nonpositive or non-finite");
            return std::sqrt(variance) / sp.k_;
        }

        void ValidateAndCalibrateExact(const FrozenBase_& base,
                                       const Vector_<>& spots,
                                       const Vector_<>& times,
                                       const DupireRiskInputs_& inputs,
                                       Matrix_<>* lVols) {
            const auto matPre = PrecomputeMaturities(base, times, inputs.quoteMaturities_);
            const auto strPre = PrecomputeStrikes(spots, inputs.quoteStrikes_);
            for (const auto& e : base.flatEntries_) {
                const double lv = EvaluateAndValidateExactNode(e, strPre[e.row_], matPre[e.col_], inputs.quoteSpreads_, base.rate_, base.dividend_);
                if (lVols)
                    (*lVols)(static_cast<int>(e.row_), static_cast<int>(e.col_)) = lv;
            }
            if (lVols)
                FillDupireBandEdges(base, spots.size(), lVols);
        }

        Vector_<> FoldAliasedRowSeeds(const FrozenBase_& base, const Matrix_<>& paramSeeds) {
            Vector_<> effective(base.flatEntries_.size(), 0.0);
            const size_t nSpots = static_cast<size_t>(paramSeeds.Rows());
            size_t offset = 0;
            for (size_t col = 0; col < base.bands_.size(); ++col) {
                const auto band = base.bands_[col];
                const size_t bandLen = band.second - band.first;
                for (size_t row = 0; row < nSpots; ++row) {
                    const size_t clamped = std::clamp(row, band.first, band.second - 1);
                    effective[offset + (clamped - band.first)] += paramSeeds(static_cast<int>(row), static_cast<int>(col));
                }
                offset += bandLen;
            }
            return effective;
        }

        void ScatterDupirePackAdjoints(Matrix_<>* calibration,
                                       const StrikePrecomp_& sp,
                                       const MaturityPrecomp_& mp,
                                       const std::array<double, 5>& adj) {
            ScatterBilinear(calibration, sp.rb0_, mp.cb0_, adj[0]);
            ScatterBilinear(calibration, sp.rb0_, mp.cb1_, adj[1]);
            ScatterBilinear(calibration, sp.rb0_, mp.cb2_, adj[2]);
            ScatterBilinear(calibration, sp.rbM_, mp.cb0_, adj[3]);
            ScatterBilinear(calibration, sp.rbP_, mp.cb0_, adj[4]);
        }

        template <class PackT_>
        bool VerifyPackReplay(const PackT_* space,
                              size_t idx,
                              size_t count,
                              const FrozenBase_& base,
                              const LocalVolSurfaceData_& surface,
                              const AAD::Jit::Kernel_& kernel) {
            for (size_t l = 0; l < count; ++l) {
                const auto& e = base.flatEntries_[idx + l];
                const double lv = space[kernel.outputs_[0]][l];
                const double ref = surface.vols_(static_cast<int>(e.row_), static_cast<int>(e.col_));
                if (!std::isfinite(lv) || std::abs(lv - ref) > 1e-6 * (1.0 + std::abs(ref)))
                    return false;
            }
            return true;
        }

        template <class PackT_>
        bool ReverseAndScatterDupirePack(PackT_* space,
                                         size_t idx,
                                         size_t count,
                                         const FrozenBase_& base,
                                         const Vector_<StrikePrecomp_>& strPre,
                                         const Vector_<MaturityPrecomp_>& matPre,
                                         const Vector_<>& seeds,
                                         const AAD::Jit::Kernel_& kernel,
                                         Matrix_<>* calibration) {
            kernel.ClearAdjoints(space);
            kernel.ClearSeeds(space);
            for (size_t l = 0; l < count; ++l)
                space[kernel.outputSeeds_[0]][l] = seeds[idx + l];
            kernel.Reverse(space);
            for (size_t l = 0; l < count; ++l) {
                const auto& e = base.flatEntries_[idx + l];
                std::array<double, 5> adj;
                for (size_t m = 0; m < 5; ++m) {
                    adj[m] = space[kernel.primalPacks_ + m][l];
                    if (!std::isfinite(adj[m]))
                        return false;
                }
                ScatterDupirePackAdjoints(calibration, strPre[e.row_], matPre[e.col_], adj);
            }
            return true;
        }

        template <class PackT_>
        bool TryPullbackDupireJitImpl(const FrozenBase_& base,
                                      const DupireRiskInputs_& inputs,
                                      const LocalVolSurfaceData_& surface,
                                      const Matrix_<>& paramSeeds,
                                      const AAD::Jit::Kernel_& kernel,
                                      Matrix_<>* calibration) {
            const auto matPre = PrecomputeMaturities(base, surface.times_, inputs.quoteMaturities_);
            const auto strPre = PrecomputeStrikes(surface.spots_, inputs.quoteStrikes_);
            const auto seeds = FoldAliasedRowSeeds(base, paramSeeds);
            std::vector<PackT_> space(kernel.workspacePacks_);
            kernel.BindPassiveParams(space.data(), {base.dividend_});
            kernel.Prepare(space.data());
            const double carry = base.rate_ - base.dividend_;
            const size_t lanes = kernel.lanes_, total = base.flatEntries_.size();
            for (size_t idx = 0; idx < total; idx += lanes) {
                const size_t count = std::min(lanes, total - idx);
                bool anySeed = false;
                for (size_t l = 0; l < count; ++l) {
                    const auto& e = base.flatEntries_[idx + l];
                    LoadDupireLane(space.data(), l, e, strPre[e.row_], matPre[e.col_], inputs.quoteSpreads_, carry);
                    anySeed = anySeed || seeds[idx + l] != 0.0;
                }
                PadDupireLanes(space.data(), count, lanes);
                kernel.Forward(space.data());
                if (!VerifyPackReplay(space.data(), idx, count, base, surface, kernel))
                    return false;
                if (anySeed && !ReverseAndScatterDupirePack(space.data(), idx, count, base, strPre, matPre, seeds, kernel, calibration))
                    return false;
            }
            for (double v : *calibration)
                REQUIRE(std::isfinite(v), "InvalidDupirePullback: non-finite calibration quote adjoint");
            return true;
        }

        bool TryPullbackDupireJit(const FrozenBase_& base,
                                  const DupireRiskInputs_& inputs,
                                  const LocalVolSurfaceData_& surface,
                                  const Matrix_<>& paramSeeds,
                                  Matrix_<>* calibration) {
            if (!AAD::Jit::Available() || base.flatEntries_.empty())
                return false;
            const auto& kernel = DupireStencilKernel();
            if (kernel.lanes_ == 8)
                return TryPullbackDupireJitImpl<AAD::Jit::Pack512_>(base, inputs, surface, paramSeeds, kernel, calibration);
            return TryPullbackDupireJitImpl<AAD::Jit::Pack_>(base, inputs, surface, paramSeeds, kernel, calibration);
        }

        double CheckedCall(const FrozenIVS_& ivs, const AAD::RiskView_<double>& quotes, const SamplePoint_& point) {
            const double impliedVol = ivs.ImpliedVol(point.first, point.second) + quotes.Spread(point.first, point.second);
            REQUIRE(std::isfinite(impliedVol) && impliedVol > 0.0, "InvalidDupireQuote: bumped implied volatility must be finite and positive");
            const double call = ivs.Call(point.first, point.second, &quotes);
            REQUIRE(std::isfinite(call), "InvalidDupireCalibration: non-finite stencil call");
            return call;
        }

        void ValidateStencil(const FrozenIVS_& ivs, const AAD::RiskView_<double>& quotes, double strike, double maturity) {
            const auto points = StencilPoints(strike, maturity);
            std::array<double, 5> calls;
            for (size_t index = 0; index < points.size(); ++index)
                calls[index] = CheckedCall(ivs, quotes, points[index]);
            const double dt = 1e-4 * maturity;
            const double ds = 1e-4 * strike;
            const double centered = calls[3] + calls[4] - 2.0 * calls[0];
            const double scale = std::abs(calls[3]) + std::abs(calls[4]) + 2.0 * std::abs(calls[0]);
            REQUIRE(centered > 8.0 * std::numeric_limits<double>::epsilon() * scale,
                    "InvalidDupireCalibration: discrete call curvature is nonpositive or numerically unresolved");
            const double curvature = centered / ds / ds;
            const double ct = (calls[2] - calls[1]) * 0.5 / dt;
            const double ck = (calls[4] - calls[3]) * 0.5 / ds;
            const double variance = 2.0 * (ct + ivs.DividendYield() * calls[0] + (ivs.Rate() - ivs.DividendYield()) * strike * ck) / curvature;
            REQUIRE(std::isfinite(curvature) && std::isfinite(ct) && std::isfinite(ck) && std::isfinite(variance) && variance > 0.0,
                    "InvalidDupireCalibration: local variance is nonpositive or non-finite");
        }

        AAD::RiskView_<double> NumericQuotes(const DupireRiskInputs_& inputs) {
            AAD::RiskView_<double> quotes(inputs.quoteStrikes_, inputs.quoteMaturities_);
            std::copy(inputs.quoteSpreads_.begin(), inputs.quoteSpreads_.end(), quotes.begin());
            return quotes;
        }

        void ValidateDomains(const FrozenBase_& base, const Vector_<>& spots, const Vector_<>& times, const AAD::RiskView_<double>& quotes) {
            const FrozenIVS_ ivs(base);
            for (size_t column = 0; column < times.size(); ++column)
                for (size_t row = base.bands_[column].first; row < base.bands_[column].second; ++row)
                    ValidateStencil(ivs, quotes, spots[row], times[column]);
        }

        bool SameMatrix(const Matrix_<>& lhs, const Matrix_<>& rhs) {
            return lhs.Rows() == rhs.Rows() && lhs.Cols() == rhs.Cols() && std::equal(lhs.begin(), lhs.end(), rhs.begin());
        }

        bool SameQuotes(const DupireRiskInputs_& lhs, const DupireRiskInputs_& rhs) {
            return lhs.quoteStrikes_ == rhs.quoteStrikes_ && lhs.quoteMaturities_ == rhs.quoteMaturities_ &&
                   SameMatrix(lhs.quoteSpreads_, rhs.quoteSpreads_);
        }

        bool SameInputs(const DupireRiskInputs_& lhs, const DupireRiskInputs_& rhs) {
            return SameQuotes(lhs, rhs) && lhs.inclusionSpots_ == rhs.inclusionSpots_ && lhs.maxSpotSpacing_ == rhs.maxSpotSpacing_ &&
                   lhs.inclusionTimes_ == rhs.inclusionTimes_ && lhs.maxTimeSpacing_ == rhs.maxTimeSpacing_;
        }

        bool SameBase(const FrozenBase_& lhs, const FrozenBase_& rhs) {
            return lhs.spot_ == rhs.spot_ && lhs.rate_ == rhs.rate_ && lhs.dividend_ == rhs.dividend_ && lhs.samples_ == rhs.samples_ &&
                   lhs.bands_ == rhs.bands_;
        }

        void ValidateSeedMatrix(const Matrix_<>& seeds, int rows, int columns, const String_& field) {
            REQUIRE(seeds.Rows() == rows && seeds.Cols() == columns, "InvalidDupirePullback: seed dimensions disagree; field=" + field);
            for (double seed : seeds)
                REQUIRE(std::isfinite(seed), "InvalidDupirePullback: non-finite seed; field=" + field);
        }

        Matrix_<> ValidatedDirectSeeds(const DupireCalibrationSnapshot_& snapshot,
                                       const DupireParameterAdjoints_& parameters,
                                       const std::optional<DupireDirectQuoteAdjoints_>& direct) {
            REQUIRE(snapshot.Matches(parameters.calibration_), "DupireSnapshotMismatch: parameter seed calibration does not match");
            ValidateSeedMatrix(parameters.adjoints_, snapshot.Surface()->vols_.Rows(), snapshot.Surface()->vols_.Cols(), "parameters");
            const auto& inputs = snapshot.Inputs();
            if (!direct)
                return Matrix_<>(inputs.quoteSpreads_.Rows(), inputs.quoteSpreads_.Cols(), 0.0);
            REQUIRE(SameQuotes(inputs, direct->calibration_.Inputs()), "DupireSnapshotMismatch: direct quote definition does not match");
            ValidateSeedMatrix(direct->adjoints_, inputs.quoteSpreads_.Rows(), inputs.quoteSpreads_.Cols(), "directQuotes");
            return direct->adjoints_;
        }

        AAD::RiskView_<AAD::Number_> RegisterQuotes(const DupireRiskInputs_& inputs, AAD::RecordingScope_* recording) {
            AAD::RiskView_<AAD::Number_> quotes(inputs.quoteStrikes_, inputs.quoteMaturities_);
            auto active = quotes.begin();
            for (double value : inputs.quoteSpreads_)
                recording->RegisterInput(*active++, value);
            return quotes;
        }

        struct OPScalarPrimal_ {
            static double Eval(double, double scalarPrice) { return scalarPrice; }
            static double Derivative(double, double, double) { return 1.0; }
        };

        AAD::Number_ WithScalarPrimal(const AAD::Number_& active, double scalar) {
            if (Value(active) == scalar)
                return active;
            return AAD::UnaryExpression_<AAD::Number_, OPScalarPrimal_>(active, scalar);
        }

        struct ReplayedCall_ {
            AAD::Number_ price_;
            double roundoff_;
        };

        ReplayedCall_ ReplayCall(const FrozenIVS_& ivs,
                                 const AAD::RiskView_<AAD::Number_>& activeQuotes,
                                 const AAD::RiskView_<double>& scalarQuotes,
                                 double strike,
                                 double maturity) {
            const double scalarPrice = ivs.Call(strike, maturity, &scalarQuotes);
            const AAD::Number_ activePrice = ivs.Call(strike, maturity, &activeQuotes);
            const double scale = ivs.Spot() * std::exp(-ivs.DividendYield() * maturity) + strike * std::exp(-ivs.Rate() * maturity);
            const double roundoff = 8.0 * std::numeric_limits<double>::epsilon() * scale;
            REQUIRE(std::isfinite(scalarPrice) && std::isfinite(Value(activePrice)) && std::isfinite(scale) &&
                        std::abs(Value(activePrice) - scalarPrice) <= roundoff,
                    "InvalidDupirePullback: stencil call replay disagrees with its scalar price");
            return {WithScalarPrimal(activePrice, scalarPrice), roundoff};
        }

        void ValidateReplayVol(double value, double low, double high) {
            REQUIRE(std::isfinite(value) && value >= low && value <= high, "InvalidDupirePullback: stencil replay exceeds its rounding bound");
        }

        AAD::Number_ ReplayLocalVol(const FrozenIVS_& ivs,
                                    const AAD::RiskView_<AAD::Number_>& activeQuotes,
                                    const AAD::RiskView_<double>& scalarQuotes,
                                    double strike,
                                    double maturity,
                                    double scalarVol) {
            std::array<double, 5> calls;
            size_t ordinal = 0;
            double callError = 0.0;
            constexpr double EPSILON = std::numeric_limits<double>::epsilon();
            const auto call = [&](double k, double t) {
                const auto price = ReplayCall(ivs, activeQuotes, scalarQuotes, k, t);
                calls[ordinal++] = Value(price.price_);
                callError = std::max(callError, price.roundoff_);
                return price.price_;
            };
            const auto activeVol = AAD::Detail::DupireLocalVolFromCalls(strike, maturity, ivs.Rate(), ivs.DividendYield(), call);
            const double dt = 1e-4 * maturity;
            const double ds = 1e-4 * strike;
            const double ct = (calls[2] - calls[1]) * 0.5 / dt;
            const double ck = (calls[4] - calls[3]) * 0.5 / ds;
            const double curvature = (calls[3] + calls[4] - 2.0 * calls[0]) / ds / ds;
            const double carry = (ivs.Rate() - ivs.DividendYield()) * strike;
            const double numerator = ct + ivs.DividendYield() * calls[0] + carry * ck;
            // Bound call and stencil contraction before restoring the independently recomputed scalar primal.
            const double ctError = (2.0 * callError + 8.0 * EPSILON * (std::abs(calls[2]) + std::abs(calls[1]))) * 0.5 / dt;
            const double ckError = (2.0 * callError + 8.0 * EPSILON * (std::abs(calls[4]) + std::abs(calls[3]))) * 0.5 / ds;
            const double curvatureError =
                (4.0 * callError + 8.0 * EPSILON * (std::abs(calls[3]) + std::abs(calls[4]) + 2.0 * std::abs(calls[0]))) / ds / ds;
            const double numeratorError = ctError + std::abs(ivs.DividendYield()) * callError + std::abs(carry) * ckError +
                                          8.0 * EPSILON * (std::abs(ct) + std::abs(ivs.DividendYield() * calls[0]) + std::abs(carry * ck));
            REQUIRE(std::isfinite(numeratorError) && std::isfinite(curvatureError) && numerator > numeratorError && curvature > curvatureError,
                    "InvalidDupirePullback: stencil replay is numerically unresolved");
            const double low = std::sqrt(2.0 * (numerator - numeratorError) / (curvature + curvatureError)) / strike;
            const double high = std::sqrt(2.0 * (numerator + numeratorError) / (curvature - curvatureError)) / strike;
            const double rounding = 16.0 * EPSILON * high;
            REQUIRE(std::isfinite(low) && std::isfinite(high), "InvalidDupirePullback: stencil replay exceeds its rounding bound");
            ValidateReplayVol(scalarVol, low - rounding, high + rounding);
            ValidateReplayVol(Value(activeVol), low - rounding, high + rounding);
            return WithScalarPrimal(activeVol, scalarVol);
        }

        struct ReplayedSurface_ {
            Vector_<> spots_;
            Vector_<> times_;
            Matrix_<AAD::Number_> lVols_;
        };

        ReplayedSurface_
        ReplayCalibration(const FrozenBase_& base, const DupireRiskInputs_& inputs, const AAD::RiskView_<AAD::Number_>& activeQuotes) {
            const FrozenIVS_ ivs(base);
            const auto scalarQuotes = NumericQuotes(inputs);
            auto scalar =
                AAD::DupireCalib(ivs, inputs.inclusionSpots_, inputs.maxSpotSpacing_, inputs.inclusionTimes_, inputs.maxTimeSpacing_, scalarQuotes);
            ReplayedSurface_ result{std::move(scalar.spots_), std::move(scalar.times_), {}};
            result.lVols_.Resize(static_cast<int>(result.spots_.size()), static_cast<int>(result.times_.size()));
            for (int column = 0; column < result.lVols_.Cols(); ++column) {
                const auto band = base.bands_[static_cast<size_t>(column)];
                for (size_t row = band.first; row < band.second; ++row)
                    result.lVols_(static_cast<int>(row), column) =
                        ReplayLocalVol(ivs, activeQuotes, scalarQuotes, result.spots_[row], result.times_[static_cast<size_t>(column)],
                                       scalar.lVols_(static_cast<int>(row), column));
                for (size_t row = 0; row < result.spots_.size(); ++row) {
                    const auto source = std::clamp(row, band.first, band.second - 1);
                    if (source != row)
                        result.lVols_(static_cast<int>(row), column) = result.lVols_(static_cast<int>(source), column);
                }
            }
            return result;
        }

        template <class C_> bool ReplayAgrees(const C_& calibrated, const LocalVolSurfaceData_& expected) {
            if (calibrated.spots_ != expected.spots_ || calibrated.times_ != expected.times_)
                return false;
            for (int row = 0; row < expected.vols_.Rows(); ++row)
                for (int column = 0; column < expected.vols_.Cols(); ++column) {
                    const double value = Value(calibrated.lVols_(row, column));
                    const double reference = expected.vols_(row, column);
                    if (!std::isfinite(value) || std::abs(value - reference) > 1e-12 + 1e-12 * std::abs(reference))
                        return false;
                }
            return true;
        }

        template <class C_> void ValidateReplay(const C_& calibrated, const LocalVolSurfaceData_& expected) {
            REQUIRE(calibrated.spots_ == expected.spots_ && calibrated.times_ == expected.times_,
                    "InvalidDupirePullback: replay changed the surface axes");
            REQUIRE(ReplayAgrees(calibrated, expected), "InvalidDupirePullback: active replay disagrees with the retained numeric surface");
        }

        Matrix_<> ExtractQuoteAdjoints(const AAD::RiskView_<AAD::Number_>& quotes) {
            Matrix_<> result(static_cast<int>(quotes.Rows()), static_cast<int>(quotes.Cols()));
            auto input = quotes.begin();
            for (int row = 0; row < result.Rows(); ++row)
                for (int column = 0; column < result.Cols(); ++column) {
                    const double risk = AAD::NativeOperations_::ReadAdjoint(*input++);
                    REQUIRE(std::isfinite(risk), "InvalidDupirePullback: non-finite calibration quote adjoint");
                    result(row, column) = risk;
                }
            return result;
        }

        Matrix_<> AddQuoteAdjoints(const Matrix_<>& calibration, const Matrix_<>& direct) {
            Matrix_<> total(calibration.Rows(), calibration.Cols());
            for (int row = 0; row < total.Rows(); ++row)
                for (int column = 0; column < total.Cols(); ++column) {
                    const double value = calibration(row, column) + direct(row, column);
                    REQUIRE(std::isfinite(value), "InvalidDupirePullback: non-finite total quote adjoint");
                    total(row, column) = value;
                }
            return total;
        }
    } // namespace

    struct DupireCalibrationSnapshot_::Data_ {
        DupireRiskInputs_ inputs_;
        FrozenBase_ base_;
        Handle_<LocalVolSurfaceData_> surface_;
        String_ algorithm_ = "DupireCentral1e-4FixedBaseBand/v1";
    };

    void DupireSecondOrderDetail::SnapshotAccess_::ValidateFixedBase(const DupireCalibrationSnapshot_& snapshot) {
        const auto& base = snapshot.data_->base_;
        for (const auto& [coordinate, volatility] : base.samples_)
            if (volatility != BASE_VOL)
                ValidationError(Reason::OUTSIDE_DOMAIN, "unregistered base sample at strike " + std::to_string(coordinate.first) +
                                                            ", maturity " + std::to_string(coordinate.second));
        if (base.bands_.size() != LOCAL_TIMES.size())
            ValidationError(Reason::OUTSIDE_DOMAIN, "unregistered calibration band count");
        for (size_t t = 0; t < LOCAL_TIMES.size(); ++t)
            if (base.bands_[t] != Band_{static_cast<size_t>(FIRST[t]), static_cast<size_t>(LAST[t] + 1)})
                ValidationError(Reason::OUTSIDE_DOMAIN, "unregistered calibration band at maturity index " + std::to_string(t));
    }

    DupireCalibrationSnapshot_::DupireCalibrationSnapshot_(std::shared_ptr<const Data_> data) : data_(std::move(data)) {}
    const DupireRiskInputs_& DupireCalibrationSnapshot_::Inputs() const { return data_->inputs_; }
    const Handle_<LocalVolSurfaceData_>& DupireCalibrationSnapshot_::Surface() const { return data_->surface_; }
    double DupireCalibrationSnapshot_::Spot() const { return data_->base_.spot_; }
    double DupireCalibrationSnapshot_::Rate() const { return data_->base_.rate_; }
    double DupireCalibrationSnapshot_::DividendYield() const { return data_->base_.dividend_; }
    const String_& DupireCalibrationSnapshot_::Algorithm() const { return data_->algorithm_; }

    bool DupireCalibrationSnapshot_::Matches(const DupireCalibrationSnapshot_& other) const {
        if (data_ == other.data_)
            return true;
        return data_->algorithm_ == other.data_->algorithm_ && SameInputs(data_->inputs_, other.data_->inputs_) &&
               SameBase(data_->base_, other.data_->base_) && data_->surface_->spots_ == other.data_->surface_->spots_ &&
               data_->surface_->times_ == other.data_->surface_->times_ && SameMatrix(data_->surface_->vols_, other.data_->surface_->vols_);
    }

    bool DupireCalibrationSnapshot_::MatchesQuotes(const DupireCalibrationSnapshot_& other) const {
        return data_ == other.data_ || SameQuotes(data_->inputs_, other.data_->inputs_);
    }

    DupireCalibrationSnapshot_ CalibrateDupireWithRisk(const AAD::IVS_& baseIvs, const DupireRiskInputs_& inputs, const String_& name) {
        const auto copied = inputs;
        const auto copiedName = name;
        ValidateInputs(copied);
        const auto spots = AAD::FillData(copied.inclusionSpots_, copied.maxSpotSpacing_, 0.01);
        constexpr double ONE_HOUR_YF = 0.000114469;
        const auto times =
            AAD::FillData(copied.inclusionTimes_, copied.maxTimeSpacing_, ONE_HOUR_YF, &copied.maxTimeSpacing_, &copied.maxTimeSpacing_ + 1);
        ValidateAxis(spots, "completedSpots");
        ValidateAxis(times, "completedTimes");
        auto base = FreezeBase(baseIvs, spots, times);
        Matrix_<> lVols(static_cast<int>(spots.size()), static_cast<int>(times.size()));
        ValidateAndCalibrateExact(base, spots, times, copied, &lVols);
        auto data = std::make_shared<DupireCalibrationSnapshot_::Data_>();
        data->inputs_ = copied;
        data->base_ = std::move(base);
        data->surface_ = Handle_<LocalVolSurfaceData_>(new LocalVolSurfaceData_(copiedName, spots, times, lVols));
        return DupireCalibrationSnapshot_(std::move(data));
    }

    DupireQuoteRisk_::DupireQuoteRisk_(const DupireCalibrationSnapshot_& calibration, Matrix_<>&& calibrated, Matrix_<>&& direct, Matrix_<>&& total)
        : calibration_(calibration), calibrationAdjoints_(std::move(calibrated)), directAdjoints_(std::move(direct)),
          totalAdjoints_(std::move(total)) {}

    DupireQuoteRisk_ PullbackDupireCalibration(const DupireCalibrationSnapshot_& snapshot,
                                               const DupireParameterAdjoints_& parameterAdjoints,
                                               const std::optional<DupireDirectQuoteAdjoints_>& directQuoteAdjoints) {
        auto direct = ValidatedDirectSeeds(snapshot, parameterAdjoints, directQuoteAdjoints);
        const auto mode = AAD::SetNumResultsForAAD(false);
        const auto& inputs = snapshot.Inputs();
        {
            AAD::RecordingScope_ guard;
            guard.Close();
        }
        Matrix_<> calibration(inputs.quoteSpreads_.Rows(), inputs.quoteSpreads_.Cols(), 0.0);
        if (TryPullbackDupireJit(snapshot.data_->base_, inputs, *snapshot.Surface(), parameterAdjoints.adjoints_, &calibration)) {
            auto total = AddQuoteAdjoints(calibration, direct);
            return DupireQuoteRisk_(snapshot, std::move(calibration), std::move(direct), std::move(total));
        }
        AAD::RecordingScope_ recording;
        const auto quotes = RegisterQuotes(inputs, &recording);
        recording.StartRecording();
        const FrozenIVS_ frozen(snapshot.data_->base_);
        auto calibrated =
            AAD::DupireCalib(frozen, inputs.inclusionSpots_, inputs.maxSpotSpacing_, inputs.inclusionTimes_, inputs.maxTimeSpacing_, quotes);
        if (!ReplayAgrees(calibrated, *snapshot.Surface())) {
            auto corrected = ReplayCalibration(snapshot.data_->base_, inputs, quotes);
            calibrated.spots_ = std::move(corrected.spots_);
            calibrated.times_ = std::move(corrected.times_);
            calibrated.lVols_ = std::move(corrected.lVols_);
        }
        recording.FinishRecording();
        ValidateReplay(calibrated, *snapshot.Surface());
        for (int row = 0; row < calibrated.lVols_.Rows(); ++row)
            for (int column = 0; column < calibrated.lVols_.Cols(); ++column)
                AAD::NativeOperations_::AddSeed(calibrated.lVols_(row, column), parameterAdjoints.adjoints_(row, column));
        recording.Reverse();
        calibration = ExtractQuoteAdjoints(quotes);
        auto total = AddQuoteAdjoints(calibration, direct);
        recording.Close();
        return DupireQuoteRisk_(snapshot, std::move(calibration), std::move(direct), std::move(total));
    }

    void ValidateDupireQuoteRecalibration(const DupireCalibrationSnapshot_& snapshot, const Matrix_<>& quoteSpreads) {
        auto inputs = snapshot.Inputs();
        inputs.quoteSpreads_ = quoteSpreads;
        ValidateInputs(inputs);
        ValidateAndCalibrateExact(snapshot.data_->base_, snapshot.Surface()->spots_, snapshot.Surface()->times_, inputs, nullptr);
    }

    DupireCalibrationSnapshot_ RecalibrateDupireWithRisk(const DupireCalibrationSnapshot_& snapshot, const Matrix_<>& quoteSpreads) {
        auto inputs = snapshot.Inputs();
        inputs.quoteSpreads_ = quoteSpreads;
        ValidateInputs(inputs);
        const auto& spots = snapshot.Surface()->spots_;
        const auto& times = snapshot.Surface()->times_;
        Matrix_<> lVols(static_cast<int>(spots.size()), static_cast<int>(times.size()));
        ValidateAndCalibrateExact(snapshot.data_->base_, spots, times, inputs, &lVols);
        auto data = std::make_shared<DupireCalibrationSnapshot_::Data_>(*snapshot.data_);
        data->inputs_.quoteSpreads_ = quoteSpreads;
        data->surface_ = Handle_<LocalVolSurfaceData_>(new LocalVolSurfaceData_(snapshot.Surface()->Name(), spots, times, lVols));
        return DupireCalibrationSnapshot_(std::move(data));
    }
} // namespace Dal
