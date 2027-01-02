#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <tuple>
#include <unordered_map>
#include <vector>

#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/math/aad/native.hpp>
#include <dal/math/random/sobolbatch_internal.hpp>
#include <dal/model/correlatedblackscholes.hpp>
#include <dal/model/gsr.hpp>
#include <dal/model/hybrid.hpp>
#include <dal/model/marketivlocalvolcomponent.hpp>
#include <dal/platform/platform.hpp>
#include <dal/script/calibrationmc_internal.hpp>
#include <dal/script/detail/jitamc.hpp>
#include <dal/script/detail/jitportfolio.hpp>
#include <dal/script/detail/jitsegmented.hpp>
#include <dal/script/detail/jittraining.hpp>
#include <dal/script/marketivscriptrefitinternal.hpp>
#include <dal/script/regressionqr.hpp>
#include <dal/script/simulation.hpp>

namespace Dal::AAD {
    struct GsrJitAccess_ {
        using Model = GSR_<double>;
        using Discount_ = Model::DiscountObservation_;
        using Libor_ = Model::LiborObservation_;
        using Swap_ = Model::SwapObservation_;

        // The passive path and the active pullback must enumerate coefficients in exactly the same order.
        template <class T_, class F_> static void Visit(const GSR_<T_>& model, const F_& bind) {
            const size_t n = model.NumFactors();
            for (size_t i = 0; i < model.steps_.size(); ++i) {
                const auto& step = model.steps_[i];
                if (step.advances_) {
                    bind(step.a_);
                    for (size_t k = 0; k < n; ++k) {
                        bind(step.loading_[k]);
                        bind(step.discountNormals_[k]);
                    }
                    for (size_t k = 0; k < n; ++k)
                        for (size_t j = 0; j <= k; ++j)
                            bind(step.lower_(k, j));
                }
                VisitObservations(model, i, bind);
            }
        }

        template <class T_, class F_> static void VisitObservations(const GSR_<T_>& model, size_t i, const F_& bind) {
            for (const auto& bond : model.bonds_[i]) {
                bind(bond.intercept_);
                for (const auto& loading : bond.loading_)
                    bind(loading);
            }
            for (const auto& request : model.observations_[i]) {
                if (const auto* f = std::get_if<typename GSR_<T_>::LiborObservation_>(&request))
                    bind(f->scale_);
                else if (const auto* swap = std::get_if<typename GSR_<T_>::SwapObservation_>(&request))
                    for (const auto& coupon : swap->floating_)
                        bind(coupon.fixing_.scale_);
            }
        }

        template <class T_, class R_> static const auto* AsDiscountObs(const R_& req) {
            return std::get_if<typename GSR_<T_>::DiscountObservation_>(&req);
        }
        template <class T_, class R_> static const auto* AsLiborObs(const R_& req) {
            return std::get_if<typename GSR_<T_>::LiborObservation_>(&req);
        }
        template <class T_, class R_> static const auto* AsSwapObs(const R_& req) {
            return std::get_if<typename GSR_<T_>::SwapObservation_>(&req);
        }
        template <class T_> static const auto& Steps(const GSR_<T_>& m) { return m.steps_; }
        template <class T_> static const auto& Bonds(const GSR_<T_>& m, size_t i) { return m.bonds_[i]; }
        template <class T_> static const auto& Observations(const GSR_<T_>& m, size_t i) { return m.observations_[i]; }
        template <class T_> static const auto& Discounts(const GSR_<T_>& m, size_t i) { return m.discountBonds_[i]; }
    };

    struct GsrSlvJitAccess_ {
        template <class T_> static const GSR_<T_>& Rates(const GSRSLV_<T_>& m) { return *m.rates_; }
        template <class T_> static const auto& Steps(const GSRSLV_<T_>& m) { return m.steps_; }
        template <class T_> static const auto& SampleEnds(const GSRSLV_<T_>& m) { return m.sampleEnds_; }
        template <class T_> static const Matrix_<>& DriverLower(const GSRSLV_<T_>& m) { return m.driverLower_; }
        template <class T_> static const T_& Kappa(const GSRSLV_<T_>& m) { return m.kappa_; }
        template <class T_> static const T_& VolOfVol(const GSRSLV_<T_>& m) { return m.volOfVol_; }
        template <class T_> static const Vector_<>& RateShifts(const GSRSLV_<T_>& m) { return m.rateShifts_; }
        template <class T_> static const Vector_<>& LeverageTimes(const GSRSLV_<T_>& m) { return m.leverageTimes_; }
        template <class T_> static const Matrix_<T_>& Leverage(const GSRSLV_<T_>& m) { return m.leverage_; }
    };

    struct HybridJitAccess_ {
        template <class T_> static const auto& Components(const HybridModel_<T_>& m) { return m.components_; }
        template <class T_> static const Matrix_<>& Lower(const HybridModel_<T_>& m) { return m.correlation_->LowerAt(0); }
        template <class T_> static const auto& Correlation(const HybridModel_<T_>& m) { return m.correlation_; }
        template <class T_> static size_t CorrelatedFactors(const HybridModel_<T_>& m) { return m.factorNames_.size(); }
        template <class T_> static size_t TotalFactors(const HybridModel_<T_>& m) { return m.totalFactors_; }
        template <class T_> static const auto& FactorSlots(const HybridModel_<T_>& m) { return m.factorSlots_; }
        template <class T_> static const auto& StateOffsets(const HybridModel_<T_>& m) { return m.stateOffsets_; }
        template <class T_> static const auto& Evolving(const HybridModel_<T_>& m) { return m.evolvingComponents_; }
        template <class T_> static size_t RateSlot(const HybridModel_<T_>& m) { return m.rateSlot_; }
        template <class T_> static size_t SpotSlot(const HybridModel_<T_>& m) { return m.spotSlot_; }
        template <class T_> static const Vector_<>& TimeLine(const HybridModel_<T_>& m) { return m.timeLine_; }
        template <class T_> static const Vector_<size_t>& ProductGrid(const HybridModel_<T_>& m) { return m.productGridIndices_; }
        template <class T_> static const auto& Definitions(const HybridModel_<T_>& m) { return *m.defLine_; }
        template <class T_> static bool TodayOnTimeLine(const HybridModel_<T_>& m) { return m.todayOnTimeLine_; }
        template <class T_> static const auto& OutputSlots(const HybridModel_<T_>& m) { return m.outputSlots_; }
        template <class T_> static const Vector_<T_>& InitialCarry(const HybridModel_<T_>& m) { return m.initialCarry_; }
        template <class T_> static const Vector_<T_>& Numeraires(const HybridModel_<T_>& m) { return m.numeraires_; }
        template <class T_> static const T_& BsSpot(const HybridBSEquity_<T_>& c) { return c.spot_; }
        template <class T_> static const Vector_<T_>& BsDrifts(const HybridBSEquity_<T_>& c) { return c.drifts_; }
        template <class T_> static const Vector_<T_>& BsStds(const HybridBSEquity_<T_>& c) { return c.stds_; }
        template <class T_> static const Vector_<T_>& FxLevels(const HybridFxBasket_<T_>& c) { return c.levels_; }
        template <class T_> static const Vector_<T_>& FxDrifts(const HybridFxBasket_<T_>& c) { return c.drifts_; }
        template <class T_> static const Vector_<T_>& FxStds(const HybridFxBasket_<T_>& c) { return c.stds_; }
        template <class T_> static const T_& LvSpot(const HybridLocalVolEquity_<T_>& c) { return c.spot_; }
        template <class T_> static const T_& LvDiv(const HybridLocalVolEquity_<T_>& c) { return c.div_; }
        template <class T_> static const Vector_<>& LvRootDt(const HybridLocalVolEquity_<T_>& c) { return c.rootDt_; }
        template <class T_> static const Vector_<T_>& LvCarry(const HybridLocalVolEquity_<T_>& c) { return c.integratedCarry_; }
        template <class T_> static const LocalVolSurface_<T_>& LvSurface(const HybridLocalVolEquity_<T_>& c) { return c.surface_; }
        template <class T_> static const Vector_<>& SurfLogSpots(const LocalVolSurface_<T_>& s) { return s.logSpots_; }
        template <class T_> static const Vector_<>& SurfTimes(const LocalVolSurface_<T_>& s) { return s.times_; }
        template <class T_> static const Matrix_<T_>& SurfVols(const LocalVolSurface_<T_>& s) { return s.vols_; }
        template <class T_> static const GSR_<T_>& GsrModel(const HybridGSRRate_<T_>& c) { return *c.model_; }
    };
} // namespace Dal::AAD

namespace Dal::Script {
    bool JitAvailable() { return AAD::Jit::Available(); }

    namespace Detail {
        JitDiagnostics_*& JitDiagnosticSink() {
            thread_local JitDiagnostics_* sink = nullptr;
            return sink;
        }

        String_ SweepEngine(size_t width) { return AAD::Jit::ResolveSweep(width > 1, width) ? "JIT" : "AADET"; }

        void ReportJit(const char* phase, const AadExecution_& execution) {
            if (auto* sink = JitDiagnosticSink())
                sink->push_back({phase, execution});
        }

        namespace {
            using namespace AAD::Jit;
            using Values_ = std::vector<Scalar_>;

            enum class VecReduceMode_ : std::uint8_t { NONE, SUM, MIN, MAX };

            struct CondVecAcc_ {
                bool active_ = false;
                bool hasSum_ = false;
                bool hasAvg_ = false;
                bool hasMin_ = false;
                bool hasMax_ = false;
                bool knownNonEmpty_ = false;
                Scalar_ sum_{nullptr, NO_OPERAND};
                Scalar_ count_{nullptr, NO_OPERAND};
                Scalar_ minVal_{nullptr, NO_OPERAND};
                Scalar_ maxVal_{nullptr, NO_OPERAND};

                [[nodiscard]] bool NeedCount() const { return hasAvg_ || ((hasMin_ || hasMax_) && !knownNonEmpty_); }
            };

            struct State_ {
                Values_ vars_, stack_, boolStack_, vecAcc_;
                std::vector<size_t> vecCount_;
                std::vector<Values_> vectors_;
                std::vector<CondVecAcc_> condVecs_;
                Scalar_ Pop() {
                    Admit(!stack_.empty(), "Missing script operand");
                    const auto value = stack_.back();
                    stack_.pop_back();
                    return value;
                }
                Scalar_ PopBool() {
                    Admit(!boolStack_.empty(), "Missing script boolean operand");
                    const auto value = boolStack_.back();
                    boolStack_.pop_back();
                    return value;
                }
            };

            struct Sample_ {
                Values_ spots_;
                Scalar_ numeraire_;
                Values_ observations_, discounts_;
            };

            // ActiveWait can run unrelated AAD tasks. Open the tape only after joining the workers.
            template <class T_> std::unique_ptr<AAD::GSR_<T_>> MakeGsrModel(const ModelData_& data) {
                using Model = AAD::GSR_<T_>;
                if (const auto* basis = dynamic_cast<const GSRBasisModelData_*>(&data))
                    return std::make_unique<Model>(*basis);
                if (const auto* multi = dynamic_cast<const MultiFactorGSRModelData_*>(&data))
                    return std::make_unique<Model>(*multi);
                if (const auto* single = dynamic_cast<const GSRModelData_*>(&data))
                    return std::make_unique<Model>(*single);
                throw Unsupported_{"Unsupported GSR data"};
            }

            void PullbackRates(const PreparedScript_& prepared,
                               const ModelData_& data,
                               const AADBatchSettings_& settings,
                               const Vector_<>& seeds,
                               Vector_<>* risks) {
                AAD::RecordingScope_ recording;
                ConfigurePassiveConstants(prepared, settings, &recording);
                auto model = MakeGsrModel<AAD::Number_>(data);
                model->Allocate(prepared.TimeLine(), prepared.DefLine());
                Admit(model->Parameters().size() == settings.nParams_, "Inconsistent GSR parameters");
                AAD::Rewind(*AAD::Tape());
                for (auto* p : model->Parameters())
                    AAD::PutOnTape(*p);
                recording.StartRecording();
                model->Init(prepared.TimeLine(), prepared.DefLine());
                recording.FinishRecording();
                size_t bound = 0;
                const auto count = seeds.size() - settings.nConstVars_;
                AAD::GsrJitAccess_::Visit(*model, [&](AAD::Number_ coefficient) {
                    Admit(bound < count, "Unexpected GSR coefficient");
                    if (!coefficient.IsPassive())
                        AAD::NativeOperations_::AddSeed(coefficient, seeds[bound]);
                    ++bound;
                });
                Admit(bound == count, "Missing GSR coefficient");
                recording.Reverse();
                size_t index = 0;
                for (const auto* parameter : model->Parameters()) {
                    const double risk = AAD::NativeOperations_::ReadAdjoint(*parameter);
                    Admit(std::isfinite(risk), "Non-finite GSR sensitivity");
                    (*risks)[index++] = risk;
                }
                std::copy(seeds.begin() + bound, seeds.end(), risks->begin() + index);
                recording.Close();
            }

            enum class PullbackKind_ : std::uint8_t { NONE, GSR_SLV, HYBRID };

            struct Path_ {
                Graph_ graph_;
                std::vector<Sample_> samples_;
                std::vector<Values_> gsrStates_;
                std::vector<double> passiveValues_;
                std::unordered_map<std::uint64_t, Scalar_> passiveMap_;
                const Vector_<>* forwardConsts_ = nullptr;
                PullbackKind_ pullback_ = PullbackKind_::NONE;
                Vector_<> directInputs_;

                static bool IsStructuralConstant(double x) { return x == 0.0 && !std::signbit(x); }

                Scalar_ AddPassiveParam(double x) {
                    passiveValues_.push_back(x);
                    return graph_.Param();
                }

                Scalar_ PassiveLiteral(double x) {
                    if (IsStructuralConstant(x))
                        return graph_.Literal(x);
                    std::uint64_t bits = 0;
                    std::memcpy(&bits, &x, sizeof(bits));
                    const auto it = passiveMap_.find(bits);
                    if (it != passiveMap_.end())
                        return it->second;
                    const auto param = AddPassiveParam(x);
                    passiveMap_.emplace(bits, param);
                    return param;
                }

                using Access_ = AAD::GsrJitAccess_;

                template <class F_> Values_ BondPrices(const AAD::GSR_<double>& model, size_t i, const Values_& state, const F_& bind) {
                    Values_ prices;
                    for (const auto& bond : Access_::Bonds(model, i)) {
                        auto exponent = bind(bond.intercept_);
                        for (size_t j = 0; j < state.size(); ++j)
                            exponent = exponent - bind(bond.loading_[j]) * state[j];
                        prices.push_back(AAD::Jit::Exp(exponent));
                        graph_.guards_.denominators_.push_back(prices.back().slot_);
                    }
                    return prices;
                }

                template <class F_>
                void Observe(const AAD::GSR_<double>& model, size_t i, const Values_& prices, Scalar_ zero, const F_& bind, Sample_* sample) {
                    const auto price = [&](const auto& bond) { return prices.at(bond.index_); };
                    const auto libor = [&](const Access_::Libor_& f) {
                        Admit(f.accrual_ != 0.0, "Zero Libor accrual");
                        return (bind(f.scale_) * price(f.start_) / price(f.end_) - 1.0) / PassiveLiteral(f.accrual_);
                    };
                    for (const auto& request : Access_::Observations(model, i)) {
                        if (const auto* df = std::get_if<Access_::Discount_>(&request))
                            sample->observations_.push_back(price(df->end_) / price(df->start_));
                        else if (const auto* f = std::get_if<Access_::Libor_>(&request))
                            sample->observations_.push_back(libor(*f));
                        else {
                            const auto& swap = std::get<Access_::Swap_>(request);
                            auto annuity = zero, floating = zero;
                            for (const auto& c : swap.fixed_)
                                annuity = annuity + price(c.payment_) * PassiveLiteral(c.accrual_);
                            graph_.guards_.denominators_.push_back(annuity.slot_);
                            for (const auto& c : swap.floating_)
                                floating = floating + libor(c.fixing_) * PassiveLiteral(c.accrual_) * price(c.payment_);
                            sample->observations_.push_back(floating / annuity);
                        }
                    }
                    for (const auto& bond : Access_::Discounts(model, i))
                        sample->discounts_.push_back(price(bond));
                }

                template <class Step_, class Bind_>
                void AdvanceFlatRateStep(const Step_& step, size_t n, const Bind_& bind, size_t* random, Values_* state, Scalar_* logNum) {
                    auto logDiscount = bind(step.a_);
                    for (size_t k = 0; k < n; ++k) {
                        const auto loading = bind(step.loading_[k]);
                        const auto normal = bind(step.discountNormals_[k]);
                        logDiscount = logDiscount - (loading * (*state)[k] + normal * graph_.Input(*random + k));
                    }
                    *logNum = *logNum - logDiscount;
                    for (size_t k = 0; k < n; ++k)
                        for (size_t j = 0; j <= k; ++j)
                            (*state)[k] = (*state)[k] + bind(step.lower_(k, j)) * graph_.Input(*random + j);
                    *random += n;
                }

                void BuildRates(const AAD::GSR_<double>& model,
                                const Vector_<>& coefficients,
                                size_t constants,
                                const std::vector<size_t>* coeffSlots = nullptr) {
                    const size_t n = model.NumFactors();
                    Admit(Access_::Steps(model).size() <= 512, "Unsupported GSR timeline");
                    if (!coeffSlots) {
                        graph_.active_ = coefficients.size() + constants;
                        Admit(graph_.Inputs() <= MAX_SLOTS, "GSR coefficient limit");
                    }
                    size_t bound = 0;
                    const auto bind = [&](double value) -> Scalar_ {
                        Admit(bound < coefficients.size() && coefficients[bound] == value, "Inconsistent GSR coefficient order");
                        return coeffSlots ? Scalar_{&graph_, (*coeffSlots)[bound++]} : graph_.Input(bound++);
                    };
                    const auto zero = graph_.Literal(0.0);
                    Values_ state(n, zero);
                    Scalar_ logNumeraire = zero;
                    size_t random = graph_.active_;
                    const auto& steps = Access_::Steps(model);
                    for (size_t i = 0; i < steps.size(); ++i) {
                        if (steps[i].advances_)
                            AdvanceFlatRateStep(steps[i], n, bind, &random, &state, &logNumeraire);
                        Sample_ sample{{zero}, AAD::Jit::Exp(logNumeraire), {}, {}};
                        graph_.guards_.denominators_.push_back(sample.numeraire_.slot_);
                        const auto prices = BondPrices(model, i, state, bind);
                        Observe(model, i, prices, zero, bind, &sample);
                        samples_.push_back(std::move(sample));
                        gsrStates_.push_back(state);
                    }
                    Admit(random == graph_.Inputs() && bound == coefficients.size(), "Inconsistent GSR path dimension");
                }

                struct Equity_ {
                    Values_ initial_, logs_, vols_, drifts_;
                };

                Equity_ EquityInputs(size_t assets, bool single, Scalar_ rate) {
                    Equity_ values;
                    for (size_t i = 0; i < assets; ++i) {
                        values.initial_.push_back(graph_.Input(i * 3));
                        values.logs_.push_back(AAD::Jit::Log(values.initial_.back()));
                        const auto vol = graph_.Input(i * 3 + 1);
                        values.vols_.push_back(vol);
                        values.drifts_.push_back((rate - graph_.Input(single ? 3 : i * 3 + 2)) - vol * 0.5 * vol);
                    }
                    return values;
                }

                static Matrix_<> FactorCorrelations(const Matrix_<>& correlations) {
                    const int n = correlations.Rows();
                    Admit(n >= 2 && correlations.Cols() == n, "Unsupported correlation matrix");
                    Matrix_<> lower(n, n, 0.0);
                    for (int i = 0; i < n; ++i) {
                        for (int j = 0; j <= i; ++j) {
                            double sum = correlations(i, j);
                            for (int k = 0; k < j; ++k)
                                sum -= lower(i, k) * lower(j, k);
                            if (i == j) {
                                Admit(std::isfinite(sum) && sum > 1e-14, "Invalid correlation matrix");
                                lower(i, j) = std::sqrt(sum);
                            } else
                                lower(i, j) = sum / lower(j, j);
                        }
                    }
                    return lower;
                }

                static Scalar_ CorrelatedDraw(size_t asset, const Values_& z, const Matrix_<>& lower) {
                    Scalar_ shock = z[0] * lower(static_cast<int>(asset), 0);
                    for (size_t j = 1; j <= asset; ++j) {
                        const double entry = lower(static_cast<int>(asset), static_cast<int>(j));
                        if (entry != 0.0)
                            shock = shock + z[j] * entry;
                    }
                    return shock;
                }

                void AdvanceEquityStepScalar(
                    Scalar_ dt, Scalar_ sqrtDt, bool single, const Matrix_<>& lower, const Values_& z, Equity_* values, Sample_* sample) {
                    for (size_t i = 0; i < values->logs_.size(); ++i) {
                        const auto shock = single ? z[0] : CorrelatedDraw(i, z, lower);
                        values->logs_[i] = values->logs_[i] + (values->drifts_[i] * dt + (values->vols_[i] * sqrtDt) * shock);
                        sample->spots_[i] = AAD::Jit::Exp(values->logs_[i]);
                        graph_.guards_.spots_.push_back(sample->spots_[i].slot_);
                    }
                }

                static bool IsUniformPositiveDt(const Vector_<>& times, double* dtOut) {
                    double prev = 0.0;
                    bool hasDt = false;
                    double dt0 = 0.0;
                    for (double t : times) {
                        const double dt = t - prev;
                        prev = t;
                        if (dt <= 0.0)
                            continue;
                        if (!hasDt) {
                            dt0 = dt;
                            hasDt = true;
                        } else if (std::abs(dt - dt0) > 1e-13 * std::max(1.0, dt0)) {
                            return false;
                        }
                    }
                    *dtOut = dt0;
                    return hasDt;
                }

                void AdvanceEquityStep(double dt, bool single, const Matrix_<>& lower, const Values_& z, Equity_* values, Sample_* sample) {
                    const auto dtVal = AddPassiveParam(dt);
                    AdvanceEquityStepScalar(dtVal, AAD::Jit::Sqrt(dtVal), single, lower, z, values, sample);
                }

                struct EquityTimeGrid_ {
                    Path_* path_;
                    bool uniform_ = false;
                    bool dedupNonUniform_ = false;
                    Scalar_ one_;
                    Scalar_ uniformDt_;
                    Scalar_ uniformSqrtDt_;
                    Scalar_ prevT_;
                    size_t stepIdx_ = 0;

                    EquityTimeGrid_(Path_* path, const Vector_<>& times)
                        : path_(path), one_(path->graph_.Literal(1.0)), uniformDt_(one_), uniformSqrtDt_(one_), prevT_(path->graph_.Literal(0.0)) {
                        double dt0 = 0.0;
                        uniform_ = IsUniformPositiveDt(times, &dt0);
                        dedupNonUniform_ = !uniform_ && times.size() > 16;
                        if (uniform_) {
                            uniformDt_ = path_->AddPassiveParam(dt0);
                            uniformSqrtDt_ = AAD::Jit::Sqrt(uniformDt_);
                        }
                    }

                    Scalar_ Next(double t, double dt, Scalar_* dtOut, Scalar_* sqrtDtOut) {
                        const size_t idx = ++stepIdx_;
                        if (uniform_) {
                            *dtOut = uniformDt_;
                            *sqrtDtOut = uniformSqrtDt_;
                            return idx == 1 ? uniformDt_ : uniformDt_ * static_cast<double>(idx);
                        }
                        *dtOut = dedupNonUniform_ ? path_->PassiveLiteral(dt) : path_->AddPassiveParam(dt);
                        *sqrtDtOut = AAD::Jit::Sqrt(*dtOut);
                        if (dedupNonUniform_) {
                            prevT_ = idx == 1 ? *dtOut : (prevT_ + *dtOut);
                            return prevT_;
                        }
                        return idx == 1 ? *dtOut : path_->AddPassiveParam(t);
                    }
                };

                void BuildEquity(const Vector_<>& times,
                                 const Vector_<AAD::SampleDef_>* defLine,
                                 const CorrelatedBSModelData_* correlated,
                                 Scalar_ rate) {
                    const bool single = correlated == nullptr;
                    const size_t assets = single ? 1U : correlated->indices_.size();
                    auto values = EquityInputs(assets, single, rate);
                    const Matrix_<> lower = single ? Matrix_<>() : FactorCorrelations(correlated->correlations_);
                    EquityTimeGrid_ grid(this, times);
                    double previous = 0.0;
                    size_t random = graph_.active_;
                    for (size_t idx = 0; idx < times.size(); ++idx) {
                        const double t = times[idx];
                        const double dt = t - previous;
                        Admit(ValidTime(t, dt), "Unsupported JIT timeline");
                        Scalar_ dtVal = grid.one_, sqrtDtVal = grid.one_;
                        const Scalar_ numeraire = dt > 0.0 ? AAD::Jit::Exp(rate * grid.Next(t, dt, &dtVal, &sqrtDtVal)) : grid.one_;
                        Sample_ sample{values.initial_, numeraire, {}, {}};
                        if (dt > 0.0) {
                            Values_ z;
                            z.reserve(assets);
                            for (size_t k = 0; k < assets; ++k)
                                z.push_back(graph_.Input(random++));
                            AdvanceEquityStepScalar(dtVal, sqrtDtVal, single, lower, z, &values, &sample);
                        }
                        if (defLine && idx < defLine->size()) {
                            for (const double mat : (*defLine)[idx].discountMats_) {
                                const Scalar_ df = AAD::Jit::Exp((-rate) * AddPassiveParam(mat - t));
                                graph_.guards_.denominators_.push_back(df.slot_);
                                sample.discounts_.push_back(df);
                            }
                        }
                        samples_.push_back(std::move(sample));
                        previous = t;
                    }
                    Admit(random == graph_.Inputs(), "Inconsistent JIT path dimension");
                }

                bool ValidTime(double t, double dt) const { return dt > 0.0 || (samples_.empty() && t == 0.0); }

                static bool SupportedCorrelated(const AAD::Model_<double>& model, const CorrelatedBSModelData_* correlated) {
                    return correlated && correlated->indices_.size() >= 2 && typeid(model) == typeid(AAD::CorrelatedBlackScholes_<double>);
                }

                void BuildEquityPath(const AADBatchSettings_& settings,
                                     const AAD::Model_<double>& model,
                                     const ModelData_* data,
                                     const Vector_<>& times,
                                     const Vector_<AAD::SampleDef_>* defLine) {
                    const auto* correlated = data ? dynamic_cast<const CorrelatedBSModelData_*>(data) : nullptr;
                    const bool single = typeid(model) == typeid(AAD::BlackScholes_<double>);
                    Admit(single || SupportedCorrelated(model, correlated), "Unsupported JIT model");
                    const size_t assets = single ? 1U : correlated->indices_.size();
                    Admit(settings.nParams_ == 3 * assets + 1 && graph_.Inputs() <= MAX_SLOTS && times.size() <= 512, "Unsupported JIT dimensions");
                    BuildEquity(times, defLine, single ? nullptr : correlated, graph_.Input(single ? 2 : 3 * assets));
                }

                template <class T_> static std::unique_ptr<AAD::HybridModel_<T_>> MakeHybrid(const HybridModelData_& data) {
                    Admit(data.correlation_ != nullptr, "Missing hybrid correlation");
                    Vector_<std::unique_ptr<AAD::HybridComponent_<T_>>> components;
                    components.reserve(data.components_.size());
                    for (const auto& component : data.components_) {
                        Admit(component != nullptr, "Null hybrid component");
                        components.push_back(AAD::CreateHybridComponent<T_>(*component));
                    }
                    return std::make_unique<AAD::HybridModel_<T_>>(data.domesticCurrency_, std::move(components), *data.correlation_);
                }

                static std::unique_ptr<AAD::HybridModel_<RecordNumber_>> MakeRecordedHybrid(const HybridModelData_& data) {
                    return MakeHybrid<RecordNumber_>(data);
                }

                static void RecordHybridSampleOutputs(const AAD::Scenario_<RecordNumber_>& scenario, RecordScope_* scope) {
                    for (const auto& s : scenario) {
                        scope->AddSpotGuard(s.spot_);
                        scope->AddDenominatorGuard(s.numeraire_);
                        scope->MarkOutput(s.spot_);
                        scope->MarkOutput(s.numeraire_);
                        for (const auto& obs : s.observations_) {
                            scope->AddSpotGuard(obs);
                            scope->MarkOutput(obs);
                        }
                        for (const auto& df : s.discounts_) {
                            scope->AddDenominatorGuard(df);
                            scope->MarkOutput(df);
                        }
                    }
                }

                void UnpackHybridSamples(const AAD::Scenario_<RecordNumber_>& scenario) {
                    samples_.clear();
                    samples_.reserve(scenario.size());
                    size_t cursor = 0;
                    for (const auto& s : scenario) {
                        Sample_ out;
                        out.spots_.push_back({&graph_, graph_.outputs_[cursor++]});
                        out.numeraire_ = {&graph_, graph_.outputs_[cursor++]};
                        out.observations_.reserve(s.observations_.size());
                        for (size_t k = 0; k < s.observations_.size(); ++k)
                            out.observations_.push_back({&graph_, graph_.outputs_[cursor++]});
                        out.discounts_.reserve(s.discounts_.size());
                        for (size_t k = 0; k < s.discounts_.size(); ++k)
                            out.discounts_.push_back({&graph_, graph_.outputs_[cursor++]});
                        samples_.push_back(std::move(out));
                    }
                    Admit(cursor == graph_.outputs_.size(), "Inconsistent hybrid JIT outputs");
                    graph_.outputs_.clear();
                    graph_.root_ = NO_OPERAND;
                }

                void BuildHybrid(const PreparedScript_& prepared,
                                 const AADBatchSettings_& settings,
                                 const AAD::Model_<double>& doubleModel,
                                 const HybridModelData_& data,
                                 const Vector_<>& constValues) {
                    auto recorded = MakeRecordedHybrid(data);
                    const auto& times = prepared.TimeLine();
                    const auto& defLine = prepared.DefLine();
                    recorded->Allocate(times, defLine);
                    Admit(recorded->Parameters().size() == settings.nParams_ && recorded->SimDim() == doubleModel.SimDim(),
                          "Inconsistent hybrid JIT dimensions");
                    RecordScope_ scope;
                    // Multi-factor SLV can exhaust raw slots on repeated bond and covariance expressions.
                    if (std::any_of(data.components_.begin(), data.components_.end(), [](const auto& component) {
                            const auto* rate = dynamic_cast<const HybridGSRSLVRateData_*>(component.get());
                            return rate && rate->model_->gaussian_->vol_->factorNames_.size() > 1;
                        }))
                        scope.ShareOperations();
                    const auto& recParams = recorded->Parameters();
                    const auto& dblParams = doubleModel.Parameters();
                    for (size_t i = 0; i < recParams.size(); ++i)
                        *recParams[i] = scope.MarkInput(*dblParams[i]);
                    for (size_t i = 0; i < settings.nConstVars_; ++i)
                        scope.MarkInput(i < constValues.size() ? constValues[i] : 0.0);
                    Vector_<RecordNumber_> normals(recorded->SimDim());
                    for (size_t i = 0; i < normals.size(); ++i)
                        normals[i] = scope.MarkInputNoDiff(0.0);
                    recorded->Init(times, defLine);
                    AAD::Scenario_<RecordNumber_> scenario;
                    AAD::AllocatePath(defLine, scenario);
                    AAD::InitializePath(scenario);
                    recorded->GenerateRecordedPath(normals, &scenario);
                    RecordHybridSampleOutputs(scenario, &scope);
                    graph_ = scope.BuildGraph();
                    UnpackHybridSamples(scenario);
                }

                void BuildGsrSlv(const PreparedScript_& prepared,
                                 const AADBatchSettings_& settings,
                                 const AAD::Model_<double>& doubleModel,
                                 const GSRSLVModelData_& data,
                                 const Vector_<>& constValues) {
                    AAD::GSRSLV_<RecordNumber_> recorded(data);
                    const auto& times = prepared.TimeLine();
                    const auto& defLine = prepared.DefLine();
                    recorded.Allocate(times, defLine);
                    Admit(recorded.Parameters().size() == settings.nParams_ && recorded.SimDim() == doubleModel.SimDim(),
                          "Inconsistent GSRSLV JIT dimensions");
                    RecordScope_ scope;
                    const auto& recParams = recorded.Parameters();
                    const auto& dblParams = doubleModel.Parameters();
                    for (size_t i = 0; i < recParams.size(); ++i)
                        *recParams[i] = scope.MarkInput(*dblParams[i]);
                    for (size_t i = 0; i < settings.nConstVars_; ++i)
                        scope.MarkInput(i < constValues.size() ? constValues[i] : 0.0);
                    Vector_<RecordNumber_> normals(recorded.SimDim());
                    for (size_t i = 0; i < normals.size(); ++i)
                        normals[i] = scope.MarkInputNoDiff(0.0);
                    recorded.Init(times, defLine);
                    AAD::Scenario_<RecordNumber_> scenario;
                    AAD::AllocatePath(defLine, scenario);
                    AAD::InitializePath(scenario);
                    recorded.GenerateRecordedPath(normals, &scenario);
                    RecordHybridSampleOutputs(scenario, &scope);
                    graph_ = scope.BuildGraph();
                    UnpackHybridSamples(scenario);
                }

                template <class RecModel_, class VisitFn_>
                static Graph_ RecordCoeffGraph(const Vector_<>& times,
                                               const Vector_<AAD::SampleDef_>& defLine,
                                               const AADBatchSettings_& settings,
                                               const AAD::Model_<double>& doubleModel,
                                               const Vector_<>& constValues,
                                               RecModel_* recorded,
                                               const VisitFn_& visitFn,
                                               std::vector<size_t>* coeffSlots) {
                    recorded->Allocate(times, defLine);
                    Admit(recorded->Parameters().size() == settings.nParams_ && recorded->SimDim() == doubleModel.SimDim(),
                          "Inconsistent recorded JIT dimensions");
                    RecordScope_ scope;
                    const auto& recParams = recorded->Parameters();
                    const auto& dblParams = doubleModel.Parameters();
                    for (size_t i = 0; i < recParams.size(); ++i)
                        *recParams[i] = scope.MarkInput(*dblParams[i]);
                    for (size_t i = 0; i < settings.nConstVars_; ++i)
                        scope.MarkInput(i < constValues.size() ? constValues[i] : 0.0);
                    for (size_t i = 0; i < recorded->SimDim(); ++i)
                        scope.MarkInputNoDiff(0.0);
                    recorded->Init(times, defLine);
                    visitFn(*recorded, [&](const RecordNumber_& c) { scope.MarkOutput(c); });
                    Graph_ g = scope.BuildGraph();
                    *coeffSlots = std::move(g.outputs_);
                    g.outputs_.clear();
                    g.root_ = NO_OPERAND;
                    return g;
                }

                void BuildGsrRecorded(const Vector_<>& times,
                                      const Vector_<AAD::SampleDef_>& defLine,
                                      const AADBatchSettings_& settings,
                                      const AAD::GSR_<double>& doubleModel,
                                      const ModelData_& data,
                                      const Vector_<>& coefficients,
                                      const Vector_<>& constValues) {
                    auto recorded = MakeGsrModel<RecordNumber_>(data);
                    std::vector<size_t> coeffSlots;
                    graph_ = RecordCoeffGraph(
                        times, defLine, settings, doubleModel, constValues, recorded.get(),
                        [](const AAD::GSR_<RecordNumber_>& m, const auto& fn) { AAD::GsrJitAccess_::Visit(m, fn); }, &coeffSlots);
                    Admit(coeffSlots.size() == coefficients.size(), "Inconsistent recorded GSR coefficients");
                    BuildRates(doubleModel, coefficients, settings.nConstVars_, &coeffSlots);
                }

                explicit Path_(Graph_ graph) : graph_(std::move(graph)) {}

                Path_(const PreparedScript_* prepared,
                      const Vector_<>& times,
                      const AADBatchSettings_& settings,
                      const AAD::Model_<double>& model,
                      const ModelData_* data,
                      const AAD::GSR_<double>* rates,
                      const Vector_<>& inputs,
                      const Vector_<>& constValues,
                      bool recordRates = false,
                      const Vector_<AAD::SampleDef_>* defLine = nullptr)
                    : graph_{settings.nParams_ + settings.nConstVars_, model.SimDim()} {
                    if (rates && recordRates) {
                        Admit(data != nullptr && (prepared != nullptr || defLine != nullptr), "Unprepared GSR second-order JIT");
                        BuildGsrRecorded(times, prepared ? prepared->DefLine() : *defLine, settings, *rates, *data, inputs, constValues);
                    } else if (rates)
                        BuildRates(*rates, inputs, settings.nConstVars_);
                    else if (const auto* hybrid = data ? dynamic_cast<const HybridModelData_*>(data) : nullptr;
                             hybrid && typeid(model) == typeid(AAD::HybridModel_<double>)) {
                        Admit(prepared != nullptr, "Unprepared hybrid JIT");
                        BuildHybrid(*prepared, settings, model, *hybrid, constValues);
                    } else if (const auto* slv = data ? dynamic_cast<const GSRSLVModelData_*>(data) : nullptr;
                               slv && typeid(model) == typeid(AAD::GSRSLV_<double>)) {
                        Admit(prepared != nullptr, "Unprepared GSR-SLV JIT");
                        BuildGsrSlv(*prepared, settings, model, *slv, constValues);
                    } else
                        BuildEquityPath(settings, model, data, times, prepared ? &prepared->DefLine() : defLine);
                }

                Path_(const PreparedScript_& prepared,
                      const AADBatchSettings_& settings,
                      const AAD::Model_<double>& model,
                      const ModelData_* data,
                      const AAD::GSR_<double>* rates,
                      const Vector_<>& inputs,
                      const Vector_<>& constValues)
                    : Path_(&prepared, prepared.TimeLine(), settings, model, data, rates, inputs, constValues) {}
            };

            struct EventProgram_ {
                const PreparedScript_* prepared_;
                const CorrelatedBSModelData_* pair_;
                const AADBatchSettings_& settings_;
                const Vector_<int>& ops_;
                const Vector_<>& constants_;
                Path_* path_;
                size_t sampleId_;
                const Sample_& sample_;
                Scalar_ zero_, one_;
                Scalar_ payment_, intrinsic_;
                Values_ features_;
                size_t constBase_;
                bool exercise_;
                const Values_* paramLiterals_ = nullptr;
                const std::vector<size_t>* obsAssets_ = nullptr;
                const std::vector<VecReduceMode_>* vecModes_ = nullptr;
                size_t obsCursor_ = 0;
                bool secondOrder_ = false;
                using BranchKey_ = std::tuple<Op_, size_t, size_t, size_t>;
                std::optional<std::map<BranchKey_, Scalar_>> branchValues_ = std::nullopt;
                Scalar_ exerciseCond_{nullptr, NO_OPERAND};

                Scalar_ SampleObservation(size_t sampleId, size_t outputId) const {
                    const auto& sample = sampleId == sampleId_ ? sample_ : path_->samples_.at(sampleId);
                    if (!sample.observations_.empty())
                        return sample.observations_.at(outputId);
                    if (!pair_)
                        return sample.spots_[0];
                    const auto& defLine = prepared_->Plan().DefLine();
                    Admit(sampleId < defLine.size() && outputId < defLine[sampleId].indexNames_.size(), "Unbound equity");
                    const auto& name = defLine[sampleId].indexNames_[outputId];
                    const auto it = std::find(pair_->indices_.begin(), pair_->indices_.end(), name);
                    Admit(it != pair_->indices_.end(), "Unbound equity");
                    return sample.spots_[static_cast<size_t>(it - pair_->indices_.begin())];
                }

                Scalar_ Observation(size_t id) {
                    if (obsAssets_) {
                        Admit(obsCursor_ < obsAssets_->size(), "Unbound JIT loop observation");
                        const size_t slot = (*obsAssets_)[obsCursor_++];
                        return !sample_.observations_.empty() ? sample_.observations_.at(slot) : sample_.spots_.at(slot);
                    }
                    Admit(prepared_ != nullptr, "Unbound JIT observation");
                    const auto& request = prepared_->Plan().Request(id);
                    if (request.historyValueId_)
                        return path_->PassiveLiteral(prepared_->Plan().KnownValue(*request.historyValueId_));
                    Admit(request.modelSlot_.has_value(), "Historical JIT observation");
                    return SampleObservation(request.modelSlot_->sampleId_, request.modelSlot_->outputId_);
                }

                Scalar_ ResolveFeature(const RegressionFeature_& def, const State_& state) const {
                    if (def.variableIndex_)
                        return state.vars_.at(*def.variableIndex_);
                    Admit(sampleId_ < def.outputBySample_.size() && def.outputBySample_[sampleId_].has_value(), "Missing JIT regression feature");
                    return SampleObservation(sampleId_, *def.outputBySample_[sampleId_]);
                }

                void CaptureRegressionFeatures(const State_& state) {
                    Admit(prepared_ != nullptr, "Unbound JIT regression features");
                    const auto& plan = prepared_->Plan();
                    const auto& defs = plan.RegressionFeatures();
                    features_.clear();
                    if (defs.empty()) {
                        const auto& bySample = plan.RegressionOutputBySample();
                        const auto value = sampleId_ < bySample.size() && bySample[sampleId_]
                                               ? SampleObservation(sampleId_, *bySample[sampleId_])
                                               : sample_.spots_[0];
                        features_.push_back(value);
                        return;
                    }
                    features_.reserve(defs.size());
                    for (const auto& def : defs)
                        features_.push_back(ResolveFeature(def, state));
                }

                Scalar_ BranchValue(Op_ op, Scalar_ left, Scalar_ right, Scalar_ third = {nullptr, NO_OPERAND}) {
                    const auto emit = [&] { return op == Op_::SELECT ? Select(left, right, third) : Binary(op, left, right); };
                    if (!branchValues_)
                        return emit();
                    const auto [it, inserted] = branchValues_->try_emplace({op, left.slot_, right.slot_, third.slot_});
                    if (inserted)
                        it->second = emit();
                    return it->second;
                }

                void MergeHardBranchValues(Scalar_ cond, const Values_& yes, size_t first, Values_* values) {
                    for (size_t k = first; k < values->size(); ++k) {
                        auto& value = (*values)[k];
                        if (yes[k].slot_ != value.slot_)
                            value = BranchValue(Op_::SELECT, cond, yes[k], value);
                    }
                }

                size_t HardBranch(size_t pc, bool hasElse, State_* state, size_t depth) {
                    Admit(!exercise_ && depth < 16, "Unsupported JIT branch");
                    const auto cond = state->PopBool();
                    const size_t middle = static_cast<size_t>(ops_[pc + 1]);
                    const size_t end = hasElse ? static_cast<size_t>(ops_[pc + 2]) : middle;
                    const size_t bodyStart = pc + (hasElse ? 3U : 2U);
                    Admit(bodyStart <= middle && middle <= end && end <= ops_.size(), "Unsupported branch layout");
                    // Both arms share the incoming prefix. Only entries appended in this branch need selection.
                    std::vector<size_t> prefixSizes(state->vectors_.size());
                    for (size_t v = 0; v < prefixSizes.size(); ++v)
                        prefixSizes[v] = state->vectors_[v].size();
                    auto yes = *state;
                    Lower(bodyStart, middle, &yes, depth + 1);
                    if (hasElse)
                        Lower(middle, end, state, depth + 1);
                    Admit(yes.vecCount_ == state->vecCount_ && yes.vectors_.size() == state->vectors_.size(), "Conditional JIT vector append");
                    for (size_t v = 0; v < yes.vectors_.size(); ++v) {
                        Admit(yes.vectors_[v].size() == state->vectors_[v].size(), "Conditional JIT vector append");
                        MergeHardBranchValues(cond, yes.vectors_[v], prefixSizes[v], &state->vectors_[v]);
                    }
                    for (size_t v = 0; v < state->condVecs_.size(); ++v) {
                        auto& no = state->condVecs_[v];
                        const auto& yv = yes.condVecs_[v];
                        if (!no.active_)
                            continue;
                        if (no.hasSum_ && yv.sum_.slot_ != no.sum_.slot_)
                            no.sum_ = BranchValue(Op_::SELECT, cond, yv.sum_, no.sum_);
                        if (no.hasMin_ && yv.minVal_.slot_ != no.minVal_.slot_)
                            no.minVal_ = BranchValue(Op_::SELECT, cond, yv.minVal_, no.minVal_);
                        if (no.hasMax_ && yv.maxVal_.slot_ != no.maxVal_.slot_)
                            no.maxVal_ = BranchValue(Op_::SELECT, cond, yv.maxVal_, no.maxVal_);
                        if (yv.count_.slot_ != no.count_.slot_)
                            no.count_ = BranchValue(Op_::SELECT, cond, yv.count_, no.count_);
                        no.knownNonEmpty_ = yv.knownNonEmpty_ && no.knownNonEmpty_;
                    }
                    MergeHardBranchValues(cond, yes.vars_, 0, &state->vars_);
                    return end;
                }

                bool HardCompare(int op, State_* state) {
                    auto& bstack = state->boolStack_;
                    if (op == Equal)
                        bstack.push_back(BranchValue(Op_::CMP_EQ, state->Pop(), zero_));
                    else if (op == Sup)
                        bstack.push_back(BranchValue(Op_::CMP_GT, state->Pop(), zero_));
                    else if (op == SupEqual)
                        bstack.push_back(BranchValue(Op_::CMP_GE, state->Pop(), zero_));
                    else if (op == True)
                        bstack.push_back(BranchValue(Op_::CMP_EQ, zero_, zero_));
                    else if (op == False)
                        bstack.push_back(BranchValue(Op_::CMP_NE, zero_, zero_));
                    else
                        return false;
                    return true;
                }

                bool HardCondition(int op, State_* state) {
                    if (HardCompare(op, state))
                        return true;
                    auto& bstack = state->boolStack_;
                    if (op == And) {
                        const auto b = state->PopBool();
                        bstack.back() = MaskAnd(bstack.back(), b);
                        return true;
                    }
                    if (op == Or) {
                        const auto b = state->PopBool();
                        bstack.back() = MaskOr(bstack.back(), b);
                        return true;
                    }
                    if (op == Not) {
                        Admit(!bstack.empty(), "Missing script boolean operand");
                        bstack.back() = MaskNot(bstack.back());
                        return true;
                    }
                    return false;
                }

                void BlendFuzzyBranchVectors(size_t nVec,
                                             size_t vecBase,
                                             const std::vector<size_t>& prefixSizes,
                                             Scalar_ degree,
                                             Scalar_ falseDegree,
                                             const State_& yes,
                                             State_* state) {
                    Admit(yes.vecCount_ == state->vecCount_ && yes.vectors_.size() == state->vectors_.size(), "Conditional JIT vector append");
                    for (size_t v = 0; v < state->vectors_.size(); ++v)
                        Admit(yes.vectors_[v].size() == state->vectors_[v].size(), "Conditional JIT vector append");
                    for (size_t k = 0; k < nVec; ++k) {
                        const size_t idx = static_cast<size_t>(ops_[vecBase + k]);
                        auto& noVec = state->vectors_.at(idx);
                        const auto& yesVec = yes.vectors_.at(idx);
                        for (size_t j = prefixSizes[idx]; j < noVec.size(); ++j)
                            if (yesVec[j].slot_ != noVec[j].slot_)
                                noVec[j] = degree * yesVec[j] + falseDegree * noVec[j];
                    }
                }

                void BlendFuzzyBranchScalars(size_t count, size_t slotBase, Scalar_ degree, Scalar_ falseDegree, const State_& yes, State_* state) {
                    for (size_t k = 0; k < count; ++k) {
                        const auto slot = ops_[slotBase + k];
                        auto& value = state->vars_.at(slot);
                        value = degree * yes.vars_.at(slot) + falseDegree * value;
                    }
                }

                size_t Branch(size_t pc, State_* state, size_t depth) {
                    Admit(!exercise_ && depth < 16 && state->condVecs_.empty(), "Unsupported JIT branch");
                    auto degree = state->Pop();
                    const size_t middle = ops_[pc + 1], end = ops_[pc + 2], count = ops_[pc + 3], vectors = pc + 4 + count;
                    Admit(vectors < middle && middle <= end && end <= ops_.size(), "Unsupported branch layout");
                    const size_t nVec = static_cast<size_t>(ops_[vectors]);
                    const size_t bodyStart = vectors + 1 + nVec;
                    Admit(bodyStart <= middle, "Unsupported branch layout");
                    std::vector<size_t> prefixSizes(state->vectors_.size());
                    for (size_t v = 0; v < prefixSizes.size(); ++v)
                        prefixSizes[v] = state->vectors_[v].size();
                    auto yes = *state;
                    Lower(bodyStart, middle, &yes, depth + 1);
                    Lower(middle, end, state, depth + 1);
                    if (!secondOrder_)
                        path_->graph_.guards_.degrees_.push_back(degree.slot_);
                    // At 0 and 1 the interpreter executes only the selected arm.
                    degree = Min(one_, Max(zero_, degree));
                    const auto falseDegree = one_ - degree;
                    BlendFuzzyBranchScalars(count, pc + 4, degree, falseDegree, yes, state);
                    BlendFuzzyBranchVectors(nVec, vectors + 1, prefixSizes, degree, falseDegree, yes, state);
                    return end;
                }

                struct Cursor_ {
                    EventProgram_& event_;
                    size_t pc_, end_;

                    int Next() {
                        Admit(pc_ < end_, "Truncated JIT instruction");
                        return event_.ops_[pc_++];
                    }
                    bool BeforeHardCompare() const {
                        if (pc_ >= end_)
                            return false;
                        const int next = event_.ops_[pc_];
                        return next == Equal || next == Sup || next == SupEqual;
                    }
                    double Scalar() { return event_.constants_[Next()]; }
                    Scalar_ LiteralAt(int idx) {
                        if (event_.paramLiterals_)
                            return event_.paramLiterals_->at(static_cast<size_t>(idx));
                        return event_.path_->PassiveLiteral(event_.constants_[idx]);
                    }
                    Scalar_ Literal() { return LiteralAt(Next()); }
                    Scalar_ StructuralLiteral() {
                        const int idx = Next();
                        return event_.paramLiterals_ ? event_.paramLiterals_->at(static_cast<size_t>(idx))
                                                     : event_.path_->graph_.Literal(event_.constants_[idx]);
                    }
                };

                Scalar_ AssignLiteral(Cursor_* cursor) const {
                    const int idx = cursor->Next();
                    return (!paramLiterals_ && constants_[idx] == 1.0) ? one_ : cursor->LiteralAt(idx);
                }

                bool LoadOrAssign(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    switch (op) {
                    case Spot:
                        Admit(!sample_.spots_.empty(), "Unbound historical spot");
                        stack.push_back(sample_.spots_[0]);
                        return true;
                    case LoadObservation:
                        stack.push_back(Observation(cursor->Next()));
                        return true;
                    case Const:
                        stack.push_back(cursor->Literal());
                        return true;
                    case ConstVar:
                        stack.push_back(path_->graph_.Input(constBase_ + cursor->Next()));
                        return true;
                    case Var:
                        stack.push_back(state->vars_.at(cursor->Next()));
                        return true;
                    case Assign:
                        state->vars_.at(cursor->Next()) = state->Pop();
                        return true;
                    case AssignConst: {
                        const auto x = AssignLiteral(cursor);
                        state->vars_.at(cursor->Next()) = x;
                        return true;
                    }
                    default:
                        return false;
                    }
                }

                static bool IsPopPay(int op) { return op == Pays || op == LsmcPays || op == LsmcFuzzyPays; }
                static bool IsConstPay(int op) { return op == PaysConst || op == LsmcPaysConst || op == LsmcFuzzyPaysConst; }

                bool Pay(int op, Cursor_* cursor, State_* state) {
                    if (op == Discard) {
                        state->Pop();
                        return true;
                    }
                    const bool pop = IsPopPay(op);
                    if (!pop && !IsConstPay(op))
                        return false;
                    const auto amount = pop ? state->Pop() : cursor->Literal();
                    const auto slot = cursor->Next();
                    if (exercise_) {
                        Admit(static_cast<size_t>(slot) == settings_.payoffIndex_, "Unsupported LSMC payment");
                        payment_ = payment_ + amount;
                    }
                    auto& value = state->vars_.at(slot);
                    value = value + amount / sample_.numeraire_;
                    return true;
                }

                static bool IsDelayedPopPay(int op) { return op == PaysOn || op == LsmcPaysOn || op == LsmcFuzzyPaysOn; }
                static bool IsDelayedConstPay(int op) { return op == PaysOnConst || op == LsmcPaysOnConst || op == LsmcFuzzyPaysOnConst; }

                bool DelayedPay(int op, Cursor_* cursor, State_* state) {
                    const bool pop = IsDelayedPopPay(op);
                    if (!pop && !IsDelayedConstPay(op))
                        return false;
                    Admit(!sample_.discounts_.empty(), "Unsupported delayed payment");
                    const auto amount = pop ? state->Pop() : cursor->Literal();
                    const auto discount = sample_.discounts_.at(cursor->Next());
                    const auto slot = cursor->Next();
                    const auto payment = amount * discount;
                    if (exercise_) {
                        Admit(static_cast<size_t>(slot) == settings_.payoffIndex_, "Unsupported LSMC payment");
                        payment_ = payment_ + payment;
                    }
                    auto& value = state->vars_.at(slot);
                    value = value + payment / sample_.numeraire_;
                    return true;
                }

                bool ExerciseOrDelay(int op, Cursor_* cursor, State_* state) {
                    if (DelayedPay(op, cursor, state))
                        return true;
                    if (op == LsmcExercise || op == LsmcFuzzyExercise) {
                        Admit(exercise_, "Unexpected LSMC exercise");
                        const int hasCond = cursor->Next();
                        if (hasCond != 0) {
                            Admit(!secondOrder_, "Conditional second-order exercise");
                            exerciseCond_ = op == LsmcExercise ? Select(state->PopBool(), one_, zero_) : state->Pop();
                        } else {
                            exerciseCond_ = one_;
                        }
                        intrinsic_ = state->Pop();
                        CaptureRegressionFeatures(*state);
                        return true;
                    }
                    return false;
                }

                // Find the first true (>=) or last false (>) log spot for the rounded scalar exp.
                // Close to one, many adjacent inputs can map to the same price. Bound the search
                // and keep the original comparison unless two adjacent doubles bracket the change.
                static std::optional<double> LogBarrier(double level, bool inclusive) {
                    if (!(level > 0.0) || !std::isnormal(level))
                        return std::nullopt;
                    const auto hit = [&](double x) { return inclusive ? std::exp(x) >= level : std::exp(x) > level; };
                    double x = std::log(level);
                    const bool above = hit(x);
                    const double infinity = std::numeric_limits<double>::infinity();
                    for (int i = 0; i < 8; ++i) {
                        const double next = std::nextafter(x, above ? -infinity : infinity);
                        if (hit(next) != above)
                            return above == inclusive ? x : next;
                        x = next;
                    }
                    return std::nullopt;
                }

                void LowerSpotBarrier(int op, const Cursor_& cursor, Scalar_* left, Scalar_* right) {
                    auto& graph = path_->graph_;
                    const auto* consts = path_->forwardConsts_;
                    const int cmp = ops_[cursor.pc_];
                    if (!consts || cmp == Equal || sample_.spots_.empty() || left->slot_ != sample_.spots_[0].slot_ || left->slot_ < graph.Inputs())
                        return;
                    const auto& spot = graph.nodes_[left->slot_ - graph.Inputs()];
                    if (spot.op_ != Op_::EXP)
                        return;
                    double level;
                    if (op == SubConst) {
                        // A varying loop column can differ across steps and calls to a shared body.
                        if (paramLiterals_ && right->slot_ >= graph.active_)
                            return;
                        level = constants_[ops_[cursor.pc_ - 1]];
                    } else if (op == Sub && right->slot_ >= constBase_ && right->slot_ - constBase_ < consts->size()) {
                        level = (*consts)[right->slot_ - constBase_];
                    } else {
                        return;
                    }
                    if (const auto barrier = LogBarrier(level, cmp == SupEqual)) {
                        *left = {&graph, spot.left_};
                        *right = paramLiterals_ ? graph.Literal(*barrier) : path_->PassiveLiteral(*barrier);
                    }
                }

                bool Arithmetic(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    switch (op) {
                    case MultiAddConst: {
                        const auto factor = cursor->Literal();
                        stack.back() = stack.back() * factor + cursor->Literal();
                        return true;
                    }
                    case AddConst:
                        stack.back() = stack.back() + cursor->Literal();
                        return true;
                    case Sub:
                    case SubConst:
                    case ConstSub: {
                        const auto other = op == Sub ? state->Pop() : cursor->Literal();
                        auto& value = stack.back();
                        auto left = op == ConstSub ? other : value;
                        auto right = op == ConstSub ? value : other;
                        if (cursor->BeforeHardCompare()) {
                            LowerSpotBarrier(op, *cursor, &left, &right);
                            value = BranchValue(Op_::SUB, left, right);
                        } else {
                            value = left - right;
                        }
                        return true;
                    }
                    case MultiConst:
                        stack.back() = stack.back() * cursor->Literal();
                        return true;
                    case DivConst: {
                        const int idx = cursor->Next();
                        if (!paramLiterals_)
                            Admit(constants_[idx] != 0.0, "Zero divisor");
                        stack.back() = stack.back() / cursor->LiteralAt(idx);
                        return true;
                    }
                    default:
                        return false;
                    }
                }

                bool MathOp(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    switch (op) {
                    case ConstDiv:
                        path_->graph_.guards_.denominators_.push_back(stack.back().slot_);
                        stack.back() = cursor->Literal() / stack.back();
                        return true;
                    case PowConst:
                        stack.back() = Binary(Op_::POW, stack.back(), cursor->StructuralLiteral());
                        path_->graph_.guards_.spots_.push_back(stack.back().slot_);
                        return true;
                    case ConstPow:
                        stack.back() = Binary(Op_::POW, cursor->Literal(), stack.back());
                        path_->graph_.guards_.spots_.push_back(stack.back().slot_);
                        return true;
                    case Sqrt:
                        stack.back() = Unary(Op_::SQRT, stack.back());
                        path_->graph_.guards_.spots_.push_back(stack.back().slot_);
                        return true;
                    case Log:
                        stack.back() = Unary(Op_::LOG, stack.back());
                        path_->graph_.guards_.spots_.push_back(stack.back().slot_);
                        return true;
                    case Exp:
                        stack.back() = Unary(Op_::EXP, stack.back());
                        return true;
                    default:
                        return false;
                    }
                }

                Scalar_ C2PositivePartJit(Scalar_ x, double width) const {
                    const auto t = Min(Max(x / x.graph_->Literal(width), zero_), one_);
                    return x * t * t * (6.0 + t * (-8.0 + 3.0 * t));
                }

                Scalar_ ApplyExtremum(Scalar_ a, Scalar_ b, bool maximum) const {
                    const auto raw = maximum ? Max(a, b) : Min(a, b);
                    if (!secondOrder_ || settings_.eps_ <= 0.0)
                        return raw;
                    const double s = settings_.eps_;
                    if (exercise_) {
                        // Frozen second-order replay admits only MAX(x, 0) and MAX(0, x).
                        const auto x = a + b;
                        const auto t = Min(Max(x / s, zero_), one_);
                        const auto positive = x * t * t * (6.0 + t * (-8.0 + 3.0 * t));
                        return Select(CmpGe(x, a.graph_->Literal(s)), x, Select(CmpGt(x, zero_), positive, zero_));
                    }
                    const auto gap = a - b;
                    const auto sVal = paramLiterals_ ? a.graph_->Literal(s) : path_->PassiveLiteral(s);
                    const auto negS = paramLiterals_ ? a.graph_->Literal(-s) : (-sVal);
                    const auto fourS = paramLiterals_ ? a.graph_->Literal(4.0 * s) : (sVal * 4.0);
                    const auto inBand = MaskAnd(CmpGt(gap, negS), CmpLt(gap, sVal));
                    const auto w = gap + sVal;
                    const auto mid = maximum ? (b + (w * w) / fourS) : (a - (w * w) / fourS);
                    return Select(inBand, mid, raw);
                }

                Scalar_ ApplyConstMax(Cursor_* cursor, Scalar_ x, bool left) const {
                    if (exercise_ && secondOrder_) {
                        const int idx = cursor->Next();
                        Admit(constants_[idx] == 0.0 && settings_.eps_ > 0.0, "Unsupported LSMC second-order extremum");
                        return C2PositivePartJit(x, settings_.eps_);
                    }
                    const auto lit = cursor->Literal();
                    return left ? ApplyExtremum(lit, x, true) : ApplyExtremum(x, lit, true);
                }

                bool ExtremaAndNegation(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    switch (op) {
                    case UMinus:
                        stack.back() = zero_ - stack.back();
                        return true;
                    case Min2Const:
                        stack.back() = ApplyExtremum(stack.back(), cursor->Literal(), false);
                        return true;
                    case Max2Const:
                        stack.back() = ApplyConstMax(cursor, stack.back(), false);
                        return true;
                    case ConstMin2:
                        stack.back() = ApplyExtremum(cursor->Literal(), stack.back(), false);
                        return true;
                    case ConstMax2:
                        stack.back() = ApplyConstMax(cursor, stack.back(), true);
                        return true;
                    case FuzzyNot:
                        stack.back() = one_ - stack.back();
                        return true;
                    case FuzzyTrue:
                        stack.push_back(one_);
                        return true;
                    case FuzzyFalse:
                        stack.push_back(zero_);
                        return true;
                    default:
                        return false;
                    }
                }

                static Op_ BinaryOp(int op) {
                    switch (op) {
                    case Add:
                        return Op_::ADD;
                    case Div:
                        return Op_::DIV;
                    case Min2:
                        return Op_::MIN;
                    case Max2:
                        return Op_::MAX;
                    case Multi:
                    case FuzzyAnd:
                        return Op_::MUL;
                    default:
                        throw Unsupported_{"Unsupported script instruction"};
                    }
                }

                void Combine(int op, State_* state) {
                    if (op == FuzzyOr) {
                        const auto b = state->Pop();
                        auto& a = state->stack_.back();
                        a = a + b - a * b;
                        return;
                    }
                    const auto kind = op == Pow ? Op_::POW : BinaryOp(op);
                    const auto b = state->Pop();
                    if (kind == Op_::DIV)
                        path_->graph_.guards_.denominators_.push_back(b.slot_);
                    auto& a = state->stack_.back();
                    if (kind == Op_::MIN || kind == Op_::MAX) {
                        a = ApplyExtremum(a, b, kind == Op_::MAX);
                        return;
                    }
                    // Repeated branch operands must share a slot before their appends are merged and the graph is simplified.
                    a = BranchValue(kind, a, b);
                    if (kind == Op_::POW)
                        path_->graph_.guards_.spots_.push_back(a.slot_);
                }

                void Compare(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    Admit(cursor->Next() == FuzzyComp, "Unsupported JIT comparison");
                    const int strike = cursor->Next();
                    const int epsIdx = cursor->Next();
                    const double eps = constants_[epsIdx];
                    cursor->Next();
                    const double width = eps < 0.0 ? settings_.eps_ : eps;
                    Admit(width > 0.0, "Invalid JIT smoothing width");
                    const auto b = op == FuzzySub ? state->Pop() : cursor->LiteralAt(strike);
                    const auto diff = op == FuzzyConstSub ? b - stack.back() : stack.back() - b;
                    const auto w = paramLiterals_ ? (eps >= 0.0 ? cursor->LiteralAt(epsIdx) : path_->graph_.Literal(width))
                                                  : path_->PassiveLiteral(width);
                    const auto ramp = Min(Max((diff + path_->graph_.Literal(0.5) * w) / w, zero_), one_);
                    if (secondOrder_) {
                        path_->graph_.guards_.degrees_.push_back(ramp.slot_);
                        stack.back() = ramp * ramp * (3.0 - 2.0 * ramp);
                    } else {
                        stack.back() = ramp;
                    }
                }

                Scalar_ ReduceVector(NodeVectorReduce_::Kind_ kind, const Values_& values) const {
                    if (kind == NodeVectorReduce_::Kind_::Sum || kind == NodeVectorReduce_::Kind_::Average) {
                        Admit(kind == NodeVectorReduce_::Kind_::Sum || !values.empty(), "Empty JIT vector average");
                        auto sum = zero_;
                        for (const auto& v : values)
                            sum = sum + v;
                        return kind == NodeVectorReduce_::Kind_::Average ? sum / static_cast<double>(values.size()) : sum;
                    }
                    Admit(!values.empty(), "Empty JIT vector extremum");
                    auto acc = values.front();
                    for (size_t i = 1; i < values.size(); ++i)
                        acc = kind == NodeVectorReduce_::Kind_::Minimum ? Min(acc, values[i]) : Max(acc, values[i]);
                    return acc;
                }

                void AppendScalarVector(size_t idx, Scalar_ value, State_* state) const {
                    const auto mode = (*vecModes_)[idx];
                    if (mode == VecReduceMode_::SUM)
                        state->vecAcc_[idx] = state->vecAcc_[idx] + value;
                    else if (state->vecCount_[idx] == 0)
                        state->vecAcc_[idx] = value;
                    else if (mode == VecReduceMode_::MIN)
                        state->vecAcc_[idx] = Min(state->vecAcc_[idx], value);
                    else
                        state->vecAcc_[idx] = Max(state->vecAcc_[idx], value);
                    ++state->vecCount_[idx];
                }

                Scalar_ ReduceScalarVector(size_t idx, NodeVectorReduce_::Kind_ kind, const State_& state) const {
                    if (kind == NodeVectorReduce_::Kind_::Sum)
                        return state.vecAcc_[idx];
                    Admit(state.vecCount_[idx] > 0, "Empty JIT vector reduction");
                    if (kind == NodeVectorReduce_::Kind_::Average)
                        return state.vecAcc_[idx] / static_cast<double>(state.vecCount_[idx]);
                    return state.vecAcc_[idx];
                }

                void AppendCondVector(size_t idx, Scalar_ value, State_* state) const {
                    auto& acc = state->condVecs_[idx];
                    if (acc.hasSum_)
                        acc.sum_ = acc.sum_ + value;
                    if (acc.hasMin_)
                        acc.minVal_ = acc.knownNonEmpty_ ? Min(acc.minVal_, value) : Select(CmpGt(acc.count_, zero_), Min(acc.minVal_, value), value);
                    if (acc.hasMax_)
                        acc.maxVal_ = acc.knownNonEmpty_ ? Max(acc.maxVal_, value) : Select(CmpGt(acc.count_, zero_), Max(acc.maxVal_, value), value);
                    if (acc.hasAvg_ || acc.hasMin_ || acc.hasMax_)
                        acc.count_ = acc.count_ + one_;
                    acc.knownNonEmpty_ = true;
                }

                Scalar_ ReduceCondVector(size_t idx, NodeVectorReduce_::Kind_ kind, const State_& state) const {
                    const auto& acc = state.condVecs_[idx];
                    if (kind == NodeVectorReduce_::Kind_::Sum)
                        return acc.sum_;
                    if (!acc.knownNonEmpty_)
                        path_->graph_.guards_.denominators_.push_back(acc.count_.slot_);
                    if (kind == NodeVectorReduce_::Kind_::Average)
                        return acc.sum_ / acc.count_;
                    return kind == NodeVectorReduce_::Kind_::Minimum ? acc.minVal_ : acc.maxVal_;
                }

                bool VectorOperation(int op, Cursor_* cursor, State_* state) {
                    auto& stack = state->stack_;
                    if (op == VectorAppend) {
                        const size_t idx = static_cast<size_t>(cursor->Next());
                        const auto val = state->Pop();
                        if (idx < state->condVecs_.size() && state->condVecs_[idx].active_)
                            AppendCondVector(idx, val, state);
                        else if (vecModes_ && (*vecModes_)[idx] != VecReduceMode_::NONE)
                            AppendScalarVector(idx, val, state);
                        else
                            state->vectors_.at(idx).push_back(val);
                        return true;
                    }
                    if (op == VectorReduce) {
                        const size_t idx = static_cast<size_t>(cursor->Next());
                        const auto kind = static_cast<NodeVectorReduce_::Kind_>(cursor->Next());
                        cursor->pc_ += 3;
                        if (idx < state->condVecs_.size() && state->condVecs_[idx].active_)
                            stack.push_back(ReduceCondVector(idx, kind, *state));
                        else if (vecModes_ && (*vecModes_)[idx] != VecReduceMode_::NONE)
                            stack.push_back(ReduceScalarVector(idx, kind, *state));
                        else
                            stack.push_back(ReduceVector(kind, state->vectors_.at(idx)));
                        return true;
                    }
                    return false;
                }

                bool LowerValueOp(int op, Cursor_* cursor, State_* state) {
                    return LoadOrAssign(op, cursor, state) || Arithmetic(op, cursor, state) || MathOp(op, cursor, state) ||
                           ExtremaAndNegation(op, cursor, state) || HardCondition(op, state);
                }

                void Lower(size_t pc, size_t end, State_* state, size_t depth = 0) {
                    // Reuse branch expressions only within one forward event. Reverse recordings need their original active nodes.
                    if (depth == 0 && !state->vectors_.empty() && !exercise_ && !secondOrder_ && (!prepared_ || !prepared_->Simulation().enableAad_))
                        branchValues_.emplace();
                    Cursor_ cursor{*this, pc, end};
                    while (cursor.pc_ < end) {
                        const int op = cursor.Next();
                        if (!LowerValueOp(op, &cursor, state))
                            LowerControl(op, &cursor, state, depth);
                    }
                    Admit(cursor.pc_ == end && state->stack_.empty() && state->boolStack_.empty(), "Unbalanced JIT event");
                }

                bool LowerBranchControl(int op, Cursor_* cursor, State_* state, size_t depth) {
                    if (op == If || op == IfElse) {
                        cursor->pc_ = HardBranch(cursor->pc_ - 1, op == IfElse, state, depth);
                        return true;
                    }
                    if (op == FuzzyIf) {
                        cursor->pc_ = Branch(cursor->pc_ - 1, state, depth);
                        return true;
                    }
                    if (op == ExactCompare) {
                        const int predicate = cursor->Next();
                        auto& x = state->stack_.back();
                        const auto mask = predicate == Equal ? CmpEq(x, zero_) : predicate == Sup ? CmpGt(x, zero_) : CmpGe(x, zero_);
                        x = Select(mask, one_, zero_);
                        return true;
                    }
                    return false;
                }

                void LowerControl(int op, Cursor_* cursor, State_* state, size_t depth) {
                    if (Pay(op, cursor, state) || ExerciseOrDelay(op, cursor, state) || VectorOperation(op, cursor, state) ||
                        LowerBranchControl(op, cursor, state, depth))
                        return;
                    if (op == FuzzySub || op == FuzzySubConst || op == FuzzyConstSub)
                        Compare(op, cursor, state);
                    else
                        Combine(op, state);
                }
            };

            std::array<std::array<Scalar_, 4>, 3> BuildFeaturePowers(const Values_& features, const ExerciseRegression_& fit, Scalar_ one) {
                const size_t nFeat = features.size();
                Admit(fit.means_.size() == nFeat && fit.sigmas_.size() == nFeat && fit.powers_.size() == fit.coefficients_.size() &&
                          fit.basisDegree_ >= 0 && fit.basisDegree_ <= 3 && nFeat <= 3,
                      "Invalid JIT multivariate regression");
                std::array<std::array<Scalar_, 4>, 3> powers{};
                for (size_t f = 0; f < nFeat; ++f) {
                    Admit(fit.sigmas_[f] > 0.0, "Invalid JIT regression scale");
                    powers[f][0] = one;
                    const auto z = (features[f] - fit.means_[f]) / fit.sigmas_[f];
                    for (int p = 1; p <= fit.basisDegree_; ++p)
                        powers[f][p] = powers[f][p - 1] * z;
                }
                return powers;
            }

            Scalar_ EvaluateMultivariateBasis(const Values_& features, const ExerciseRegression_& fit, Scalar_ zero, Scalar_ one) {
                auto& g = *zero.graph_;
                const auto powers = BuildFeaturePowers(features, fit, one);
                const size_t nFeat = features.size();
                auto continuation = zero;
                for (size_t term = 0; term < fit.coefficients_.size(); ++term) {
                    auto value = g.Literal(fit.coefficients_[term]);
                    for (size_t f = 0; f < nFeat; ++f)
                        if (const size_t deg = fit.powers_[term][f]; deg > 0)
                            value = value * powers[f][deg];
                    continuation = continuation + value;
                }
                return continuation;
            }

            Scalar_ EvaluateContinuation(const Values_& features, const ExerciseRegression_& fit, Scalar_ zero, Scalar_ one) {
                auto& g = *zero.graph_;
                if (!fit.powers_.empty())
                    return EvaluateMultivariateBasis(features, fit, zero, one);
                if (fit.coefficients_.empty())
                    return zero;
                if (fit.coefficients_.size() == 1)
                    return g.Literal(fit.coefficients_[0]);
                Admit(!features.empty() && fit.sigma_ > 0.0, "Invalid JIT regression scale");
                const auto z = (features[0] - fit.mean_) / fit.sigma_;
                auto continuation = zero;
                for (size_t j = fit.coefficients_.size(); j-- > 0;)
                    continuation = continuation * z + fit.coefficients_[j];
                return continuation;
            }

            Scalar_ C2ExerciseRampJit(Scalar_ value, double lower, double invWidth, Scalar_ zero, Scalar_ one) {
                const auto t = Min(Max((value - lower) * invWidth, zero), one);
                return t * t * t * (10.0 + t * (-15.0 + 6.0 * t));
            }

            Scalar_
            Blend(const Values_& features, Scalar_ h, Scalar_ hold, Scalar_ cond, const ExerciseRegression_& fit, double width, bool secondOrder) {
                Admit(width > 0.0, "Invalid JIT exercise width");
                auto& g = *h.graph_;
                const auto zero = g.Literal(0.0), one = g.Literal(1.0);
                const auto continuation = EvaluateContinuation(features, fit, zero, one);
                auto d = secondOrder ? C2ExerciseRampJit(h, 0.0, 1.0 / width, zero, one) *
                                           C2ExerciseRampJit(h - continuation, -0.5 * width, 1.0 / width, zero, one)
                                     : Min(Max((h - continuation + 0.5 * width) / width, zero), one) * Min(Max(h / width, zero), one);
                if (cond.slot_ != NO_OPERAND && cond.slot_ != one.slot_)
                    d = d * cond;
                return d * h + (one - d) * hold;
            }

            Scalar_ ExerciseValue(const JitExercise_& exercise,
                                  const Values_& pays,
                                  const Values_& intrinsics,
                                  const Values_& conds,
                                  const std::vector<Values_>& features,
                                  const Values_& numeraires,
                                  Scalar_ zero,
                                  bool secondOrder = false) {
                auto value = zero;
                for (size_t i = pays.size(); i-- > 0;) {
                    if (i + 1 < pays.size())
                        value = value * (numeraires[i] / numeraires[i + 1]);
                    value = value + pays[i];
                    const size_t day = exercise.eventToExercise_[i];
                    if (day != NO_OPERAND)
                        value = Blend(features[i], intrinsics[i], value, conds[i], exercise.fits_[day], exercise.widths_[day], secondOrder);
                }
                return value / numeraires.front();
            }

            size_t FixedOperandCount(int op);

            void InitConditionalVectors(const ScriptProduct_& product,
                                        const ScriptCompiled_& program,
                                        Scalar_ zero,
                                        Scalar_ one,
                                        State_* state) {
                const size_t nVec = product.VectorValues().size();
                if (nVec == 0)
                    return;
                std::vector<CondVecAcc_> accs(nVec);
                std::vector<bool> disallowed(nVec, false), hasCondAppend(nVec, false);
                const auto scan = [&](const Vector_<int>& ops) {
                    size_t pc = 0;
                    std::vector<size_t> ifEnds;
                    while (pc < ops.size()) {
                        while (!ifEnds.empty() && ifEnds.back() <= pc)
                            ifEnds.pop_back();
                        const int op = ops[pc++];
                        if (op == VectorRead || op == VectorAssign) {
                            if (pc < ops.size() && static_cast<size_t>(ops[pc]) < nVec)
                                disallowed[static_cast<size_t>(ops[pc])] = true;
                            pc += op == VectorRead ? 5U : 5U;
                            continue;
                        }
                        if (op == If || op == IfElse) {
                            const size_t n = op == If ? 1U : 2U;
                            if (pc + n > ops.size())
                                return false;
                            ifEnds.push_back(static_cast<size_t>(ops[pc + n - 1]));
                            pc += n;
                            continue;
                        }
                        if (op == VectorAppend) {
                            if (pc >= ops.size())
                                return false;
                            const size_t idx = static_cast<size_t>(ops[pc++]);
                            if (!ifEnds.empty() && idx < nVec)
                                hasCondAppend[idx] = true;
                            continue;
                        }
                        if (op == VectorReduce) {
                            if (pc + 5 > ops.size())
                                return false;
                            const size_t idx = static_cast<size_t>(ops[pc]);
                            const auto kind = static_cast<NodeVectorReduce_::Kind_>(ops[pc + 1]);
                            if (idx < nVec) {
                                if (kind == NodeVectorReduce_::Kind_::Sum)
                                    accs[idx].hasSum_ = true;
                                else if (kind == NodeVectorReduce_::Kind_::Average)
                                    accs[idx].hasSum_ = accs[idx].hasAvg_ = true;
                                else if (kind == NodeVectorReduce_::Kind_::Minimum)
                                    accs[idx].hasMin_ = true;
                                else if (kind == NodeVectorReduce_::Kind_::Maximum)
                                    accs[idx].hasMax_ = true;
                            }
                            pc += 5;
                            continue;
                        }
                        if (op == FuzzyIf) {
                            if (pc + 4 > ops.size())
                                return false;
                            const size_t nAff = static_cast<size_t>(ops[pc + 2]);
                            if (pc + 4 + nAff > ops.size())
                                return false;
                            const size_t nV = static_cast<size_t>(ops[pc + 3 + nAff]);
                            for (size_t k = 0; k < nV && pc + 4 + nAff + k < ops.size(); ++k)
                                if (static_cast<size_t>(ops[pc + 4 + nAff + k]) < nVec)
                                    disallowed[static_cast<size_t>(ops[pc + 4 + nAff + k])] = true;
                            pc += 4 + nAff + nV;
                            continue;
                        }
                        pc += FixedOperandCount(op);
                        if (pc > ops.size())
                            return false;
                    }
                    return true;
                };
                for (const auto& ops : program.NodeStreams())
                    if (!scan(ops))
                        return;
                bool any = false;
                for (size_t v = 0; v < nVec; ++v) {
                    if (disallowed[v] || !hasCondAppend[v])
                        continue;
                    if (!accs[v].hasSum_ && !accs[v].hasAvg_ && !accs[v].hasMin_ && !accs[v].hasMax_)
                        continue;
                    accs[v].active_ = true;
                    accs[v].sum_ = zero;
                    accs[v].count_ = zero;
                    accs[v].minVal_ = zero;
                    accs[v].maxVal_ = zero;
                    for (const auto& elem : state->vectors_[v]) {
                        if (accs[v].hasSum_)
                            accs[v].sum_ = accs[v].sum_ + elem;
                        if (accs[v].hasMin_)
                            accs[v].minVal_ = accs[v].knownNonEmpty_ ? Min(accs[v].minVal_, elem) : elem;
                        if (accs[v].hasMax_)
                            accs[v].maxVal_ = accs[v].knownNonEmpty_ ? Max(accs[v].maxVal_, elem) : elem;
                        accs[v].count_ = accs[v].count_ + one;
                        accs[v].knownNonEmpty_ = true;
                    }
                    state->vectors_[v].clear();
                    any = true;
                }
                if (any)
                    state->condVecs_ = std::move(accs);
            }

            State_ InitialEventState(const ScriptProduct_& product,
                                     const PreparedScript_* prepared,
                                     const AADBatchSettings_& settings,
                                     Path_* path,
                                     size_t constBase,
                                     Scalar_ zero,
                                     Scalar_ one) {
                State_ state;
                state.vectors_.resize(product.VectorValues().size());
                if (product.PastEvents().empty()) {
                    for (const auto value : product.VarValues())
                        state.vars_.push_back(path->PassiveLiteral(value));
                    return state;
                }
                Admit(prepared != nullptr, "Historical replay requires preparation");
                // Hard historical bytecode keeps script constants active and discards settled payments.
                state.vars_.assign(product.VarNames().size(), zero);
                const auto& past = prepared->HistoricalCompiledProgram();
                const Sample_ known{{}, one, {}, {}};
                for (size_t i = 0; i < past.NodeStreams().size(); ++i) {
                    EventProgram_ event{
                        prepared, nullptr,   settings, past.NodeStreams()[i], past.ConstStreams()[i], path, 0, known, zero, one, zero, zero,
                        {},       constBase, false};
                    event.Lower(0, event.ops_.size(), &state);
                }
                return state;
            }

            void Record(const ScriptProduct_& product,
                        const PreparedScript_* prepared,
                        const ModelData_* data,
                        const ScriptCompiled_& program,
                        const AADBatchSettings_& settings,
                        const JitExercise_* exercise,
                        Path_* path,
                        bool secondOrder = false,
                        std::optional<size_t> firstConstant = std::nullopt) {
                auto& graph = path->graph_;
                const auto zero = graph.Literal(0.0), one = graph.Literal(1.0);
                Values_ pays, intrinsics, conds, numeraires;
                std::vector<Values_> features;
                const auto* pair = data ? dynamic_cast<const CorrelatedBSModelData_*>(data) : nullptr;
                const size_t constBase = firstConstant.value_or(graph.active_ - settings.nConstVars_);
                auto state = InitialEventState(product, prepared, settings, path, constBase, zero, one);
                if (!exercise && !secondOrder && (!prepared || !prepared->Simulation().enableAad_))
                    InitConditionalVectors(product, program, zero, one, &state);
                for (size_t i = 0; i < program.NodeStreams().size(); ++i) {
                    const size_t sampleId = prepared ? prepared->Plan().EventToSample()[i] : i;
                    const auto& sample = path->samples_.at(sampleId);
                    EventProgram_ event{prepared, pair, settings, program.NodeStreams()[i], program.ConstStreams()[i], path,      sampleId,
                                        sample,   zero, one,      zero,                     zero,                      {},        constBase,
                                        exercise != nullptr, nullptr, nullptr, nullptr, 0, secondOrder};
                    event.Lower(0, event.ops_.size(), &state);
                    if (exercise) {
                        pays.push_back(event.payment_);
                        intrinsics.push_back(event.intrinsic_);
                        conds.push_back(event.exerciseCond_);
                        features.push_back(std::move(event.features_));
                        numeraires.push_back(sample.numeraire_);
                    }
                }
                if (!exercise) {
                    graph.root_ = state.vars_.at(settings.payoffIndex_).slot_;
                    return;
                }
                graph.root_ = ExerciseValue(*exercise, pays, intrinsics, conds, features, numeraires, zero, secondOrder).slot_;
            }

            constexpr size_t MAX_TLS_BUFFER_BYTES = 4U * 1024U * 1024U;

            template <class Vec_> void EnsureAtLeast(Vec_* buf, size_t n) {
                if (buf->size() < n)
                    buf->resize(n);
            }

            template <class T_> void TrimIfOversized(std::vector<T_>* buf) {
                if (buf->capacity() * sizeof(T_) > MAX_TLS_BUFFER_BYTES)
                    std::vector<T_>().swap(*buf);
            }

            void TrimIfOversized(Vector_<>* buf) {
                if (buf->capacity() * sizeof(double) > MAX_TLS_BUFFER_BYTES) {
                    Vector_<> empty;
                    buf->Swap(&empty);
                }
            }

            template <class PackT_> struct TlsJitBuffers_ {
                Vector_<> draws_;
                Vector_<> risks_;
                std::vector<PackT_> space_;
                std::vector<PackT_> normalsBuf_;
                std::vector<PackT_> outBuf_;
                std::vector<PackT_> rowAdjoints_;
                std::vector<AAD::Jit::Pack_> pack4Buf_;
                bool inUse_ = false;
            };

            template <class PackT_> class TlsJitLease_ {
                std::unique_ptr<TlsJitBuffers_<PackT_>> fallback_;
                TlsJitBuffers_<PackT_>* ptr_ = nullptr;
                bool ownsTls_ = false;

                static TlsJitBuffers_<PackT_>& ThreadLocal() {
                    thread_local std::unique_ptr<TlsJitBuffers_<PackT_>> buffers;
                    if (!buffers)
                        buffers = std::make_unique<TlsJitBuffers_<PackT_>>();
                    return *buffers;
                }

            public:
                TlsJitLease_() {
                    auto& tls = ThreadLocal();
                    if (!tls.inUse_) {
                        tls.inUse_ = true;
                        ptr_ = &tls;
                        ownsTls_ = true;
                    } else {
                        fallback_ = std::make_unique<TlsJitBuffers_<PackT_>>();
                        ptr_ = fallback_.get();
                    }
                }

                ~TlsJitLease_() {
                    if (!ownsTls_)
                        return;
                    TrimIfOversized(&ptr_->draws_);
                    TrimIfOversized(&ptr_->risks_);
                    TrimIfOversized(&ptr_->space_);
                    TrimIfOversized(&ptr_->normalsBuf_);
                    TrimIfOversized(&ptr_->outBuf_);
                    TrimIfOversized(&ptr_->rowAdjoints_);
                    TrimIfOversized(&ptr_->pack4Buf_);
                    ptr_->inUse_ = false;
                }

                TlsJitLease_(const TlsJitLease_&) = delete;
                TlsJitLease_& operator=(const TlsJitLease_&) = delete;

                [[nodiscard]] TlsJitBuffers_<PackT_>& Get() const { return *ptr_; }
            };

            // A pair of packs still feeds the dual loop on long paths.
            size_t MaxTilePacks(size_t normals) { return normals ? std::clamp<size_t>(256 / normals, 2, 64) : 64; }

            FORCE_INLINE bool FillWideNormalPacks(
                size_t normals, size_t tilePacks, Random_* random, AAD::Jit::Pack512_* buf, std::vector<AAD::Jit::Pack_>* pack4Buf) {
                if (!pack4Buf)
                    return false;
                EnsureAtLeast(pack4Buf, 2 * tilePacks * normals);
                if (!Dal::Detail::TryFillNormalPacks(random, pack4Buf->data()->data(), 2 * tilePacks))
                    return false;
                for (size_t pack = 0; pack < tilePacks; ++pack) {
                    auto* dst = buf + pack * normals;
                    const auto* lo = pack4Buf->data() + (2 * pack) * normals;
                    const auto* hi = pack4Buf->data() + (2 * pack + 1) * normals;
                    for (size_t k = 0; k < normals; ++k) {
                        std::copy_n(lo[k].data(), 4, dst[k].data());
                        std::copy_n(hi[k].data(), 4, dst[k].data() + 4);
                    }
                }
                return true;
            }

            template <class PackT_> constexpr size_t PackLanes() { return sizeof(PackT_) / sizeof(double); }

            template <class PackT_>
            FORCE_INLINE bool TryFillFastNormalTile(
                size_t normals, size_t tilePacks, Random_* random, PackT_* buf, std::vector<AAD::Jit::Pack_>* pack4Buf) {
                if constexpr (PackLanes<PackT_>() == 4)
                    return Dal::Detail::TryFillNormalPacks(random, buf->data(), tilePacks);
                else
                    return Dal::Detail::TryFillNormalPacks8(random, buf->data(), tilePacks) ||
                           FillWideNormalPacks(normals, tilePacks, random, buf, pack4Buf);
            }

            template <class PackT_>
            FORCE_INLINE void FillNormalTile(
                size_t normals, size_t tilePacks, Random_* random, Vector_<>* draws, PackT_* buf, std::vector<AAD::Jit::Pack_>* pack4Buf = nullptr) {
                constexpr size_t LANES = PackLanes<PackT_>();
                if (!random || normals == 0 || TryFillFastNormalTile(normals, tilePacks, random, buf, pack4Buf))
                    return;
                for (size_t pack = 0; pack < tilePacks; ++pack) {
                    auto* dst = buf + pack * normals;
                    for (size_t lane = 0; lane < LANES; ++lane) {
                        random->FillNormal(draws);
                        for (size_t k = 0; k < normals; ++k)
                            dst[k][lane] = (*draws)[k];
                    }
                }
            }

            template <class PackT_>
            FORCE_INLINE void FillTailPack(size_t normals, size_t lanes, Random_* random, Vector_<>* draws, PackT_* dst) {
                constexpr size_t LANES = PackLanes<PackT_>();
                if (!random || normals == 0)
                    return;
                for (size_t lane = 0; lane < lanes; ++lane) {
                    random->FillNormal(draws);
                    for (size_t k = 0; k < normals; ++k)
                        dst[k][lane] = (*draws)[k];
                }
                for (size_t lane = lanes; lane < LANES; ++lane)
                    for (size_t k = 0; k < normals; ++k)
                        dst[k][lane] = dst[k][0];
            }

            template <class PackT_> FORCE_INLINE void SumLanes(size_t count, size_t lanes, const PackT_* adjoints, Vector_<>* risks) {
                for (size_t i = 0; i < count; ++i) {
                    double sum = (*risks)[i];
                    for (size_t lane = 0; lane < lanes; ++lane)
                        sum += adjoints[i][lane];
                    (*risks)[i] = sum;
                }
            }

            template <class PackT_>
            double RunEvaluateFullPacks(const Graph_& graph,
                                        const Kernel_& kernel,
                                        size_t fullPacks,
                                        size_t maxTilePacks,
                                        Random_* random,
                                        Vector_<>* draws,
                                        PackT_* space,
                                        PackT_* adjoints,
                                        PackT_* normalsBuf,
                                        std::vector<AAD::Jit::Pack_>* pack4Buf,
                                        Vector_<>* risks) {
                constexpr size_t LANES = PackLanes<PackT_>();
                if (fullPacks == 0)
                    return 0.0;
                for (size_t i = 0; i < graph.active_; ++i)
                    adjoints[i].fill(0.0);
                PackT_ payoffAcc{};
                payoffAcc.fill(0.0);
                for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                    const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                    FillNormalTile(graph.normals_, tilePacks, random, draws, normalsBuf, pack4Buf);
                    if (kernel.RunBatch(space, normalsBuf, tilePacks, &payoffAcc)) {
                        kernel.Validate(space, LANES);
                        throw Unsupported_{"Invalid JIT batch"};
                    }
                }
                double total = 0.0;
                for (size_t lane = 0; lane < LANES; ++lane)
                    total += payoffAcc[lane];
                SumLanes(graph.active_, LANES, adjoints, risks);
                return total;
            }

            template <class PackT_>
            double RunEvaluateTailPack(const Graph_& graph,
                                       const Kernel_& kernel,
                                       size_t tail,
                                       Random_* random,
                                       Vector_<>* draws,
                                       PackT_* space,
                                       PackT_* adjoints,
                                       PackT_* normalsBuf,
                                       Vector_<>* risks) {
                if (tail == 0)
                    return 0.0;
                for (size_t i = 0; i < graph.active_; ++i)
                    adjoints[i].fill(0.0);
                PackT_ tailPayoff{};
                tailPayoff.fill(0.0);
                FillTailPack(graph.normals_, tail, random, draws, normalsBuf);
                if (kernel.RunBatch(space, normalsBuf, 1, &tailPayoff)) {
                    kernel.Validate(space, tail);
                    throw Unsupported_{"Invalid JIT tail"};
                }
                double total = 0.0;
                for (size_t lane = 0; lane < tail; ++lane)
                    total += tailPayoff[lane];
                SumLanes(graph.active_, tail, adjoints, risks);
                return total;
            }

            std::optional<uint64_t> LsmcPricingScrambleKey(size_t replicates, std::optional<int> pricingSeed, size_t replicate) {
                if (replicates <= 1)
                    return std::nullopt;
                return LsmcScrambleKey(true, pricingSeed.value_or(0), replicate);
            }

            std::optional<uint64_t> PricingScrambleKey(const MonteCarloSettings_& sim, size_t replicate) {
                if (!sim.lsmcRqmcReplicates_)
                    return std::nullopt;
                return LsmcScrambleKey(true, sim.lsmcPricingSeed_.value_or(0), replicate);
            }

            struct PricingStream_ {
                size_t offset_;
                std::optional<uint64_t> scrambleKey_;
                bool useSkipTo_ = false;
            };

            void SkipStreamRng(Random_* random, size_t pathIndex, bool useSkipTo) {
                if (!random)
                    return;
                if (useSkipTo)
                    random->SkipTo(pathIndex);
                else
                    random->SkipNormalTo(pathIndex);
            }

            std::unique_ptr<Random_> IrnPositioner(const AADBatchSettings_& settings, const AAD::Model_<double>& model) {
                if (settings.rsg_ != "irn" || ThreadPool_::GetInstance()->NumThreads() == 1)
                    return nullptr;
                return CreateRNG(settings.rsg_, model, settings.useBb_, std::nullopt, settings.normalPrecision_);
            }

            template <class W_, class R_>
            void EvaluateSingleChunkWorker(size_t nActive, const ChunkPlan_& chunks, const W_& worker, const R_& reduce) {
                AADBatchValues_ partial(nActive);
                worker([&](const auto& evaluate) {
                    for (size_t i = 0; i < chunks.BatchCount(); ++i) {
                        evaluate(chunks.BatchAt(i), &partial, nullptr);
                        reduce(partial);
                    }
                });
            }

            template <class PackT_>
            void EvaluateTyped(const Path_& path,
                               const Kernel_& kernel,
                               const AAD::Model_<double>& model,
                               const Vector_<>& inputs,
                               const AADBatchSettings_& settings,
                               const PricingStream_& stream,
                               AADBatchValues_* result) {
                constexpr size_t LANES = PackLanes<PackT_>();
                const auto& graph = path.graph_;
                const size_t maxTilePacks = MaxTilePacks(graph.normals_);
                const ChunkPlan_ chunks(settings.nPaths_);
                const auto loopStepParams = CollectLoopStepParams(graph);
                const auto worker = [&](const auto& run) {
                    auto random = CreateRNG(settings.rsg_, model, settings.useBb_, stream.scrambleKey_, settings.normalPrecision_);
                    TlsJitLease_<PackT_> lease;
                    auto& tls = lease.Get();
                    tls.draws_.Resize(graph.normals_);
                    tls.risks_.Resize(graph.active_);
                    EnsureAtLeast(&tls.space_, kernel.workspacePacks_);
                    EnsureAtLeast(&tls.normalsBuf_, maxTilePacks * std::max<size_t>(1, graph.normals_));
                    auto* adjoints = tls.space_.data() + kernel.primalPacks_;
                    adjoints[graph.active_].fill(1.0);
                    for (size_t i = 0; i < graph.active_; ++i)
                        tls.space_[i].fill(inputs[i]);
                    kernel.BindPassiveParams(tls.space_.data(), path.passiveValues_);
                    kernel.BindLoopStepParams(tls.space_.data(), loopStepParams);
                    kernel.Prepare(tls.space_.data());
                    run([&](const PathBatch_& batch, AADBatchValues_* values, std::unique_ptr<Random_> positioned) {
                        std::fill(tls.risks_.begin(), tls.risks_.end(), 0.0);
                        if (positioned)
                            random = std::move(positioned);
                        else
                            SkipStreamRng(random.get(), stream.offset_ + batch.firstPath_, stream.useSkipTo_);
                        double total = RunEvaluateFullPacks(graph, kernel, batch.pathCount_ / LANES, maxTilePacks, random.get(), &tls.draws_,
                                                            tls.space_.data(), adjoints, tls.normalsBuf_.data(), &tls.pack4Buf_, &tls.risks_);
                        total += RunEvaluateTailPack(graph, kernel, batch.pathCount_ % LANES, random.get(), &tls.draws_, tls.space_.data(), adjoints,
                                                     tls.normalsBuf_.data(), &tls.risks_);
                        values->aggregated_ = total;
                        for (size_t i = 0; i < graph.active_; ++i) {
                            Admit(std::isfinite(tls.risks_[i]), "Non-finite JIT adjoint");
                            values->risks_[i] = tls.risks_[i] / static_cast<double>(settings.nPaths_);
                        }
                    });
                };
                const auto reduce = [&](const AADBatchValues_& partial) {
                    result->aggregated_ += partial.aggregated_;
                    for (size_t i = 0; i < graph.active_; ++i)
                        result->risks_[i] += partial.risks_[i];
                };
                auto* pool = ThreadPool_::GetInstance();
                if (pool->NumThreads() == 1 || chunks.BatchCount() == 1) {
                    EvaluateSingleChunkWorker(graph.active_, chunks, worker, reduce);
                    return;
                }
                const size_t capacity = ChunkPartialCapacity(chunks.BatchCount(), (1 + graph.active_) * sizeof(double));
                OrderedChunkResults_<AADBatchValues_> partials(MakeSimulationPartials(capacity, [&] { return AADBatchValues_(graph.active_); }));
                RunChunkWorkers(pool, chunks, &partials, IrnPositioner(settings, model), worker, reduce, stream.offset_, stream.useSkipTo_);
            }

            void Evaluate(const Path_& path,
                          const Kernel_& kernel,
                          const AAD::Model_<double>& model,
                          const Vector_<>& inputs,
                          const AADBatchSettings_& settings,
                          const PricingStream_& stream,
                          AADBatchValues_* result) {
                if (kernel.lanes_ == 8)
                    EvaluateTyped<AAD::Jit::Pack512_>(path, kernel, model, inputs, settings, stream, result);
                else
                    EvaluateTyped<AAD::Jit::Pack_>(path, kernel, model, inputs, settings, stream, result);
            }

            bool SupportsExercise(const PreparedScript_& prepared) {
                const auto& s = prepared.Simulation();
                return !s.lsmcTrainingMemoryMb_;
            }

            Vector_<> BindCoefficients(const AAD::GSR_<double>* rates, size_t) {
                Vector_<> inputs;
                if (rates) {
                    AAD::GsrJitAccess_::Visit(*rates, [&](double x) {
                        Admit(inputs.size() < MAX_SLOTS, "GSR coefficient limit");
                        inputs.push_back(x);
                    });
                }
                return inputs;
            }

            void AppendActiveInputs(const AAD::Model_<double>& model,
                                    bool prebound,
                                    const Vector_<>& constValues,
                                    size_t expected,
                                    Vector_<>* inputs) {
                if (!prebound) {
                    inputs->reserve(expected);
                    for (const auto* parameter : model.Parameters())
                        inputs->push_back(*parameter);
                }
                for (const auto value : constValues)
                    inputs->push_back(value);
                Admit(inputs->size() == expected, "Inconsistent JIT input count");
            }

            void CheckPath(const ScriptProduct_& product,
                           const PreparedScript_* prepared,
                           const ScriptCompiled_* program,
                           const AADBatchSettings_& settings,
                           const JitExercise_* exercise) {
                Admit(JitAvailable(), "Native JIT unavailable");
                Admit(program != nullptr, "Tree evaluation");
                // The raw API shares its exact reduction order with direct batch collectors.
                Admit(prepared != nullptr, "Raw script collector order");
                Admit(!AAD::ProfilingActive() && !AAD::HasCallerRecording() && !AAD::Tape()->multi_, "Native recording context");
                if (exercise)
                    Admit(SupportsExercise(*prepared), "Unsupported LSMC policy");
            }

            constexpr size_t MIN_LOOP_RUN = 16;
            constexpr size_t MIN_SHARED_TEMPLATE_USES = 4;

            struct LoopStepInfo_ {
                bool loopable_ = false;
                bool pinned_ = false;
                bool usesNumeraire_ = false;
                std::vector<int> canonOps_;
                std::vector<size_t> obsAssets_;
                std::vector<std::pair<int, double>> epsWidths_;
                std::vector<size_t> appendedVecs_;
            };

            // Inline events need persistent samples only for observations referenced by a different date.
            void PrepareLoopSamples(const std::vector<LoopStepInfo_>& infos, Path_* path) {
                if (std::any_of(infos.begin(), infos.end(), [](const auto& info) { return info.pinned_; }))
                    path->samples_.resize(infos.size());
            }

            const Sample_& BindInlineSample(Path_* path, size_t index, Sample_& sample) {
                if (path->samples_.empty())
                    return sample;
                path->samples_[index] = std::move(sample);
                return path->samples_[index];
            }

            template <size_t N_> bool ContainsOp(const std::array<int, N_>& ops, int op) {
                return std::find(ops.begin(), ops.end(), op) != ops.end();
            }

            size_t FixedOperandCount(int op) {
                static constexpr std::array<int, 25> ONE{
                    LoadObservation, Const,        ConstVar,     Var,          Assign,       Pays,       AddConst,      SubConst,
                    ConstSub,        MultiConst,   DivConst,     ConstDiv,     PowConst,     ConstPow,   Min2Const,     Max2Const,
                    ConstMin2,       ConstMax2,    VectorAppend, LsmcPays,     LsmcFuzzyPays, LsmcExercise, LsmcFuzzyExercise, If,
                    ExactCompare};
                static constexpr std::array<int, 9> TWO{AssignConst,   PaysConst,          MultiAddConst, PaysOn,
                                                        LsmcPaysConst, LsmcFuzzyPaysConst, LsmcPaysOn,    LsmcFuzzyPaysOn, IfElse};
                static constexpr std::array<int, 3> THREE{PaysOnConst, LsmcPaysOnConst, LsmcFuzzyPaysOnConst};
                static constexpr std::array<int, 3> FOUR{FuzzySub, FuzzySubConst, FuzzyConstSub};
                if (ContainsOp(ONE, op))
                    return 1;
                if (ContainsOp(TWO, op))
                    return 2;
                if (ContainsOp(THREE, op))
                    return 3;
                return ContainsOp(FOUR, op) ? 4U : 0U;
            }

            bool MergeReduceKind(VecReduceMode_* mode, NodeVectorReduce_::Kind_ kind) {
                const VecReduceMode_ target = (kind == NodeVectorReduce_::Kind_::Sum || kind == NodeVectorReduce_::Kind_::Average)
                                                  ? VecReduceMode_::SUM
                                                  : (kind == NodeVectorReduce_::Kind_::Minimum ? VecReduceMode_::MIN : VecReduceMode_::MAX);
                const bool conflict = *mode != VecReduceMode_::NONE && *mode != target;
                *mode = target;
                return conflict;
            }

            bool ScanFuzzyIfVectors(const Vector_<int>& ops, size_t* pc, std::vector<bool>* disallowed) {
                if (*pc + 4 > ops.size())
                    return false;
                const size_t nAff = static_cast<size_t>(ops[*pc + 2]);
                if (*pc + 4 + nAff > ops.size())
                    return false;
                const size_t nVec = static_cast<size_t>(ops[*pc + 3 + nAff]);
                for (size_t k = 0; k < nVec && *pc + 4 + nAff + k < ops.size(); ++k)
                    (*disallowed)[static_cast<size_t>(ops[*pc + 4 + nAff + k])] = true;
                *pc += 4 + nAff + nVec;
                return *pc <= ops.size();
            }

            bool AdvanceVectorScan(const Vector_<int>& ops,
                                   size_t* pc,
                                   std::vector<size_t>* ifEnds,
                                   std::vector<bool>* disallowed,
                                   std::vector<VecReduceMode_>* modes,
                                   std::vector<bool>* conflict) {
                while (!ifEnds->empty() && ifEnds->back() <= *pc)
                    ifEnds->pop_back();
                const int op = ops[(*pc)++];
                if (op == VectorRead || op == VectorAssign)
                    return false;
                if (op == If || op == IfElse) {
                    const size_t n = op == If ? 1U : 2U;
                    if (*pc + n > ops.size())
                        return false;
                    ifEnds->push_back(static_cast<size_t>(ops[*pc + n - 1]));
                    *pc += n;
                    return true;
                }
                if (op == VectorAppend && !ifEnds->empty()) {
                    if (*pc >= ops.size())
                        return false;
                    const size_t idx = static_cast<size_t>(ops[(*pc)++]);
                    if (idx < disallowed->size())
                        (*disallowed)[idx] = true;
                    return true;
                }
                if (op == VectorReduce) {
                    if (*pc + 5 > ops.size())
                        return false;
                    const size_t idx = static_cast<size_t>(ops[*pc]);
                    if (MergeReduceKind(&(*modes)[idx], static_cast<NodeVectorReduce_::Kind_>(ops[*pc + 1])))
                        (*conflict)[idx] = true;
                    *pc += 5;
                    return true;
                }
                if (op == FuzzyIf)
                    return ScanFuzzyIfVectors(ops, pc, disallowed);
                *pc += FixedOperandCount(op);
                return *pc <= ops.size();
            }

            bool ScanEventVectors(const Vector_<int>& ops,
                                  std::vector<bool>* disallowed,
                                  std::vector<VecReduceMode_>* modes,
                                  std::vector<bool>* conflict) {
                size_t pc = 0;
                std::vector<size_t> ifEnds;
                while (pc < ops.size())
                    if (!AdvanceVectorScan(ops, &pc, &ifEnds, disallowed, modes, conflict))
                        return false;
                return true;
            }

            std::vector<VecReduceMode_> AnalyzeVectorModes(const ScriptProduct_& product, const ScriptCompiled_& program) {
                const size_t nVec = product.VectorValues().size();
                std::vector<VecReduceMode_> modes(nVec, VecReduceMode_::NONE);
                std::vector<bool> disallowed(nVec, false), conflict(nVec, false);
                for (size_t v = 0; v < nVec; ++v)
                    disallowed[v] = !product.VectorValues()[v].empty();
                for (const auto& ops : program.NodeStreams())
                    if (!ScanEventVectors(ops, &disallowed, &modes, &conflict))
                        return std::vector<VecReduceMode_>(nVec, VecReduceMode_::NONE);
                for (size_t v = 0; v < nVec; ++v)
                    if (disallowed[v] || conflict[v])
                        modes[v] = VecReduceMode_::NONE;
                return modes;
            }

            bool ResolveLoopAsset(int id,
                                  size_t sampleId,
                                  const PreparedScript_& prepared,
                                  const CorrelatedBSModelData_* pair,
                                  size_t* asset,
                                  bool useOutputSlot = false) {
                const auto& request = prepared.Plan().Request(id);
                if (!request.modelSlot_.has_value() || request.modelSlot_->sampleId_ != sampleId)
                    return false;
                if (useOutputSlot) {
                    *asset = request.modelSlot_->outputId_;
                    return true;
                }
                if (!pair) {
                    *asset = 0;
                    return true;
                }
                const auto& defLine = prepared.Plan().DefLine();
                const size_t outId = request.modelSlot_->outputId_;
                if (sampleId >= defLine.size() || outId >= defLine[sampleId].indexNames_.size())
                    return false;
                const auto it = std::find(pair->indices_.begin(), pair->indices_.end(), defLine[sampleId].indexNames_[outId]);
                if (it == pair->indices_.end())
                    return false;
                *asset = static_cast<size_t>(it - pair->indices_.begin());
                return true;
            }

            bool IsLoopZeroArgOp(int op) {
                static constexpr std::array<int, 22> OPS{Spot,   Add,  Sub,   Multi,    Div,      Pow,   Min2,     Max2,
                                                         FuzzyAnd, Sqrt, Log,   Exp,      UMinus,   FuzzyNot, Equal, Sup,
                                                         SupEqual, And,  Or,    Not,      True,     False};
                return ContainsOp(OPS, op);
            }

            bool IsLoopSimpleOneArgOp(int op) {
                static constexpr std::array<int, 16> OPS{Const,      ConstVar,  Var,       Assign,    AddConst, SubConst,
                                                         ConstSub,   MultiConst, ConstDiv,  PowConst,  ConstPow, Min2Const,
                                                         Max2Const,  ConstMin2, ConstMax2, If};
                return ContainsOp(OPS, op);
            }

            bool CopyLoopOperands(const Vector_<int>& ops, size_t count, size_t* pc, LoopStepInfo_* info) {
                if (*pc + count > ops.size())
                    return false;
                for (size_t k = 0; k < count; ++k)
                    info->canonOps_.push_back(ops[(*pc)++]);
                return true;
            }

            bool InspectLoopSimpleOp(int op, const Vector_<int>& ops, const Vector_<>& constants, size_t* pc, LoopStepInfo_* info) {
                if (IsLoopZeroArgOp(op))
                    return true;
                if (IsLoopSimpleOneArgOp(op) || op == ExactCompare)
                    return CopyLoopOperands(ops, 1, pc, info);
                if (op == DivConst)
                    return *pc < ops.size() && constants[ops[*pc]] != 0.0 && CopyLoopOperands(ops, 1, pc, info);
                return false;
            }

            bool InspectLoopAssignOrPayOp(int op, const Vector_<int>& ops, size_t* pc, LoopStepInfo_* info) {
                if (op == AssignConst || op == MultiAddConst || op == IfElse)
                    return CopyLoopOperands(ops, 2, pc, info);
                if (op == Pays || op == PaysConst) {
                    info->usesNumeraire_ = true;
                    return CopyLoopOperands(ops, op == PaysConst ? 2U : 1U, pc, info);
                }
                return false;
            }

            bool InspectLoopFuzzyComp(const Vector_<int>& ops,
                                      const Vector_<>& constants,
                                      const AADBatchSettings_& settings,
                                      size_t* pc,
                                      LoopStepInfo_* info) {
                if (*pc + 4 > ops.size() || ops[*pc] != FuzzyComp)
                    return false;
                const int epsIdx = ops[*pc + 2];
                const double width = constants[epsIdx] < 0.0 ? settings.eps_ : constants[epsIdx];
                if (width <= 0.0)
                    return false;
                info->epsWidths_.emplace_back(epsIdx, width);
                return CopyLoopOperands(ops, 4, pc, info);
            }

            bool InspectLoopFuzzyOp(
                int op, const Vector_<int>& ops, const Vector_<>& constants, const AADBatchSettings_& settings, size_t* pc, LoopStepInfo_* info) {
                static constexpr std::array<int, 3> COMP{FuzzySub, FuzzySubConst, FuzzyConstSub};
                if (ContainsOp(COMP, op))
                    return InspectLoopFuzzyComp(ops, constants, settings, pc, info);
                if (op != FuzzyIf || *pc + 4 > ops.size())
                    return false;
                const size_t nAff = static_cast<size_t>(ops[*pc + 2]);
                if (*pc + 4 + nAff > ops.size() || ops[*pc + 3 + nAff] != 0)
                    return false;
                return CopyLoopOperands(ops, 4 + nAff, pc, info);
            }

            bool InspectLoopObsOrVec(int op,
                                     const Vector_<int>& ops,
                                     size_t sampleId,
                                     const PreparedScript_& prepared,
                                     const CorrelatedBSModelData_* pair,
                                     const std::vector<VecReduceMode_>& vecModes,
                                     size_t* pc,
                                     LoopStepInfo_* info,
                                     bool useOutputSlot = false) {
                if (op == LoadObservation) {
                    size_t asset = 0;
                    if (*pc >= ops.size() || !ResolveLoopAsset(ops[(*pc)++], sampleId, prepared, pair, &asset, useOutputSlot))
                        return false;
                    info->obsAssets_.push_back(asset);
                    info->canonOps_.push_back(static_cast<int>(asset));
                    return true;
                }
                if (op != VectorAppend || *pc >= ops.size())
                    return false;
                const size_t v = static_cast<size_t>(ops[(*pc)++]);
                if (v >= vecModes.size() || vecModes[v] == VecReduceMode_::NONE)
                    return false;
                ++info->appendedVecs_[v];
                info->canonOps_.push_back(static_cast<int>(v));
                return true;
            }

            bool InspectLoopOpcode(int op,
                                   const Vector_<int>& ops,
                                   const Vector_<>& constants,
                                   size_t sampleId,
                                   const PreparedScript_& prepared,
                                   const CorrelatedBSModelData_* pair,
                                   const AADBatchSettings_& settings,
                                   const std::vector<VecReduceMode_>& vecModes,
                                   size_t* pc,
                                   LoopStepInfo_* info,
                                   bool useOutputSlot = false) {
                info->canonOps_.push_back(op);
                if (InspectLoopSimpleOp(op, ops, constants, pc, info) || InspectLoopAssignOrPayOp(op, ops, pc, info))
                    return true;
                if (op == LoadObservation || op == VectorAppend)
                    return InspectLoopObsOrVec(op, ops, sampleId, prepared, pair, vecModes, pc, info, useOutputSlot);
                return InspectLoopFuzzyOp(op, ops, constants, settings, pc, info);
            }

            size_t SkipFuzzyIfHeader(const Vector_<int>& ops, size_t pc) {
                const size_t nAff = static_cast<size_t>(ops[pc + 2]);
                const size_t nVec = pc + 3 + nAff < ops.size() ? static_cast<size_t>(ops[pc + 3 + nAff]) : 0;
                return 4 + nAff + nVec;
            }

            void RecordPinnedLoad(int id, size_t eventIdx, const PreparedScript_& prepared, std::vector<bool>* pinned) {
                const auto& req = prepared.Plan().Request(id);
                if (req.modelSlot_.has_value() && req.modelSlot_->sampleId_ != eventIdx && req.modelSlot_->sampleId_ < pinned->size())
                    (*pinned)[req.modelSlot_->sampleId_] = true;
            }

            void MarkEventPinnedSamples(size_t i, const Vector_<int>& ops, const PreparedScript_& prepared, std::vector<bool>* pinned) {
                size_t pc = 0;
                while (pc < ops.size()) {
                    const int op = ops[pc++];
                    if (op == LoadObservation && pc < ops.size())
                        RecordPinnedLoad(ops[pc++], i, prepared, pinned);
                    else if (op == FuzzyIf && pc + 3 < ops.size())
                        pc += SkipFuzzyIfHeader(ops, pc);
                    else
                        pc += op == VectorReduce ? 5U : FixedOperandCount(op);
                }
            }

            void MarkPinnedSamples(const PreparedScript_& prepared, const ScriptCompiled_& program, std::vector<bool>* pinned) {
                for (size_t i = 0; i < program.NodeStreams().size(); ++i)
                    MarkEventPinnedSamples(i, program.NodeStreams()[i], prepared, pinned);
            }

            LoopStepInfo_ InspectLoopStep(size_t i,
                                          double dt,
                                          bool pinned,
                                          const PreparedScript_& prepared,
                                          const CorrelatedBSModelData_* pair,
                                          const ScriptCompiled_& program,
                                          const AADBatchSettings_& settings,
                                          const std::vector<VecReduceMode_>& vecModes,
                                          bool useOutputSlot = false) {
                LoopStepInfo_ info;
                info.pinned_ = pinned;
                info.appendedVecs_.assign(vecModes.size(), 0);
                if (pinned || dt <= 0.0)
                    return info;
                const auto& ops = program.NodeStreams()[i];
                const auto& constants = program.ConstStreams()[i];
                size_t pc = 0;
                while (pc < ops.size()) {
                    const int op = ops[pc++];
                    if (!InspectLoopOpcode(op, ops, constants, i, prepared, pair, settings, vecModes, &pc, &info, useOutputSlot))
                        return info;
                }
                info.loopable_ = true;
                return info;
            }

            bool SameLoopStep(size_t a, size_t b, const ScriptCompiled_& program, const std::vector<LoopStepInfo_>& infos) {
                return infos[a].loopable_ && infos[b].loopable_ && infos[a].canonOps_ == infos[b].canonOps_ &&
                       program.ConstStreams()[a].size() == program.ConstStreams()[b].size() && infos[a].obsAssets_ == infos[b].obsAssets_ &&
                       infos[a].epsWidths_ == infos[b].epsWidths_;
            }

            std::vector<size_t> CountTemplateOccurrences(const ScriptCompiled_& program, const std::vector<LoopStepInfo_>& infos) {
                const size_t n = infos.size();
                std::vector<size_t> counts(n, 0);
                std::vector<size_t> reps;
                std::vector<size_t> repCounts;
                std::vector<size_t> groupOf(n, NO_OPERAND);
                for (size_t i = 0; i < n; ++i) {
                    if (!infos[i].loopable_)
                        continue;
                    size_t found = NO_OPERAND;
                    for (size_t r = 0; r < reps.size(); ++r)
                        if (SameLoopStep(reps[r], i, program, infos)) {
                            found = r;
                            break;
                        }
                    if (found == NO_OPERAND) {
                        found = reps.size();
                        reps.push_back(i);
                        repCounts.push_back(0);
                    }
                    ++repCounts[found];
                    groupOf[i] = found;
                }
                for (size_t i = 0; i < n; ++i)
                    if (groupOf[i] != NO_OPERAND)
                        counts[i] = repCounts[groupOf[i]];
                return counts;
            }

            bool HasEquityLoopRun(const ScriptCompiled_& program, const std::vector<LoopStepInfo_>& infos) {
                const size_t n = infos.size();
                size_t i = 0;
                while (i < n) {
                    if (!infos[i].loopable_) {
                        ++i;
                        continue;
                    }
                    size_t j = i + 1;
                    while (j < n && SameLoopStep(i, j, program, infos))
                        ++j;
                    if (j - i >= MIN_LOOP_RUN)
                        return true;
                    i = j;
                }
                return false;
            }

            struct StepParamLayout_ {
                size_t paramCount_ = 0;
                size_t dtParam_ = NO_OPERAND;
                size_t sqrtDtParam_ = NO_OPERAND;
                size_t tParam_ = NO_OPERAND;
                size_t dtInv_ = NO_OPERAND;
                size_t sqrtDtInv_ = NO_OPERAND;
                size_t tInv_ = NO_OPERAND;
                double dtUniform_ = 0.0;
                double sqrtDtUniform_ = 0.0;
                double tUniform_ = 0.0;
                std::vector<size_t> constParam_;
                std::vector<size_t> constInv_;
                std::vector<double> constUniform_;
                std::vector<double> constInvValues_;
                std::vector<double> timeInvValues_;
                std::vector<double> table_;
            };

            bool BitsEqual(double a, double b) { return std::memcmp(&a, &b, sizeof(double)) == 0; }

            void RegisterStepColumn(const std::vector<double>& col,
                                    bool forceVarying,
                                    std::vector<std::vector<double>>* varying,
                                    size_t* paramIdx,
                                    double* uniformVal) {
                bool same = !forceVarying;
                for (size_t k = 1; same && k < col.size(); ++k)
                    same = BitsEqual(col[0], col[k]);
                if (same) {
                    *paramIdx = NO_OPERAND;
                    *uniformVal = col[0];
                    return;
                }
                *paramIdx = varying->size();
                varying->push_back(col);
            }

            void RegisterInvariantColumn(const std::vector<double>& col,
                                         bool forceVarying,
                                         bool skipStructuralZero,
                                         std::vector<std::vector<double>>* varying,
                                         size_t* paramIdx,
                                         size_t* invIdx,
                                         double* uniformVal,
                                         std::vector<double>* invValues) {
                RegisterStepColumn(col, forceVarying, varying, paramIdx, uniformVal);
                if (*paramIdx == NO_OPERAND && (!skipStructuralZero || !Path_::IsStructuralConstant(*uniformVal))) {
                    *invIdx = invValues->size();
                    invValues->push_back(*uniformVal);
                }
            }

            void CollectLoopConstColumns(size_t start,
                                         size_t len,
                                         const ScriptCompiled_& program,
                                         bool forceVarying,
                                         std::vector<std::vector<double>>* varying,
                                         StepParamLayout_* layout) {
                const size_t nConst = program.ConstStreams()[start].size();
                layout->constParam_.assign(nConst, NO_OPERAND);
                layout->constInv_.assign(nConst, NO_OPERAND);
                layout->constUniform_.assign(nConst, 0.0);
                for (size_t c = 0; c < nConst; ++c) {
                    std::vector<double> col(len);
                    for (size_t k = 0; k < len; ++k)
                        col[k] = program.ConstStreams()[start + k][c];
                    RegisterInvariantColumn(col, forceVarying, true, varying, &layout->constParam_[c], &layout->constInv_[c],
                                            &layout->constUniform_[c], &layout->constInvValues_);
                }
            }

            StepParamLayout_ BuildStepParamLayout(size_t start,
                                                  size_t len,
                                                  const Vector_<>& times,
                                                  double prevTime,
                                                  const ScriptCompiled_& program,
                                                  bool usesNumeraire,
                                                  bool forceVarying) {
                StepParamLayout_ layout;
                std::vector<std::vector<double>> varying;
                std::vector<double> dtCol(len), sqrtCol(len), tCol(len);
                double prev = prevTime;
                for (size_t k = 0; k < len; ++k) {
                    const double t = times[start + k];
                    dtCol[k] = t - prev;
                    sqrtCol[k] = std::sqrt(dtCol[k]);
                    tCol[k] = t;
                    prev = t;
                }
                RegisterInvariantColumn(dtCol, forceVarying, false, &varying, &layout.dtParam_, &layout.dtInv_, &layout.dtUniform_,
                                        &layout.timeInvValues_);
                RegisterInvariantColumn(sqrtCol, forceVarying, false, &varying, &layout.sqrtDtParam_, &layout.sqrtDtInv_, &layout.sqrtDtUniform_,
                                        &layout.timeInvValues_);
                if (usesNumeraire)
                    RegisterInvariantColumn(tCol, forceVarying, true, &varying, &layout.tParam_, &layout.tInv_, &layout.tUniform_,
                                            &layout.timeInvValues_);
                CollectLoopConstColumns(start, len, program, forceVarying, &varying, &layout);
                layout.paramCount_ = varying.size();
                layout.table_.resize(len * layout.paramCount_);
                for (size_t k = 0; k < len; ++k)
                    for (size_t p = 0; p < layout.paramCount_; ++p)
                        layout.table_[k * layout.paramCount_ + p] = varying[p][k];
                return layout;
            }

            Scalar_ ResolveParamScalar(Graph_* g, size_t paramBase, size_t paramIdx, double uniformVal) {
                return paramIdx == NO_OPERAND ? g->Literal(uniformVal) : g->Input(paramBase + paramIdx);
            }

            struct EquityLoopCtx_ {
                const PreparedScript_* prepared_;
                const CorrelatedBSModelData_* pair_;
                const ScriptCompiled_* program_;
                const AADBatchSettings_& settings_;
                const std::vector<VecReduceMode_>& vecModes_;
                const std::vector<size_t>& scalarVecIds_;
                const Matrix_<>& lower_;
                bool single_;
                size_t assets_;
                size_t constBase_;
                Scalar_ rate_;
                bool secondOrder_ = false;
                const Vector_<>* forwardConsts_ = nullptr;
            };

            State_ InitLoopBodyState(Graph_* bg, size_t nInv, size_t nVars, Scalar_ zero, const EquityLoopCtx_& ctx) {
                State_ bodyState;
                bodyState.vars_.reserve(nVars);
                for (size_t v = 0; v < nVars; ++v)
                    bodyState.vars_.push_back(bg->Input(nInv + ctx.assets_ + v));
                bodyState.vecAcc_.assign(ctx.vecModes_.size(), zero);
                bodyState.vecCount_.assign(ctx.vecModes_.size(), 1);
                for (size_t s = 0; s < ctx.scalarVecIds_.size(); ++s)
                    bodyState.vecAcc_[ctx.scalarVecIds_[s]] = bg->Input(nInv + ctx.assets_ + nVars + s);
                return bodyState;
            }

            void EmitLoopBodyOutputs(Graph_* bg, const Path_::Equity_& bodyEq, const State_& bodyState, const EquityLoopCtx_& ctx) {
                for (size_t a = 0; a < ctx.assets_; ++a)
                    bg->AddOutput(bodyEq.logs_[a].slot_);
                for (const auto& v : bodyState.vars_)
                    bg->AddOutput(v.slot_);
                for (const size_t v : ctx.scalarVecIds_)
                    bg->AddOutput(bodyState.vecAcc_[v].slot_);
            }

            Scalar_ ResolveLoopTimeScalar(
                Graph_* g, size_t timeInvBase, size_t paramBase, size_t invIdx, size_t paramIdx, double uniformVal) {
                if (invIdx != NO_OPERAND)
                    return g->Input(timeInvBase + invIdx);
                return ResolveParamScalar(g, paramBase, paramIdx, uniformVal);
            }

            LoopBody_ BuildEquityLoopBody(size_t start,
                                          const LoopStepInfo_& info,
                                          const StepParamLayout_& layout,
                                          const EquityLoopCtx_& ctx,
                                          size_t nVars) {
                const size_t constInvBase = 1 + 2 * ctx.assets_ + ctx.settings_.nConstVars_;
                const size_t timeInvBase = constInvBase + layout.constInvValues_.size();
                const size_t nInv = timeInvBase + layout.timeInvValues_.size();
                const size_t nCarry = ctx.assets_ + nVars + ctx.scalarVecIds_.size();
                const size_t nParam = layout.paramCount_;
                Path_ bodyPath(Graph_{nInv + nCarry, nParam + ctx.assets_});
                bodyPath.forwardConsts_ = ctx.forwardConsts_;
                auto& bg = bodyPath.graph_;
                const auto zero = bg.Literal(0.0), one = bg.Literal(1.0);
                const auto rate = bg.Input(0);
                Path_::Equity_ bodyEq;
                Values_ z;
                const size_t paramBase = nInv + nCarry;
                for (size_t a = 0; a < ctx.assets_; ++a) {
                    bodyEq.drifts_.push_back(bg.Input(1 + a));
                    bodyEq.vols_.push_back(bg.Input(1 + ctx.assets_ + a));
                    bodyEq.logs_.push_back(bg.Input(nInv + a));
                    z.push_back(bg.Input(paramBase + nParam + a));
                }
                const auto dtVal = ResolveLoopTimeScalar(&bg, timeInvBase, paramBase, layout.dtInv_, layout.dtParam_, layout.dtUniform_);
                const auto sqrtDtVal =
                    ResolveLoopTimeScalar(&bg, timeInvBase, paramBase, layout.sqrtDtInv_, layout.sqrtDtParam_, layout.sqrtDtUniform_);
                const auto numeraire =
                    info.usesNumeraire_
                        ? AAD::Jit::Exp(rate * ResolveLoopTimeScalar(&bg, timeInvBase, paramBase, layout.tInv_, layout.tParam_, layout.tUniform_))
                        : one;
                Sample_ sample{Values_(ctx.assets_, zero), numeraire, {}, {}};
                bodyPath.AdvanceEquityStepScalar(dtVal, sqrtDtVal, ctx.single_, ctx.lower_, z, &bodyEq, &sample);

                Values_ paramLits;
                paramLits.reserve(layout.constParam_.size());
                for (size_t c = 0; c < layout.constParam_.size(); ++c) {
                    if (layout.constInv_[c] != NO_OPERAND)
                        paramLits.push_back(bg.Input(constInvBase + layout.constInv_[c]));
                    else
                        paramLits.push_back(ResolveParamScalar(&bg, paramBase, layout.constParam_[c], layout.constUniform_[c]));
                }

                auto bodyState = InitLoopBodyState(&bg, nInv, nVars, zero, ctx);
                EventProgram_ ev{ctx.prepared_,
                                 ctx.pair_,
                                 ctx.settings_,
                                 ctx.program_->NodeStreams()[start],
                                 ctx.program_->ConstStreams()[start],
                                 &bodyPath,
                                 0,
                                 sample,
                                 zero,
                                 one,
                                 zero,
                                 zero,
                                 {},
                                 1 + 2 * ctx.assets_,
                                 false,
                                 &paramLits,
                                 &info.obsAssets_,
                                 &ctx.vecModes_,
                                 0,
                                 ctx.secondOrder_};
                ev.Lower(0, ev.ops_.size(), &bodyState);
                EmitLoopBodyOutputs(&bg, bodyEq, bodyState, ctx);
                return {nInv, nCarry, nParam, ctx.assets_, std::move(bg)};
            }

            bool NeedsExtremumInitPeel(const LoopStepInfo_& info, const std::vector<VecReduceMode_>& vecModes, const State_& state) {
                for (size_t v = 0; v < vecModes.size(); ++v)
                    if (info.appendedVecs_[v] > 0 && (vecModes[v] == VecReduceMode_::MIN || vecModes[v] == VecReduceMode_::MAX) &&
                        state.vecCount_[v] == 0)
                        return true;
                return false;
            }

            void LowerEquityInlineStep(size_t i,
                                       double t,
                                       double dt,
                                       size_t* normalIdx,
                                       const EquityLoopCtx_& ctx,
                                       Path_* path,
                                       Path_::Equity_* equity,
                                       State_* state) {
                auto& g = path->graph_;
                const auto zero = g.Literal(0.0), one = g.Literal(1.0);
                const auto numeraire = t == 0.0 ? one : AAD::Jit::Exp(ctx.rate_ * path->AddPassiveParam(t));
                Sample_ sample{equity->initial_, numeraire, {}, {}};
                if (dt > 0.0) {
                    Values_ z;
                    z.reserve(ctx.assets_);
                    for (size_t k = 0; k < ctx.assets_; ++k)
                        z.push_back(g.Input(g.active_ + (*normalIdx)++));
                    path->AdvanceEquityStep(dt, ctx.single_, ctx.lower_, z, equity, &sample);
                }
                for (const double mat : ctx.prepared_->DefLine()[i].discountMats_) {
                    const Scalar_ df = AAD::Jit::Exp((-ctx.rate_) * path->AddPassiveParam(mat - t));
                    g.guards_.denominators_.push_back(df.slot_);
                    sample.discounts_.push_back(df);
                }
                EventProgram_ ev{ctx.prepared_,
                                 ctx.pair_,
                                 ctx.settings_,
                                 ctx.program_->NodeStreams()[i],
                                 ctx.program_->ConstStreams()[i],
                                 path,
                                 i,
                                 BindInlineSample(path, i, sample),
                                 zero,
                                 one,
                                 zero,
                                 zero,
                                 {},
                                 ctx.constBase_,
                                 false,
                                 nullptr,
                                 nullptr,
                                 &ctx.vecModes_,
                                 0,
                                 ctx.secondOrder_};
                ev.Lower(0, ev.ops_.size(), state);
            }

            std::vector<size_t> CollectLoopInvariants(const EquityLoopCtx_& ctx, const Path_::Equity_& equity) {
                std::vector<size_t> invs;
                invs.reserve(1 + 2 * ctx.assets_ + ctx.settings_.nConstVars_);
                invs.push_back(ctx.rate_.slot_);
                for (size_t a = 0; a < ctx.assets_; ++a)
                    invs.push_back(equity.drifts_[a].slot_);
                for (size_t a = 0; a < ctx.assets_; ++a)
                    invs.push_back(equity.vols_[a].slot_);
                for (size_t c = 0; c < ctx.settings_.nConstVars_; ++c)
                    invs.push_back(ctx.constBase_ + c);
                return invs;
            }

            std::vector<size_t> CollectLoopCarries(const EquityLoopCtx_& ctx, const Path_::Equity_& equity, const State_& state) {
                std::vector<size_t> carries;
                carries.reserve(ctx.assets_ + state.vars_.size() + ctx.scalarVecIds_.size());
                for (size_t a = 0; a < ctx.assets_; ++a)
                    carries.push_back(equity.logs_[a].slot_);
                for (const auto& v : state.vars_)
                    carries.push_back(v.slot_);
                for (const size_t v : ctx.scalarVecIds_)
                    carries.push_back(state.vecAcc_[v].slot_);
                return carries;
            }

            void UnpackLoopCarries(const EquityLoopCtx_& ctx,
                                   const std::vector<Scalar_>& outs,
                                   size_t len,
                                   const LoopStepInfo_& info,
                                   Path_::Equity_* equity,
                                   State_* state) {
                for (size_t a = 0; a < ctx.assets_; ++a)
                    equity->logs_[a] = outs[a];
                for (size_t v = 0; v < state->vars_.size(); ++v)
                    state->vars_[v] = outs[ctx.assets_ + v];
                for (size_t s = 0; s < ctx.scalarVecIds_.size(); ++s)
                    state->vecAcc_[ctx.scalarVecIds_[s]] = outs[ctx.assets_ + state->vars_.size() + s];
                for (size_t v = 0; v < ctx.vecModes_.size(); ++v)
                    state->vecCount_[v] += len * info.appendedVecs_[v];
            }

            void LowerEquityLoopRun(size_t start,
                                    size_t len,
                                    double prevTime,
                                    bool forceVarying,
                                    size_t* normalIdx,
                                    const LoopStepInfo_& info,
                                    const EquityLoopCtx_& ctx,
                                    Path_* path,
                                    Path_::Equity_* equity,
                                    State_* state) {
                const auto& times = ctx.prepared_->TimeLine();
                const auto layout = BuildStepParamLayout(start, len, times, prevTime, *ctx.program_, info.usesNumeraire_, forceVarying);
                const size_t bodyId = AddLoopBody(&path->graph_, BuildEquityLoopBody(start, info, layout, ctx, state->vars_.size()));
                auto invs = CollectLoopInvariants(ctx, *equity);
                for (const double val : layout.constInvValues_)
                    invs.push_back(path->PassiveLiteral(val).slot_);
                for (const double val : layout.timeInvValues_)
                    invs.push_back(path->AddPassiveParam(val).slot_);
                auto initCarries = CollectLoopCarries(ctx, *equity, *state);
                const auto outs = AddLoop(&path->graph_, {bodyId, len, *normalIdx, std::move(invs), std::move(initCarries), layout.table_, {}});
                *normalIdx += len * ctx.assets_;
                UnpackLoopCarries(ctx, outs, len, info, equity, state);
            }

            bool CheckOneToOneEventTimeline(const PreparedScript_& prepared, const ScriptCompiled_& program, size_t minEvents = 0) {
                const size_t nEvents = program.NodeStreams().size();
                if (nEvents < minEvents || prepared.TimeLine().size() != nEvents)
                    return false;
                const auto& eventToSample = prepared.Plan().EventToSample();
                for (size_t i = 0; i < nEvents; ++i)
                    if (eventToSample[i] != i)
                        return false;
                return true;
            }

            bool BuildEquityLoopInfos(const PreparedScript_& prepared,
                                      const CorrelatedBSModelData_* correlated,
                                      const ScriptCompiled_& program,
                                      const AADBatchSettings_& settings,
                                      const std::vector<VecReduceMode_>& vecModes,
                                      std::vector<LoopStepInfo_>* infos) {
                const auto& times = prepared.TimeLine();
                const size_t nEvents = program.NodeStreams().size();
                std::vector<bool> pinned(nEvents, false);
                MarkPinnedSamples(prepared, program, &pinned);
                infos->reserve(nEvents);
                double prev = 0.0;
                for (size_t i = 0; i < nEvents; ++i) {
                    const double dt = times[i] - prev;
                    if (!(dt > 0.0 || (i == 0 && times[i] == 0.0)))
                        return false;
                    infos->push_back(InspectLoopStep(i, dt, pinned[i], prepared, correlated, program, settings, vecModes));
                    prev = times[i];
                }
                return HasEquityLoopRun(program, *infos);
            }

            State_ InitEquityLoopState(const ScriptProduct_& product,
                                       const PreparedScript_& prepared,
                                       const AADBatchSettings_& settings,
                                       const std::vector<VecReduceMode_>& vecModes,
                                       size_t constBase,
                                       Path_* path,
                                       std::vector<size_t>* scalarVecIds) {
                bool hasRawVec = false;
                for (size_t v = 0; v < vecModes.size(); ++v) {
                    if (vecModes[v] != VecReduceMode_::NONE)
                        scalarVecIds->push_back(v);
                    else
                        hasRawVec = true;
                }
                const auto zero = path->graph_.Literal(0.0);
                const auto one = path->graph_.Literal(1.0);
                State_ state = InitialEventState(product, &prepared, settings, path, constBase, zero, one);
                state.vecAcc_.assign(vecModes.size(), zero);
                state.vecCount_.assign(vecModes.size(), 0);
                for (const size_t v : *scalarVecIds) {
                    for (const auto& elem : state.vectors_[v]) {
                        if (vecModes[v] == VecReduceMode_::SUM)
                            state.vecAcc_[v] = state.vecAcc_[v] + elem;
                        else if (state.vecCount_[v] == 0)
                            state.vecAcc_[v] = elem;
                        else if (vecModes[v] == VecReduceMode_::MIN)
                            state.vecAcc_[v] = Min(state.vecAcc_[v], elem);
                        else
                            state.vecAcc_[v] = Max(state.vecAcc_[v], elem);
                        ++state.vecCount_[v];
                    }
                    state.vectors_[v].clear();
                }
                if (!hasRawVec)
                    state.vectors_.clear();
                return state;
            }

            size_t MatchRunLength(size_t i, const ScriptCompiled_& program, const std::vector<LoopStepInfo_>& infos) {
                if (!infos[i].loopable_)
                    return 0;
                size_t j = i + 1;
                while (j < infos.size() && SameLoopStep(i, j, program, infos))
                    ++j;
                return j - i;
            }

            void LowerEquityLoopSequence(const std::vector<LoopStepInfo_>& infos,
                                         const std::vector<size_t>& templateCounts,
                                         const EquityLoopCtx_& ctx,
                                         Path_* path,
                                         Path_::Equity_* equity,
                                         State_* state) {
                const auto& times = ctx.prepared_->TimeLine();
                size_t i = 0, normalIdx = 0;
                double prevTime = 0.0;
                while (i < infos.size()) {
                    const size_t runLen = MatchRunLength(i, *ctx.program_, infos);
                    const bool useLoop = (runLen >= MIN_LOOP_RUN || templateCounts[i] >= MIN_SHARED_TEMPLATE_USES) &&
                                         !NeedsExtremumInitPeel(infos[i], ctx.vecModes_, *state);
                    if (useLoop) {
                        const size_t stepLen = runLen >= MIN_LOOP_RUN ? runLen : 1U;
                        const bool forceVarying = templateCounts[i] > stepLen;
                        LowerEquityLoopRun(i, stepLen, prevTime, forceVarying, &normalIdx, infos[i], ctx, path, equity, state);
                        prevTime = times[i + stepLen - 1];
                        i += stepLen;
                    } else {
                        LowerEquityInlineStep(i, times[i], times[i] - prevTime, &normalIdx, ctx, path, equity, state);
                        prevTime = times[i];
                        ++i;
                    }
                }
                Admit(normalIdx == path->graph_.normals_, "Inconsistent JIT loop path dimension");
            }

            bool IsSupportedEquityLoopModel(const AAD::Model_<double>& model, const CorrelatedBSModelData_* correlated, bool* single) {
                *single = typeid(model) == typeid(AAD::BlackScholes_<double>);
                return *single || Path_::SupportedCorrelated(model, correlated);
            }

            std::optional<Path_> TryBuildEquityLoopPath(const ScriptProduct_& product,
                                                        const PreparedScript_& prepared,
                                                        const AAD::Model_<double>& model,
                                                        const ModelData_& data,
                                                        const ScriptCompiled_& program,
                                                        const AADBatchSettings_& settings,
                                                        bool secondOrder = false,
                                                        const Vector_<>* forwardConsts = nullptr) {
                const auto* correlated = dynamic_cast<const CorrelatedBSModelData_*>(&data);
                bool single = false;
                if (!IsSupportedEquityLoopModel(model, correlated, &single) || !CheckOneToOneEventTimeline(prepared, program, 65))
                    return std::nullopt;
                const auto vecModes = AnalyzeVectorModes(product, program);
                std::vector<LoopStepInfo_> infos;
                if (!BuildEquityLoopInfos(prepared, correlated, program, settings, vecModes, &infos))
                    return std::nullopt;
                const size_t assets = single ? 1U : correlated->indices_.size();
                Admit(settings.nParams_ == 3 * assets + 1 && settings.nParams_ + settings.nConstVars_ + model.SimDim() <= MAX_SLOTS,
                      "Unsupported JIT dimensions");
                Path_ path(Graph_{settings.nParams_ + settings.nConstVars_, model.SimDim()});
                path.forwardConsts_ = forwardConsts;
                PrepareLoopSamples(infos, &path);
                const auto rate = path.graph_.Input(single ? 2 : 3 * assets);
                auto equity = path.EquityInputs(assets, single, rate);
                const Matrix_<> lower = single ? Matrix_<>() : Path_::FactorCorrelations(correlated->correlations_);
                std::vector<size_t> scalarVecIds;
                const size_t constBase = path.graph_.active_ - settings.nConstVars_;
                auto state = InitEquityLoopState(product, prepared, settings, vecModes, constBase, &path, &scalarVecIds);
                const EquityLoopCtx_ ctx{&prepared,    correlated, &program, settings, vecModes,
                                         scalarVecIds, lower,      single,   assets,   constBase,
                                         rate,         secondOrder, forwardConsts};
                LowerEquityLoopSequence(infos, CountTemplateOccurrences(program, infos), ctx, &path, &equity, &state);
                path.graph_.root_ = state.vars_.at(settings.payoffIndex_).slot_;
                return path;
            }

            constexpr size_t MIN_LV_LOOP_RUN = 4;

            void AdvanceLocalVolStep(
                Graph_* g, Scalar_ sqrtDt, Scalar_ stepCarry, Scalar_ t0, Scalar_ z, size_t tableId, Scalar_* logSpot) {
                const Scalar_ vol = AAD::Jit::Lookup2D(*logSpot, t0, tableId);
                const Scalar_ stdDev = vol * sqrtDt;
                const Scalar_ half = g->Literal(0.5);
                *logSpot = *logSpot + (stepCarry - (half * stdDev) * stdDev + stdDev * z);
            }

            using MarketJit_ = MarketIvLocalVolDetail::JitAccess_;

            size_t AddMarketLoop(Graph_* graph, const AAD::HybridLocalVolEquity_<double>& equity, Vector_<>* inputs) {
                using Access = AAD::HybridJitAccess_;
                const auto& surface = Access::LvSurface(equity);
                const auto& xs = Access::SurfLogSpots(surface);
                const auto& ts = Access::SurfTimes(surface);
                const auto& vols = Access::SurfVols(surface);
                const Table2D_ table{0, xs.size(), ts.size(), {xs.begin(), xs.end()}, {ts.begin(), ts.end()}};
                *inputs = Vector_<>(vols.Data(), vols.Data() + xs.size() * ts.size());
                AddTable2D(graph, table);
                Graph_ body{1, 4};
                auto logSpot = body.Input(0);
                AdvanceLocalVolStep(&body, body.Input(1), body.Input(2), body.Input(3), body.Input(4), AddTable2D(&body, table), &logSpot);
                // Defer extreme paths to the model's checked exponentiation, including non-observation steps.
                const auto safe = CmpLt(Abs(logSpot), body.Literal(std::log(std::numeric_limits<double>::max())));
                body.guards_.denominators_.push_back(Select(safe, body.Literal(1.), body.Literal(0.)).slot_);
                body.AddOutput(logSpot.slot_);
                return AddLoopBody(graph, {0, 1, 3, 1, std::move(body)});
            }

            Sample_ MarketSample(const AAD::HybridModel_<double>& model, const AAD::SampleDef_& def, size_t sample, Scalar_ spot, Path_* path) {
                using Access = AAD::HybridJitAccess_;
                const size_t grid = Access::ProductGrid(model)[sample];
                const auto& rate = *Access::Components(model)[Access::RateSlot(model)];
                Sample_ result{{spot}, path->PassiveLiteral(def.numeraire_ ? Access::Numeraires(model)[sample] : 1.0), {}, {}};
                for (const auto& slot : Access::OutputSlots(model)[sample]) {
                    if (slot.component_ == Access::SpotSlot(model))
                        result.observations_.push_back(spot);
                    else
                        result.observations_.push_back(path->PassiveLiteral(rate.Observe(grid, slot.observable_, {}, 0, grid == 0)));
                }
                if (!def.discountMats_.empty()) {
                    Vector_<> discounts(def.discountMats_.size());
                    rate.FillDiscounts(grid, Access::TimeLine(model)[grid], def.discountMats_, {}, 0, &discounts);
                    for (const double value : discounts)
                        result.discounts_.push_back(path->PassiveLiteral(value));
                }
                return result;
            }

            void BuildMarketForward(const PreparedScript_& prepared, const AAD::MarketIvLocalVolModel_& market, Path_* path, Vector_<>* inputs) {
                using Access = AAD::HybridJitAccess_;
                const auto* hybrid = MarketJit_::Prepared(market);
                Admit(hybrid && hybrid->SimDim() == market.SimDim(), "Unprepared market IV model");
                const auto& model = *hybrid;
                const auto* term =
                    dynamic_cast<const MarketIvLocalVolDetail::TermCarryEquity_*>(Access::Components(model)[Access::SpotSlot(model)].get());
                Admit(term != nullptr, "Unsupported market IV component");
                const auto& equity = term->Equity();
                const auto& vols = Access::SurfVols(Access::LvSurface(equity));
                auto& graph = path->graph_;
                graph.active_ += static_cast<size_t>(vols.Rows()) * vols.Cols();
                Admit(graph.Inputs() < MAX_SLOTS, "Market IV table limit");
                const auto body = AddMarketLoop(&graph, equity, inputs);
                const auto& grid = Access::ProductGrid(model);
                const auto& times = Access::TimeLine(model);
                Admit(grid.size() == prepared.DefLine().size() && times.size() == graph.normals_ + 1, "Market IV grid mismatch");
                const double initial = Access::LvSpot(equity);
                auto state = path->PassiveLiteral(std::log(initial));
                size_t previous = 0;
                for (size_t i = 0; i < grid.size(); ++i) {
                    const size_t count = grid[i] - previous;
                    if (count > 0) {
                        LoopCall_ call{body, count, previous, {}, {state.slot_}, {}, {}, {}};
                        call.stepParams_.reserve(3 * count);
                        for (size_t step = previous; step < grid[i]; ++step) {
                            call.stepParams_.push_back(Access::LvRootDt(equity)[step]);
                            call.stepParams_.push_back(Access::LvCarry(equity)[step]);
                            call.stepParams_.push_back(times[step]);
                        }
                        state = AddLoop(&graph, std::move(call)).front();
                    }
                    const auto spot = grid[i] == 0 ? path->PassiveLiteral(initial) : AAD::Jit::Exp(state);
                    // A shared refit grid can require payment numeraires absent from the first trade.
                    path->samples_.push_back(MarketSample(model, Access::Definitions(model)[i], i, spot, path));
                    previous = grid[i];
                }
            }

            struct LocalVolHybridSpec_ {
                const HybridLocalVolEquityData_* equity_ = nullptr;
                const HybridDeterministicRateData_* rate_ = nullptr;
                const HybridLogDfRateData_* logDfRate_ = nullptr;
                std::shared_ptr<const LogDfInterpolation_> logDfInterp_;
                size_t eqParamBase_ = 0;
                size_t rateParamBase_ = 0;
                size_t rateParamCount_ = 0;
                size_t nSpots_ = 0;
                size_t nTimes_ = 0;
                Table2D_ table_;
                Vector_<> simTimes_;
                std::vector<size_t> productGrid_;
            };

            void AssignLocalVolComponent(const HybridComponentData_* comp, LocalVolHybridSpec_* spec) {
                if (const auto* eq = dynamic_cast<const HybridLocalVolEquityData_*>(comp))
                    spec->equity_ = eq;
                else if (const auto* rt = dynamic_cast<const HybridDeterministicRateData_*>(comp))
                    spec->rate_ = rt;
                else if (const auto* ldf = dynamic_cast<const HybridLogDfRateData_*>(comp))
                    spec->logDfRate_ = ldf;
            }

            bool FindLocalVolComponents(const HybridModelData_& data, LocalVolHybridSpec_* spec) {
                if (data.components_.size() != 2)
                    return false;
                for (const auto& comp : data.components_)
                    AssignLocalVolComponent(comp.get(), spec);
                return spec->equity_ != nullptr && (spec->rate_ != nullptr || spec->logDfRate_ != nullptr) && spec->equity_->surface_ != nullptr;
            }

            bool BindLocalVolRateSpec(LocalVolHybridSpec_* spec, String_* rateName) {
                if (spec->rate_) {
                    *rateName = spec->rate_->Name();
                    spec->rateParamCount_ = 1U;
                    return true;
                }
                if (spec->logDfRate_->logDF_.size() < 2)
                    return false;
                *rateName = spec->logDfRate_->Name();
                spec->rateParamCount_ = spec->logDfRate_->logDF_.size() - 1;
                spec->logDfInterp_ = std::make_shared<LogDfInterpolation_>(spec->logDfRate_->times_, LogDfScheme_(spec->logDfRate_->scheme_));
                return true;
            }

            void PopulateLocalVolTable(const LocalVolSurfaceData_& surf, LocalVolHybridSpec_* spec) {
                spec->table_.baseSlot_ = spec->eqParamBase_ + 2U;
                spec->table_.rows_ = spec->nSpots_;
                spec->table_.cols_ = spec->nTimes_;
                spec->table_.xs_.resize(spec->nSpots_);
                for (size_t i = 0; i < spec->nSpots_; ++i)
                    spec->table_.xs_[i] = std::log(surf.spots_[i]);
                spec->table_.ts_.assign(surf.times_.begin(), surf.times_.end());
            }

            bool ValidLocalVolSurfaceShape(const LocalVolSurfaceData_& surf, LocalVolHybridSpec_* spec) {
                spec->nSpots_ = surf.spots_.size();
                spec->nTimes_ = surf.times_.size();
                return spec->nSpots_ > 0 && spec->nTimes_ > 0 && surf.vols_.Rows() == static_cast<int>(spec->nSpots_) &&
                       surf.vols_.Cols() == static_cast<int>(spec->nTimes_);
            }

            bool MatchLocalVolComponents(const HybridModelData_& data, LocalVolHybridSpec_* spec) {
                String_ rateName;
                if (!FindLocalVolComponents(data, spec) || !ValidLocalVolSurfaceShape(*spec->equity_->surface_, spec) ||
                    !BindLocalVolRateSpec(spec, &rateName))
                    return false;
                const bool eqFirst = spec->equity_->Name() < rateName;
                spec->eqParamBase_ = eqFirst ? 0U : spec->rateParamCount_;
                spec->rateParamBase_ = eqFirst ? (2U + spec->nSpots_ * spec->nTimes_) : 0U;
                PopulateLocalVolTable(*spec->equity_->surface_, spec);
                return true;
            }

            bool CheckLocalVolDefLine(const PreparedScript_& prepared, const String_& indexName) {
                for (const auto& def : prepared.DefLine())
                    for (const auto& idx : def.indexNames_)
                        if (idx != indexName)
                            return false;
                return true;
            }

            bool BuildLocalVolProductGrid(const PreparedScript_& prepared, const HybridLocalVolEquityData_& eq, LocalVolHybridSpec_* spec) {
                if (!CheckLocalVolDefLine(prepared, eq.index_))
                    return false;
                const auto& prodTimes = prepared.TimeLine();
                spec->productGrid_.resize(prodTimes.size());
                size_t g = 0;
                for (size_t e = 0; e < prodTimes.size(); ++e) {
                    while (g < spec->simTimes_.size() && spec->simTimes_[g] < prodTimes[e])
                        ++g;
                    if (g >= spec->simTimes_.size() || spec->simTimes_[g] != prodTimes[e])
                        return false;
                    const bool validOrder = e == 0 ? (prodTimes[0] == 0.0 ? g == 0 : g > 0) : g > spec->productGrid_[e - 1];
                    if (!validOrder)
                        return false;
                    spec->productGrid_[e] = g;
                }
                return !spec->productGrid_.empty() && spec->productGrid_.back() + 1 == spec->simTimes_.size();
            }

            bool ValidLocalVolDimensions(const AAD::HybridModel_<double>& hybridModel,
                                         const LocalVolHybridSpec_& spec,
                                         const AADBatchSettings_& settings) {
                const bool validSim =
                    hybridModel.NumFactors() == 1 && spec.simTimes_.size() >= 2 && hybridModel.SimDim() + 1 == spec.simTimes_.size();
                const size_t totalInputs = settings.nParams_ + settings.nConstVars_ + hybridModel.SimDim();
                return validSim && settings.nParams_ == 2 + spec.nSpots_ * spec.nTimes_ + spec.rateParamCount_ && totalInputs <= MAX_SLOTS;
            }

            std::optional<LocalVolHybridSpec_> MatchLocalVolHybrid(const PreparedScript_& prepared,
                                                                   const AAD::Model_<double>& model,
                                                                   const ModelData_& data,
                                                                   const ScriptCompiled_& program,
                                                                   const AADBatchSettings_& settings) {
                if (typeid(model) != typeid(AAD::HybridModel_<double>) || !CheckOneToOneEventTimeline(prepared, program))
                    return std::nullopt;
                const auto* hybridData = dynamic_cast<const HybridModelData_*>(&data);
                if (!hybridData)
                    return std::nullopt;
                const auto& hybridModel = static_cast<const AAD::HybridModel_<double>&>(model);
                LocalVolHybridSpec_ spec;
                if (!MatchLocalVolComponents(*hybridData, &spec))
                    return std::nullopt;
                spec.simTimes_ = hybridModel.SimulationTimes();
                if (!ValidLocalVolDimensions(hybridModel, spec, settings) || !BuildLocalVolProductGrid(prepared, *spec.equity_, &spec))
                    return std::nullopt;
                return spec;
            }

            bool HasLocalVolSubstepLoop(const LocalVolHybridSpec_& spec) {
                for (size_t e = 0; e < spec.productGrid_.size(); ++e) {
                    const size_t prev = e == 0 ? 0U : spec.productGrid_[e - 1];
                    if (spec.productGrid_[e] - prev >= MIN_LV_LOOP_RUN)
                        return true;
                }
                return false;
            }

            bool HasLocalVolEventRun(const ScriptCompiled_& program, const std::vector<LoopStepInfo_>& infos) {
                size_t i = 0;
                while (i < infos.size()) {
                    const size_t len = MatchRunLength(i, program, infos);
                    if (len >= MIN_LV_LOOP_RUN)
                        return true;
                    i += std::max<size_t>(1, len);
                }
                return false;
            }

            bool HasLocalVolLoopWork(const ScriptCompiled_& program,
                                     const std::vector<LoopStepInfo_>& infos,
                                     const LocalVolHybridSpec_& spec) {
                const size_t simSteps = spec.simTimes_.size() - 1;
                if (simSteps * spec.nSpots_ < 64 && simSteps <= 32)
                    return false;
                return HasLocalVolSubstepLoop(spec) || HasLocalVolEventRun(program, infos);
            }

            bool BuildLocalVolLoopInfos(const PreparedScript_& prepared,
                                        const ScriptCompiled_& program,
                                        const AADBatchSettings_& settings,
                                        const std::vector<VecReduceMode_>& vecModes,
                                        const LocalVolHybridSpec_& spec,
                                        std::vector<LoopStepInfo_>* infos) {
                const auto& times = prepared.TimeLine();
                const size_t nEvents = program.NodeStreams().size();
                std::vector<bool> pinned(nEvents, false);
                MarkPinnedSamples(prepared, program, &pinned);
                infos->reserve(nEvents);
                double prev = 0.0;
                for (size_t i = 0; i < nEvents; ++i) {
                    const double dt = times[i] - prev;
                    const size_t prevGrid = i == 0 ? 0U : spec.productGrid_[i - 1];
                    const bool singleSubstep = spec.productGrid_[i] - prevGrid == 1;
                    auto info = InspectLoopStep(i, dt, pinned[i] || !singleSubstep, prepared, nullptr, program, settings, vecModes);
                    infos->push_back(std::move(info));
                    prev = times[i];
                }
                return HasLocalVolLoopWork(program, *infos, spec);
            }

            struct LocalVolStepLayout_ {
                size_t paramCount_ = 0;
                size_t dtParam_ = NO_OPERAND;
                size_t sqrtDtParam_ = NO_OPERAND;
                size_t t0Param_ = NO_OPERAND;
                size_t tParam_ = NO_OPERAND;
                double dtUniform_ = 0.0;
                double sqrtDtUniform_ = 0.0;
                double t0Uniform_ = 0.0;
                double tUniform_ = 0.0;
                std::vector<size_t> constParam_;
                std::vector<double> constUniform_;
                std::vector<double> table_;
            };

            struct LocalVolLoopCtx_ {
                const PreparedScript_* prepared_;
                const ScriptCompiled_* program_;
                const AADBatchSettings_& settings_;
                const std::vector<VecReduceMode_>& vecModes_;
                const std::vector<size_t>& scalarVecIds_;
                const LocalVolHybridSpec_& spec_;
                size_t outerTableId_;
                size_t constBase_;
                Scalar_ spot_;
                Scalar_ rate_;
                Scalar_ carryRate_;
                std::vector<Scalar_> logDfs_;
                std::vector<Scalar_> stepCarries_;
                bool secondOrder_ = false;
            };

            Scalar_ LocalVolLogDiscount(Graph_* g, const LocalVolHybridSpec_& spec, double time) {
                Scalar_ result = g->Literal(0.0);
                for (const auto& [index, weight] : spec.logDfInterp_->WeightsAt(time))
                    if (index > 0)
                        result = result + g->Input(spec.rateParamBase_ + index - 1) * weight;
                return result;
            }

            void AppendLocalVolEventConsts(size_t eventStart,
                                           size_t len,
                                           bool forceVarying,
                                           const ScriptCompiled_& program,
                                           std::vector<std::vector<double>>* varying,
                                           LocalVolStepLayout_* layout) {
                const size_t nConst = program.ConstStreams()[eventStart].size();
                layout->constParam_.assign(nConst, NO_OPERAND);
                layout->constUniform_.assign(nConst, 0.0);
                for (size_t c = 0; c < nConst; ++c) {
                    std::vector<double> col(len);
                    for (size_t k = 0; k < len; ++k)
                        col[k] = program.ConstStreams()[eventStart + k][c];
                    RegisterStepColumn(col, forceVarying, varying, &layout->constParam_[c], &layout->constUniform_[c]);
                }
            }

            LocalVolStepLayout_ BuildLocalVolStepLayout(size_t firstStep,
                                                        size_t len,
                                                        size_t eventStart,
                                                        bool withEvent,
                                                        bool usesNumeraire,
                                                        bool forceVarying,
                                                        const LocalVolLoopCtx_& ctx) {
                LocalVolStepLayout_ layout;
                std::vector<std::vector<double>> varying;
                std::vector<double> dtCol(len), sqrtCol(len), t0Col(len), tCol(len);
                for (size_t k = 0; k < len; ++k) {
                    const double t0 = ctx.spec_.simTimes_[firstStep + k];
                    const double t1 = ctx.spec_.simTimes_[firstStep + k + 1];
                    dtCol[k] = t1 - t0;
                    sqrtCol[k] = std::sqrt(dtCol[k]);
                    t0Col[k] = t0;
                    tCol[k] = t1;
                }
                const bool detRate = ctx.spec_.logDfRate_ == nullptr;
                if (detRate)
                    RegisterStepColumn(dtCol, forceVarying, &varying, &layout.dtParam_, &layout.dtUniform_);
                RegisterStepColumn(sqrtCol, forceVarying, &varying, &layout.sqrtDtParam_, &layout.sqrtDtUniform_);
                RegisterStepColumn(t0Col, forceVarying, &varying, &layout.t0Param_, &layout.t0Uniform_);
                if (detRate && withEvent && usesNumeraire)
                    RegisterStepColumn(tCol, forceVarying, &varying, &layout.tParam_, &layout.tUniform_);
                if (withEvent)
                    AppendLocalVolEventConsts(eventStart, len, forceVarying, *ctx.program_, &varying, &layout);
                layout.paramCount_ = varying.size();
                layout.table_.resize(len * layout.paramCount_);
                for (size_t k = 0; k < len; ++k)
                    for (size_t p = 0; p < layout.paramCount_; ++p)
                        layout.table_[k * layout.paramCount_ + p] = varying[p][k];
                return layout;
            }

            LoopBody_ BuildLocalVolPureBody(const LocalVolStepLayout_& layout, const LocalVolLoopCtx_& ctx) {
                const bool logDf = ctx.spec_.logDfRate_ != nullptr;
                const size_t nInv = logDf ? 0U : 1U;
                const size_t nStepIn = logDf ? 1U : 0U;
                const size_t nCarry = 1U;
                const size_t bodyActive = nInv + nStepIn + nCarry;
                Graph_ bg{bodyActive, layout.paramCount_ + 1};
                const size_t tid = AddTable2D(&bg, ctx.spec_.table_);
                Scalar_ logSpot = bg.Input(1);
                const Scalar_ sqrtDt = ResolveParamScalar(&bg, bodyActive, layout.sqrtDtParam_, layout.sqrtDtUniform_);
                const Scalar_ t0 = ResolveParamScalar(&bg, bodyActive, layout.t0Param_, layout.t0Uniform_);
                const Scalar_ stepCarry = logDf ? bg.Input(0) : bg.Input(0) * ResolveParamScalar(&bg, bodyActive, layout.dtParam_, layout.dtUniform_);
                AdvanceLocalVolStep(&bg, sqrtDt, stepCarry, t0, bg.Input(bodyActive + layout.paramCount_), tid, &logSpot);
                bg.AddOutput(logSpot.slot_);
                return {nInv, nCarry, layout.paramCount_, 1, std::move(bg), nStepIn};
            }

            State_ InitLocalVolBodyState(Graph_* bg, size_t carryBase, size_t nVars, Scalar_ zero, const LocalVolLoopCtx_& ctx) {
                State_ bodyState;
                bodyState.vars_.reserve(nVars);
                for (size_t v = 0; v < nVars; ++v)
                    bodyState.vars_.push_back(bg->Input(carryBase + 1 + v));
                bodyState.vecAcc_.assign(ctx.vecModes_.size(), zero);
                bodyState.vecCount_.assign(ctx.vecModes_.size(), 1);
                for (size_t s = 0; s < ctx.scalarVecIds_.size(); ++s)
                    bodyState.vecAcc_[ctx.scalarVecIds_[s]] = bg->Input(carryBase + 1 + nVars + s);
                return bodyState;
            }

            void EmitLocalVolBodyOutputs(Graph_* bg, Scalar_ logSpot, const State_& bodyState, const LocalVolLoopCtx_& ctx) {
                bg->AddOutput(logSpot.slot_);
                for (const auto& v : bodyState.vars_)
                    bg->AddOutput(v.slot_);
                for (const size_t v : ctx.scalarVecIds_)
                    bg->AddOutput(bodyState.vecAcc_[v].slot_);
            }

            Scalar_ ResolveLocalVolBodyNumeraire(Graph_* bg,
                                                 bool logDf,
                                                 bool usesNumeraire,
                                                 size_t nInv,
                                                 size_t bodyActive,
                                                 const LocalVolStepLayout_& layout,
                                                 Scalar_ one) {
                if (!usesNumeraire)
                    return one;
                const Scalar_ numeraire =
                    logDf ? bg->Input(nInv + 1) : AAD::Jit::Exp(bg->Input(0) * ResolveParamScalar(bg, bodyActive, layout.tParam_, layout.tUniform_));
                bg->guards_.denominators_.push_back(numeraire.slot_);
                return numeraire;
            }

            LoopBody_ BuildLocalVolEventBody(size_t eventStart,
                                             const LoopStepInfo_& info,
                                             const LocalVolStepLayout_& layout,
                                             const LocalVolLoopCtx_& ctx,
                                             size_t nVars) {
                const bool logDf = ctx.spec_.logDfRate_ != nullptr;
                const size_t nInv = (logDf ? 0U : 2U) + ctx.settings_.nConstVars_;
                const size_t nStepIn = logDf ? (info.usesNumeraire_ ? 2U : 1U) : 0U;
                const size_t carryBase = nInv + nStepIn;
                const size_t nCarry = 1 + nVars + ctx.scalarVecIds_.size();
                const size_t bodyActive = carryBase + nCarry;
                Path_ bodyPath(Graph_{bodyActive, layout.paramCount_ + 1});
                auto& bg = bodyPath.graph_;
                const size_t tid = AddTable2D(&bg, ctx.spec_.table_);
                const auto zero = bg.Literal(0.0), one = bg.Literal(1.0);
                Scalar_ logSpot = bg.Input(carryBase);
                const Scalar_ sqrtDt = ResolveParamScalar(&bg, bodyActive, layout.sqrtDtParam_, layout.sqrtDtUniform_);
                const Scalar_ t0 = ResolveParamScalar(&bg, bodyActive, layout.t0Param_, layout.t0Uniform_);
                const Scalar_ stepCarry =
                    logDf ? bg.Input(nInv) : bg.Input(1) * ResolveParamScalar(&bg, bodyActive, layout.dtParam_, layout.dtUniform_);
                AdvanceLocalVolStep(&bg, sqrtDt, stepCarry, t0, bg.Input(bodyActive + layout.paramCount_), tid, &logSpot);
                const Scalar_ spot = AAD::Jit::Exp(logSpot);
                bg.guards_.spots_.push_back(spot.slot_);
                const Scalar_ numeraire = ResolveLocalVolBodyNumeraire(&bg, logDf, info.usesNumeraire_, nInv, bodyActive, layout, one);
                Sample_ sample{{spot}, numeraire, {}, {}};
                Values_ paramLits;
                paramLits.reserve(layout.constParam_.size());
                for (size_t c = 0; c < layout.constParam_.size(); ++c)
                    paramLits.push_back(ResolveParamScalar(&bg, bodyActive, layout.constParam_[c], layout.constUniform_[c]));
                auto bodyState = InitLocalVolBodyState(&bg, carryBase, nVars, zero, ctx);
                EventProgram_ ev{ctx.prepared_, nullptr, ctx.settings_, ctx.program_->NodeStreams()[eventStart],
                                 ctx.program_->ConstStreams()[eventStart], &bodyPath, 0, sample, zero, one, zero, zero, {}, logDf ? 0U : 2U, false,
                                 &paramLits, &info.obsAssets_, &ctx.vecModes_, 0, ctx.secondOrder_};
                ev.Lower(0, ev.ops_.size(), &bodyState);
                EmitLocalVolBodyOutputs(&bg, logSpot, bodyState, ctx);
                return {nInv, nCarry, layout.paramCount_, 1, std::move(bg), nStepIn};
            }

            void AdvanceLocalVolInlineStep(size_t step, size_t* normalIdx, const LocalVolLoopCtx_& ctx, Path_* path, Scalar_* logSpot) {
                auto& g = path->graph_;
                const double t0 = ctx.spec_.simTimes_[step];
                const double dt = ctx.spec_.simTimes_[step + 1] - t0;
                const Scalar_ z = g.Input(g.active_ + (*normalIdx)++);
                const Scalar_ stepCarry = ctx.spec_.logDfRate_ ? ctx.stepCarries_[step] : ctx.carryRate_ * g.Literal(dt);
                AdvanceLocalVolStep(&g, g.Literal(std::sqrt(dt)), stepCarry, g.Literal(t0), z, ctx.outerTableId_, logSpot);
            }

            void LowerLocalVolPureSubsteps(
                size_t firstStep, size_t count, size_t* normalIdx, const LocalVolLoopCtx_& ctx, Path_* path, Scalar_* logSpot) {
                if (count == 0)
                    return;
                if (count < 2) {
                    AdvanceLocalVolInlineStep(firstStep, normalIdx, ctx, path, logSpot);
                    return;
                }
                const auto layout = BuildLocalVolStepLayout(firstStep, count, 0, false, false, true, ctx);
                const size_t bodyId = AddLoopBody(&path->graph_, BuildLocalVolPureBody(layout, ctx));
                std::vector<size_t> invs, stepInputs;
                if (ctx.spec_.logDfRate_) {
                    stepInputs.reserve(count);
                    for (size_t k = 0; k < count; ++k)
                        stepInputs.push_back(ctx.stepCarries_[firstStep + k].slot_);
                } else
                    invs.push_back(ctx.carryRate_.slot_);
                const auto outs = AddLoop(
                    &path->graph_, {bodyId, count, *normalIdx, std::move(invs), {logSpot->slot_}, layout.table_, {}, std::move(stepInputs)});
                *normalIdx += count;
                *logSpot = outs[0];
            }

            std::vector<size_t>
            CollectLocalVolEventStepInputs(size_t firstStep, size_t len, bool usesNumeraire, const LocalVolLoopCtx_& ctx, Graph_* g) {
                std::vector<size_t> stepInputs;
                if (!ctx.spec_.logDfRate_)
                    return stepInputs;
                stepInputs.reserve(len * (usesNumeraire ? 2U : 1U));
                for (size_t k = 0; k < len; ++k) {
                    stepInputs.push_back(ctx.stepCarries_[firstStep + k].slot_);
                    if (usesNumeraire)
                        stepInputs.push_back(AAD::Jit::Exp(-ctx.logDfs_[firstStep + k + 1]).slot_);
                }
                static_cast<void>(g);
                return stepInputs;
            }

            void LowerLocalVolLoopRun(size_t eventStart,
                                      size_t len,
                                      bool forceVarying,
                                      size_t* normalIdx,
                                      const LoopStepInfo_& info,
                                      const LocalVolLoopCtx_& ctx,
                                      Path_* path,
                                      Scalar_* logSpot,
                                      State_* state) {
                const size_t firstStep = ctx.spec_.productGrid_[eventStart] - 1;
                const auto layout = BuildLocalVolStepLayout(firstStep, len, eventStart, true, info.usesNumeraire_, forceVarying, ctx);
                const size_t bodyId = AddLoopBody(&path->graph_, BuildLocalVolEventBody(eventStart, info, layout, ctx, state->vars_.size()));
                std::vector<size_t> invs;
                if (!ctx.spec_.logDfRate_) {
                    invs.push_back(ctx.rate_.slot_);
                    invs.push_back(ctx.carryRate_.slot_);
                }
                for (size_t c = 0; c < ctx.settings_.nConstVars_; ++c)
                    invs.push_back(ctx.constBase_ + c);
                std::vector<size_t> carries;
                carries.reserve(1 + state->vars_.size() + ctx.scalarVecIds_.size());
                carries.push_back(logSpot->slot_);
                for (const auto& v : state->vars_)
                    carries.push_back(v.slot_);
                for (const size_t v : ctx.scalarVecIds_)
                    carries.push_back(state->vecAcc_[v].slot_);
                auto stepInputs = CollectLocalVolEventStepInputs(firstStep, len, info.usesNumeraire_, ctx, &path->graph_);
                const auto outs = AddLoop(
                    &path->graph_, {bodyId, len, *normalIdx, std::move(invs), std::move(carries), layout.table_, {}, std::move(stepInputs)});
                *normalIdx += len;
                *logSpot = outs[0];
                for (size_t v = 0; v < state->vars_.size(); ++v)
                    state->vars_[v] = outs[1 + v];
                for (size_t s = 0; s < ctx.scalarVecIds_.size(); ++s)
                    state->vecAcc_[ctx.scalarVecIds_[s]] = outs[1 + state->vars_.size() + s];
                for (size_t v = 0; v < ctx.vecModes_.size(); ++v)
                    state->vecCount_[v] += len * info.appendedVecs_[v];
            }

            void LowerLocalVolInlineEvent(size_t i,
                                          size_t prevGrid,
                                          size_t* normalIdx,
                                          const LocalVolLoopCtx_& ctx,
                                          Path_* path,
                                          Scalar_* logSpot,
                                          State_* state) {
                auto& g = path->graph_;
                const auto zero = g.Literal(0.0), one = g.Literal(1.0);
                const size_t gridIdx = ctx.spec_.productGrid_[i];
                const double t = ctx.prepared_->TimeLine()[i];
                Scalar_ spot = ctx.spot_;
                Scalar_ numeraire = one;
                if (gridIdx > prevGrid) {
                    const size_t nSub = gridIdx - prevGrid;
                    LowerLocalVolPureSubsteps(prevGrid, nSub - 1, normalIdx, ctx, path, logSpot);
                    AdvanceLocalVolInlineStep(gridIdx - 1, normalIdx, ctx, path, logSpot);
                    spot = AAD::Jit::Exp(*logSpot);
                    numeraire = ctx.spec_.logDfRate_ ? AAD::Jit::Exp(-ctx.logDfs_[gridIdx]) : AAD::Jit::Exp(ctx.rate_ * t);
                }
                g.guards_.spots_.push_back(spot.slot_);
                g.guards_.denominators_.push_back(numeraire.slot_);
                Sample_ sample{{spot}, numeraire, {}, {}};
                for (const double mat : ctx.prepared_->DefLine()[i].discountMats_) {
                    const Scalar_ df = ctx.spec_.logDfRate_ ? AAD::Jit::Exp(LocalVolLogDiscount(&g, ctx.spec_, mat) - ctx.logDfs_[gridIdx])
                                                            : AAD::Jit::Exp(ctx.rate_ * (t - mat));
                    g.guards_.denominators_.push_back(df.slot_);
                    sample.discounts_.push_back(df);
                }
                EventProgram_ ev{ctx.prepared_,
                                 nullptr,
                                 ctx.settings_,
                                 ctx.program_->NodeStreams()[i],
                                 ctx.program_->ConstStreams()[i],
                                 path,
                                 i,
                                 BindInlineSample(path, i, sample),
                                 zero,
                                 one,
                                 zero,
                                 zero,
                                 {},
                                 ctx.constBase_,
                                 false,
                                 nullptr,
                                 nullptr,
                                 &ctx.vecModes_,
                                 0,
                                 ctx.secondOrder_};
                ev.Lower(0, ev.ops_.size(), state);
            }

            void LowerLocalVolSequence(const std::vector<LoopStepInfo_>& infos,
                                       const std::vector<size_t>& templateCounts,
                                       const LocalVolLoopCtx_& ctx,
                                       Path_* path,
                                       Scalar_* logSpot,
                                       State_* state) {
                size_t i = 0, prevGrid = 0, normalIdx = 0;
                while (i < infos.size()) {
                    const size_t runLen = MatchRunLength(i, *ctx.program_, infos);
                    const bool useLoop = (runLen >= MIN_LV_LOOP_RUN || templateCounts[i] >= MIN_SHARED_TEMPLATE_USES) &&
                                         !NeedsExtremumInitPeel(infos[i], ctx.vecModes_, *state);
                    if (useLoop) {
                        const size_t stepLen = runLen >= MIN_LV_LOOP_RUN ? runLen : 1U;
                        const bool forceVarying = templateCounts[i] > stepLen;
                        LowerLocalVolLoopRun(i, stepLen, forceVarying, &normalIdx, infos[i], ctx, path, logSpot, state);
                        prevGrid = ctx.spec_.productGrid_[i + stepLen - 1];
                        i += stepLen;
                    } else {
                        LowerLocalVolInlineEvent(i, prevGrid, &normalIdx, ctx, path, logSpot, state);
                        prevGrid = ctx.spec_.productGrid_[i];
                        ++i;
                    }
                }
                Admit(normalIdx == path->graph_.normals_, "Inconsistent local-vol JIT loop path dimension");
            }

            void PrecomputeLocalVolLogDfCarries(
                Graph_* g, const LocalVolHybridSpec_& spec, Scalar_ div, std::vector<Scalar_>* logDfs, std::vector<Scalar_>* stepCarries) {
                if (!spec.logDfRate_)
                    return;
                logDfs->reserve(spec.simTimes_.size());
                for (const double t : spec.simTimes_)
                    logDfs->push_back(LocalVolLogDiscount(g, spec, t));
                stepCarries->reserve(spec.simTimes_.size() - 1);
                for (size_t k = 0; k + 1 < spec.simTimes_.size(); ++k) {
                    const double dt = spec.simTimes_[k + 1] - spec.simTimes_[k];
                    stepCarries->push_back(((*logDfs)[k] - (*logDfs)[k + 1]) - div * g->Literal(dt));
                }
            }

            std::optional<Path_> TryBuildLocalVolHybridLoopPath(const ScriptProduct_& product,
                                                                const PreparedScript_& prepared,
                                                                const AAD::Model_<double>& model,
                                                                const ModelData_& data,
                                                                const ScriptCompiled_& program,
                                                                const AADBatchSettings_& settings,
                                                                bool secondOrder = false) {
                const auto spec = MatchLocalVolHybrid(prepared, model, data, program, settings);
                if (!spec)
                    return std::nullopt;
                if (secondOrder && spec->table_.rows_ * spec->table_.cols_ > 64)
                    return std::nullopt;
                const auto vecModes = AnalyzeVectorModes(product, program);
                std::vector<LoopStepInfo_> infos;
                if (!BuildLocalVolLoopInfos(prepared, program, settings, vecModes, *spec, &infos))
                    return std::nullopt;
                Path_ path(Graph_{settings.nParams_ + settings.nConstVars_, model.SimDim()});
                PrepareLoopSamples(infos, &path);
                const size_t outerTableId = AddTable2D(&path.graph_, spec->table_);
                const Scalar_ spot = path.graph_.Input(spec->eqParamBase_);
                const Scalar_ div = path.graph_.Input(spec->eqParamBase_ + 1);
                const Scalar_ zero = path.graph_.Literal(0.0);
                const Scalar_ rate = spec->rate_ ? path.graph_.Input(spec->rateParamBase_) : zero;
                const Scalar_ carryRate = spec->rate_ ? (rate - div) : zero;
                std::vector<Scalar_> logDfs, stepCarries;
                PrecomputeLocalVolLogDfCarries(&path.graph_, *spec, div, &logDfs, &stepCarries);
                Scalar_ logSpot = AAD::Jit::Log(spot);
                std::vector<size_t> scalarVecIds;
                const size_t constBase = path.graph_.active_ - settings.nConstVars_;
                auto state = InitEquityLoopState(product, prepared, settings, vecModes, constBase, &path, &scalarVecIds);
                const LocalVolLoopCtx_ ctx{&prepared,    &program, settings, vecModes, scalarVecIds, *spec, outerTableId,
                                           constBase, spot, rate, carryRate, std::move(logDfs),
                                           std::move(stepCarries), secondOrder};
                LowerLocalVolSequence(infos, CountTemplateOccurrences(program, infos), ctx, &path, &logSpot, &state);
                path.graph_.root_ = state.vars_.at(settings.payoffIndex_).slot_;
                return path;
            }

            // ---- Shared GSR / HJM observation signature & LoopBlock helpers ----

            struct GsrObsItemSig_ {
                int kind_ = 0; // 0=Discount, 1=Libor, 2=Swap
                size_t startIdx_ = 0;
                size_t endIdx_ = 0;
                std::vector<size_t> fixedPay_;
                std::vector<size_t> floatStart_, floatEnd_, floatPay_;

                bool operator==(const GsrObsItemSig_& rhs) const {
                    return kind_ == rhs.kind_ && startIdx_ == rhs.startIdx_ && endIdx_ == rhs.endIdx_ && fixedPay_ == rhs.fixedPay_ &&
                           floatStart_ == rhs.floatStart_ && floatEnd_ == rhs.floatEnd_ && floatPay_ == rhs.floatPay_;
                }
            };

            struct GsrObsSig_ {
                size_t nBonds_ = 0;
                std::vector<GsrObsItemSig_> items_;

                bool operator==(const GsrObsSig_& rhs) const { return nBonds_ == rhs.nBonds_ && items_ == rhs.items_; }
            };

            template <class T_> GsrObsSig_ BuildGsrObsSig(const AAD::GSR_<T_>& model, size_t sample) {
                GsrObsSig_ sig;
                sig.nBonds_ = AAD::GsrJitAccess_::Bonds(model, sample).size();
                for (const auto& req : AAD::GsrJitAccess_::Observations(model, sample)) {
                    GsrObsItemSig_ item;
                    if (const auto* df = AAD::GsrJitAccess_::AsDiscountObs<T_>(req)) {
                        item.kind_ = 0;
                        item.startIdx_ = df->start_.index_;
                        item.endIdx_ = df->end_.index_;
                    } else if (const auto* f = AAD::GsrJitAccess_::AsLiborObs<T_>(req)) {
                        item.kind_ = 1;
                        item.startIdx_ = f->start_.index_;
                        item.endIdx_ = f->end_.index_;
                    } else {
                        const auto* sw = AAD::GsrJitAccess_::AsSwapObs<T_>(req);
                        item.kind_ = 2;
                        for (const auto& c : sw->fixed_)
                            item.fixedPay_.push_back(c.payment_.index_);
                        for (const auto& c : sw->floating_) {
                            item.floatStart_.push_back(c.fixing_.start_.index_);
                            item.floatEnd_.push_back(c.fixing_.end_.index_);
                            item.floatPay_.push_back(c.payment_.index_);
                        }
                    }
                    sig.items_.push_back(std::move(item));
                }
                return sig;
            }

            template <class T_> void CollectGsrObsAccruals(const AAD::GSR_<T_>& model, size_t sample, std::vector<double>* out) {
                for (const auto& req : AAD::GsrJitAccess_::Observations(model, sample)) {
                    if (const auto* f = AAD::GsrJitAccess_::AsLiborObs<T_>(req)) {
                        out->push_back(f->accrual_);
                    } else if (const auto* sw = AAD::GsrJitAccess_::AsSwapObs<T_>(req)) {
                        for (const auto& c : sw->fixed_)
                            out->push_back(c.accrual_);
                        for (const auto& c : sw->floating_) {
                            out->push_back(c.fixing_.accrual_);
                            out->push_back(c.accrual_);
                        }
                    }
                }
            }

            Values_ EmitGsrBondPrices(
                Graph_* g, size_t nBonds, size_t nFactors, const Values_& state, const Values_* symY, const Values_& inputs, size_t* inCur) {
                Values_ prices;
                prices.reserve(nBonds);
                Values_ loads(nFactors, g->Literal(0.0));
                for (size_t b = 0; b < nBonds; ++b) {
                    Scalar_ exponent = inputs[(*inCur)++];
                    for (size_t k = 0; k < nFactors; ++k) {
                        loads[k] = inputs[(*inCur)++];
                        exponent = exponent - loads[k] * state[k];
                    }
                    if (symY) {
                        size_t yIdx = 0;
                        for (size_t i = 0; i < nFactors; ++i)
                            for (size_t j = 0; j <= i; ++j, ++yIdx) {
                                const double w = i == j ? 0.5 : 1.0;
                                exponent = exponent - ((*symY)[yIdx] * loads[i]) * (loads[j] * w);
                            }
                    }
                    prices.push_back(AAD::Jit::Exp(exponent));
                    g->guards_.denominators_.push_back(prices.back().slot_);
                }
                return prices;
            }

            Scalar_ EmitGsrSwapObs(Graph_* g,
                                   const GsrObsItemSig_& item,
                                   const Values_& prices,
                                   const Values_& inputs,
                                   size_t* inCur,
                                   const Values_& accruals,
                                   size_t* accCur) {
                Scalar_ annuity = g->Literal(0.0);
                Scalar_ floating = g->Literal(0.0);
                for (const size_t payIdx : item.fixedPay_)
                    annuity = annuity + prices[payIdx] * accruals[(*accCur)++];
                g->guards_.denominators_.push_back(annuity.slot_);
                for (size_t c = 0; c < item.floatPay_.size(); ++c) {
                    const Scalar_ scale = inputs[(*inCur)++];
                    const Scalar_ fixAcc = accruals[(*accCur)++];
                    const Scalar_ payAcc = accruals[(*accCur)++];
                    const Scalar_ libor = (scale * prices[item.floatStart_[c]] / prices[item.floatEnd_[c]] - 1.0) / fixAcc;
                    floating = floating + libor * payAcc * prices[item.floatPay_[c]];
                }
                return floating / annuity;
            }

            void EmitGsrObservations(Graph_* g,
                                     const GsrObsSig_& sig,
                                     const Values_& prices,
                                     const Values_& inputs,
                                     size_t* inCur,
                                     const Values_& accruals,
                                     size_t* accCur,
                                     Values_* obsOut) {
                obsOut->clear();
                obsOut->reserve(sig.items_.size());
                for (const auto& item : sig.items_) {
                    if (item.kind_ == 0) {
                        obsOut->push_back(prices[item.endIdx_] / prices[item.startIdx_]);
                    } else if (item.kind_ == 1) {
                        const Scalar_ scale = inputs[(*inCur)++];
                        const Scalar_ acc = accruals[(*accCur)++];
                        obsOut->push_back((scale * prices[item.startIdx_] / prices[item.endIdx_] - 1.0) / acc);
                    } else {
                        obsOut->push_back(EmitGsrSwapObs(g, item, prices, inputs, inCur, accruals, accCur));
                    }
                }
            }

            struct GenericParamLayout_ {
                size_t paramCount_ = 0;
                std::vector<size_t> paramIdx_;
                std::vector<double> uniformVal_;
                std::vector<double> table_;
            };

            GenericParamLayout_ BuildGenericParamLayout(size_t len, const std::vector<std::vector<double>>& cols, bool forceVarying) {
                GenericParamLayout_ layout;
                std::vector<std::vector<double>> varying;
                layout.paramIdx_.assign(cols.size(), NO_OPERAND);
                layout.uniformVal_.assign(cols.size(), 0.0);
                for (size_t c = 0; c < cols.size(); ++c)
                    RegisterStepColumn(cols[c], forceVarying, &varying, &layout.paramIdx_[c], &layout.uniformVal_[c]);
                layout.paramCount_ = varying.size();
                layout.table_.resize(len * layout.paramCount_);
                for (size_t k = 0; k < len; ++k)
                    for (size_t p = 0; p < layout.paramCount_; ++p)
                        layout.table_[k * layout.paramCount_ + p] = varying[p][k];
                return layout;
            }

            Values_ ResolveLayoutScalars(Graph_* g, size_t paramBase, const GenericParamLayout_& layout, size_t offset, size_t count) {
                Values_ out;
                out.reserve(count);
                for (size_t i = 0; i < count; ++i)
                    out.push_back(ResolveParamScalar(g, paramBase, layout.paramIdx_[offset + i], layout.uniformVal_[offset + i]));
                return out;
            }

            State_ InitModelBodyState(Graph_* bg,
                                      size_t varBase,
                                      size_t nVars,
                                      Scalar_ zero,
                                      const std::vector<VecReduceMode_>& vecModes,
                                      const std::vector<size_t>& scalarVecIds) {
                State_ bodyState;
                bodyState.vars_.reserve(nVars);
                for (size_t v = 0; v < nVars; ++v)
                    bodyState.vars_.push_back(bg->Input(varBase + v));
                bodyState.vecAcc_.assign(vecModes.size(), zero);
                bodyState.vecCount_.assign(vecModes.size(), 1);
                for (size_t s = 0; s < scalarVecIds.size(); ++s)
                    bodyState.vecAcc_[scalarVecIds[s]] = bg->Input(varBase + nVars + s);
                return bodyState;
            }

            void EmitStateOutputs(Graph_* bg, const Values_& modelCarries, const State_& bodyState, const std::vector<size_t>& scalarVecIds) {
                for (const auto& m : modelCarries)
                    bg->AddOutput(m.slot_);
                for (const auto& v : bodyState.vars_)
                    bg->AddOutput(v.slot_);
                for (const size_t v : scalarVecIds)
                    bg->AddOutput(bodyState.vecAcc_[v].slot_);
            }

            void UnpackGenericStateCarries(const std::vector<Scalar_>& outs,
                                           size_t modelCount,
                                           size_t len,
                                           const LoopStepInfo_& info,
                                           const std::vector<VecReduceMode_>& vecModes,
                                           const std::vector<size_t>& scalarVecIds,
                                           Values_* modelCarries,
                                           State_* state) {
                for (size_t m = 0; m < modelCount; ++m)
                    (*modelCarries)[m] = outs[m];
                for (size_t v = 0; v < state->vars_.size(); ++v)
                    state->vars_[v] = outs[modelCount + v];
                for (size_t s = 0; s < scalarVecIds.size(); ++s)
                    state->vecAcc_[scalarVecIds[s]] = outs[modelCount + state->vars_.size() + s];
                for (size_t v = 0; v < vecModes.size(); ++v)
                    state->vecCount_[v] += len * info.appendedVecs_[v];
            }

            // ---- Standalone GSR LoopBlock folding (1F & Multi-Factor) ----

            struct GsrLoopCtx_ {
                const PreparedScript_* prepared_;
                const AAD::GSR_<double>* model_;
                const ScriptCompiled_* program_;
                const AADBatchSettings_& settings_;
                const Vector_<>& coeffs_;
                const std::vector<VecReduceMode_>& vecModes_;
                const std::vector<size_t>& scalarVecIds_;
                const std::vector<GsrObsSig_>& sigs_;
                size_t nFactors_;
                size_t constBase_;
                const std::vector<size_t>* coeffSlots_ = nullptr;
                bool secondOrder_ = false;

                [[nodiscard]] size_t CoeffSlot(size_t i) const { return coeffSlots_ ? (*coeffSlots_)[i] : i; }
            };

            size_t MatchGsrRunLength(size_t i,
                                     const ScriptCompiled_& program,
                                     const std::vector<LoopStepInfo_>& infos,
                                     const std::vector<GsrObsSig_>& sigs) {
                if (!infos[i].loopable_)
                    return 0;
                size_t j = i + 1;
                while (j < infos.size() && SameLoopStep(i, j, program, infos) && sigs[i] == sigs[j])
                    ++j;
                return j - i;
            }

            bool HasGsrLoopRun(const ScriptCompiled_& program, const std::vector<LoopStepInfo_>& infos, const std::vector<GsrObsSig_>& sigs) {
                size_t i = 0;
                while (i < infos.size()) {
                    const size_t len = MatchGsrRunLength(i, program, infos, sigs);
                    if (len >= MIN_LOOP_RUN)
                        return true;
                    i += std::max<size_t>(1, len);
                }
                return false;
            }

            size_t CountGsrStepCoeffSlots(const AAD::GSR_<double>& model, size_t sample) {
                const size_t n = model.NumFactors();
                size_t count = 1 + 2 * n + (n * (n + 1)) / 2;
                count += AAD::GsrJitAccess_::Bonds(model, sample).size() * (1 + n);
                for (const auto& req : AAD::GsrJitAccess_::Observations(model, sample)) {
                    if (AAD::GsrJitAccess_::AsLiborObs<double>(req))
                        ++count;
                    else if (const auto* sw = AAD::GsrJitAccess_::AsSwapObs<double>(req))
                        count += sw->floating_.size();
                }
                return count;
            }

            void AdvanceGsrBodyStep(size_t n, const Values_& stepIn, const Values_& z, size_t* inCur, Values_* state, Scalar_* logNum) {
                Scalar_ logDisc = stepIn[(*inCur)++];
                for (size_t k = 0; k < n; ++k) {
                    const Scalar_ loading = stepIn[(*inCur)++];
                    const Scalar_ discNorm = stepIn[(*inCur)++];
                    logDisc = logDisc - (loading * (*state)[k] + discNorm * z[k]);
                }
                *logNum = *logNum - logDisc;
                for (size_t k = 0; k < n; ++k)
                    for (size_t j = 0; j <= k; ++j)
                        (*state)[k] = (*state)[k] + stepIn[(*inCur)++] * z[j];
            }

            GenericParamLayout_ BuildGsrRunParamLayout(size_t start, size_t len, const GsrLoopCtx_& ctx) {
                const size_t nConst = ctx.program_->ConstStreams()[start].size();
                std::vector<double> firstAcc;
                CollectGsrObsAccruals(*ctx.model_, start, &firstAcc);
                const size_t nAcc = firstAcc.size();
                std::vector<std::vector<double>> cols(nConst + nAcc, std::vector<double>(len, 0.0));
                for (size_t k = 0; k < len; ++k) {
                    for (size_t c = 0; c < nConst; ++c)
                        cols[c][k] = ctx.program_->ConstStreams()[start + k][c];
                    std::vector<double> acc;
                    CollectGsrObsAccruals(*ctx.model_, start + k, &acc);
                    for (size_t a = 0; a < nAcc; ++a)
                        cols[nConst + a][k] = acc[a];
                }
                return BuildGenericParamLayout(len, cols, false);
            }

            LoopBody_ BuildGsrEventBody(size_t start,
                                        const LoopStepInfo_& info,
                                        const GenericParamLayout_& layout,
                                        size_t nStepIn,
                                        size_t nVars,
                                        const GsrLoopCtx_& ctx) {
                const size_t n = ctx.nFactors_;
                const size_t nInv = ctx.settings_.nConstVars_;
                const size_t carryBase = nInv + nStepIn;
                const size_t nCarry = n + 1 + nVars + ctx.scalarVecIds_.size();
                const size_t bodyActive = carryBase + nCarry;
                Path_ bodyPath(Graph_{bodyActive, layout.paramCount_ + n});
                auto& bg = bodyPath.graph_;
                const auto zero = bg.Literal(0.0), one = bg.Literal(1.0);
                Values_ stepIn, state, z;
                stepIn.reserve(nStepIn);
                for (size_t i = 0; i < nStepIn; ++i)
                    stepIn.push_back(bg.Input(nInv + i));
                state.reserve(n);
                for (size_t k = 0; k < n; ++k)
                    state.push_back(bg.Input(carryBase + k));
                Scalar_ logNum = bg.Input(carryBase + n);
                z.reserve(n);
                for (size_t k = 0; k < n; ++k)
                    z.push_back(bg.Input(bodyActive + layout.paramCount_ + k));

                size_t inCur = 0;
                AdvanceGsrBodyStep(n, stepIn, z, &inCur, &state, &logNum);
                const Scalar_ numeraire = AAD::Jit::Exp(logNum);
                bg.guards_.denominators_.push_back(numeraire.slot_);
                const auto& sig = ctx.sigs_[start];
                const Values_ prices = EmitGsrBondPrices(&bg, sig.nBonds_, n, state, nullptr, stepIn, &inCur);
                const size_t nConst = ctx.program_->ConstStreams()[start].size();
                const Values_ paramLits = ResolveLayoutScalars(&bg, bodyActive, layout, 0, nConst);
                const Values_ accVals = ResolveLayoutScalars(&bg, bodyActive, layout, nConst, layout.paramIdx_.size() - nConst);
                Sample_ sample{{zero}, numeraire, {}, {}};
                size_t accCur = 0;
                EmitGsrObservations(&bg, sig, prices, stepIn, &inCur, accVals, &accCur, &sample.observations_);
                auto bodyState = InitModelBodyState(&bg, carryBase + n + 1, nVars, zero, ctx.vecModes_, ctx.scalarVecIds_);
                EventProgram_ ev{ctx.prepared_, nullptr, ctx.settings_, ctx.program_->NodeStreams()[start],
                                 ctx.program_->ConstStreams()[start], &bodyPath, 0, sample, zero, one, zero, zero, {}, 0, false, &paramLits,
                                 &info.obsAssets_, &ctx.vecModes_, 0, ctx.secondOrder_};
                ev.Lower(0, ev.ops_.size(), &bodyState);
                Values_ carries = state;
                carries.push_back(logNum);
                EmitStateOutputs(&bg, carries, bodyState, ctx.scalarVecIds_);
                return {nInv, nCarry, layout.paramCount_, n, std::move(bg), nStepIn};
            }

            void LowerGsrInlineStep(size_t i,
                                    const GsrLoopCtx_& ctx,
                                    size_t* bound,
                                    size_t* normalIdx,
                                    Path_* path,
                                    Values_* modelState,
                                    State_* state) {
                auto& g = path->graph_;
                const size_t n = ctx.nFactors_;
                const auto zero = g.Literal(0.0), one = g.Literal(1.0);
                const auto bind = [&](double value) -> Scalar_ {
                    Admit(*bound < ctx.coeffs_.size() && ctx.coeffs_[*bound] == value, "Inconsistent GSR loop coefficient order");
                    return {&g, ctx.CoeffSlot((*bound)++)};
                };
                const auto& step = AAD::GsrJitAccess_::Steps(*ctx.model_)[i];
                if (step.advances_) {
                    Scalar_ logDisc = bind(step.a_);
                    for (size_t k = 0; k < n; ++k) {
                        const auto loading = bind(step.loading_[k]);
                        const auto normal = bind(step.discountNormals_[k]);
                        logDisc = logDisc - (loading * (*modelState)[k] + normal * g.Input(g.active_ + *normalIdx + k));
                    }
                    (*modelState)[n] = (*modelState)[n] - logDisc;
                    for (size_t k = 0; k < n; ++k)
                        for (size_t j = 0; j <= k; ++j)
                            (*modelState)[k] = (*modelState)[k] + bind(step.lower_(k, j)) * g.Input(g.active_ + *normalIdx + j);
                    *normalIdx += n;
                }
                Sample_ sample{{zero}, AAD::Jit::Exp((*modelState)[n]), {}, {}};
                g.guards_.denominators_.push_back(sample.numeraire_.slot_);
                Values_ rateState(modelState->begin(), modelState->begin() + static_cast<std::ptrdiff_t>(n));
                const auto prices = path->BondPrices(*ctx.model_, i, rateState, bind);
                path->Observe(*ctx.model_, i, prices, zero, bind, &sample);
                EventProgram_ ev{ctx.prepared_,
                                 nullptr,
                                 ctx.settings_,
                                 ctx.program_->NodeStreams()[i],
                                 ctx.program_->ConstStreams()[i],
                                 path,
                                 i,
                                 BindInlineSample(path, i, sample),
                                 zero,
                                 one,
                                 zero,
                                 zero,
                                 {},
                                 ctx.constBase_,
                                 false,
                                 nullptr,
                                 nullptr,
                                 &ctx.vecModes_,
                                 0,
                                 ctx.secondOrder_};
                ev.Lower(0, ev.ops_.size(), state);
            }

            void LowerGsrLoopRun(size_t start,
                                 size_t len,
                                 const LoopStepInfo_& info,
                                 const GsrLoopCtx_& ctx,
                                 size_t* bound,
                                 size_t* normalIdx,
                                 Path_* path,
                                 Values_* modelState,
                                 State_* state) {
                const size_t nStepIn = CountGsrStepCoeffSlots(*ctx.model_, start);
                const auto layout = BuildGsrRunParamLayout(start, len, ctx);
                const size_t bodyId = AddLoopBody(&path->graph_, BuildGsrEventBody(start, info, layout, nStepIn, state->vars_.size(), ctx));
                std::vector<size_t> invs;
                for (size_t c = 0; c < ctx.settings_.nConstVars_; ++c)
                    invs.push_back(ctx.constBase_ + c);
                std::vector<size_t> carries;
                carries.reserve(modelState->size() + state->vars_.size() + ctx.scalarVecIds_.size());
                for (const auto& m : *modelState)
                    carries.push_back(m.slot_);
                for (const auto& v : state->vars_)
                    carries.push_back(v.slot_);
                for (const size_t v : ctx.scalarVecIds_)
                    carries.push_back(state->vecAcc_[v].slot_);
                std::vector<size_t> stepInputs;
                stepInputs.reserve(len * nStepIn);
                for (size_t k = 0; k < len; ++k) {
                    Admit(CountGsrStepCoeffSlots(*ctx.model_, start + k) == nStepIn, "Inconsistent GSR loop step input width");
                    for (size_t s = 0; s < nStepIn; ++s)
                        stepInputs.push_back(ctx.CoeffSlot((*bound)++));
                }
                const auto outs = AddLoop(&path->graph_,
                                          {bodyId, len, *normalIdx, std::move(invs), std::move(carries), layout.table_, {}, std::move(stepInputs)});
                *normalIdx += len * ctx.nFactors_;
                UnpackGenericStateCarries(outs, modelState->size(), len, info, ctx.vecModes_, ctx.scalarVecIds_, modelState, state);
            }

            void BuildGsrLoopInfos(const PreparedScript_& prepared,
                                   const AAD::GSR_<double>& model,
                                   const ScriptCompiled_& program,
                                   const AADBatchSettings_& settings,
                                   const std::vector<VecReduceMode_>& vecModes,
                                   std::vector<LoopStepInfo_>* infos,
                                   std::vector<GsrObsSig_>* sigs) {
                const auto& times = prepared.TimeLine();
                const size_t nEvents = program.NodeStreams().size();
                std::vector<bool> pinned(nEvents, false);
                MarkPinnedSamples(prepared, program, &pinned);
                infos->reserve(nEvents);
                sigs->reserve(nEvents);
                double prev = 0.0;
                const auto& steps = AAD::GsrJitAccess_::Steps(model);
                for (size_t i = 0; i < nEvents; ++i) {
                    const double dt = times[i] - prev;
                    const bool pin = pinned[i] || !steps[i].advances_ || !AAD::GsrJitAccess_::Discounts(model, i).empty();
                    infos->push_back(InspectLoopStep(i, dt, pin, prepared, nullptr, program, settings, vecModes, true));
                    sigs->push_back(BuildGsrObsSig(model, i));
                    prev = times[i];
                }
            }

            void LowerGsrLoopSequence(const std::vector<LoopStepInfo_>& infos,
                                      const GsrLoopCtx_& ctx,
                                      Path_* path,
                                      Values_* modelState,
                                      State_* state) {
                size_t bound = 0, normalIdx = 0, i = 0;
                while (i < infos.size()) {
                    const size_t runLen = MatchGsrRunLength(i, *ctx.program_, infos, ctx.sigs_);
                    const bool useLoop = runLen >= MIN_LOOP_RUN && !NeedsExtremumInitPeel(infos[i], ctx.vecModes_, *state);
                    if (useLoop) {
                        LowerGsrLoopRun(i, runLen, infos[i], ctx, &bound, &normalIdx, path, modelState, state);
                        i += runLen;
                    } else {
                        LowerGsrInlineStep(i, ctx, &bound, &normalIdx, path, modelState, state);
                        ++i;
                    }
                }
                Admit(bound == ctx.coeffs_.size() && normalIdx == path->graph_.normals_, "Inconsistent GSR loop path dimension");
            }

            Path_ InitGsrLoopPath(const ScriptProduct_& product,
                                  const PreparedScript_& prepared,
                                  const AAD::GSR_<double>& model,
                                  const ModelData_& data,
                                  const AADBatchSettings_& settings,
                                  const Vector_<>& coeffs,
                                  bool secondOrder,
                                  std::vector<size_t>* coeffSlots) {
                if (!secondOrder)
                    return Path_(Graph_{coeffs.size() + settings.nConstVars_, model.SimDim()});
                auto recorded = MakeGsrModel<RecordNumber_>(data);
                Graph_ g = Path_::RecordCoeffGraph(
                    prepared.TimeLine(), prepared.DefLine(), settings, model, product.ConstVarValues(), recorded.get(),
                    [](const AAD::GSR_<RecordNumber_>& m, const auto& fn) { AAD::GsrJitAccess_::Visit(m, fn); }, coeffSlots);
                Admit(coeffSlots->size() == coeffs.size(), "Inconsistent recorded GSR loop coefficients");
                return Path_(std::move(g));
            }

            std::optional<Path_> TryBuildGsrLoopPath(const ScriptProduct_& product,
                                                     const PreparedScript_& prepared,
                                                     const AAD::GSR_<double>& model,
                                                     const ModelData_& data,
                                                     const ScriptCompiled_& program,
                                                     const AADBatchSettings_& settings,
                                                     const Vector_<>& coeffs,
                                                     bool secondOrder = false) {
                if (!CheckOneToOneEventTimeline(prepared, program, MIN_LOOP_RUN))
                    return std::nullopt;
                if (!secondOrder && coeffs.size() + settings.nConstVars_ + model.SimDim() > MAX_SLOTS)
                    return std::nullopt;
                const auto vecModes = AnalyzeVectorModes(product, program);
                std::vector<LoopStepInfo_> infos;
                std::vector<GsrObsSig_> sigs;
                BuildGsrLoopInfos(prepared, model, program, settings, vecModes, &infos, &sigs);
                if (!HasGsrLoopRun(program, infos, sigs))
                    return std::nullopt;
                std::vector<size_t> coeffSlots;
                Path_ path = InitGsrLoopPath(product, prepared, model, data, settings, coeffs, secondOrder, &coeffSlots);
                PrepareLoopSamples(infos, &path);
                Values_ modelState(model.NumFactors() + 1, path.graph_.Literal(0.0));
                std::vector<size_t> scalarVecIds;
                const size_t constBase = secondOrder ? settings.nParams_ : coeffs.size();
                auto state = InitEquityLoopState(product, prepared, settings, vecModes, constBase, &path, &scalarVecIds);
                const GsrLoopCtx_ ctx{&prepared, &model,    &program, settings, coeffs, vecModes, scalarVecIds, sigs, model.NumFactors(),
                                      constBase, secondOrder ? &coeffSlots : nullptr, secondOrder};
                LowerGsrLoopSequence(infos, ctx, &path, &modelState, &state);
                path.graph_.root_ = state.vars_.at(settings.payoffIndex_).slot_;
                return path;
            }

            // ---- Shared Two-Stage Direct Pullback + Standalone GSR-SLV LoopBlock folding ----

            void FinishDirectPullback(const Vector_<AAD::Number_*>& params,
                                      Vector_<AAD::Number_>* coeffs,
                                      const Vector_<>& seeds,
                                      size_t nConstVars,
                                      AAD::RecordingScope_* recording,
                                      Vector_<>* risks) {
                const size_t count = seeds.size() - nConstVars;
                Admit(coeffs->size() == count, "Inconsistent JIT pullback coefficients");
                for (size_t i = 0; i < count; ++i)
                    if (!(*coeffs)[i].IsPassive())
                        AAD::NativeOperations_::AddSeed((*coeffs)[i], seeds[i]);
                recording->Reverse();
                size_t index = 0;
                for (const auto* parameter : params) {
                    const double risk = AAD::NativeOperations_::ReadAdjoint(*parameter);
                    Admit(std::isfinite(risk), "Non-finite JIT sensitivity");
                    (*risks)[index++] = risk;
                }
                std::copy(seeds.begin() + static_cast<std::ptrdiff_t>(count), seeds.end(), risks->begin() + static_cast<std::ptrdiff_t>(index));
                recording->Close();
            }

            struct GsrSlvRecordedMeta_ {
                size_t nFactors_ = 0;
                size_t symYCount_ = 0;
                size_t stepSlotCount_ = 0;
                size_t kappaSlot_ = NO_OPERAND;
                size_t volOfVolSlot_ = NO_OPERAND;
                Table2D_ levTable_;
                Matrix_<> driverLower_;
                std::vector<size_t> sampleEnds_;
                std::vector<double> stepTime_, stepDt_, stepSqrtDt_;
                std::vector<std::vector<size_t>> stepSlots_;
                std::vector<GsrObsSig_> sigs_;
                std::vector<std::vector<size_t>> sampleObsSlots_;
                std::vector<std::vector<double>> sampleAccruals_;
                std::vector<std::vector<size_t>> sampleDiscountBonds_;
            };

            template <class Step_, class F_> void VisitGsrSlvStep(const Step_& st, size_t n, const F_& bind) {
                for (size_t k = 0; k < n; ++k)
                    bind(st.h_[k]);
                for (size_t k = 0; k < n; ++k)
                    bind(st.g_[k]);
                for (size_t k = 0; k < n; ++k)
                    bind(st.hg_[k]);
                for (size_t k = 0; k < n; ++k)
                    bind(st.covarianceH_[k]);
                for (size_t i = 0; i < n; ++i)
                    for (size_t j = 0; j <= i; ++j)
                        bind(st.covariance_(static_cast<int>(i), static_cast<int>(j)));
                bind(st.bankBase_);
                bind(st.bridgeVariance_);
                bind(st.bridgeStd_);
            }

            template <class T_, class F_> void VisitGsrSlvAll(const AAD::GSRSLV_<T_>& model, const F_& bind) {
                const auto& lev = AAD::GsrSlvJitAccess_::Leverage(model);
                for (int r = 0; r < lev.Rows(); ++r)
                    for (int c = 0; c < lev.Cols(); ++c)
                        bind(lev(r, c));
                bind(AAD::GsrSlvJitAccess_::Kappa(model));
                bind(AAD::GsrSlvJitAccess_::VolOfVol(model));
                const auto& rates = AAD::GsrSlvJitAccess_::Rates(model);
                const auto& steps = AAD::GsrSlvJitAccess_::Steps(model);
                const auto& ends = AAD::GsrSlvJitAccess_::SampleEnds(model);
                size_t prev = 0;
                for (size_t e = 0; e < ends.size(); ++e) {
                    for (size_t s = prev; s < ends[e]; ++s)
                        VisitGsrSlvStep(steps[s], rates.NumFactors(), bind);
                    AAD::GsrJitAccess_::VisitObservations(rates, e, bind);
                    prev = ends[e];
                }
            }

            void PullbackGsrSlv(const PreparedScript_& prepared,
                                const ModelData_& data,
                                const AADBatchSettings_& settings,
                                const Vector_<>& seeds,
                                Vector_<>* risks) {
                const auto* slv = dynamic_cast<const GSRSLVModelData_*>(&data);
                Admit(slv != nullptr, "Unsupported GSR-SLV pullback data");
                AAD::RecordingScope_ recording;
                ConfigurePassiveConstants(prepared, settings, &recording);
                AAD::GSRSLV_<AAD::Number_> model(*slv);
                model.Allocate(prepared.TimeLine(), prepared.DefLine());
                Admit(model.Parameters().size() == settings.nParams_, "Inconsistent GSR-SLV parameters");
                AAD::Rewind(*AAD::Tape());
                for (auto* p : model.Parameters())
                    AAD::PutOnTape(*p);
                recording.StartRecording();
                model.Init(prepared.TimeLine(), prepared.DefLine());
                Vector_<AAD::Number_> coeffs;
                VisitGsrSlvAll(model, [&](const AAD::Number_& c) { coeffs.push_back(c); });
                recording.FinishRecording();
                FinishDirectPullback(model.Parameters(), &coeffs, seeds, settings.nConstVars_, &recording, risks);
            }

            void BindGsrSlvStepsAndSamples(const AAD::GSRSLV_<double>& model, GsrSlvRecordedMeta_* meta, Vector_<>* directInputs) {
                const auto& rates = AAD::GsrSlvJitAccess_::Rates(model);
                const auto& steps = AAD::GsrSlvJitAccess_::Steps(model);
                const auto& ends = AAD::GsrSlvJitAccess_::SampleEnds(model);
                const size_t n = meta->nFactors_;
                const auto push = [&](double v) {
                    const size_t slot = directInputs->size();
                    directInputs->push_back(v);
                    return slot;
                };
                meta->stepTime_.resize(steps.size());
                meta->stepDt_.resize(steps.size());
                meta->stepSqrtDt_.resize(steps.size());
                meta->stepSlots_.resize(steps.size());
                meta->sigs_.resize(ends.size());
                meta->sampleObsSlots_.resize(ends.size());
                meta->sampleAccruals_.resize(ends.size());
                meta->sampleDiscountBonds_.resize(ends.size());
                size_t prev = 0;
                for (size_t e = 0; e < ends.size(); ++e) {
                    for (size_t s = prev; s < ends[e]; ++s) {
                        meta->stepTime_[s] = steps[s].time_;
                        meta->stepDt_[s] = steps[s].width_;
                        meta->stepSqrtDt_[s] = steps[s].sqrtWidth_;
                        VisitGsrSlvStep(steps[s], n, [&](double v) { meta->stepSlots_[s].push_back(push(v)); });
                    }
                    meta->sigs_[e] = BuildGsrObsSig(rates, e);
                    CollectGsrObsAccruals(rates, e, &meta->sampleAccruals_[e]);
                    AAD::GsrJitAccess_::VisitObservations(rates, e, [&](double v) { meta->sampleObsSlots_[e].push_back(push(v)); });
                    for (const auto& db : AAD::GsrJitAccess_::Discounts(rates, e))
                        meta->sampleDiscountBonds_[e].push_back(db.index_);
                    prev = ends[e];
                }
                meta->stepSlotCount_ = steps.empty() ? 0 : meta->stepSlots_[0].size();
            }

            bool BindGsrSlvMeta(const AAD::GSRSLV_<double>& model,
                                const AADBatchSettings_& settings,
                                GsrSlvRecordedMeta_* meta,
                                Vector_<>* directInputs) {
                const auto& lev = AAD::GsrSlvJitAccess_::Leverage(model);
                const size_t rows = static_cast<size_t>(lev.Rows()), cols = static_cast<size_t>(lev.Cols());
                if (rows == 0 || cols == 0)
                    return false;
                const auto& xs = AAD::GsrSlvJitAccess_::RateShifts(model);
                const auto& ts = AAD::GsrSlvJitAccess_::LeverageTimes(model);
                meta->levTable_ = {0U, rows, cols, std::vector<double>(xs.begin(), xs.end()), std::vector<double>(ts.begin(), ts.end())};
                for (int r = 0; r < lev.Rows(); ++r)
                    for (int c = 0; c < lev.Cols(); ++c)
                        directInputs->push_back(lev(r, c));
                meta->kappaSlot_ = directInputs->size();
                directInputs->push_back(AAD::GsrSlvJitAccess_::Kappa(model));
                meta->volOfVolSlot_ = directInputs->size();
                directInputs->push_back(AAD::GsrSlvJitAccess_::VolOfVol(model));
                const auto& rates = AAD::GsrSlvJitAccess_::Rates(model);
                meta->nFactors_ = rates.NumFactors();
                meta->symYCount_ = (meta->nFactors_ * (meta->nFactors_ + 1)) / 2;
                meta->driverLower_ = AAD::GsrSlvJitAccess_::DriverLower(model);
                const auto& ends = AAD::GsrSlvJitAccess_::SampleEnds(model);
                meta->sampleEnds_.assign(ends.begin(), ends.end());
                BindGsrSlvStepsAndSamples(model, meta, directInputs);
                return directInputs->size() + settings.nConstVars_ + model.SimDim() <= MAX_SLOTS;
            }

            Values_ CorrelateGsrSlvDrivers(Graph_* g, size_t n, const Matrix_<>& driverLower, const Values_& rawZ) {
                Values_ drivers(n + 1, g->Literal(0.0));
                for (int i = 0; i < driverLower.Rows(); ++i)
                    for (int j = 0; j <= i; ++j)
                        if (driverLower(i, j) != 0.0)
                            drivers[static_cast<size_t>(i)] = drivers[static_cast<size_t>(i)] + rawZ[static_cast<size_t>(j)] * driverLower(i, j);
                return drivers;
            }

            struct GsrSlvStepScalars_ {
                Values_ h_, gv_, hg_, covH_, cov_;
                Scalar_ bankBase_, bridgeVar_, bridgeStd_;
            };

            GsrSlvStepScalars_ UnpackGsrSlvStepInputs(Graph_* g, size_t n, const Values_& stepIn, size_t* inCur) {
                const size_t symY = (n * (n + 1)) / 2;
                const auto take = [&](size_t count) {
                    Values_ v;
                    v.reserve(count);
                    for (size_t k = 0; k < count; ++k)
                        v.push_back(stepIn[(*inCur)++]);
                    return v;
                };
                static_cast<void>(g);
                GsrSlvStepScalars_ s{take(n), take(n), take(n), take(n), take(symY), stepIn[*inCur], stepIn[*inCur + 1], stepIn[*inCur + 2]};
                *inCur += 3;
                return s;
            }

            Scalar_ AdvanceGsrSlvRates(Graph_* g,
                                       size_t n,
                                       Scalar_ dt,
                                       Scalar_ sqrtDt,
                                       Scalar_ varScale,
                                       Scalar_ diff,
                                       const GsrSlvStepScalars_& s,
                                       const Values_& drivers,
                                       Values_* state) {
                const size_t symY = (n * (n + 1)) / 2;
                const auto zero = g->Literal(0.0);
                const auto halfDt2 = dt * dt * 0.5;
                Scalar_ yHH = zero;
                for (size_t i = 0; i < n; ++i) {
                    Scalar_ drift = zero;
                    for (size_t j = 0; j < n; ++j) {
                        const size_t a = std::max(i, j), b = std::min(i, j);
                        drift = drift + (*state)[n + (a * (a + 1)) / 2 + b] * s.h_[j];
                    }
                    yHH = yHH + s.h_[i] * drift;
                    (*state)[i] = (*state)[i] + dt * drift + halfDt2 * varScale * s.covH_[i] + diff * sqrtDt * s.gv_[i] * drivers[i];
                }
                for (size_t k = 0; k < symY; ++k)
                    (*state)[n + k] = (*state)[n + k] + dt * varScale * s.cov_[k];
                return yHH;
            }

            void EmitGsrSlvSubstep(Graph_* g,
                                   size_t n,
                                   size_t levTid,
                                   const Matrix_<>& driverLower,
                                   Scalar_ kappa,
                                   Scalar_ volOfVol,
                                   Scalar_ t0,
                                   Scalar_ dt,
                                   Scalar_ sqrtDt,
                                   const Values_& stepIn,
                                   const Values_& rawZ,
                                   size_t* inCur,
                                   Values_* state) {
                const size_t symY = (n * (n + 1)) / 2;
                const auto zero = g->Literal(0.0);
                const Values_ drivers = CorrelateGsrSlvDrivers(g, n, driverLower, rawZ);
                const auto s = UnpackGsrSlvStepInputs(g, n, stepIn, inCur);
                Scalar_ shift = zero, noiseH = zero;
                for (size_t k = 0; k < n; ++k) {
                    shift = shift + s.h_[k] * (*state)[k];
                    noiseH = noiseH + s.hg_[k] * drivers[k];
                }
                const Scalar_ lev = AAD::Jit::Lookup2D(shift, t0, levTid);
                const Scalar_ var = (*state)[n + symY];
                const Scalar_ varScale = (lev * lev) * var;
                const Scalar_ sqrtVar =
                    AAD::Jit::Select(AAD::Jit::CmpGt(var, zero), AAD::Jit::Sqrt(AAD::Jit::Max(var, g->Literal(1e-300))), zero);
                const Scalar_ diff = lev * sqrtVar;
                const Scalar_ yHH = AdvanceGsrSlvRates(g, n, dt, sqrtDt, varScale, diff, s, drivers, state);
                const Scalar_ dt3Over6 = (dt * dt * dt) * (1.0 / 6.0);
                (*state)[n + symY + 2] = (*state)[n + symY + 2] + s.bankBase_ + dt * shift + (dt * dt * 0.5) * yHH +
                                         varScale * s.bridgeVar_ * dt3Over6 + diff * ((dt * 0.5) * sqrtDt * noiseH + s.bridgeStd_ * rawZ[n + 1]);
                const Scalar_ latVar = (*state)[n + symY + 1] + dt * kappa * (g->Literal(1.0) - var) + volOfVol * sqrtDt * sqrtVar * drivers[n];
                g->guards_.spots_.push_back(latVar.slot_);
                (*state)[n + symY + 1] = latVar;
                (*state)[n + symY] = AAD::Jit::Max(latVar, zero);
            }

            LoopBody_ BuildGsrSlvPureBody(const GenericParamLayout_& layout, const GsrSlvRecordedMeta_& meta) {
                const size_t nInv = 2U;
                const size_t nStepIn = meta.stepSlotCount_;
                const size_t nCarry = meta.nFactors_ + meta.symYCount_ + 3U;
                const size_t carryBase = nInv + nStepIn;
                const size_t bodyActive = carryBase + nCarry;
                const size_t nNorm = meta.nFactors_ + 2U;
                Graph_ bg{bodyActive, layout.paramCount_ + nNorm};
                const size_t levTid = AddTable2D(&bg, meta.levTable_);
                Values_ stepIn, state, rawZ;
                for (size_t i = 0; i < nStepIn; ++i)
                    stepIn.push_back(bg.Input(nInv + i));
                for (size_t i = 0; i < nCarry; ++i)
                    state.push_back(bg.Input(carryBase + i));
                for (size_t i = 0; i < nNorm; ++i)
                    rawZ.push_back(bg.Input(bodyActive + layout.paramCount_ + i));
                const auto p = ResolveLayoutScalars(&bg, bodyActive, layout, 0, 3);
                size_t inCur = 0;
                EmitGsrSlvSubstep(&bg, meta.nFactors_, levTid, meta.driverLower_, bg.Input(0), bg.Input(1), p[0], p[1], p[2], stepIn, rawZ, &inCur,
                                  &state);
                for (const auto& s : state)
                    bg.AddOutput(s.slot_);
                return {nInv, nCarry, layout.paramCount_, nNorm, std::move(bg), nStepIn};
            }

            void EmitGsrSlvInlineSubstep(
                size_t step, const GsrSlvRecordedMeta_& meta, size_t levTid, size_t* normalIdx, Graph_* g, Values_* modelState) {
                const size_t nNorm = meta.nFactors_ + 2U;
                Values_ stepIn, rawZ;
                for (const size_t slot : meta.stepSlots_[step])
                    stepIn.push_back({g, slot});
                for (size_t k = 0; k < nNorm; ++k)
                    rawZ.push_back(g->Input(g->active_ + *normalIdx + k));
                size_t inCur = 0;
                EmitGsrSlvSubstep(g, meta.nFactors_, levTid, meta.driverLower_, {g, meta.kappaSlot_}, {g, meta.volOfVolSlot_},
                                  g->Literal(meta.stepTime_[step]), g->Literal(meta.stepDt_[step]), g->Literal(meta.stepSqrtDt_[step]), stepIn, rawZ,
                                  &inCur, modelState);
                *normalIdx += nNorm;
            }

            void LowerGsrSlvPureSubsteps(
                size_t firstStep, size_t count, const GsrSlvRecordedMeta_& meta, size_t levTid, size_t* normalIdx, Graph_* g, Values_* modelState) {
                if (count == 0)
                    return;
                if (count < 2) {
                    EmitGsrSlvInlineSubstep(firstStep, meta, levTid, normalIdx, g, modelState);
                    return;
                }
                const size_t nNorm = meta.nFactors_ + 2U;
                std::vector<std::vector<double>> cols(3, std::vector<double>(count, 0.0));
                for (size_t k = 0; k < count; ++k) {
                    cols[0][k] = meta.stepTime_[firstStep + k];
                    cols[1][k] = meta.stepDt_[firstStep + k];
                    cols[2][k] = meta.stepSqrtDt_[firstStep + k];
                }
                const auto layout = BuildGenericParamLayout(count, cols, true);
                const size_t bodyId = AddLoopBody(g, BuildGsrSlvPureBody(layout, meta));
                std::vector<size_t> carries, stepInputs;
                for (const auto& s : *modelState)
                    carries.push_back(s.slot_);
                stepInputs.reserve(count * meta.stepSlotCount_);
                for (size_t k = 0; k < count; ++k)
                    stepInputs.insert(stepInputs.end(), meta.stepSlots_[firstStep + k].begin(), meta.stepSlots_[firstStep + k].end());
                const auto outs = AddLoop(g, {bodyId, count, *normalIdx, {meta.kappaSlot_, meta.volOfVolSlot_}, std::move(carries), layout.table_,
                                              {}, std::move(stepInputs)});
                *normalIdx += count * nNorm;
                for (size_t i = 0; i < modelState->size(); ++i)
                    (*modelState)[i] = outs[i];
            }

            struct GsrSlvLoopCtx_ {
                const PreparedScript_* prepared_;
                const ScriptCompiled_* program_;
                const AADBatchSettings_& settings_;
                const std::vector<VecReduceMode_>& vecModes_;
                const std::vector<size_t>& scalarVecIds_;
                const GsrSlvRecordedMeta_& meta_;
                size_t outerLevTid_;
                size_t constBase_;
                bool secondOrder_ = false;
            };

            LoopBody_ BuildGsrSlvEventBody(size_t eventStart,
                                           const LoopStepInfo_& info,
                                           const GenericParamLayout_& layout,
                                           size_t nObsSlots,
                                           size_t nVars,
                                           const GsrSlvLoopCtx_& ctx) {
                const auto& meta = ctx.meta_;
                const size_t nInv = 2U + ctx.settings_.nConstVars_;
                const size_t nStepIn = meta.stepSlotCount_ + nObsSlots;
                const size_t carryBase = nInv + nStepIn;
                const size_t nModel = meta.nFactors_ + meta.symYCount_ + 3U;
                const size_t nCarry = nModel + nVars + ctx.scalarVecIds_.size();
                const size_t bodyActive = carryBase + nCarry;
                const size_t nNorm = meta.nFactors_ + 2U;
                Path_ bodyPath(Graph_{bodyActive, layout.paramCount_ + nNorm});
                auto& bg = bodyPath.graph_;
                const size_t levTid = AddTable2D(&bg, meta.levTable_);
                const auto zero = bg.Literal(0.0), one = bg.Literal(1.0);
                Values_ stepIn, modelState, rawZ;
                for (size_t i = 0; i < nStepIn; ++i)
                    stepIn.push_back(bg.Input(nInv + i));
                for (size_t i = 0; i < nModel; ++i)
                    modelState.push_back(bg.Input(carryBase + i));
                for (size_t i = 0; i < nNorm; ++i)
                    rawZ.push_back(bg.Input(bodyActive + layout.paramCount_ + i));
                const auto stepP = ResolveLayoutScalars(&bg, bodyActive, layout, 0, 3);
                size_t inCur = 0;
                EmitGsrSlvSubstep(&bg, meta.nFactors_, levTid, meta.driverLower_, bg.Input(0), bg.Input(1), stepP[0], stepP[1], stepP[2], stepIn,
                                  rawZ, &inCur, &modelState);
                const Scalar_ numeraire = AAD::Jit::Exp(modelState[meta.nFactors_ + meta.symYCount_ + 2]);
                bg.guards_.denominators_.push_back(numeraire.slot_);
                Values_ x(modelState.begin(), modelState.begin() + static_cast<std::ptrdiff_t>(meta.nFactors_));
                Values_ symY(modelState.begin() + static_cast<std::ptrdiff_t>(meta.nFactors_),
                             modelState.begin() + static_cast<std::ptrdiff_t>(meta.nFactors_ + meta.symYCount_));
                const auto& sig = meta.sigs_[eventStart];
                const Values_ prices = EmitGsrBondPrices(&bg, sig.nBonds_, meta.nFactors_, x, &symY, stepIn, &inCur);
                const size_t nConst = ctx.program_->ConstStreams()[eventStart].size();
                const Values_ paramLits = ResolveLayoutScalars(&bg, bodyActive, layout, 3, nConst);
                const Values_ accVals = ResolveLayoutScalars(&bg, bodyActive, layout, 3 + nConst, layout.paramIdx_.size() - 3 - nConst);
                Sample_ sample{{zero}, numeraire, {}, {}};
                size_t accCur = 0;
                EmitGsrObservations(&bg, sig, prices, stepIn, &inCur, accVals, &accCur, &sample.observations_);
                auto bodyState = InitModelBodyState(&bg, carryBase + nModel, nVars, zero, ctx.vecModes_, ctx.scalarVecIds_);
                EventProgram_ ev{ctx.prepared_, nullptr, ctx.settings_, ctx.program_->NodeStreams()[eventStart],
                                 ctx.program_->ConstStreams()[eventStart], &bodyPath, 0, sample, zero, one, zero, zero, {}, 2U, false, &paramLits,
                                 &info.obsAssets_, &ctx.vecModes_, 0, ctx.secondOrder_};
                ev.Lower(0, ev.ops_.size(), &bodyState);
                EmitStateOutputs(&bg, modelState, bodyState, ctx.scalarVecIds_);
                return {nInv, nCarry, layout.paramCount_, nNorm, std::move(bg), nStepIn};
            }

            std::vector<size_t> CollectGenericCarries(const Values_& modelState, const State_& state, const std::vector<size_t>& scalarVecIds) {
                std::vector<size_t> carries;
                carries.reserve(modelState.size() + state.vars_.size() + scalarVecIds.size());
                for (const auto& m : modelState)
                    carries.push_back(m.slot_);
                for (const auto& v : state.vars_)
                    carries.push_back(v.slot_);
                for (const size_t v : scalarVecIds)
                    carries.push_back(state.vecAcc_[v].slot_);
                return carries;
            }

            GenericParamLayout_ BuildGsrSlvEventLayout(size_t eventStart, size_t len, const GsrSlvLoopCtx_& ctx) {
                const auto& meta = ctx.meta_;
                const size_t firstStep = meta.sampleEnds_[eventStart] - 1;
                const size_t nConst = ctx.program_->ConstStreams()[eventStart].size();
                const size_t nAcc = meta.sampleAccruals_[eventStart].size();
                std::vector<std::vector<double>> cols(3 + nConst + nAcc, std::vector<double>(len, 0.0));
                for (size_t k = 0; k < len; ++k) {
                    cols[0][k] = meta.stepTime_[firstStep + k];
                    cols[1][k] = meta.stepDt_[firstStep + k];
                    cols[2][k] = meta.stepSqrtDt_[firstStep + k];
                    for (size_t c = 0; c < nConst; ++c)
                        cols[3 + c][k] = ctx.program_->ConstStreams()[eventStart + k][c];
                    for (size_t a = 0; a < nAcc; ++a)
                        cols[3 + nConst + a][k] = meta.sampleAccruals_[eventStart + k][a];
                }
                return BuildGenericParamLayout(len, cols, false);
            }

            void LowerGsrSlvEventRun(size_t eventStart,
                                     size_t len,
                                     const LoopStepInfo_& info,
                                     const GsrSlvLoopCtx_& ctx,
                                     size_t* normalIdx,
                                     Path_* path,
                                     Values_* modelState,
                                     State_* state) {
                const auto& meta = ctx.meta_;
                const size_t firstStep = meta.sampleEnds_[eventStart] - 1;
                const size_t nObsSlots = meta.sampleObsSlots_[eventStart].size();
                const auto layout = BuildGsrSlvEventLayout(eventStart, len, ctx);
                const size_t bodyId = AddLoopBody(&path->graph_, BuildGsrSlvEventBody(eventStart, info, layout, nObsSlots, state->vars_.size(), ctx));
                std::vector<size_t> invs{meta.kappaSlot_, meta.volOfVolSlot_};
                for (size_t c = 0; c < ctx.settings_.nConstVars_; ++c)
                    invs.push_back(ctx.constBase_ + c);
                auto carries = CollectGenericCarries(*modelState, *state, ctx.scalarVecIds_);
                std::vector<size_t> stepInputs;
                stepInputs.reserve(len * (meta.stepSlotCount_ + nObsSlots));
                for (size_t k = 0; k < len; ++k) {
                    const auto& ss = meta.stepSlots_[firstStep + k];
                    const auto& os = meta.sampleObsSlots_[eventStart + k];
                    stepInputs.insert(stepInputs.end(), ss.begin(), ss.end());
                    stepInputs.insert(stepInputs.end(), os.begin(), os.end());
                }
                const auto outs = AddLoop(&path->graph_,
                                          {bodyId, len, *normalIdx, std::move(invs), std::move(carries), layout.table_, {}, std::move(stepInputs)});
                *normalIdx += len * (meta.nFactors_ + 2U);
                UnpackGenericStateCarries(outs, modelState->size(), len, info, ctx.vecModes_, ctx.scalarVecIds_, modelState, state);
            }

            void LowerGsrSlvInlineEvent(size_t e,
                                        size_t prevStep,
                                        const GsrSlvLoopCtx_& ctx,
                                        size_t* normalIdx,
                                        Path_* path,
                                        Values_* modelState,
                                        State_* state) {
                const auto& meta = ctx.meta_;
                auto& g = path->graph_;
                const size_t target = meta.sampleEnds_[e];
                LowerGsrSlvPureSubsteps(prevStep, target - prevStep, meta, ctx.outerLevTid_, normalIdx, &g, modelState);
                const auto zero = g.Literal(0.0), one = g.Literal(1.0);
                const Scalar_ numeraire = AAD::Jit::Exp((*modelState)[meta.nFactors_ + meta.symYCount_ + 2]);
                g.guards_.denominators_.push_back(numeraire.slot_);
                Values_ x(modelState->begin(), modelState->begin() + static_cast<std::ptrdiff_t>(meta.nFactors_));
                Values_ symY(modelState->begin() + static_cast<std::ptrdiff_t>(meta.nFactors_),
                             modelState->begin() + static_cast<std::ptrdiff_t>(meta.nFactors_ + meta.symYCount_));
                Values_ obsIn, accVals;
                for (const size_t s : meta.sampleObsSlots_[e])
                    obsIn.push_back({&g, s});
                for (const double a : meta.sampleAccruals_[e])
                    accVals.push_back(g.Literal(a));
                size_t inCur = 0, accCur = 0;
                const Values_ prices = EmitGsrBondPrices(&g, meta.sigs_[e].nBonds_, meta.nFactors_, x, &symY, obsIn, &inCur);
                Sample_ sample{{zero}, numeraire, {}, {}};
                EmitGsrObservations(&g, meta.sigs_[e], prices, obsIn, &inCur, accVals, &accCur, &sample.observations_);
                for (const size_t idx : meta.sampleDiscountBonds_[e])
                    sample.discounts_.push_back(prices[idx]);
                EventProgram_ ev{ctx.prepared_,
                                 nullptr,
                                 ctx.settings_,
                                 ctx.program_->NodeStreams()[e],
                                 ctx.program_->ConstStreams()[e],
                                 path,
                                 e,
                                 BindInlineSample(path, e, sample),
                                 zero,
                                 one,
                                 zero,
                                 zero,
                                 {},
                                 ctx.constBase_,
                                 false,
                                 nullptr,
                                 nullptr,
                                 &ctx.vecModes_,
                                 0,
                                 ctx.secondOrder_};
                ev.Lower(0, ev.ops_.size(), state);
            }

            bool HasGsrSlvLoopWork(const ScriptCompiled_& program, const std::vector<LoopStepInfo_>& infos, const GsrSlvRecordedMeta_& meta) {
                if (meta.stepSlots_.size() >= 8) {
                    size_t prev = 0;
                    for (const size_t end : meta.sampleEnds_) {
                        if (end - prev >= 2)
                            return true;
                        prev = end;
                    }
                }
                return HasGsrLoopRun(program, infos, meta.sigs_);
            }

            std::vector<LoopStepInfo_> BuildGsrSlvLoopInfos(const PreparedScript_& prepared,
                                                            const ScriptCompiled_& program,
                                                            const AADBatchSettings_& settings,
                                                            const std::vector<VecReduceMode_>& vecModes,
                                                            const GsrSlvRecordedMeta_& meta) {
                const size_t nEvents = program.NodeStreams().size();
                std::vector<bool> pinned(nEvents, false);
                MarkPinnedSamples(prepared, program, &pinned);
                std::vector<LoopStepInfo_> infos;
                infos.reserve(nEvents);
                double prevTime = 0.0;
                for (size_t e = 0; e < nEvents; ++e) {
                    const size_t prevEnd = e == 0 ? 0U : meta.sampleEnds_[e - 1];
                    const bool pin = pinned[e] || (meta.sampleEnds_[e] - prevEnd != 1) || !meta.sampleDiscountBonds_[e].empty();
                    infos.push_back(InspectLoopStep(e, prepared.TimeLine()[e] - prevTime, pin, prepared, nullptr, program, settings, vecModes, true));
                    prevTime = prepared.TimeLine()[e];
                }
                return infos;
            }

            void LowerGsrSlvLoopSequence(const std::vector<LoopStepInfo_>& infos,
                                         const GsrSlvLoopCtx_& ctx,
                                         Path_* path,
                                         Values_* modelState,
                                         State_* state) {
                size_t e = 0, prevStep = 0, normalIdx = 0;
                while (e < infos.size()) {
                    const size_t runLen = MatchGsrRunLength(e, *ctx.program_, infos, ctx.meta_.sigs_);
                    const bool useLoop = runLen >= MIN_LOOP_RUN && !NeedsExtremumInitPeel(infos[e], ctx.vecModes_, *state);
                    if (useLoop) {
                        LowerGsrSlvEventRun(e, runLen, infos[e], ctx, &normalIdx, path, modelState, state);
                        prevStep = ctx.meta_.sampleEnds_[e + runLen - 1];
                        e += runLen;
                    } else {
                        LowerGsrSlvInlineEvent(e, prevStep, ctx, &normalIdx, path, modelState, state);
                        prevStep = ctx.meta_.sampleEnds_[e];
                        ++e;
                    }
                }
                Admit(normalIdx == path->graph_.normals_, "Inconsistent GSR-SLV loop path dimension");
            }

            bool RemapContiguousTableBase(
                const std::vector<size_t>& coeffSlots, size_t oldBase, size_t count, size_t active, size_t* newBase) {
                if (count == 0 || oldBase + count > coeffSlots.size())
                    return false;
                const size_t base = coeffSlots[oldBase];
                if (base + count > active)
                    return false;
                for (size_t k = 1; k < count; ++k)
                    if (coeffSlots[oldBase + k] != base + k)
                        return false;
                *newBase = base;
                return true;
            }

            void RemapSlotVec(const std::vector<size_t>& coeffSlots, std::vector<size_t>* slots) {
                for (size_t& s : *slots)
                    if (s != NO_OPERAND)
                        s = coeffSlots[s];
            }

            void RemapSlotVec2D(const std::vector<size_t>& coeffSlots, std::vector<std::vector<size_t>>* rows) {
                for (auto& row : *rows)
                    RemapSlotVec(coeffSlots, &row);
            }

            bool RemapGsrSlvMeta(const std::vector<size_t>& coeffSlots, size_t active, GsrSlvRecordedMeta_* meta) {
                const size_t levCount = meta->levTable_.rows_ * meta->levTable_.cols_;
                if (levCount > 64 || !RemapContiguousTableBase(coeffSlots, meta->levTable_.baseSlot_, levCount, active, &meta->levTable_.baseSlot_))
                    return false;
                meta->kappaSlot_ = coeffSlots[meta->kappaSlot_];
                meta->volOfVolSlot_ = coeffSlots[meta->volOfVolSlot_];
                RemapSlotVec2D(coeffSlots, &meta->stepSlots_);
                RemapSlotVec2D(coeffSlots, &meta->sampleObsSlots_);
                return true;
            }

            std::optional<Path_> InitGsrSlvLoopPath(const ScriptProduct_& product,
                                                    const PreparedScript_& prepared,
                                                    const AAD::GSRSLV_<double>& slvModel,
                                                    const GSRSLVModelData_& slv,
                                                    const AADBatchSettings_& settings,
                                                    bool secondOrder,
                                                    GsrSlvRecordedMeta_* meta,
                                                    Vector_<>* directInputs) {
                if (!secondOrder) {
                    Path_ path(Graph_{directInputs->size() + settings.nConstVars_, slvModel.SimDim()});
                    path.pullback_ = PullbackKind_::GSR_SLV;
                    path.directInputs_ = std::move(*directInputs);
                    return path;
                }
                AAD::GSRSLV_<RecordNumber_> recorded(slv);
                std::vector<size_t> coeffSlots;
                Graph_ g = Path_::RecordCoeffGraph(
                    prepared.TimeLine(), prepared.DefLine(), settings, slvModel, product.ConstVarValues(), &recorded,
                    [](const AAD::GSRSLV_<RecordNumber_>& m, const auto& fn) { VisitGsrSlvAll(m, fn); }, &coeffSlots);
                if (coeffSlots.size() != directInputs->size() || !RemapGsrSlvMeta(coeffSlots, g.active_, meta))
                    return std::nullopt;
                return Path_(std::move(g));
            }

            std::optional<Path_> TryBuildGsrSlvLoopPath(const ScriptProduct_& product,
                                                        const PreparedScript_& prepared,
                                                        const AAD::Model_<double>& model,
                                                        const ModelData_& data,
                                                        const ScriptCompiled_& program,
                                                        const AADBatchSettings_& settings,
                                                        bool secondOrder = false) {
                const auto* slv = dynamic_cast<const GSRSLVModelData_*>(&data);
                if (!slv || typeid(model) != typeid(AAD::GSRSLV_<double>) || !CheckOneToOneEventTimeline(prepared, program))
                    return std::nullopt;
                const auto& slvModel = static_cast<const AAD::GSRSLV_<double>&>(model);
                GsrSlvRecordedMeta_ meta;
                Vector_<> directInputs;
                if (!BindGsrSlvMeta(slvModel, settings, &meta, &directInputs))
                    return std::nullopt;
                const auto vecModes = AnalyzeVectorModes(product, program);
                const auto infos = BuildGsrSlvLoopInfos(prepared, program, settings, vecModes, meta);
                if (!HasGsrSlvLoopWork(program, infos, meta))
                    return std::nullopt;
                auto pathOpt = InitGsrSlvLoopPath(product, prepared, slvModel, *slv, settings, secondOrder, &meta, &directInputs);
                if (!pathOpt)
                    return std::nullopt;
                auto& path = *pathOpt;
                PrepareLoopSamples(infos, &path);
                const size_t outerLevTid = AddTable2D(&path.graph_, meta.levTable_);
                const auto zero = path.graph_.Literal(0.0), one = path.graph_.Literal(1.0);
                Values_ modelState(meta.nFactors_ + meta.symYCount_ + 3U, zero);
                modelState[meta.nFactors_ + meta.symYCount_] = one;
                modelState[meta.nFactors_ + meta.symYCount_ + 1] = one;
                std::vector<size_t> scalarVecIds;
                const size_t constBase = secondOrder ? settings.nParams_ : path.directInputs_.size();
                auto state = InitEquityLoopState(product, prepared, settings, vecModes, constBase, &path, &scalarVecIds);
                const GsrSlvLoopCtx_ ctx{&prepared, &program, settings, vecModes, scalarVecIds, meta, outerLevTid, constBase, secondOrder};
                LowerGsrSlvLoopSequence(infos, ctx, &path, &modelState, &state);
                path.graph_.root_ = state.vars_.at(settings.payoffIndex_).slot_;
                return path;
            }

            // ---- General HybridModel LoopBlock folding (BS / FXBasket / LocalVol + Det / LogDF / GSR) ----

            enum class HybridCompKind_ : std::uint8_t { DET_RATE, LOGDF_RATE, GSR_RATE, BS, FX, LV };

            struct HybridCompInfo_ {
                HybridCompKind_ kind_ = HybridCompKind_::DET_RATE;
                size_t compIndex_ = 0;
                size_t stateOffset_ = 0;
                size_t stateDim_ = 0;
                std::vector<size_t> factorSlots_;
                size_t lvTableIdx_ = NO_OPERAND;
            };

            struct HybridOutputRef_ {
                size_t component_ = 0;
                size_t observable_ = 0;
                bool operator==(const HybridOutputRef_& rhs) const { return component_ == rhs.component_ && observable_ == rhs.observable_; }
            };

            struct GeneralHybridMeta_ {
                bool detNumeraire_ = true;
                bool hasGsrRate_ = false;
                bool needsCarryAdj_ = false;
                bool todayOnTimeLine_ = false;
                size_t rateSlot_ = 0;
                size_t spotSlot_ = 0;
                size_t totalState_ = 0;
                size_t corrFactors_ = 0;
                size_t totalFactors_ = 0;
                size_t stepSlotCount_ = 0;
                Matrix_<> lower_;
                std::vector<HybridCompInfo_> comps_;
                std::vector<size_t> evolving_;
                std::vector<Table2D_> lvTables_;
                std::vector<size_t> initStateSlots_;
                std::vector<std::vector<size_t>> todaySpotSlots_;
                std::vector<size_t> productGrid_;
                std::vector<double> stepTime_, stepSqrtDt_;
                std::vector<std::vector<size_t>> stepSlots_;
                std::vector<size_t> sampleNumSlots_;
                std::vector<std::vector<size_t>> sampleDetDiscounts_;
                std::vector<GsrObsSig_> sigs_;
                std::vector<std::vector<size_t>> sampleObsSlots_;
                std::vector<std::vector<double>> sampleAccruals_;
                std::vector<std::vector<size_t>> sampleDiscountBonds_;
                std::vector<std::vector<HybridOutputRef_>> sampleOutputs_;
            };

            template <class T_, class F_> void VisitHybridLvTables(const AAD::HybridModel_<T_>& m, const F_& bind) {
                for (const auto& comp : AAD::HybridJitAccess_::Components(m)) {
                    if (const auto* lv = dynamic_cast<const AAD::HybridLocalVolEquity_<T_>*>(comp.get())) {
                        const auto& vols = AAD::HybridJitAccess_::SurfVols(AAD::HybridJitAccess_::LvSurface(*lv));
                        for (int r = 0; r < vols.Rows(); ++r)
                            for (int c = 0; c < vols.Cols(); ++c)
                                bind(vols(r, c));
                    }
                }
            }

            template <class T_, class F_> void VisitHybridInitComp(const AAD::HybridComponent_<T_>* comp, const F_& bind) {
                if (const auto* bs = dynamic_cast<const AAD::HybridBSEquity_<T_>*>(comp)) {
                    const auto& spot = AAD::HybridJitAccess_::BsSpot(*bs);
                    bind(Dal::log(spot));
                    bind(spot);
                } else if (const auto* fx = dynamic_cast<const AAD::HybridFxBasket_<T_>*>(comp)) {
                    const auto& lvls = AAD::HybridJitAccess_::FxLevels(*fx);
                    for (size_t k = 0; k < fx->StateDim(); ++k) {
                        bind(Dal::log(lvls[3 * k]));
                        bind(lvls[3 * k]);
                    }
                } else if (const auto* lv = dynamic_cast<const AAD::HybridLocalVolEquity_<T_>*>(comp)) {
                    const auto& spot = AAD::HybridJitAccess_::LvSpot(*lv);
                    bind(Dal::log(spot));
                    bind(spot);
                }
            }

            template <class T_, class F_>
            void VisitHybridGsrStep(const AAD::GSR_<T_>& gsr, size_t step, bool needCarry, const T_& carry, const F_& bind) {
                const auto& st = AAD::GsrJitAccess_::Steps(gsr)[step + 1];
                bind(st.hybridDrift_);
                bind(st.hybridBridgeVol_);
                for (size_t k = 0; k < gsr.NumFactors(); ++k) {
                    bind(st.loading_[k]);
                    bind(st.hybridNormals_[k]);
                    bind(st.hybridStateVol_[k]);
                }
                if (needCarry)
                    bind(carry);
            }

            template <class T_, class F_>
            void VisitHybridCompStep(const AAD::HybridComponent_<T_>* comp, size_t step, double dt, bool needCarry, const T_& carry, const F_& bind) {
                if (const auto* gsr = dynamic_cast<const AAD::HybridGSRRate_<T_>*>(comp)) {
                    VisitHybridGsrStep(AAD::HybridJitAccess_::GsrModel(*gsr), step, needCarry, carry, bind);
                } else if (const auto* bs = dynamic_cast<const AAD::HybridBSEquity_<T_>*>(comp)) {
                    bind(AAD::HybridJitAccess_::BsDrifts(*bs)[step]);
                    bind(AAD::HybridJitAccess_::BsStds(*bs)[step]);
                } else if (const auto* fx = dynamic_cast<const AAD::HybridFxBasket_<T_>*>(comp)) {
                    const auto& dr = AAD::HybridJitAccess_::FxDrifts(*fx);
                    const auto& sd = AAD::HybridJitAccess_::FxStds(*fx);
                    for (size_t k = 0; k < fx->StateDim(); ++k) {
                        bind(dr[step * fx->StateDim() + k]);
                        bind(sd[step * fx->StateDim() + k]);
                    }
                } else if (const auto* lv = dynamic_cast<const AAD::HybridLocalVolEquity_<T_>*>(comp)) {
                    bind(AAD::HybridJitAccess_::LvCarry(*lv)[step] - AAD::HybridJitAccess_::LvDiv(*lv) * dt);
                }
            }

            template <class T_, class F_>
            void VisitHybridSample(const AAD::HybridModel_<T_>& m, const PreparedScript_& prepared, size_t e, const F_& bind) {
                const auto& comps = AAD::HybridJitAccess_::Components(m);
                const size_t rateSlot = AAD::HybridJitAccess_::RateSlot(m);
                const auto* gsrRate = dynamic_cast<const AAD::HybridGSRRate_<T_>*>(comps[rateSlot].get());
                const auto& def = prepared.DefLine()[e];
                if (m.NumeraireIsDeterministic() && def.numeraire_)
                    bind(AAD::HybridJitAccess_::Numeraires(m)[e]);
                if (gsrRate)
                    AAD::GsrJitAccess_::VisitObservations(AAD::HybridJitAccess_::GsrModel(*gsrRate), AAD::HybridJitAccess_::ProductGrid(m)[e], bind);
                else if (m.NumeraireIsDeterministic() && !def.discountMats_.empty()) {
                    const T_ logBase = comps[rateSlot]->LogDiscount(prepared.TimeLine()[e]);
                    for (const double mat : def.discountMats_)
                        bind(Dal::exp(comps[rateSlot]->LogDiscount(mat) - logBase));
                }
            }

            template <class T_, class F_> void VisitHybridAll(const AAD::HybridModel_<T_>& m, const PreparedScript_& prepared, const F_& bind) {
                VisitHybridLvTables(m, bind);
                const auto& comps = AAD::HybridJitAccess_::Components(m);
                for (const auto& comp : comps)
                    VisitHybridInitComp(comp.get(), bind);
                const auto& simTimes = AAD::HybridJitAccess_::TimeLine(m);
                const auto& evolving = AAD::HybridJitAccess_::Evolving(m);
                const auto& carry = AAD::HybridJitAccess_::InitialCarry(m);
                const auto& pg = AAD::HybridJitAccess_::ProductGrid(m);
                const bool needCarry = !m.NumeraireIsDeterministic() && evolving.size() > 1;
                size_t prev = 0;
                for (size_t e = 0; e < pg.size(); ++e) {
                    for (size_t s = prev; s < pg[e]; ++s) {
                        const double dt = simTimes[s + 1] - simTimes[s];
                        for (const size_t ci : evolving)
                            VisitHybridCompStep(comps[ci].get(), s, dt, needCarry, carry[s], bind);
                    }
                    VisitHybridSample(m, prepared, e, bind);
                    prev = pg[e];
                }
            }

            void PullbackHybrid(const PreparedScript_& prepared,
                                const ModelData_& data,
                                const AADBatchSettings_& settings,
                                const Vector_<>& seeds,
                                Vector_<>* risks) {
                const auto* hybrid = dynamic_cast<const HybridModelData_*>(&data);
                Admit(hybrid != nullptr, "Unsupported hybrid pullback data");
                AAD::RecordingScope_ recording;
                ConfigurePassiveConstants(prepared, settings, &recording);
                auto model = Path_::MakeHybrid<AAD::Number_>(*hybrid);
                model->Allocate(prepared.TimeLine(), prepared.DefLine());
                Admit(model->Parameters().size() == settings.nParams_, "Inconsistent hybrid parameters");
                AAD::Rewind(*AAD::Tape());
                for (auto* p : model->Parameters())
                    AAD::PutOnTape(*p);
                recording.StartRecording();
                model->Init(prepared.TimeLine(), prepared.DefLine());
                Vector_<AAD::Number_> coeffs;
                VisitHybridAll(*model, prepared, [&](const AAD::Number_& c) { coeffs.push_back(c); });
                recording.FinishRecording();
                FinishDirectPullback(model->Parameters(), &coeffs, seeds, settings.nConstVars_, &recording, risks);
            }

            bool ClassifyHybridRateComp(const AAD::HybridComponent_<double>* comp, HybridCompInfo_* ci, GeneralHybridMeta_* meta) {
                if (dynamic_cast<const AAD::HybridDeterministicRate_<double>*>(comp)) {
                    ci->kind_ = HybridCompKind_::DET_RATE;
                    return true;
                }
                if (dynamic_cast<const AAD::HybridLogDfRate_<double>*>(comp)) {
                    ci->kind_ = HybridCompKind_::LOGDF_RATE;
                    return true;
                }
                if (dynamic_cast<const AAD::HybridGSRRate_<double>*>(comp)) {
                    ci->kind_ = HybridCompKind_::GSR_RATE;
                    meta->hasGsrRate_ = true;
                    return true;
                }
                return false;
            }

            bool ClassifyHybridAssetComp(
                const AAD::HybridComponent_<double>* comp, HybridCompInfo_* ci, GeneralHybridMeta_* meta, Vector_<>* directInputs) {
                if (dynamic_cast<const AAD::HybridBSEquity_<double>*>(comp)) {
                    ci->kind_ = HybridCompKind_::BS;
                    return true;
                }
                if (dynamic_cast<const AAD::HybridFxBasket_<double>*>(comp)) {
                    ci->kind_ = HybridCompKind_::FX;
                    return true;
                }
                if (const auto* lv = dynamic_cast<const AAD::HybridLocalVolEquity_<double>*>(comp)) {
                    const auto& surf = AAD::HybridJitAccess_::LvSurface(*lv);
                    const auto& vols = AAD::HybridJitAccess_::SurfVols(surf);
                    const size_t rows = static_cast<size_t>(vols.Rows()), cols = static_cast<size_t>(vols.Cols());
                    if (rows == 0 || cols == 0)
                        return false;
                    const size_t base = directInputs->size();
                    for (int r = 0; r < vols.Rows(); ++r)
                        for (int c = 0; c < vols.Cols(); ++c)
                            directInputs->push_back(vols(r, c));
                    const auto& xs = AAD::HybridJitAccess_::SurfLogSpots(surf);
                    const auto& ts = AAD::HybridJitAccess_::SurfTimes(surf);
                    ci->kind_ = HybridCompKind_::LV;
                    ci->lvTableIdx_ = meta->lvTables_.size();
                    meta->lvTables_.push_back(
                        {base, rows, cols, std::vector<double>(xs.begin(), xs.end()), std::vector<double>(ts.begin(), ts.end())});
                    return true;
                }
                return false;
            }

            bool ClassifyHybridComponents(const AAD::HybridModel_<double>& model, GeneralHybridMeta_* meta, Vector_<>* directInputs) {
                const auto& comps = AAD::HybridJitAccess_::Components(model);
                const auto& offsets = AAD::HybridJitAccess_::StateOffsets(model);
                const auto& fslots = AAD::HybridJitAccess_::FactorSlots(model);
                meta->comps_.resize(comps.size());
                for (size_t i = 0; i < comps.size(); ++i) {
                    auto& ci = meta->comps_[i];
                    ci.compIndex_ = i;
                    ci.stateOffset_ = offsets[i];
                    ci.stateDim_ = comps[i]->StateDim();
                    ci.factorSlots_.assign(fslots[i].begin(), fslots[i].end());
                    if (!ClassifyHybridRateComp(comps[i].get(), &ci, meta) && !ClassifyHybridAssetComp(comps[i].get(), &ci, meta, directInputs))
                        return false;
                }
                return true;
            }

            void PopulateHybridHeader(const AAD::HybridModel_<double>& model, GeneralHybridMeta_* meta) {
                meta->detNumeraire_ = model.NumeraireIsDeterministic();
                meta->rateSlot_ = AAD::HybridJitAccess_::RateSlot(model);
                meta->spotSlot_ = AAD::HybridJitAccess_::SpotSlot(model);
                meta->totalState_ = model.StateDim();
                meta->corrFactors_ = AAD::HybridJitAccess_::CorrelatedFactors(model);
                meta->totalFactors_ = AAD::HybridJitAccess_::TotalFactors(model);
                meta->todayOnTimeLine_ = AAD::HybridJitAccess_::TodayOnTimeLine(model);
                meta->lower_ = AAD::HybridJitAccess_::Lower(model);
                const auto& ev = AAD::HybridJitAccess_::Evolving(model);
                meta->evolving_.assign(ev.begin(), ev.end());
                meta->needsCarryAdj_ = !meta->detNumeraire_ && meta->evolving_.size() > 1;
                const auto& pg = AAD::HybridJitAccess_::ProductGrid(model);
                meta->productGrid_.assign(pg.begin(), pg.end());
            }

            void BindHybridInitSlots(const AAD::HybridModel_<double>& model, GeneralHybridMeta_* meta, Vector_<>* directInputs) {
                const auto& comps = AAD::HybridJitAccess_::Components(model);
                meta->initStateSlots_.assign(meta->totalState_, NO_OPERAND);
                meta->todaySpotSlots_.resize(comps.size());
                const auto push = [&](double v) {
                    const size_t s = directInputs->size();
                    directInputs->push_back(v);
                    return s;
                };
                for (size_t i = 0; i < comps.size(); ++i) {
                    size_t k = 0;
                    bool isLog = true;
                    VisitHybridInitComp(comps[i].get(), [&](double v) {
                        if (isLog)
                            meta->initStateSlots_[meta->comps_[i].stateOffset_ + k] = push(v);
                        else {
                            meta->todaySpotSlots_[i].push_back(push(v));
                            ++k;
                        }
                        isLog = !isLog;
                    });
                }
            }

            void BindHybridRateSample(const AAD::HybridModel_<double>& model,
                                      const PreparedScript_& prepared,
                                      size_t e,
                                      GeneralHybridMeta_* meta,
                                      Vector_<>* directInputs) {
                const auto& comps = AAD::HybridJitAccess_::Components(model);
                const auto& def = prepared.DefLine()[e];
                const auto push = [&](double v) {
                    const size_t s = directInputs->size();
                    directInputs->push_back(v);
                    return s;
                };
                if (meta->hasGsrRate_) {
                    const auto& gsr = AAD::HybridJitAccess_::GsrModel(
                        static_cast<const AAD::HybridGSRRate_<double>&>(*comps[meta->rateSlot_]));
                    const size_t gridIdx = meta->productGrid_[e];
                    meta->sigs_[e] = BuildGsrObsSig(gsr, gridIdx);
                    CollectGsrObsAccruals(gsr, gridIdx, &meta->sampleAccruals_[e]);
                    AAD::GsrJitAccess_::VisitObservations(gsr, gridIdx, [&](double v) { meta->sampleObsSlots_[e].push_back(push(v)); });
                    for (const auto& db : AAD::GsrJitAccess_::Discounts(gsr, gridIdx))
                        meta->sampleDiscountBonds_[e].push_back(db.index_);
                } else if (meta->detNumeraire_ && !def.discountMats_.empty()) {
                    const double logBase = comps[meta->rateSlot_]->LogDiscount(prepared.TimeLine()[e]);
                    for (const double mat : def.discountMats_)
                        meta->sampleDetDiscounts_[e].push_back(push(std::exp(comps[meta->rateSlot_]->LogDiscount(mat) - logBase)));
                }
            }

            void BindHybridSampleEntry(const AAD::HybridModel_<double>& model,
                                       const PreparedScript_& prepared,
                                       size_t e,
                                       GeneralHybridMeta_* meta,
                                       Vector_<>* directInputs) {
                if (meta->detNumeraire_ && prepared.DefLine()[e].numeraire_) {
                    meta->sampleNumSlots_[e] = directInputs->size();
                    directInputs->push_back(AAD::HybridJitAccess_::Numeraires(model)[e]);
                }
                BindHybridRateSample(model, prepared, e, meta, directInputs);
                for (const auto& os : AAD::HybridJitAccess_::OutputSlots(model)[e])
                    meta->sampleOutputs_[e].push_back({os.component_, os.observable_});
            }

            void BindHybridStepsAndSamples(
                const AAD::HybridModel_<double>& model, const PreparedScript_& prepared, GeneralHybridMeta_* meta, Vector_<>* directInputs) {
                const auto& simTimes = AAD::HybridJitAccess_::TimeLine(model);
                const size_t nSteps = simTimes.size() - 1;
                const size_t nSamples = prepared.TimeLine().size();
                meta->stepTime_.resize(nSteps);
                meta->stepSqrtDt_.resize(nSteps);
                meta->stepSlots_.resize(nSteps);
                meta->sampleNumSlots_.assign(nSamples, NO_OPERAND);
                meta->sampleDetDiscounts_.resize(nSamples);
                meta->sigs_.resize(nSamples);
                meta->sampleObsSlots_.resize(nSamples);
                meta->sampleAccruals_.resize(nSamples);
                meta->sampleDiscountBonds_.resize(nSamples);
                meta->sampleOutputs_.resize(nSamples);
                const auto& comps = AAD::HybridJitAccess_::Components(model);
                const auto& carry = AAD::HybridJitAccess_::InitialCarry(model);
                const auto push = [&](double v) {
                    const size_t s = directInputs->size();
                    directInputs->push_back(v);
                    return s;
                };
                size_t prev = 0;
                for (size_t e = 0; e < nSamples; ++e) {
                    for (size_t s = prev; s < meta->productGrid_[e]; ++s) {
                        const double dt = simTimes[s + 1] - simTimes[s];
                        meta->stepTime_[s] = simTimes[s];
                        meta->stepSqrtDt_[s] = std::sqrt(dt);
                        for (const size_t ci : meta->evolving_)
                            VisitHybridCompStep(comps[ci].get(), s, dt, meta->needsCarryAdj_, carry[s],
                                                [&](double v) { meta->stepSlots_[s].push_back(push(v)); });
                    }
                    BindHybridSampleEntry(model, prepared, e, meta, directInputs);
                    prev = meta->productGrid_[e];
                }
                meta->stepSlotCount_ = nSteps == 0 ? 0 : meta->stepSlots_[0].size();
            }

            bool BindHybridMeta(const AAD::HybridModel_<double>& model,
                                const PreparedScript_& prepared,
                                const AADBatchSettings_& settings,
                                GeneralHybridMeta_* meta,
                                Vector_<>* directInputs) {
                if (!dynamic_cast<const ConstantFactorCorrelation_*>(AAD::HybridJitAccess_::Correlation(model).get()))
                    return false;
                if (!ClassifyHybridComponents(model, meta, directInputs))
                    return false;
                PopulateHybridHeader(model, meta);
                const size_t nSteps = AAD::HybridJitAccess_::TimeLine(model).size() - 1;
                if (meta->productGrid_.empty() || meta->productGrid_.back() != nSteps || nSteps * meta->totalFactors_ != model.SimDim())
                    return false;
                BindHybridInitSlots(model, meta, directInputs);
                BindHybridStepsAndSamples(model, prepared, meta, directInputs);
                return directInputs->size() + settings.nConstVars_ + model.SimDim() <= MAX_SLOTS;
            }

            Values_ CorrelateHybridFactors(Graph_* g, const GeneralHybridMeta_& meta, const Values_& rawZ) {
                const auto zero = g->Literal(0.0);
                Values_ factors(meta.totalFactors_, zero);
                for (size_t i = 0; i < meta.corrFactors_; ++i) {
                    Scalar_ sum = zero;
                    for (size_t j = 0; j <= i; ++j) {
                        const double entry = meta.lower_(static_cast<int>(i), static_cast<int>(j));
                        if (entry != 0.0)
                            sum = sum + rawZ[j] * entry;
                    }
                    factors[i] = sum;
                }
                for (size_t i = meta.corrFactors_; i < meta.totalFactors_; ++i)
                    factors[i] = rawZ[i];
                return factors;
            }

            void EmitHybridGsrStep(const HybridCompInfo_& ci,
                                   bool needCarry,
                                   const Values_& factors,
                                   const Values_& stepIn,
                                   size_t* inCur,
                                   Values_* state,
                                   Scalar_* carryAdj) {
                const size_t off = ci.stateOffset_, n = ci.stateDim_ - 1;
                const Scalar_ drift = stepIn[(*inCur)++];
                const Scalar_ bridgeVol = stepIn[(*inCur)++];
                Scalar_ inc = drift + bridgeVol * factors[ci.factorSlots_[n]];
                for (size_t k = 0; k < n; ++k) {
                    const Scalar_ load = stepIn[(*inCur)++];
                    const Scalar_ hNorm = stepIn[(*inCur)++];
                    const Scalar_ sVol = stepIn[(*inCur)++];
                    inc = inc + load * (*state)[off + k] + hNorm * factors[ci.factorSlots_[k]];
                    (*state)[off + k] = (*state)[off + k] + sVol * factors[ci.factorSlots_[k]];
                }
                const Scalar_ prevLogNum = (*state)[off + n];
                (*state)[off + n] = prevLogNum + inc;
                if (needCarry)
                    *carryAdj = ((*state)[off + n] - prevLogNum) - stepIn[(*inCur)++];
            }

            void EmitHybridAssetStep(Graph_* g,
                                     const HybridCompInfo_& ci,
                                     const std::vector<size_t>& lvTids,
                                     Scalar_ t0,
                                     Scalar_ sqrtDt,
                                     bool needCarry,
                                     Scalar_ carryAdj,
                                     const Values_& factors,
                                     const Values_& stepIn,
                                     size_t* inCur,
                                     Values_* state) {
                const size_t off = ci.stateOffset_;
                if (ci.kind_ == HybridCompKind_::BS) {
                    const Scalar_ drift = stepIn[(*inCur)++];
                    const Scalar_ sd = stepIn[(*inCur)++];
                    const Scalar_ d = needCarry ? (drift + carryAdj) : drift;
                    (*state)[off] = (*state)[off] + d + sd * factors[ci.factorSlots_[0]];
                } else if (ci.kind_ == HybridCompKind_::FX) {
                    for (size_t k = 0; k < ci.stateDim_; ++k) {
                        const Scalar_ drift = stepIn[(*inCur)++];
                        const Scalar_ sd = stepIn[(*inCur)++];
                        (*state)[off + k] = (*state)[off + k] + drift + sd * factors[ci.factorSlots_[k]];
                    }
                    if (needCarry)
                        (*state)[off] = (*state)[off] + carryAdj;
                } else if (ci.kind_ == HybridCompKind_::LV) {
                    const Scalar_ netCarry = stepIn[(*inCur)++];
                    const Scalar_ vol = AAD::Jit::Lookup2D((*state)[off], t0, lvTids[ci.lvTableIdx_]);
                    const Scalar_ sd = vol * sqrtDt;
                    const Scalar_ carry = needCarry ? (netCarry + carryAdj) : netCarry;
                    (*state)[off] = (*state)[off] + (carry - (g->Literal(0.5) * sd) * sd + sd * factors[ci.factorSlots_[0]]);
                }
            }

            void EmitHybridSubstep(Graph_* g,
                                   const GeneralHybridMeta_& meta,
                                   const std::vector<size_t>& lvTids,
                                   Scalar_ t0,
                                   Scalar_ sqrtDt,
                                   const Values_& stepIn,
                                   const Values_& rawZ,
                                   size_t* inCur,
                                   Values_* state) {
                const Values_ factors = CorrelateHybridFactors(g, meta, rawZ);
                Scalar_ carryAdj = g->Literal(0.0);
                for (const size_t idx : meta.evolving_) {
                    const auto& ci = meta.comps_[idx];
                    if (ci.kind_ == HybridCompKind_::GSR_RATE)
                        EmitHybridGsrStep(ci, meta.needsCarryAdj_, factors, stepIn, inCur, state, &carryAdj);
                    else
                        EmitHybridAssetStep(g, ci, lvTids, t0, sqrtDt, meta.needsCarryAdj_, carryAdj, factors, stepIn, inCur, state);
                }
            }

            std::vector<size_t> RegisterHybridLvTables(Graph_* g, const GeneralHybridMeta_& meta) {
                std::vector<size_t> tids;
                tids.reserve(meta.lvTables_.size());
                for (const auto& tbl : meta.lvTables_)
                    tids.push_back(AddTable2D(g, tbl));
                return tids;
            }

            Scalar_ EmitHybridSampleNumeraire(Graph_* g,
                                              const GeneralHybridMeta_& meta,
                                              bool usesNum,
                                              const Values_& state,
                                              const Values_& obsIn,
                                              size_t* inCur) {
                if (!usesNum)
                    return g->Literal(1.0);
                if (meta.detNumeraire_) {
                    const Scalar_ num = obsIn[(*inCur)++];
                    g->guards_.denominators_.push_back(num.slot_);
                    return num;
                }
                const auto& rc = meta.comps_[meta.rateSlot_];
                const Scalar_ num = AAD::Jit::Exp(state[rc.stateOffset_ + rc.stateDim_ - 1]);
                g->guards_.denominators_.push_back(num.slot_);
                return num;
            }

            Values_ EmitHybridGsrSampleObs(Graph_* g,
                                           const GeneralHybridMeta_& meta,
                                           size_t e,
                                           const Values_& state,
                                           const Values_& obsIn,
                                           size_t* inCur,
                                           const Values_& accVals,
                                           size_t* accCur,
                                           Values_* gsrPricesOut) {
                Values_ gsrObs;
                if (!meta.hasGsrRate_ || (meta.sigs_[e].nBonds_ == 0 && meta.sigs_[e].items_.empty()))
                    return gsrObs;
                const auto& rc = meta.comps_[meta.rateSlot_];
                const size_t n = rc.stateDim_ - 1;
                Values_ x(state.begin() + static_cast<std::ptrdiff_t>(rc.stateOffset_),
                          state.begin() + static_cast<std::ptrdiff_t>(rc.stateOffset_ + n));
                *gsrPricesOut = EmitGsrBondPrices(g, meta.sigs_[e].nBonds_, n, x, nullptr, obsIn, inCur);
                EmitGsrObservations(g, meta.sigs_[e], *gsrPricesOut, obsIn, inCur, accVals, accCur, &gsrObs);
                return gsrObs;
            }

            Scalar_ ResolveHybridOutputValue(Graph_* g,
                                             const GeneralHybridMeta_& meta,
                                             const HybridOutputRef_& ref,
                                             bool today,
                                             Scalar_ spot0,
                                             const Values_& state,
                                             const Values_& gsrObs) {
                if (ref.component_ == meta.rateSlot_)
                    return gsrObs[ref.observable_];
                if (ref.component_ == meta.spotSlot_ && ref.observable_ == 0)
                    return spot0;
                return today ? Scalar_{g, meta.todaySpotSlots_[ref.component_][ref.observable_]}
                             : AAD::Jit::Exp(state[meta.comps_[ref.component_].stateOffset_ + ref.observable_]);
            }

            Sample_ EmitHybridSample(Graph_* g,
                                     const GeneralHybridMeta_& meta,
                                     size_t e,
                                     bool today,
                                     bool usesNum,
                                     const Values_& state,
                                     const Values_& obsIn,
                                     size_t* inCur,
                                     const Values_& accVals,
                                     size_t* accCur,
                                     Values_* gsrPricesOut) {
                const Scalar_ numeraire = EmitHybridSampleNumeraire(g, meta, usesNum, state, obsIn, inCur);
                const Values_ gsrObs = EmitHybridGsrSampleObs(g, meta, e, state, obsIn, inCur, accVals, accCur, gsrPricesOut);
                const auto& sc = meta.comps_[meta.spotSlot_];
                const Scalar_ spot0 = today ? Scalar_{g, meta.todaySpotSlots_[meta.spotSlot_][0]} : AAD::Jit::Exp(state[sc.stateOffset_]);
                g->guards_.spots_.push_back(spot0.slot_);
                Sample_ sample{{spot0}, numeraire, {}, {}};
                sample.observations_.reserve(meta.sampleOutputs_[e].size());
                for (const auto& ref : meta.sampleOutputs_[e]) {
                    const Scalar_ val = ResolveHybridOutputValue(g, meta, ref, today, spot0, state, gsrObs);
                    g->guards_.spots_.push_back(val.slot_);
                    sample.observations_.push_back(val);
                }
                return sample;
            }

            LoopBody_ BuildHybridPureBody(const GenericParamLayout_& layout, const GeneralHybridMeta_& meta) {
                const size_t nStepIn = meta.stepSlotCount_;
                const size_t nCarry = meta.totalState_;
                const size_t bodyActive = nStepIn + nCarry;
                const size_t nNorm = meta.totalFactors_;
                Graph_ bg{bodyActive, layout.paramCount_ + nNorm};
                const auto lvTids = RegisterHybridLvTables(&bg, meta);
                Values_ stepIn, state, rawZ;
                for (size_t i = 0; i < nStepIn; ++i)
                    stepIn.push_back(bg.Input(i));
                for (size_t i = 0; i < nCarry; ++i)
                    state.push_back(bg.Input(nStepIn + i));
                for (size_t i = 0; i < nNorm; ++i)
                    rawZ.push_back(bg.Input(bodyActive + layout.paramCount_ + i));
                const auto zero = bg.Literal(0.0);
                Scalar_ t0 = zero, sqrtDt = zero;
                if (!meta.lvTables_.empty()) {
                    const auto p = ResolveLayoutScalars(&bg, bodyActive, layout, 0, 2);
                    t0 = p[0];
                    sqrtDt = p[1];
                }
                size_t inCur = 0;
                EmitHybridSubstep(&bg, meta, lvTids, t0, sqrtDt, stepIn, rawZ, &inCur, &state);
                for (const auto& s : state)
                    bg.AddOutput(s.slot_);
                return {0U, nCarry, layout.paramCount_, nNorm, std::move(bg), nStepIn};
            }

            void EmitHybridInlineSubstep(size_t step,
                                         const GeneralHybridMeta_& meta,
                                         const std::vector<size_t>& outerLvTids,
                                         size_t* normalIdx,
                                         Graph_* g,
                                         Values_* modelState) {
                Values_ stepIn, rawZ;
                for (const size_t slot : meta.stepSlots_[step])
                    stepIn.push_back({g, slot});
                for (size_t k = 0; k < meta.totalFactors_; ++k)
                    rawZ.push_back(g->Input(g->active_ + *normalIdx + k));
                size_t inCur = 0;
                EmitHybridSubstep(g, meta, outerLvTids, g->Literal(meta.stepTime_[step]), g->Literal(meta.stepSqrtDt_[step]), stepIn, rawZ, &inCur,
                                  modelState);
                *normalIdx += meta.totalFactors_;
            }

            void LowerHybridPureSubsteps(size_t firstStep,
                                         size_t count,
                                         const GeneralHybridMeta_& meta,
                                         const std::vector<size_t>& outerLvTids,
                                         size_t* normalIdx,
                                         Graph_* g,
                                         Values_* modelState) {
                if (count == 0)
                    return;
                if (count < 2) {
                    EmitHybridInlineSubstep(firstStep, meta, outerLvTids, normalIdx, g, modelState);
                    return;
                }
                std::vector<std::vector<double>> cols;
                if (!meta.lvTables_.empty()) {
                    cols.assign(2, std::vector<double>(count, 0.0));
                    for (size_t k = 0; k < count; ++k) {
                        cols[0][k] = meta.stepTime_[firstStep + k];
                        cols[1][k] = meta.stepSqrtDt_[firstStep + k];
                    }
                }
                const auto layout = BuildGenericParamLayout(count, cols, true);
                const size_t bodyId = AddLoopBody(g, BuildHybridPureBody(layout, meta));
                std::vector<size_t> carries, stepInputs;
                for (const auto& s : *modelState)
                    carries.push_back(s.slot_);
                stepInputs.reserve(count * meta.stepSlotCount_);
                for (size_t k = 0; k < count; ++k)
                    stepInputs.insert(stepInputs.end(), meta.stepSlots_[firstStep + k].begin(), meta.stepSlots_[firstStep + k].end());
                const auto outs = AddLoop(g, {bodyId, count, *normalIdx, {}, std::move(carries), layout.table_, {}, std::move(stepInputs)});
                *normalIdx += count * meta.totalFactors_;
                for (size_t i = 0; i < modelState->size(); ++i)
                    (*modelState)[i] = outs[i];
            }

            struct GeneralHybridLoopCtx_ {
                const PreparedScript_* prepared_;
                const ScriptCompiled_* program_;
                const AADBatchSettings_& settings_;
                const std::vector<VecReduceMode_>& vecModes_;
                const std::vector<size_t>& scalarVecIds_;
                const GeneralHybridMeta_& meta_;
                std::vector<size_t> outerLvTids_;
                size_t constBase_;
                bool secondOrder_ = false;
            };

            size_t MatchHybridRunLength(size_t i,
                                        const PreparedScript_& prepared,
                                        const ScriptCompiled_& program,
                                        const std::vector<LoopStepInfo_>& infos,
                                        const GeneralHybridMeta_& meta) {
                if (!infos[i].loopable_)
                    return 0;
                size_t j = i + 1;
                while (j < infos.size() && SameLoopStep(i, j, program, infos) &&
                       prepared.DefLine()[i].numeraire_ == prepared.DefLine()[j].numeraire_ && meta.sampleOutputs_[i] == meta.sampleOutputs_[j] &&
                       (!meta.hasGsrRate_ || meta.sigs_[i] == meta.sigs_[j]))
                    ++j;
                return j - i;
            }

            bool HasGeneralHybridLoopWork(const PreparedScript_& prepared,
                                          const ScriptCompiled_& program,
                                          const std::vector<LoopStepInfo_>& infos,
                                          const GeneralHybridMeta_& meta) {
                if (meta.stepSlots_.size() >= 8) {
                    size_t prev = 0;
                    for (const size_t grid : meta.productGrid_) {
                        if (grid - prev >= 2)
                            return true;
                        prev = grid;
                    }
                }
                size_t i = 0;
                while (i < infos.size()) {
                    const size_t len = MatchHybridRunLength(i, prepared, program, infos, meta);
                    if (len >= MIN_LOOP_RUN)
                        return true;
                    i += std::max<size_t>(1, len);
                }
                return false;
            }

            LoopBody_ BuildHybridEventBody(size_t eventStart,
                                           const LoopStepInfo_& info,
                                           const GenericParamLayout_& layout,
                                           size_t nObsSlots,
                                           size_t nVars,
                                           const GeneralHybridLoopCtx_& ctx) {
                const auto& meta = ctx.meta_;
                const size_t nInv = ctx.settings_.nConstVars_;
                const size_t nStepIn = meta.stepSlotCount_ + nObsSlots;
                const size_t carryBase = nInv + nStepIn;
                const size_t nModel = meta.totalState_;
                const size_t nCarry = nModel + nVars + ctx.scalarVecIds_.size();
                const size_t bodyActive = carryBase + nCarry;
                const size_t nNorm = meta.totalFactors_;
                Path_ bodyPath(Graph_{bodyActive, layout.paramCount_ + nNorm});
                auto& bg = bodyPath.graph_;
                const auto lvTids = RegisterHybridLvTables(&bg, meta);
                const auto zero = bg.Literal(0.0), one = bg.Literal(1.0);
                Values_ stepIn, modelState, rawZ;
                for (size_t i = 0; i < nStepIn; ++i)
                    stepIn.push_back(bg.Input(nInv + i));
                for (size_t i = 0; i < nModel; ++i)
                    modelState.push_back(bg.Input(carryBase + i));
                for (size_t i = 0; i < nNorm; ++i)
                    rawZ.push_back(bg.Input(bodyActive + layout.paramCount_ + i));
                const size_t nLvCols = meta.lvTables_.empty() ? 0U : 2U;
                Scalar_ t0 = zero, sqrtDt = zero;
                if (nLvCols == 2) {
                    const auto stepP = ResolveLayoutScalars(&bg, bodyActive, layout, 0, 2);
                    t0 = stepP[0];
                    sqrtDt = stepP[1];
                }
                size_t inCur = 0, accCur = 0;
                EmitHybridSubstep(&bg, meta, lvTids, t0, sqrtDt, stepIn, rawZ, &inCur, &modelState);
                const size_t nConst = ctx.program_->ConstStreams()[eventStart].size();
                const Values_ paramLits = ResolveLayoutScalars(&bg, bodyActive, layout, nLvCols, nConst);
                const Values_ accVals = ResolveLayoutScalars(&bg, bodyActive, layout, nLvCols + nConst, layout.paramIdx_.size() - nLvCols - nConst);
                const bool usesNum = ctx.prepared_->DefLine()[eventStart].numeraire_;
                Values_ gsrPrices;
                const Sample_ sample =
                    EmitHybridSample(&bg, meta, eventStart, false, usesNum, modelState, stepIn, &inCur, accVals, &accCur, &gsrPrices);
                auto bodyState = InitModelBodyState(&bg, carryBase + nModel, nVars, zero, ctx.vecModes_, ctx.scalarVecIds_);
                EventProgram_ ev{ctx.prepared_, nullptr, ctx.settings_, ctx.program_->NodeStreams()[eventStart],
                                 ctx.program_->ConstStreams()[eventStart], &bodyPath, 0, sample, zero, one, zero, zero, {}, 0U, false, &paramLits,
                                 &info.obsAssets_, &ctx.vecModes_, 0, ctx.secondOrder_};
                ev.Lower(0, ev.ops_.size(), &bodyState);
                EmitStateOutputs(&bg, modelState, bodyState, ctx.scalarVecIds_);
                return {nInv, nCarry, layout.paramCount_, nNorm, std::move(bg), nStepIn};
            }

            GenericParamLayout_ BuildHybridEventLayout(size_t eventStart, size_t len, const GeneralHybridLoopCtx_& ctx) {
                const auto& meta = ctx.meta_;
                const size_t firstStep = meta.productGrid_[eventStart] - 1;
                const size_t nLvCols = meta.lvTables_.empty() ? 0U : 2U;
                const size_t nConst = ctx.program_->ConstStreams()[eventStart].size();
                const size_t nAcc = meta.hasGsrRate_ ? meta.sampleAccruals_[eventStart].size() : 0U;
                std::vector<std::vector<double>> cols(nLvCols + nConst + nAcc, std::vector<double>(len, 0.0));
                for (size_t k = 0; k < len; ++k) {
                    if (nLvCols == 2) {
                        cols[0][k] = meta.stepTime_[firstStep + k];
                        cols[1][k] = meta.stepSqrtDt_[firstStep + k];
                    }
                    for (size_t c = 0; c < nConst; ++c)
                        cols[nLvCols + c][k] = ctx.program_->ConstStreams()[eventStart + k][c];
                    for (size_t a = 0; a < nAcc; ++a)
                        cols[nLvCols + nConst + a][k] = meta.sampleAccruals_[eventStart + k][a];
                }
                return BuildGenericParamLayout(len, cols, false);
            }

            std::vector<size_t>
            CollectHybridEventStepInputs(size_t eventStart, size_t len, bool passDetNum, size_t nObsSlots, const GeneralHybridMeta_& meta) {
                const size_t firstStep = meta.productGrid_[eventStart] - 1;
                std::vector<size_t> stepInputs;
                stepInputs.reserve(len * (meta.stepSlotCount_ + nObsSlots));
                for (size_t k = 0; k < len; ++k) {
                    const auto& ss = meta.stepSlots_[firstStep + k];
                    stepInputs.insert(stepInputs.end(), ss.begin(), ss.end());
                    if (passDetNum)
                        stepInputs.push_back(meta.sampleNumSlots_[eventStart + k]);
                    if (meta.hasGsrRate_) {
                        const auto& os = meta.sampleObsSlots_[eventStart + k];
                        stepInputs.insert(stepInputs.end(), os.begin(), os.end());
                    }
                }
                return stepInputs;
            }

            void LowerHybridEventRun(size_t eventStart,
                                     size_t len,
                                     const LoopStepInfo_& info,
                                     const GeneralHybridLoopCtx_& ctx,
                                     size_t* normalIdx,
                                     Path_* path,
                                     Values_* modelState,
                                     State_* state) {
                const auto& meta = ctx.meta_;
                const bool passDetNum = meta.detNumeraire_ && ctx.prepared_->DefLine()[eventStart].numeraire_;
                const size_t nObsSlots = (passDetNum ? 1U : 0U) + (meta.hasGsrRate_ ? meta.sampleObsSlots_[eventStart].size() : 0U);
                const auto layout = BuildHybridEventLayout(eventStart, len, ctx);
                const size_t bodyId = AddLoopBody(&path->graph_, BuildHybridEventBody(eventStart, info, layout, nObsSlots, state->vars_.size(), ctx));
                std::vector<size_t> invs;
                for (size_t c = 0; c < ctx.settings_.nConstVars_; ++c)
                    invs.push_back(ctx.constBase_ + c);
                auto carries = CollectGenericCarries(*modelState, *state, ctx.scalarVecIds_);
                auto stepInputs = CollectHybridEventStepInputs(eventStart, len, passDetNum, nObsSlots, meta);
                const auto outs = AddLoop(&path->graph_,
                                          {bodyId, len, *normalIdx, std::move(invs), std::move(carries), layout.table_, {}, std::move(stepInputs)});
                *normalIdx += len * meta.totalFactors_;
                UnpackGenericStateCarries(outs, modelState->size(), len, info, ctx.vecModes_, ctx.scalarVecIds_, modelState, state);
            }

            void FillHybridInlineDiscounts(Graph_* g, const GeneralHybridMeta_& meta, size_t e, const Values_& gsrPrices, Sample_* sample) {
                if (meta.hasGsrRate_) {
                    for (const size_t idx : meta.sampleDiscountBonds_[e])
                        sample->discounts_.push_back(gsrPrices[idx]);
                    return;
                }
                for (const size_t s : meta.sampleDetDiscounts_[e]) {
                    g->guards_.denominators_.push_back(s);
                    sample->discounts_.push_back({g, s});
                }
            }

            void LowerHybridInlineEvent(size_t e,
                                        size_t prevStep,
                                        const GeneralHybridLoopCtx_& ctx,
                                        size_t* normalIdx,
                                        Path_* path,
                                        Values_* modelState,
                                        State_* state) {
                const auto& meta = ctx.meta_;
                auto& g = path->graph_;
                const size_t target = meta.productGrid_[e];
                LowerHybridPureSubsteps(prevStep, target - prevStep, meta, ctx.outerLvTids_, normalIdx, &g, modelState);
                const auto zero = g.Literal(0.0), one = g.Literal(1.0);
                const bool usesNum = ctx.prepared_->DefLine()[e].numeraire_;
                Values_ obsIn, accVals;
                if (meta.detNumeraire_ && usesNum)
                    obsIn.push_back({&g, meta.sampleNumSlots_[e]});
                if (meta.hasGsrRate_) {
                    for (const size_t s : meta.sampleObsSlots_[e])
                        obsIn.push_back({&g, s});
                    for (const double a : meta.sampleAccruals_[e])
                        accVals.push_back(g.Literal(a));
                }
                size_t inCur = 0, accCur = 0;
                Values_ gsrPrices;
                Sample_ sample = EmitHybridSample(&g, meta, e, meta.todayOnTimeLine_ && e == 0, usesNum, *modelState, obsIn, &inCur, accVals,
                                                  &accCur, &gsrPrices);
                FillHybridInlineDiscounts(&g, meta, e, gsrPrices, &sample);
                EventProgram_ ev{ctx.prepared_,
                                 nullptr,
                                 ctx.settings_,
                                 ctx.program_->NodeStreams()[e],
                                 ctx.program_->ConstStreams()[e],
                                 path,
                                 e,
                                 BindInlineSample(path, e, sample),
                                 zero,
                                 one,
                                 zero,
                                 zero,
                                 {},
                                 ctx.constBase_,
                                 false,
                                 nullptr,
                                 nullptr,
                                 &ctx.vecModes_,
                                 0,
                                 ctx.secondOrder_};
                ev.Lower(0, ev.ops_.size(), state);
            }

            std::vector<LoopStepInfo_> BuildGeneralHybridLoopInfos(const PreparedScript_& prepared,
                                                                   const ScriptCompiled_& program,
                                                                   const AADBatchSettings_& settings,
                                                                   const std::vector<VecReduceMode_>& vecModes,
                                                                   const GeneralHybridMeta_& meta) {
                const size_t nEvents = program.NodeStreams().size();
                std::vector<bool> pinned(nEvents, false);
                MarkPinnedSamples(prepared, program, &pinned);
                std::vector<LoopStepInfo_> infos;
                infos.reserve(nEvents);
                double prevTime = 0.0;
                for (size_t e = 0; e < nEvents; ++e) {
                    const size_t prevGrid = e == 0 ? 0U : meta.productGrid_[e - 1];
                    const bool pin = pinned[e] || (meta.productGrid_[e] - prevGrid != 1) || !prepared.DefLine()[e].discountMats_.empty() ||
                                     (meta.todayOnTimeLine_ && e == 0);
                    infos.push_back(InspectLoopStep(e, prepared.TimeLine()[e] - prevTime, pin, prepared, nullptr, program, settings, vecModes, true));
                    prevTime = prepared.TimeLine()[e];
                }
                return infos;
            }

            void LowerGeneralHybridSequence(const std::vector<LoopStepInfo_>& infos,
                                            const GeneralHybridLoopCtx_& ctx,
                                            Path_* path,
                                            Values_* modelState,
                                            State_* state) {
                size_t e = 0, prevStep = 0, normalIdx = 0;
                while (e < infos.size()) {
                    const size_t runLen = MatchHybridRunLength(e, *ctx.prepared_, *ctx.program_, infos, ctx.meta_);
                    const bool useLoop = runLen >= MIN_LOOP_RUN && !NeedsExtremumInitPeel(infos[e], ctx.vecModes_, *state);
                    if (useLoop) {
                        LowerHybridEventRun(e, runLen, infos[e], ctx, &normalIdx, path, modelState, state);
                        prevStep = ctx.meta_.productGrid_[e + runLen - 1];
                        e += runLen;
                    } else {
                        LowerHybridInlineEvent(e, prevStep, ctx, &normalIdx, path, modelState, state);
                        prevStep = ctx.meta_.productGrid_[e];
                        ++e;
                    }
                }
                Admit(normalIdx == path->graph_.normals_, "Inconsistent general hybrid loop path dimension");
            }

            bool RemapGeneralHybridMeta(const std::vector<size_t>& coeffSlots, size_t active, GeneralHybridMeta_* meta) {
                for (auto& tbl : meta->lvTables_) {
                    const size_t count = tbl.rows_ * tbl.cols_;
                    if (count > 64 || !RemapContiguousTableBase(coeffSlots, tbl.baseSlot_, count, active, &tbl.baseSlot_))
                        return false;
                }
                RemapSlotVec(coeffSlots, &meta->initStateSlots_);
                RemapSlotVec2D(coeffSlots, &meta->todaySpotSlots_);
                RemapSlotVec2D(coeffSlots, &meta->stepSlots_);
                RemapSlotVec(coeffSlots, &meta->sampleNumSlots_);
                RemapSlotVec2D(coeffSlots, &meta->sampleDetDiscounts_);
                RemapSlotVec2D(coeffSlots, &meta->sampleObsSlots_);
                return true;
            }

            std::optional<Path_> InitGeneralHybridLoopPath(const ScriptProduct_& product,
                                                           const PreparedScript_& prepared,
                                                           const AAD::HybridModel_<double>& hybridModel,
                                                           const HybridModelData_& hybrid,
                                                           const AADBatchSettings_& settings,
                                                           bool secondOrder,
                                                           GeneralHybridMeta_* meta,
                                                           Vector_<>* directInputs) {
                if (!secondOrder) {
                    Path_ path(Graph_{directInputs->size() + settings.nConstVars_, hybridModel.SimDim()});
                    path.pullback_ = PullbackKind_::HYBRID;
                    path.directInputs_ = std::move(*directInputs);
                    return path;
                }
                auto recorded = Path_::MakeRecordedHybrid(hybrid);
                std::vector<size_t> coeffSlots;
                Graph_ g = Path_::RecordCoeffGraph(
                    prepared.TimeLine(), prepared.DefLine(), settings, hybridModel, product.ConstVarValues(), recorded.get(),
                    [&](const AAD::HybridModel_<RecordNumber_>& m, const auto& fn) { VisitHybridAll(m, prepared, fn); }, &coeffSlots);
                if (coeffSlots.size() != directInputs->size() || !RemapGeneralHybridMeta(coeffSlots, g.active_, meta))
                    return std::nullopt;
                return Path_(std::move(g));
            }

            Values_ InitHybridModelState(Graph_* g, const GeneralHybridMeta_& meta) {
                Values_ modelState(meta.totalState_, g->Literal(0.0));
                for (size_t i = 0; i < meta.totalState_; ++i)
                    if (meta.initStateSlots_[i] != NO_OPERAND)
                        modelState[i] = {g, meta.initStateSlots_[i]};
                return modelState;
            }

            bool ShouldUseGeneralHybridLoop(const PreparedScript_& prepared,
                                            const ScriptCompiled_& program,
                                            const std::vector<LoopStepInfo_>& infos,
                                            const GeneralHybridMeta_& meta,
                                            bool secondOrder) {
                if (secondOrder && infos.size() <= 128 && meta.lvTables_.empty())
                    return false;
                return HasGeneralHybridLoopWork(prepared, program, infos, meta);
            }

            std::optional<Path_> TryBuildGeneralHybridLoopPath(const ScriptProduct_& product,
                                                               const PreparedScript_& prepared,
                                                               const AAD::Model_<double>& model,
                                                               const ModelData_& data,
                                                               const ScriptCompiled_& program,
                                                               const AADBatchSettings_& settings,
                                                               bool secondOrder = false) {
                const auto* hybrid = dynamic_cast<const HybridModelData_*>(&data);
                if (!hybrid || typeid(model) != typeid(AAD::HybridModel_<double>) || !CheckOneToOneEventTimeline(prepared, program))
                    return std::nullopt;
                const auto& hybridModel = static_cast<const AAD::HybridModel_<double>&>(model);
                GeneralHybridMeta_ meta;
                Vector_<> directInputs;
                if (!BindHybridMeta(hybridModel, prepared, settings, &meta, &directInputs))
                    return std::nullopt;
                const auto vecModes = AnalyzeVectorModes(product, program);
                const auto infos = BuildGeneralHybridLoopInfos(prepared, program, settings, vecModes, meta);
                if (!ShouldUseGeneralHybridLoop(prepared, program, infos, meta, secondOrder))
                    return std::nullopt;
                auto pathOpt = InitGeneralHybridLoopPath(product, prepared, hybridModel, *hybrid, settings, secondOrder, &meta, &directInputs);
                if (!pathOpt)
                    return std::nullopt;
                auto& path = *pathOpt;
                PrepareLoopSamples(infos, &path);
                const auto outerLvTids = RegisterHybridLvTables(&path.graph_, meta);
                auto modelState = InitHybridModelState(&path.graph_, meta);
                std::vector<size_t> scalarVecIds;
                const size_t constBase = secondOrder ? settings.nParams_ : path.directInputs_.size();
                auto state = InitEquityLoopState(product, prepared, settings, vecModes, constBase, &path, &scalarVecIds);
                const GeneralHybridLoopCtx_ ctx{&prepared, &program, settings, vecModes, scalarVecIds, meta, outerLvTids, constBase, secondOrder};
                LowerGeneralHybridSequence(infos, ctx, &path, &modelState, &state);
                path.graph_.root_ = state.vars_.at(settings.payoffIndex_).slot_;
                return path;
            }

            std::optional<Path_> TryBuildLoopedPath(const ScriptProduct_& product,
                                                    const PreparedScript_& prepared,
                                                    const AAD::Model_<double>& model,
                                                    const ModelData_& data,
                                                    const AAD::GSR_<double>* rates,
                                                    const ScriptCompiled_& program,
                                                    const AADBatchSettings_& settings,
                                                    const Vector_<>& inputs,
                                                    bool secondOrder = false,
                                                    const Vector_<>* forwardConsts = nullptr) {
                if (rates)
                    return TryBuildGsrLoopPath(product, prepared, *rates, data, program, settings, inputs, secondOrder);
                if (auto looped = TryBuildEquityLoopPath(product, prepared, model, data, program, settings, secondOrder, forwardConsts))
                    return looped;
                if (auto looped = TryBuildLocalVolHybridLoopPath(product, prepared, model, data, program, settings, secondOrder))
                    return looped;
                if (auto looped = TryBuildGsrSlvLoopPath(product, prepared, model, data, program, settings, secondOrder))
                    return looped;
                return TryBuildGeneralHybridLoopPath(product, prepared, model, data, program, settings, secondOrder);
            }
            void FinalizeJitRisks(const PreparedScript_& prepared,
                                  const ModelData_& data,
                                  const AAD::GSR_<double>* rates,
                                  PullbackKind_ pullback,
                                  const AADBatchSettings_& settings,
                                  Vector_<>* rawRisks,
                                  Vector_<>* outRisks) {
                if (rates)
                    PullbackRates(prepared, data, settings, *rawRisks, outRisks);
                else if (pullback == PullbackKind_::GSR_SLV)
                    PullbackGsrSlv(prepared, data, settings, *rawRisks, outRisks);
                else if (pullback == PullbackKind_::HYBRID)
                    PullbackHybrid(prepared, data, settings, *rawRisks, outRisks);
                else
                    *outRisks = std::move(*rawRisks);
            }
            String_ IsaName(AAD::Jit::Isa_ isa) { return isa == AAD::Jit::Isa_::AVX512 ? String_("AVX512") : String_("AVX2"); }

            AadExecution_ MakeJitExecution(const AAD::Jit::Kernel_& code, size_t workerBytes, double compileSeconds) {
                return {"JIT",       "",          code.codeBytes_,    workerBytes,         compileSeconds,
                        code.cacheHit_, IsaName(code.isa_), code.lanes_, code.forwardSpills_, code.reverseSpills_};
            }

            void SetFallbackExecution(const char* reason, AadExecution_* aad) {
                *aad = {};
                aad->fallback_ = reason;
                aad->engine_ = SweepEngine();
            }

            class JitAttempt_ {
                const char* phase_;
                AadExecution_* result_;
                bool aad_;
                std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
                AadExecution_ execution_;

                bool Publish(bool success) {
                    if (success)
                        AAD::Jit::RecordExecutionHit();
                    else if (!execution_.fallback_.empty())
                        AAD::Jit::RecordExecutionFallback(execution_.fallback_.c_str());
                    if (phase_)
                        ReportJit(phase_, execution_);
                    if (result_)
                        *result_ = std::move(execution_);
                    return success;
                }

            public:
                explicit JitAttempt_(const char* phase, AadExecution_* result = nullptr, bool aad = false)
                    : phase_(phase), result_(result), aad_(aad) {}

                void Compiled(const AAD::Jit::Kernel_& code, size_t bytes) {
                    if (!result_ && !JitDiagnosticSink())
                        return;
                    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start_).count();
                    execution_ = MakeJitExecution(code, bytes, seconds);
                    if (!aad_)
                        execution_.engine_.clear();
                }

                bool Fallback(const char* reason) {
                    execution_ = {};
                    if (aad_)
                        execution_.engine_ = reason ? SweepEngine() : String_("AADET");
                    if (reason)
                        execution_.fallback_ = reason;
                    return Publish(false);
                }

                bool Finish(bool success) { return success ? Publish(true) : Fallback("JIT runtime guard"); }
            };

            Kernel_ CompileScriptPath(const Graph_& graph, const PreparedScript_* prepared, size_t paths, EntryProfile_ profile) {
                if (prepared && prepared->Simulation().adaptiveJit_)
                    return AAD::Jit::CompileAdaptive(graph, paths, profile);
                return AAD::Jit::CompileWide(graph, profile);
            }
            void EvaluateExerciseReplicates(const Path_& path,
                                            const Kernel_& code,
                                            const AAD::Model_<double>& model,
                                            const Vector_<>& inputs,
                                            const AADBatchSettings_& settings,
                                            const PreparedScript_& prepared,
                                            const JitExercise_* exercise,
                                            AADBatchValues_* totals) {
                if (!exercise) {
                    Evaluate(path, code, model, inputs, settings, {0, std::nullopt}, totals);
                    return;
                }
                const auto& sim = prepared.Simulation();
                const size_t replicates =
                    exercise->replicates_ > 1 ? exercise->replicates_ : static_cast<size_t>(sim.lsmcRqmcReplicates_.value_or(1));
                const auto seed = exercise->pricingSeed_ ? exercise->pricingSeed_ : sim.lsmcPricingSeed_;
                for (size_t r = 0; r < replicates; ++r) {
                    const PricingStream_ stream{exercise->offset_ + r * settings.nPaths_, LsmcPricingScrambleKey(replicates, seed, r), true};
                    Evaluate(path, code, model, inputs, settings, stream, totals);
                }
                if (replicates > 1) {
                    const double invRep = 1.0 / static_cast<double>(replicates);
                    totals->aggregated_ *= invRep;
                    for (double& risk : totals->risks_)
                        risk *= invRep;
                }
            }
        } // namespace

        bool TryJit(const ScriptProduct_& product,
                    const PreparedScript_* prepared,
                    const AAD::Model_<double>& model,
                    const ModelData_& data,
                    const ScriptCompiled_* program,
                    const AADBatchSettings_& settings,
                    SimResults_* result,
                    const JitExercise_* exercise) {
            using namespace AAD::Jit;
            try {
                CheckPath(product, prepared, program, settings, exercise);
                const auto start = std::chrono::steady_clock::now();
                const auto& times = prepared->TimeLine();
                const auto* rates = dynamic_cast<const AAD::GSR_<double>*>(&model);
                auto inputs = BindCoefficients(rates, times.size());
                auto looped = exercise ? std::nullopt : TryBuildLoopedPath(product, *prepared, model, data, rates, *program, settings, inputs);
                if (!looped) {
                    looped.emplace(*prepared, settings, model, &data, rates, inputs, product.ConstVarValues());
                    Record(product, prepared, &data, *program, settings, exercise, &*looped);
                }
                auto& path = *looped;
                path.graph_.checkpoint_ = prepared->Simulation().jitCheckpoint_ && !path.graph_.loopCalls_.empty();
                path.graph_.runtimeStepParams_ = !path.graph_.loopCalls_.empty();
                const bool direct = path.pullback_ != PullbackKind_::NONE;
                if (direct)
                    inputs = std::move(path.directInputs_);
                const auto& graph = path.graph_;
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), ChunkPlan_(settings.nPaths_).BatchCount());
                const auto code = CompileScriptPath(graph, prepared, settings.nPaths_, EntryProfile_::AAD_BATCH);
                const size_t packBytes = code.lanes_ * sizeof(double);
                const auto bytes =
                    (code.workspacePacks_ + MaxTilePacks(graph.normals_) * graph.normals_) * packBytes + graph.active_ * sizeof(double);
                Admit(bytes * workers <= 64 * 1024 * 1024, "JIT worker memory limit");
                const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                AppendActiveInputs(model, rates != nullptr || direct, product.ConstVarValues(), graph.active_, &inputs);
                AADBatchValues_ totals(graph.active_);
                EvaluateExerciseReplicates(path, code, model, inputs, settings, *prepared, exercise, &totals);
                result->aggregated_ = totals.aggregated_;
                FinalizeJitRisks(*prepared, data, rates, path.pullback_, settings, &totals.risks_, &result->risks_);
                result->aad_ = MakeJitExecution(code, bytes, elapsed);
                return true;
            } catch (const Unsupported_& unsupported) {
                // A runtime guard can trip after earlier chunks have been reduced.
                result->aggregated_ = 0.0;
                std::fill(result->risks_.begin(), result->risks_.end(), 0.0);
                SetFallbackExecution(unsupported.reason_, &result->aad_);
                return false;
            }
        }

        namespace {
            struct SecondOrderAxes_ {
                const std::vector<size_t>& inputs_;
                size_t offset_, count_, width_;
                PricingStream_ stream_;

                size_t Input(size_t direction, size_t column) const { return inputs_[width_ == 1 ? offset_ + direction : column]; }
            };

            struct SecondOrderChunk_ {
                double aggregated_ = 0.0;
                Vector_<> risks_;
                Vector_<> secondOrderRisks_;

                SecondOrderChunk_(size_t nActive, size_t nDirs) : risks_(nActive, 0.0), secondOrderRisks_(nDirs, 0.0) {}
            };

            void ResetNumericBatch(SecondOrderChunk_* batch) {
                batch->aggregated_ = 0.0;
                std::fill(batch->risks_.begin(), batch->risks_.end(), 0.0);
                std::fill(batch->secondOrderRisks_.begin(), batch->secondOrderRisks_.end(), 0.0);
            }

            void CheckSecondOrderPath(const ScriptProduct_& product,
                                      const PreparedScript_* prepared,
                                      const ScriptCompiled_* program,
                                      const AADBatchSettings_& settings,
                                      const std::vector<size_t>& cols,
                                      const JitExercise_* exercise) {
                Admit(JitAvailable() && ResolveSweep(false, 1), "Native JIT unavailable");
                Admit(program != nullptr && settings.nPaths_ > 0 && !cols.empty(), "Unsupported second-order JIT");
                Admit(!AAD::ProfilingActive() && !AAD::HasCallerRecording() && !AAD::Tape()->multi_, "Native recording context");
                if (!exercise) {
                    Admit(!product.ContainsExercise(), "Unsupported second-order JIT");
                    return;
                }
                Admit(prepared != nullptr && SupportsExercise(*prepared), "Unsupported LSMC second-order JIT");
                Admit(!prepared->Simulation().lsmcSecondOrderRecordingCapacityBudgetBytes_.has_value(), "LSMC second-order capacity budget");
            }

            template <class PackT_>
            void RunSecondOrderPack(const Kernel_& kernel,
                                    const SecondOrderAxes_& axes,
                                    size_t lanes,
                                    bool includePrimal,
                                    PackT_* space,
                                    double* total,
                                    Vector_<>* risks,
                                    Vector_<>* curvatures) {
                kernel.Forward(space);
                kernel.Validate(space, lanes);
                if (includePrimal) {
                    const auto& pvPack = space[kernel.outputs_[0]];
                    for (size_t l = 0; l < lanes; ++l) {
                        Admit(std::isfinite(pvPack[l]), "Non-finite JIT second-order payoff");
                        *total += pvPack[l];
                    }
                    kernel.ClearAdjoints(space);
                    kernel.ClearSeeds(space);
                    space[kernel.outputSeeds_[0]].fill(1.0);
                    kernel.Reverse(space);
                    SumLanes(kernel.activeInputs_, lanes, space + kernel.primalPacks_, risks);
                }
                for (size_t d = 0; d < axes.count_; ++d) {
                    kernel.ClearAdjoints(space);
                    kernel.ClearSeeds(space);
                    space[kernel.outputSeeds_[1 + d]].fill(1.0);
                    kernel.Reverse(space);
                    for (size_t c = 0; c < axes.width_; ++c) {
                        const auto& adj = space[kernel.primalPacks_ + axes.Input(d, c)];
                        auto& sum = (*curvatures)[d * axes.width_ + c];
                        for (size_t lane = 0; lane < lanes; ++lane)
                            sum += adj[lane];
                    }
                }
            }

            template <class PackT_>
            void RunSecondOrderBatch(size_t nActive,
                                     size_t nNorm,
                                     size_t maxTilePacks,
                                     const Kernel_& kernel,
                                     const SecondOrderAxes_& axes,
                                     bool includePrimal,
                                     const PathBatch_& batch,
                                     Random_* random,
                                     bool positioned,
                                     Vector_<>* draws,
                                     PackT_* space,
                                     PackT_* normalsBuf,
                                     std::vector<AAD::Jit::Pack_>* pack4Buf,
                                     SecondOrderChunk_* out) {
                constexpr size_t LANES = PackLanes<PackT_>();
                double total = 0.0;
                std::fill(out->risks_.begin(), out->risks_.end(), 0.0);
                std::fill(out->secondOrderRisks_.begin(), out->secondOrderRisks_.end(), 0.0);
                if (random && !positioned)
                    random->SkipNormalTo(axes.stream_.offset_ + batch.firstPath_);
                const size_t fullPacks = batch.pathCount_ / LANES;
                for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                    const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                    FillNormalTile(nNorm, tilePacks, random, draws, normalsBuf, pack4Buf);
                    for (size_t p = 0; p < tilePacks; ++p) {
                        if (nNorm > 0)
                            std::memcpy(space + nActive, normalsBuf + p * nNorm, nNorm * sizeof(PackT_));
                        RunSecondOrderPack(kernel, axes, LANES, includePrimal, space, &total, &out->risks_, &out->secondOrderRisks_);
                    }
                }
                if (const size_t tail = batch.pathCount_ % LANES; tail > 0) {
                    FillTailPack(nNorm, tail, random, draws, normalsBuf);
                    if (nNorm > 0)
                        std::memcpy(space + nActive, normalsBuf, nNorm * sizeof(PackT_));
                    RunSecondOrderPack(kernel, axes, tail, includePrimal, space, &total, &out->risks_, &out->secondOrderRisks_);
                }
                out->aggregated_ = total;
            }

            void NormalizeSecondOrderChunk(double invPaths, bool includePrimal, SecondOrderChunk_* chunk) {
                if (includePrimal) {
                    for (double& r : chunk->risks_) {
                        Admit(std::isfinite(r), "Non-finite JIT adjoint");
                        r *= invPaths;
                    }
                }
                for (double& h : chunk->secondOrderRisks_) {
                    Admit(std::isfinite(h), "Non-finite JIT second-order adjoint");
                    h *= invPaths;
                }
            }

            template <class PackT_>
            void EvaluateSecondOrderTyped(const Graph_& graph,
                                          const std::vector<double>& passiveValues,
                                          const Kernel_& kernel,
                                          const AAD::Model_<double>& model,
                                          const Vector_<>& inputs,
                                          const AADBatchSettings_& settings,
                                          const SecondOrderAxes_& axes,
                                          bool includePrimal,
                                          SimResults_* result) {
                const size_t maxTilePacks = MaxTilePacks(graph.normals_);
                const ChunkPlan_ chunks(settings.nPaths_);
                const size_t capacity = ChunkPartialCapacity(chunks.BatchCount(), (1 + graph.active_ + axes.count_ * axes.width_) * sizeof(double));
                OrderedChunkResults_<SecondOrderChunk_> partials(MakeSimulationPartials(
                    capacity, [&] { return SecondOrderChunk_(includePrimal ? graph.active_ : 0U, axes.count_ * axes.width_); }));
                const double invPaths = 1.0 / static_cast<double>(settings.nPaths_);
                const auto worker = [&](const auto& run) {
                    auto random = CreateRNG(settings.rsg_, model, settings.useBb_, axes.stream_.scrambleKey_, settings.normalPrecision_);
                    TlsJitLease_<PackT_> lease;
                    auto& tls = lease.Get();
                    tls.draws_.Resize(graph.normals_);
                    EnsureAtLeast(&tls.space_, kernel.workspacePacks_);
                    EnsureAtLeast(&tls.normalsBuf_, maxTilePacks * std::max<size_t>(1, graph.normals_));
                    for (size_t i = 0; i < graph.active_; ++i)
                        tls.space_[i].fill(inputs[i]);
                    kernel.BindPassiveParams(tls.space_.data(), passiveValues);
                    kernel.Prepare(tls.space_.data());
                    run([&](const PathBatch_& batch, SecondOrderChunk_* values, std::unique_ptr<Random_> positioned) {
                        const bool hasPos = positioned != nullptr;
                        if (hasPos)
                            random = std::move(positioned);
                        RunSecondOrderBatch(graph.active_, graph.normals_, maxTilePacks, kernel, axes, includePrimal, batch, random.get(), hasPos,
                                            &tls.draws_, tls.space_.data(), tls.normalsBuf_.data(), &tls.pack4Buf_, values);
                        NormalizeSecondOrderChunk(invPaths, includePrimal, values);
                    });
                };
                auto positioner = IrnPositioner(settings, model);
                RunChunkWorkers(
                    ThreadPool_::GetInstance(), chunks, &partials, std::move(positioner), worker,
                    [&](const SecondOrderChunk_& partial) {
                        if (includePrimal) {
                            result->aggregated_ += partial.aggregated_;
                            for (size_t i = 0; i < graph.active_; ++i)
                                result->risks_[i] += partial.risks_[i];
                        }
                        for (size_t d = 0; d < axes.count_ * axes.width_; ++d)
                            result->secondOrderRisks_[axes.offset_ * axes.width_ + d] += partial.secondOrderRisks_[d];
                    },
                    axes.stream_.offset_, axes.stream_.useSkipTo_);
            }

            void EvaluateSecondOrder(const Graph_& graph,
                                     const std::vector<double>& passiveValues,
                                     const Kernel_& kernel,
                                     const AAD::Model_<double>& model,
                                     const Vector_<>& inputs,
                                     const AADBatchSettings_& settings,
                                     const SecondOrderAxes_& axes,
                                     bool includePrimal,
                                     SimResults_* result) {
                if (kernel.lanes_ == 8)
                    EvaluateSecondOrderTyped<AAD::Jit::Pack512_>(
                        graph, passiveValues, kernel, model, inputs, settings, axes, includePrimal, result);
                else
                    EvaluateSecondOrderTyped<AAD::Jit::Pack_>(
                        graph, passiveValues, kernel, model, inputs, settings, axes, includePrimal, result);
            }

            struct CompiledTangentChunk_ {
                Graph_ graph_;
                Kernel_ code_;
                size_t workerBytes_ = 0;
            };

            CompiledTangentChunk_ CompileSecondOrderChunk(
                const Graph_& primal, const std::vector<size_t>& cols, size_t offset, size_t width, size_t* chunkSize, size_t workers) {
                constexpr size_t WORKER_MEM_LIMIT = 64 * 1024 * 1024;
                for (;;) {
                    const size_t len = std::min(*chunkSize, cols.size() - offset);
                    const std::vector<size_t> subCols(
                        cols.begin() + static_cast<std::ptrdiff_t>(offset), cols.begin() + static_cast<std::ptrdiff_t>(offset + len));
                    try {
                        Graph_ tanGraph = BuildTangentGraph(primal, subCols);
                        const Kernel_ code = CompileWide(tanGraph);
                        const size_t packBytes = code.lanes_ * sizeof(double);
                        const size_t bytes = (code.workspacePacks_ + MaxTilePacks(tanGraph.normals_) * tanGraph.normals_) * packBytes +
                                             (tanGraph.active_ + len * width) * sizeof(double);
                        Admit(bytes * workers <= WORKER_MEM_LIMIT, "JIT worker memory limit");
                        return {std::move(tanGraph), code, bytes};
                    } catch (const Unsupported_&) {
                        if (len <= 1)
                            throw;
                        *chunkSize = len / 2;
                    }
                }
            }

            Path_ BuildSecondOrderPrimalPath(const ScriptProduct_& product,
                                             const PreparedScript_* prepared,
                                             const AAD::Model_<double>& model,
                                             const ModelData_& data,
                                             const ScriptCompiled_& program,
                                             const AADBatchSettings_& settings,
                                             const JitExercise_* exercise) {
                const auto& times = prepared ? prepared->TimeLine() : product.TimeLine();
                const auto* rates = dynamic_cast<const AAD::GSR_<double>*>(&model);
                const auto rateCoeffs = BindCoefficients(rates, times.size());
                if (prepared && !exercise) {
                    if (auto looped = TryBuildLoopedPath(product, *prepared, model, data, rates, program, settings, rateCoeffs, true))
                        return std::move(*looped);
                }
                const auto defLine = prepared ? Vector_<AAD::SampleDef_>{} : product.DefLine();
                Path_ path(prepared, times, settings, model, &data, rates, rateCoeffs, product.ConstVarValues(), rates != nullptr,
                           prepared ? nullptr : &defLine);
                Record(product, prepared, &data, program, settings, exercise, &path, true);
                return path;
            }

            void ScaleSecondOrderReplicates(size_t replicates, SimResults_* result) {
                if (replicates <= 1)
                    return;
                const double inv = 1.0 / static_cast<double>(replicates);
                result->aggregated_ *= inv;
                for (double& r : result->risks_)
                    r *= inv;
                for (double& h : result->secondOrderRisks_)
                    h *= inv;
            }

            void ExecuteSecondOrderChunks(const Path_& primal,
                                          const AAD::Model_<double>& model,
                                          const Vector_<>& inputs,
                                          const AADBatchSettings_& settings,
                                          const std::vector<size_t>& secondOrderCols,
                                          size_t baseOffset,
                                          size_t replicates,
                                          std::optional<int> pricingSeed,
                                          std::chrono::steady_clock::time_point start,
                                          SimResults_* result) {
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), ChunkPlan_(settings.nPaths_).BatchCount());
                size_t chunkSize = std::min<size_t>(secondOrderCols.size(), 8U);
                const size_t width = result->secondOrderRisks_.size() / secondOrderCols.size();
                size_t totalCodeBytes = 0, maxWorkerBytes = 0, lanes = 0, forwardSpills = 0, reverseSpills = 0;
                Isa_ isa = Isa_::AVX2;
                bool allCacheHit = true;
                double compileSeconds = 0.0;
                for (size_t offset = 0; offset < secondOrderCols.size();) {
                    const auto c0 = std::chrono::steady_clock::now();
                    auto chunk = CompileSecondOrderChunk(primal.graph_, secondOrderCols, offset, width, &chunkSize, workers);
                    compileSeconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - c0).count();
                    const size_t len = chunk.graph_.OutputCount() - 1;
                    for (size_t r = 0; r < replicates; ++r) {
                        const PricingStream_ stream{baseOffset + r * settings.nPaths_, LsmcPricingScrambleKey(replicates, pricingSeed, r)};
                        const SecondOrderAxes_ axes{secondOrderCols, offset, len, width, stream};
                        EvaluateSecondOrder(chunk.graph_, primal.passiveValues_, chunk.code_, model, inputs, settings, axes, offset == 0, result);
                    }
                    totalCodeBytes += chunk.code_.codeBytes_;
                    maxWorkerBytes = std::max(maxWorkerBytes, chunk.workerBytes_);
                    allCacheHit = allCacheHit && chunk.code_.cacheHit_;
                    isa = chunk.code_.isa_;
                    lanes = chunk.code_.lanes_;
                    forwardSpills += chunk.code_.forwardSpills_;
                    reverseSpills += chunk.code_.reverseSpills_;
                    offset += len;
                }
                ScaleSecondOrderReplicates(replicates, result);
                const auto totalSetup = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                result->aad_ = {"JIT",       "",          totalCodeBytes, maxWorkerBytes, std::min(compileSeconds, totalSetup),
                                allCacheHit, IsaName(isa), lanes,         forwardSpills,  reverseSpills};
            }
        } // namespace

        bool TryJitSecondOrder(const ScriptProduct_& product,
                               const PreparedScript_* prepared,
                               const AAD::Model_<double>& model,
                               const ModelData_& data,
                               const ScriptCompiled_* program,
                               const AADBatchSettings_& settings,
                               const std::vector<size_t>& secondOrderCols,
                               SimResults_* result,
                               const JitExercise_* exercise) {
            using namespace AAD::Jit;
            try {
                CheckSecondOrderPath(product, prepared, program, settings, secondOrderCols, exercise);
                const auto start = std::chrono::steady_clock::now();
                auto primal = BuildSecondOrderPrimalPath(product, prepared, model, data, *program, settings, exercise);
                Vector_<> inputs;
                AppendActiveInputs(model, false, product.ConstVarValues(), primal.graph_.active_, &inputs);
                const size_t baseOffset = exercise ? exercise->offset_ : 0U;
                const size_t replicates = exercise ? exercise->replicates_ : 1U;
                const auto pricingSeed = exercise ? exercise->pricingSeed_ : std::nullopt;
                ExecuteSecondOrderChunks(primal, model, inputs, settings, secondOrderCols, baseOffset, replicates, pricingSeed, start, result);
                return true;
            } catch (const Unsupported_& unsupported) {
                result->aggregated_ = 0.0;
                std::fill(result->risks_.begin(), result->risks_.end(), 0.0);
                std::fill(result->secondOrderRisks_.begin(), result->secondOrderRisks_.end(), 0.0);
                SetFallbackExecution(unsupported.reason_, &result->aad_);
                return false;
            }
        }

        namespace {
            void CheckTrainingRequest(const JitLsmcTrainingRequest_& req) {
                Admit(JitAvailable(), "Native JIT unavailable");
                Admit(req.compiled_ != nullptr, "Tree evaluation");
                Admit(!req.anyConditional_ || req.condByDay_ != nullptr, "Missing LSMC condition storage");
                Admit(req.exerciseDayCount_ > 0, "No LSMC exercise days");
            }

            std::vector<size_t> CollectConditionalDays(const JitLsmcTrainingRequest_& req) {
                std::vector<size_t> days;
                if (!req.anyConditional_ || !req.condByDay_)
                    return days;
                for (size_t d = 0; d < req.condByDay_->size(); ++d)
                    if (!(*req.condByDay_)[d].empty())
                        days.push_back(d);
                return days;
            }

            void AppendGraphOutputs(Graph_* graph, const Values_& values) {
                for (const auto& value : values)
                    graph->AddOutput(value.slot_);
            }

            void RecordExerciseDayFeatures(const EventProgram_& event, size_t day, size_t nFeatures, Values_* xs, Values_* hs) {
                Admit(event.features_.size() == nFeatures, "Inconsistent LSMC feature count");
                for (size_t f = 0; f < nFeatures; ++f)
                    (*xs)[day * nFeatures + f] = event.features_[f];
                (*hs)[day] = event.intrinsic_;
            }

            void RecordTrainingDiscounts(const Values_& numeraires, const JitLsmcTrainingRequest_& req, Graph_* graph) {
                if (!req.discountByEvent_ || req.discountByEvent_->Rows() == 0)
                    return;
                Admit(numeraires.size() == req.discountByEvent_->Rows() + 1, "Inconsistent LSMC discount rows");
                for (size_t e = 0; e + 1 < numeraires.size(); ++e)
                    graph->AddOutput((numeraires[e] / numeraires[e + 1]).slot_);
            }

            void RecordLsmcTraining(const JitLsmcTrainingRequest_& req, const AADBatchSettings_& settings, Path_* path) {
                auto& graph = path->graph_;
                const auto& product = req.prepared_.Product();
                const auto& program = *req.compiled_;
                const size_t nFeatures = req.prepared_.Plan().RegressionFeatureCount();
                const auto zero = graph.Literal(0.0), one = graph.Literal(1.0);
                const size_t constBase = graph.active_ - settings.nConstVars_;
                auto state = InitialEventState(product, &req.prepared_, settings, path, constBase, zero, one);
                Values_ pays(req.paysEventIds_.size(), zero);
                Values_ xs(req.exerciseDayCount_ * nFeatures, zero);
                Values_ hs(req.exerciseDayCount_, zero);
                Values_ conds(req.exerciseDayCount_, one);
                Values_ numeraires;
                const auto* correlated = req.modelData_ ? dynamic_cast<const CorrelatedBSModelData_*>(req.modelData_) : nullptr;
                for (size_t i = 0; i < program.NodeStreams().size(); ++i) {
                    const size_t sampleId = req.prepared_.Plan().EventToSample()[i];
                    const auto& sample = path->samples_.at(sampleId);
                    EventProgram_ event{&req.prepared_, correlated, settings, program.NodeStreams()[i], program.ConstStreams()[i],
                                        path,           sampleId,   sample,   zero,                     one,
                                        zero,           zero,       {},       constBase,                true};
                    event.Lower(0, event.ops_.size(), &state);
                    if (req.eventToPays_[i] != NO_OPERAND)
                        pays[req.eventToPays_[i]] = event.payment_;
                    if (const size_t day = req.eventToExercise_[i]; day != NO_OPERAND) {
                        RecordExerciseDayFeatures(event, day, nFeatures, &xs, &hs);
                        conds[day] = event.exerciseCond_.slot_ != NO_OPERAND ? event.exerciseCond_ : one;
                    }
                    numeraires.push_back(sample.numeraire_);
                }
                AppendGraphOutputs(&graph, pays);
                AppendGraphOutputs(&graph, xs);
                AppendGraphOutputs(&graph, hs);
                RecordTrainingDiscounts(numeraires, req, &graph);
                for (const size_t day : CollectConditionalDays(req))
                    graph.AddOutput(conds[day].slot_);
            }

            template <class PackT_>
            FORCE_INLINE void FillTrainingTile(size_t normals,
                                               size_t tilePacks,
                                               size_t firstPath,
                                               Random_* random,
                                               TrainingGaussians_* gaussians,
                                               size_t gaussianOffset,
                                               Vector_<>* draws,
                                               PackT_* buf,
                                               std::vector<AAD::Jit::Pack_>* pack4Buf) {
                constexpr size_t LANES = PackLanes<PackT_>();
                if (normals == 0)
                    return;
                if (!gaussians) {
                    FillNormalTile(normals, tilePacks, random, draws, buf, pack4Buf);
                    return;
                }
                for (size_t pack = 0; pack < tilePacks; ++pack) {
                    auto* dst = buf + pack * normals;
                    for (size_t lane = 0; lane < LANES; ++lane) {
                        gaussians->FillNormal(random, gaussianOffset + firstPath + pack * LANES + lane, draws);
                        for (size_t k = 0; k < normals; ++k)
                            dst[k][lane] = (*draws)[k];
                    }
                }
            }

            template <class PackT_>
            FORCE_INLINE void FillTrainingTail(size_t normals,
                                               size_t lanes,
                                               size_t firstPath,
                                               Random_* random,
                                               TrainingGaussians_* gaussians,
                                               size_t gaussianOffset,
                                               Vector_<>* draws,
                                               PackT_* dst) {
                constexpr size_t LANES = PackLanes<PackT_>();
                if (normals == 0)
                    return;
                if (!gaussians) {
                    FillTailPack(normals, lanes, random, draws, dst);
                    return;
                }
                for (size_t lane = 0; lane < lanes; ++lane) {
                    gaussians->FillNormal(random, gaussianOffset + firstPath + lane, draws);
                    for (size_t k = 0; k < normals; ++k)
                        dst[k][lane] = (*draws)[k];
                }
                for (size_t lane = lanes; lane < LANES; ++lane)
                    for (size_t k = 0; k < normals; ++k)
                        dst[k][lane] = dst[k][0];
            }

            template <class PackT_> FORCE_INLINE bool StoreOutputRow(const PackT_& pack, size_t lanes, double* dst) {
                for (size_t lane = 0; lane < lanes; ++lane) {
                    const double v = pack[lane];
                    if (!std::isfinite(v))
                        return false;
                    dst[lane] = v;
                }
                return true;
            }

            template <class PackT_> FORCE_INLINE bool StorePositiveRow(const PackT_& pack, size_t lanes, double* dst) {
                for (size_t lane = 0; lane < lanes; ++lane) {
                    const double v = pack[lane];
                    if (!std::isfinite(v) || !(v > 0.0))
                        return false;
                    dst[lane] = v;
                }
                return true;
            }

            template <class PackT_>
            FORCE_INLINE bool ScatterRows(const PackT_* src, size_t count, size_t lanes, size_t path, LsmcRows_* dst, bool positive) {
                for (size_t k = 0; k < count; ++k) {
                    double* row = (*dst)[k] + path;
                    if (!(positive ? StorePositiveRow(src[k], lanes, row) : StoreOutputRow(src[k], lanes, row)))
                        return false;
                }
                return true;
            }

            template <class PackT_>
            FORCE_INLINE bool ScatterTrainingPack(const JitLsmcTrainingRequest_& req,
                                                  const PackT_* src,
                                                  size_t lanes,
                                                  size_t path,
                                                  size_t nPays,
                                                  size_t nXs,
                                                  size_t nDays,
                                                  size_t nDisc,
                                                  const std::vector<size_t>& condDays) {
                if (!ScatterRows(src, nPays, lanes, path, req.pays_, false))
                    return false;
                if (!ScatterRows(src + nPays, nXs, lanes, path, req.xByDay_, false))
                    return false;
                if (!ScatterRows(src + nPays + nXs, nDays, lanes, path, req.hByDay_, false))
                    return false;
                if (nDisc != 0 && !ScatterRows(src + nPays + nXs + nDays, nDisc, lanes, path, req.discountByEvent_, true))
                    return false;
                const PackT_* condSrc = src + nPays + nXs + nDays + nDisc;
                for (size_t c = 0; c < condDays.size(); ++c) {
                    char* dst = &(*req.condByDay_)[condDays[c]][path];
                    for (size_t lane = 0; lane < lanes; ++lane) {
                        const double v = condSrc[c][lane];
                        if (!std::isfinite(v))
                            return false;
                        dst[lane] = static_cast<char>(v > 0.5 ? 1 : 0);
                    }
                }
                return true;
            }

            template <class PackT_>
            FORCE_INLINE bool
            ScatterTrainingOutputs(const JitLsmcTrainingRequest_& req, const PackT_* outBuf, size_t packs, size_t basePath, size_t lastLanes) {
                constexpr size_t LANES = PackLanes<PackT_>();
                const size_t nPays = req.paysEventIds_.size();
                const size_t nXs = req.exerciseDayCount_ * req.prepared_.Plan().RegressionFeatureCount();
                const size_t nDays = req.exerciseDayCount_;
                const size_t nDisc = req.discountByEvent_ ? req.discountByEvent_->Rows() : 0;
                const auto condDays = CollectConditionalDays(req);
                const size_t outCount = nPays + nXs + nDays + nDisc + condDays.size();
                for (size_t pack = 0; pack < packs; ++pack) {
                    const size_t lanes = pack + 1 == packs ? lastLanes : LANES;
                    if (!ScatterTrainingPack(req, outBuf + pack * outCount, lanes, basePath + pack * LANES, nPays, nXs, nDays, nDisc, condDays))
                        return false;
                }
                return true;
            }

            template <class PackT_> struct TrainingWorker_ {
                std::unique_ptr<Random_> random_;
                std::vector<PackT_> space_;
                size_t outCount_ = 0;

                TrainingWorker_(const JitLsmcTrainingRequest_& req,
                                const Kernel_& kernel,
                                const Vector_<>& inputs,
                                const std::vector<double>& passiveValues,
                                size_t,
                                size_t,
                                size_t outCount)
                    : random_(CreateRNG(req.prepared_.Simulation().rsg_,
                                        req.model_,
                                        req.prepared_.Simulation().useBb_,
                                        req.scrambleKey_,
                                        req.prepared_.Simulation().normalPrecision_)),
                      space_(kernel.workspacePacks_), outCount_(outCount) {
                    for (size_t i = 0; i < inputs.size(); ++i)
                        space_[i].fill(inputs[i]);
                    kernel.BindPassiveParams(space_.data(), passiveValues);
                    kernel.Prepare(space_.data());
                }
            };

            std::vector<std::unique_ptr<Random_>> PrepositionIrnBatches(const MonteCarloSettings_& sim,
                                                                        const AAD::Model_<double>& model,
                                                                        const BatchPlan_& plan,
                                                                        size_t offset,
                                                                        std::optional<uint64_t> scrambleKey) {
                std::vector<std::unique_ptr<Random_>> positioned;
                if (sim.rsg_ != "irn" || plan.BatchCount() <= 1 || ThreadPool_::GetInstance()->NumThreads() <= 1)
                    return positioned;
                auto cursor = CreateRNG(sim.rsg_, model, sim.useBb_, scrambleKey, sim.normalPrecision_);
                if (!cursor)
                    return positioned;
                positioned.resize(plan.BatchCount());
                for (size_t b = 0; b < plan.BatchCount(); ++b) {
                    cursor->SkipTo(offset + plan.BatchAt(b).firstPath_);
                    Dal::Detail::BufferCapacitySuspension_ suspension;
                    positioned[b] = cursor->Clone();
                }
                return positioned;
            }

            template <class PackT_>
            bool RunTrainingFullPacks(const JitLsmcTrainingRequest_& req,
                                      const Kernel_& kernel,
                                      size_t normals,
                                      size_t maxTilePacks,
                                      size_t firstPath,
                                      size_t fullPacks,
                                      Random_* rng,
                                      TlsJitBuffers_<PackT_>* tls,
                                      TrainingWorker_<PackT_>* worker) {
                constexpr size_t LANES = PackLanes<PackT_>();
                for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                    const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                    const size_t basePath = firstPath + done * LANES;
                    FillTrainingTile(normals, tilePacks, basePath, rng, req.gaussians_, req.gaussianOffset_, &tls->draws_, tls->normalsBuf_.data(),
                                     &tls->pack4Buf_);
                    kernel.ForwardBatch(worker->space_.data(), tls->normalsBuf_.data(), tilePacks, tls->outBuf_.data());
                    if (!ScatterTrainingOutputs(req, tls->outBuf_.data(), tilePacks, basePath, LANES))
                        return false;
                }
                return true;
            }

            template <class PackT_>
            bool RunTrainingBatch(const JitLsmcTrainingRequest_& req,
                                  const Kernel_& kernel,
                                  size_t normals,
                                  size_t maxTilePacks,
                                  const PathBatch_& batch,
                                  Random_* positioned,
                                  TrainingWorker_<PackT_>* worker) {
                constexpr size_t LANES = PackLanes<PackT_>();
                TlsJitLease_<PackT_> lease;
                auto& tls = lease.Get();
                tls.draws_.Resize(normals);
                EnsureAtLeast(&tls.normalsBuf_, maxTilePacks * std::max<size_t>(1, normals));
                EnsureAtLeast(&tls.outBuf_, maxTilePacks * worker->outCount_);
                Random_* rng = positioned ? positioned : worker->random_.get();
                if (!positioned && rng)
                    rng->SkipTo(req.pathOffset_ + batch.firstPath_);
                const size_t fullPacks = batch.pathCount_ / LANES;
                if (!RunTrainingFullPacks(req, kernel, normals, maxTilePacks, batch.firstPath_, fullPacks, rng, &tls, worker))
                    return false;
                const size_t tail = batch.pathCount_ % LANES;
                if (tail > 0) {
                    const size_t basePath = batch.firstPath_ + fullPacks * LANES;
                    FillTrainingTail(normals, tail, basePath, rng, req.gaussians_, req.gaussianOffset_, &tls.draws_, tls.normalsBuf_.data());
                    kernel.ForwardBatch(worker->space_.data(), tls.normalsBuf_.data(), 1, tls.outBuf_.data());
                    return ScatterTrainingOutputs(req, tls.outBuf_.data(), 1, basePath, tail);
                }
                return true;
            }

            template <class PackT_>
            bool RunTrainingWorkersTyped(const JitLsmcTrainingRequest_& req,
                                         const Kernel_& kernel,
                                         const Vector_<>& inputs,
                                         const std::vector<double>& passiveValues,
                                         size_t normals,
                                         size_t maxTilePacks,
                                         size_t outCount) {
                auto positioned = req.gaussians_
                                      ? std::vector<std::unique_ptr<Random_>>()
                                      : PrepositionIrnBatches(req.prepared_.Simulation(), req.model_, req.batchPlan_, req.pathOffset_, req.scrambleKey_);
                std::atomic<bool> failed{false};
                RunLsmcBatches<TrainingWorker_<PackT_>>(req.batchPlan_, [&](size_t index, const PathBatch_& batch, auto& local) {
                    if (failed.load(std::memory_order_relaxed))
                        return;
                    if (!local)
                        local = std::make_unique<TrainingWorker_<PackT_>>(req, kernel, inputs, passiveValues, normals, maxTilePacks, outCount);
                    Random_* batchRng = index < positioned.size() ? positioned[index].get() : nullptr;
                    if (!RunTrainingBatch(req, kernel, normals, maxTilePacks, batch, batchRng, local.get()))
                        failed.store(true, std::memory_order_relaxed);
                });
                return !failed.load(std::memory_order_relaxed);
            }

            template <class PackT_> bool SumFinitePacks(const PackT_* outBuf, size_t packs, size_t lastLanes, double* sum) {
                constexpr size_t LANES = PackLanes<PackT_>();
                for (size_t pack = 0; pack < packs; ++pack) {
                    const size_t lanes = pack + 1 == packs ? lastLanes : LANES;
                    for (size_t lane = 0; lane < lanes; ++lane) {
                        const double v = outBuf[pack][lane];
                        if (!std::isfinite(v))
                            return false;
                        *sum += v;
                    }
                }
                return true;
            }

            template <class PackT_>
            bool RunForwardValueBatch(size_t normals,
                                      const Kernel_& kernel,
                                      size_t maxTilePacks,
                                      const PricingStream_& stream,
                                      const PathBatch_& batch,
                                      Random_* random,
                                      bool positioned,
                                      Vector_<>* draws,
                                      PackT_* space,
                                      PackT_* normalsBuf,
                                      PackT_* outBuf,
                                      std::vector<AAD::Jit::Pack_>* pack4Buf,
                                      double* sumOut) {
                constexpr size_t LANES = PackLanes<PackT_>();
                double sum = 0.0;
                if (!positioned)
                    SkipStreamRng(random, stream.offset_ + batch.firstPath_, stream.useSkipTo_);
                const size_t fullPacks = batch.pathCount_ / LANES;
                for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                    const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                    FillNormalTile(normals, tilePacks, random, draws, normalsBuf, pack4Buf);
                    kernel.ForwardBatch(space, normalsBuf, tilePacks, outBuf);
                    if (!SumFinitePacks(outBuf, tilePacks, LANES, &sum))
                        return false;
                }
                if (const size_t tail = batch.pathCount_ % LANES; tail > 0) {
                    FillTailPack(normals, tail, random, draws, normalsBuf);
                    kernel.ForwardBatch(space, normalsBuf, 1, outBuf);
                    if (!SumFinitePacks(outBuf, 1, tail, &sum))
                        return false;
                }
                *sumOut = sum;
                return true;
            }

            template <class PackT_>
            bool EvaluateForwardValueTyped(const Path_& path,
                                           const Kernel_& kernel,
                                           const AAD::Model_<double>& model,
                                           const Vector_<>& inputs,
                                           const AADBatchSettings_& settings,
                                           const PricingStream_& stream,
                                           double* totalOut) {
                const auto& graph = path.graph_;
                const size_t maxTilePacks = MaxTilePacks(graph.normals_);
                const ChunkPlan_ chunks(settings.nPaths_);
                const size_t capacity = ChunkPartialCapacity(chunks.BatchCount(), sizeof(double));
                OrderedChunkResults_<double> partials(MakeSimulationPartials(capacity, [] { return 0.0; }));
                std::atomic<bool> failed{false};
                const auto worker = [&](const auto& run) {
                    auto random = CreateRNG(settings.rsg_, model, settings.useBb_, stream.scrambleKey_, settings.normalPrecision_);
                    TlsJitLease_<PackT_> lease;
                    auto& tls = lease.Get();
                    tls.draws_.Resize(graph.normals_);
                    EnsureAtLeast(&tls.space_, kernel.workspacePacks_);
                    EnsureAtLeast(&tls.normalsBuf_, maxTilePacks * std::max<size_t>(1, graph.normals_));
                    EnsureAtLeast(&tls.outBuf_, maxTilePacks);
                    for (size_t i = 0; i < graph.active_; ++i)
                        tls.space_[i].fill(inputs[i]);
                    kernel.BindPassiveParams(tls.space_.data(), path.passiveValues_);
                    kernel.Prepare(tls.space_.data());
                    run([&](const PathBatch_& batch, double* value, std::unique_ptr<Random_> positioned) {
                        if (failed.load(std::memory_order_relaxed))
                            return;
                        const bool hasPos = positioned != nullptr;
                        if (hasPos)
                            random = std::move(positioned);
                        if (!RunForwardValueBatch(graph.normals_, kernel, maxTilePacks, stream, batch, random.get(), hasPos, &tls.draws_,
                                                  tls.space_.data(), tls.normalsBuf_.data(), tls.outBuf_.data(), &tls.pack4Buf_, value))
                            failed.store(true, std::memory_order_relaxed);
                    });
                };
                double sum = 0.0;
                RunChunkWorkers(
                    ThreadPool_::GetInstance(), chunks, &partials, IrnPositioner(settings, model), worker, [&](double partial) { sum += partial; },
                    stream.offset_, stream.useSkipTo_);
                if (failed.load(std::memory_order_relaxed))
                    return false;
                *totalOut = sum;
                return true;
            }

            bool EvaluateForwardValue(const Path_& path,
                                      const Kernel_& kernel,
                                      const AAD::Model_<double>& model,
                                      const Vector_<>& inputs,
                                      const AADBatchSettings_& settings,
                                      const PricingStream_& stream,
                                      double* totalOut) {
                if (kernel.lanes_ == 8)
                    return EvaluateForwardValueTyped<AAD::Jit::Pack512_>(path, kernel, model, inputs, settings, stream, totalOut);
                return EvaluateForwardValueTyped<AAD::Jit::Pack_>(path, kernel, model, inputs, settings, stream, totalOut);
            }
            template <class PackT_> double SumPackLanes(const PackT_& acc, size_t lanes) {
                double sum = 0.0;
                for (size_t lane = 0; lane < lanes; ++lane)
                    sum += acc[lane];
                return sum;
            }

            template <class PackT_>
            bool RunForwardSumBatch(size_t normals,
                                    const Kernel_& kernel,
                                    size_t maxTilePacks,
                                    const PathBatch_& batch,
                                    Random_* random,
                                    Vector_<>* draws,
                                    PackT_* space,
                                    PackT_* normalsBuf,
                                    std::vector<AAD::Jit::Pack_>* pack4Buf,
                                    double* sumOut) {
                constexpr size_t LANES = PackLanes<PackT_>();
                double sum = 0.0;
                if (random)
                    random->SkipNormalTo(batch.firstPath_);
                const size_t fullPacks = batch.pathCount_ / LANES;
                if (fullPacks > 0) {
                    PackT_ acc{};
                    acc.fill(0.0);
                    for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                        const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                        FillNormalTile(normals, tilePacks, random, draws, normalsBuf, pack4Buf);
                        if (kernel.ForwardBatchSum(space, normalsBuf, tilePacks, &acc) != 0)
                            return false;
                    }
                    sum += SumPackLanes(acc, LANES);
                }
                if (const size_t tail = batch.pathCount_ % LANES; tail > 0) {
                    PackT_ tailAcc{};
                    tailAcc.fill(0.0);
                    FillTailPack(normals, tail, random, draws, normalsBuf);
                    if (kernel.ForwardBatchSum(space, normalsBuf, 1, &tailAcc) != 0)
                        return false;
                    sum += SumPackLanes(tailAcc, tail);
                }
                *sumOut = sum;
                return std::isfinite(sum);
            }

            template <class PackT_>
            bool EvaluateForwardSumTyped(const Path_& path,
                                         const Kernel_& kernel,
                                         const AAD::Model_<double>& model,
                                         const Vector_<>& inputs,
                                         const AADBatchSettings_& settings,
                                         double* totalOut) {
                const auto& graph = path.graph_;
                const size_t maxTilePacks = MaxTilePacks(graph.normals_);
                const ChunkPlan_ chunks(settings.nPaths_);
                const size_t capacity = ChunkPartialCapacity(chunks.BatchCount(), sizeof(double));
                OrderedChunkResults_<double> partials(MakeSimulationPartials(capacity, [] { return 0.0; }));
                std::atomic<bool> failed{false};
                const auto loopStepParams = CollectLoopStepParams(graph);
                const auto worker = [&](const auto& run) {
                    auto random = CreateRNG(settings.rsg_, model, settings.useBb_, std::nullopt, settings.normalPrecision_);
                    TlsJitLease_<PackT_> lease;
                    auto& tls = lease.Get();
                    tls.draws_.Resize(graph.normals_);
                    EnsureAtLeast(&tls.space_, kernel.workspacePacks_);
                    EnsureAtLeast(&tls.normalsBuf_, maxTilePacks * std::max<size_t>(1, graph.normals_));
                    for (size_t i = 0; i < graph.active_; ++i)
                        tls.space_[i].fill(inputs[i]);
                    kernel.BindPassiveParams(tls.space_.data(), path.passiveValues_);
                    kernel.BindLoopStepParams(tls.space_.data(), loopStepParams);
                    kernel.Prepare(tls.space_.data());
                    run([&](const PathBatch_& batch, double* value, std::unique_ptr<Random_> positioned) {
                        if (failed.load(std::memory_order_relaxed))
                            return;
                        if (positioned)
                            random = std::move(positioned);
                        if (!RunForwardSumBatch(graph.normals_, kernel, maxTilePacks, batch, random.get(), &tls.draws_, tls.space_.data(),
                                                tls.normalsBuf_.data(), &tls.pack4Buf_, value))
                            failed.store(true, std::memory_order_relaxed);
                    });
                };
                double sum = 0.0;
                RunChunkWorkers(ThreadPool_::GetInstance(), chunks, &partials, IrnPositioner(settings, model), worker,
                                [&](double partial) { sum += partial; });
                if (failed.load(std::memory_order_relaxed))
                    return false;
                *totalOut = sum;
                return true;
            }

            bool EvaluateForwardSum(const Path_& path,
                                    const Kernel_& kernel,
                                    const AAD::Model_<double>& model,
                                    const Vector_<>& inputs,
                                    const AADBatchSettings_& settings,
                                    double* totalOut) {
                if (kernel.lanes_ == 8)
                    return EvaluateForwardSumTyped<AAD::Jit::Pack512_>(path, kernel, model, inputs, settings, totalOut);
                return EvaluateForwardSumTyped<AAD::Jit::Pack_>(path, kernel, model, inputs, settings, totalOut);
            }

            void CheckForwardPath(const ScriptProduct_& product, const ScriptCompiled_* program, const AADBatchSettings_& settings) {
                Admit(JitAvailable() && program != nullptr && settings.nPaths_ > 0, "Forward JIT unavailable");
                Admit(!AAD::ProfilingActive() && !product.ContainsExercise(), "Unsupported forward JIT request");
            }

            template <class PackT_>
            bool SampleMarketBlocks(const AAD::MarketIvLocalVolModel_& model,
                                    const std::vector<MarketBlockTrade_>& trades,
                                    const Path_& path,
                                    const Kernel_& kernel,
                                    const Vector_<>& inputs,
                                    size_t paths,
                                    MarketIvScriptBlockPvs_* result) {
                using MarketIvScriptRefitInternal::PayoffMean_;
                const auto& sim = trades.front().script_.Simulation();
                auto random = CreateRNG(sim.rsg_, model, sim.useBb_, std::nullopt, sim.normalPrecision_);
                Vector_<> draws(model.SimDim());
                // Request-owned buffers stay on the refit workspace ledger.
                Vector_<PackT_> space(kernel.workspacePacks_), normals(model.SimDim()), output(trades.size());
                for (size_t i = 0; i < inputs.size(); ++i)
                    space[i].fill(inputs[i]);
                kernel.BindPassiveParams(space.data(), path.passiveValues_);
                kernel.Prepare(space.data());
                PayoffMean_ overall;
                for (size_t b = 0; b < result->blockMeans_.size(); ++b) {
                    if (random)
                        random->SkipNormalTo(b * paths);
                    PayoffMean_ block;
                    for (size_t first = 0; first < paths; first += PackLanes<PackT_>()) {
                        const size_t lanes = std::min(PackLanes<PackT_>(), paths - first);
                        FillTailPack(model.SimDim(), lanes, random.get(), &draws, normals.data());
                        kernel.ForwardBatch(space.data(), normals.data(), 1, output.data());
                        for (size_t lane = 0; lane < lanes; ++lane) {
                            PayoffMean_ weighted;
                            for (size_t t = 0; t < trades.size(); ++t) {
                                const double value = trades[t].weight_ * output[t][lane];
                                if (!std::isfinite(value))
                                    return false;
                                weighted += value;
                            }
                            const double total = weighted.Sum();
                            if (!std::isfinite(total))
                                return false;
                            block += total;
                        }
                    }
                    result->blockMeans_[b] = block.Mean();
                    overall += result->blockMeans_[b];
                }
                result->mean_ = overall.Mean();
                return true;
            }
        } // namespace

        bool TryJitMarketBlocks(const AAD::MarketIvLocalVolModel_& model,
                                const std::vector<MarketBlockTrade_>& trades,
                                size_t pathsPerBlock,
                                MarketIvScriptBlockPvs_* result) {
            using namespace AAD::Jit;
            JitAttempt_ attempt("MarketIV.Refit");
            try {
                Admit(JitAvailable() && !trades.empty(), "Market IV JIT unavailable");
                const auto& first = trades.front().script_;
                const auto& sim = first.Simulation();
                size_t constants = 0;
                for (const auto& trade : trades)
                    constants += trade.script_.Product().ConstVarValues().size();
                Path_ path(Graph_{constants, model.SimDim()});
                Vector_<> inputs;
                BuildMarketForward(first, model, &path, &inputs);
                for (const auto& trade : trades) {
                    const auto& script = trade.script_;
                    const auto& product = script.Product();
                    const auto& values = product.ConstVarValues();
                    const AADBatchSettings_ settings{
                        sim.rsg_, sim.useBb_, -1, 0., pathsPerBlock, 0, values.size(), product.PayOffIdx(), sim.normalPrecision_};
                    CheckForwardPath(product, &script.CompiledProgram(), settings);
                    path.forwardConsts_ = &values;
                    Record(product, &script, nullptr, script.CompiledProgram(), settings, nullptr, &path, false, inputs.size());
                    path.graph_.AddOutput(path.graph_.root_);
                    for (double value : values)
                        inputs.push_back(value);
                }
                const auto kernel = CompileScriptPath(path.graph_, &first, pathsPerBlock * result->blockMeans_.size(), EntryProfile_::FORWARD_BATCH);
                const size_t bytes =
                    ((kernel.workspacePacks_ + model.SimDim() + trades.size()) * kernel.lanes_ + inputs.size() + model.SimDim()) * sizeof(double);
                Admit(bytes <= MarketJit_::WorkspaceRemaining(model), "Market IV JIT workspace limit");
                attempt.Compiled(kernel, bytes);
                return attempt.Finish(kernel.lanes_ == 8
                                          ? SampleMarketBlocks<AAD::Jit::Pack512_>(model, trades, path, kernel, inputs, pathsPerBlock, result)
                                          : SampleMarketBlocks<AAD::Jit::Pack_>(model, trades, path, kernel, inputs, pathsPerBlock, result));
            } catch (const Unsupported_& unsupported) {
                return attempt.Fallback(unsupported.reason_);
            }
        }

        bool TryJitDouble(const ScriptProduct_& product,
                          const PreparedScript_* prepared,
                          const AAD::Model_<double>& model,
                          const ModelData_* data,
                          const ScriptCompiled_* program,
                          const AADBatchSettings_& settings,
                          double* aggregated,
                          AadExecution_* execution) {
            using namespace AAD::Jit;
            JitAttempt_ attempt(nullptr, execution);
            try {
                CheckForwardPath(product, program, settings);
                const auto& times = prepared ? prepared->TimeLine() : product.TimeLine();
                const auto* rates = dynamic_cast<const AAD::GSR_<double>*>(&model);
                auto inputs = BindCoefficients(rates, times.size());
                const auto* market = dynamic_cast<const AAD::MarketIvLocalVolModel_*>(&model);
                std::optional<Path_> path;
                if (prepared && data && !market)
                    path = TryBuildLoopedPath(product, *prepared, model, *data, rates, *program, settings, inputs, false, &product.ConstVarValues());
                if (!path) {
                    if (market && prepared) {
                        path.emplace(Graph_{settings.nConstVars_, model.SimDim()});
                        BuildMarketForward(*prepared, *market, &*path, &inputs);
                    } else
                        path.emplace(prepared, times, settings, model, data, rates, inputs, product.ConstVarValues());
                    path->forwardConsts_ = &product.ConstVarValues();
                    Record(product, prepared, data, *program, settings, nullptr, &*path);
                }
                path->graph_.runtimeStepParams_ = !path->graph_.loopCalls_.empty();
                const auto& graph = path->graph_;
                const auto kernel = CompileScriptPath(graph, prepared, settings.nPaths_, EntryProfile_::FORWARD_BATCH_SUM);
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), ChunkPlan_(settings.nPaths_).BatchCount());
                const size_t packBytes = kernel.lanes_ * sizeof(double);
                const size_t bytes =
                    (kernel.workspacePacks_ + MaxTilePacks(graph.normals_) * std::max<size_t>(1, graph.normals_)) * packBytes;
                Admit(bytes * workers <= 64 * 1024 * 1024, "JIT forward memory limit");
                if (market)
                    Admit(bytes * workers + inputs.size() * sizeof(double) <= MarketJit_::WorkspaceRemaining(*market),
                          "Market IV JIT workspace limit");
                const bool direct = path->pullback_ != PullbackKind_::NONE;
                if (direct)
                    inputs = std::move(path->directInputs_);
                AppendActiveInputs(model, rates != nullptr || direct, product.ConstVarValues(), graph.active_, &inputs);
                attempt.Compiled(kernel, bytes);
                return attempt.Finish(EvaluateForwardSum(*path, kernel, model, inputs, settings, aggregated));
            } catch (const Unsupported_& unsupported) {
                return attempt.Fallback(unsupported.reason_);
            }
        }

        namespace {
            void RecordLsmcHardReplay(const JitLsmcHardReplayRequest_& req, const AADBatchSettings_& settings, Path_* path) {
                auto& graph = path->graph_;
                const auto& product = req.prepared_.Product();
                const auto& program = *req.compiled_;
                const auto zero = graph.Literal(0.0), one = graph.Literal(1.0);
                const size_t constBase = graph.active_ - settings.nConstVars_;
                auto state = InitialEventState(product, &req.prepared_, settings, path, constBase, zero, one);
                const size_t nDays = req.regressions_.size();
                Values_ fired(nDays, zero);
                Scalar_ exercised = zero, pv = zero;
                const auto* correlated = req.modelData_ ? dynamic_cast<const CorrelatedBSModelData_*>(req.modelData_) : nullptr;
                const bool hasPays = product.HasPays();
                for (size_t i = 0; i < program.NodeStreams().size(); ++i) {
                    const Scalar_ preEx = hasPays ? state.vars_[settings.payoffIndex_] : zero;
                    const size_t sampleId = req.prepared_.Plan().EventToSample()[i];
                    const auto& sample = path->samples_.at(sampleId);
                    EventProgram_ event{&req.prepared_, correlated, settings, program.NodeStreams()[i], program.ConstStreams()[i],
                                        path,           sampleId,   sample,   zero,                     one,
                                        zero,           zero,       {},       constBase,                true};
                    event.Lower(0, event.ops_.size(), &state);
                    if (const size_t day = req.eventToExercise_[i]; day != NO_OPERAND) {
                        const auto cont = EvaluateContinuation(event.features_, req.regressions_[day], zero, one);
                        auto want = Select(CmpGt(event.intrinsic_, zero), Select(CmpGt(event.intrinsic_, cont), one, zero), zero);
                        if (event.exerciseCond_.slot_ != NO_OPERAND && event.exerciseCond_.slot_ != one.slot_)
                            want = Select(CmpGt(event.exerciseCond_, zero), want, zero);
                        const auto fire = Select(CmpEq(exercised, zero), want, zero);
                        fired[day] = fire;
                        const auto fireMask = CmpGt(fire, zero);
                        pv = Select(fireMask, preEx + event.intrinsic_ / sample.numeraire_, pv);
                        exercised = Select(fireMask, one, exercised);
                    }
                }
                const Scalar_ finalPay = hasPays ? state.vars_[settings.payoffIndex_] : zero;
                pv = Select(CmpEq(exercised, zero), finalPay, pv);
                graph.AddOutput(pv.slot_);
                AppendGraphOutputs(&graph, fired);
            }

            template <class PackT_>
            bool ReduceHardReplayTile(const PackT_* outBuf,
                                      size_t packs,
                                      size_t lastLanes,
                                      size_t nDays,
                                      double* sum,
                                      double* sumSq,
                                      Vector_<size_t>* counts) {
                constexpr size_t LANES = PackLanes<PackT_>();
                const size_t outCount = 1 + nDays;
                for (size_t p = 0; p < packs; ++p) {
                    const size_t lanes = p + 1 == packs ? lastLanes : LANES;
                    const PackT_* row = outBuf + p * outCount;
                    for (size_t l = 0; l < lanes; ++l) {
                        const double pv = row[0][l];
                        if (!std::isfinite(pv))
                            return false;
                        *sum += pv;
                        *sumSq += pv * pv;
                        for (size_t d = 0; d < nDays; ++d)
                            if (row[1 + d][l] > 0.5)
                                ++(*counts)[d];
                    }
                }
                return true;
            }

            template <class PackT_>
            bool RunHardReplayChunk(const Kernel_& kernel,
                                    size_t normals,
                                    size_t nDays,
                                    size_t maxTilePacks,
                                    size_t count,
                                    Random_* random,
                                    Vector_<>* draws,
                                    PackT_* space,
                                    PackT_* normalsBuf,
                                    PackT_* outBuf,
                                    std::vector<AAD::Jit::Pack_>* pack4Buf,
                                    double* chunkSum,
                                    double* sumSq,
                                    Vector_<size_t>* counts) {
                constexpr size_t LANES = PackLanes<PackT_>();
                double sum = 0.0;
                const size_t fullPacks = count / LANES;
                for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                    const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                    FillNormalTile(normals, tilePacks, random, draws, normalsBuf, pack4Buf);
                    kernel.ForwardBatch(space, normalsBuf, tilePacks, outBuf);
                    if (!ReduceHardReplayTile(outBuf, tilePacks, LANES, nDays, &sum, sumSq, counts))
                        return false;
                }
                if (const size_t tail = count % LANES; tail > 0) {
                    FillTailPack(normals, tail, random, draws, normalsBuf);
                    kernel.ForwardBatch(space, normalsBuf, 1, outBuf);
                    if (!ReduceHardReplayTile(outBuf, 1, tail, nDays, &sum, sumSq, counts))
                        return false;
                }
                *chunkSum = sum;
                return std::isfinite(sum);
            }

            struct HardReplayBatchOut_ {
                double sumSq_ = 0.0;
                Vector_<size_t> counts_;
            };

            template <class PackT_>
            bool RunHardReplayBatch(const JitLsmcHardReplayRequest_& req,
                                    const Kernel_& kernel,
                                    const Vector_<>& inputs,
                                    const std::vector<double>& passiveValues,
                                    size_t normals,
                                    size_t maxTilePacks,
                                    size_t pricingOffset,
                                    std::optional<uint64_t> scrambleKey,
                                    const PathBatch_& batch,
                                    Random_* positioned,
                                    const ChunkPlan_& chunks,
                                    Vector_<>* chunkSums,
                                    HardReplayBatchOut_* out) {
                const auto& sim = req.prepared_.Simulation();
                std::unique_ptr<Random_> ownedRng;
                Random_* random = positioned;
                if (!random) {
                    ownedRng = CreateRNG(sim.rsg_, req.model_, sim.useBb_, scrambleKey, sim.normalPrecision_);
                    random = ownedRng.get();
                    if (random)
                        random->SkipTo(pricingOffset + batch.firstPath_);
                }
                TlsJitLease_<PackT_> lease;
                auto& tls = lease.Get();
                const size_t nDays = req.regressions_.size();
                tls.draws_.Resize(normals);
                EnsureAtLeast(&tls.space_, kernel.workspacePacks_);
                EnsureAtLeast(&tls.normalsBuf_, maxTilePacks * std::max<size_t>(1, normals));
                EnsureAtLeast(&tls.outBuf_, maxTilePacks * (1 + nDays));
                for (size_t i = 0; i < inputs.size(); ++i)
                    tls.space_[i].fill(inputs[i]);
                kernel.BindPassiveParams(tls.space_.data(), passiveValues);
                kernel.Prepare(tls.space_.data());
                for (size_t first = 0; first < batch.pathCount_; first += chunks.BatchSize()) {
                    const size_t count = std::min(chunks.BatchSize(), batch.pathCount_ - first);
                    double cSum = 0.0;
                    if (!RunHardReplayChunk(kernel, normals, nDays, maxTilePacks, count, random, &tls.draws_, tls.space_.data(),
                                            tls.normalsBuf_.data(), tls.outBuf_.data(), &tls.pack4Buf_, &cSum, &out->sumSq_, &out->counts_))
                        return false;
                    (*chunkSums)[(batch.firstPath_ + first) / chunks.BatchSize()] = cSum;
                }
                return true;
            }

            bool ReduceHardReplayOuts(const Vector_<>& chunkSums,
                                      const Vector_<HardReplayBatchOut_>& outs,
                                      size_t nDays,
                                      double* sumOut,
                                      double* sumSqOut,
                                      Vector_<size_t>* countsOut) {
                double sum = 0.0, sumSq = 0.0;
                for (const double c : chunkSums)
                    sum += c;
                for (const auto& o : outs) {
                    sumSq += o.sumSq_;
                    for (size_t d = 0; d < nDays; ++d)
                        (*countsOut)[d] += o.counts_[d];
                }
                *sumOut = sum;
                *sumSqOut = sumSq;
                return std::isfinite(sum) && std::isfinite(sumSq);
            }

            template <class F_> void DispatchIndexedBatches(size_t count, const F_& runBatch) {
                auto* pool = ThreadPool_::GetInstance();
                if (UseSimulationParallelFor(pool, count)) {
                    pool->ParallelFor(
                        count,
                        [&](size_t begin, size_t end) {
                            for (size_t b = begin; b < end; ++b)
                                runBatch(b);
                        },
                        1U);
                    return;
                }
                SimulationTaskGroup_ tasks(pool, count);
                for (size_t b = 0; b < count; ++b)
                    tasks.Spawn([&, b]() { return runBatch(b); });
                tasks.Complete();
            }

            template <class PackT_>
            bool RunHardReplayWorkersTyped(const JitLsmcHardReplayRequest_& req,
                                           const Kernel_& kernel,
                                           const Vector_<>& inputs,
                                           const std::vector<double>& passiveValues,
                                           size_t normals,
                                           size_t maxTilePacks,
                                           size_t pricingOffset,
                                           std::optional<uint64_t> scrambleKey,
                                           double* sumOut,
                                           double* sumSqOut,
                                           Vector_<size_t>* countsOut) {
                const ChunkPlan_ chunks(req.batchPlan_.PathCount());
                const size_t nDays = req.regressions_.size();
                const size_t nBatches = req.batchPlan_.BatchCount();
                Vector_<> chunkSums(chunks.BatchCount(), 0.0);
                Vector_<HardReplayBatchOut_> outs(nBatches);
                for (auto& o : outs)
                    o.counts_ = Vector_<size_t>(nDays, 0);
                auto positioned = PrepositionIrnBatches(req.prepared_.Simulation(), req.model_, req.batchPlan_, pricingOffset, scrambleKey);
                std::atomic<bool> failed{false};
                DispatchIndexedBatches(nBatches, [&](size_t b) {
                    if (failed.load(std::memory_order_relaxed))
                        return true;
                    Random_* batchRng = b < positioned.size() ? positioned[b].get() : nullptr;
                    if (!RunHardReplayBatch<PackT_>(req, kernel, inputs, passiveValues, normals, maxTilePacks, pricingOffset, scrambleKey,
                                                    req.batchPlan_.BatchAt(b), batchRng, chunks, &chunkSums, &outs[b]))
                        failed.store(true, std::memory_order_relaxed);
                    return true;
                });
                if (failed.load(std::memory_order_relaxed))
                    return false;
                return ReduceHardReplayOuts(chunkSums, outs, nDays, sumOut, sumSqOut, countsOut);
            }

            // ---- AMC (EXERCISE INTO) SIMD JIT lowering & execution ----

            void CheckAmcRequest(const PreparedScript_& prepared, bool aad, size_t paths) {
                const auto& sim = prepared.Simulation();
                Admit(JitAvailable() && AAD::CaptureEngine().jit_, "JIT unavailable");
                Admit(!AAD::ProfilingActive(), "AAD profiling");
                Admit(sim.compiled_.value_or(DEFAULT_COMPILED), "Compiled script disabled");
                Admit(sim.rsg_ != "irn", "AMC IRN generator");
                Admit(!aad || (!AAD::HasCallerRecording() && !AAD::Tape()->multi_), "AMC recording context");
                Admit(paths > 0, "Empty AMC request");
            }

            Scalar_ AddAmcPassiveParam(Path_* path, double value) {
                path->passiveValues_.push_back(value);
                return path->graph_.Param();
            }

            std::array<std::array<Scalar_, 4>, 3>
            BuildAmcFeaturePowers(Path_* path, const Values_& features, const ExerciseRegression_& fit, Scalar_ one) {
                const size_t nFeat = features.size();
                Admit(fit.means_.size() == nFeat && fit.sigmas_.size() == nFeat && fit.powers_.size() == fit.coefficients_.size() &&
                          fit.basisDegree_ >= 0 && fit.basisDegree_ <= 3 && nFeat <= 3,
                      "Invalid AMC JIT multivariate regression");
                std::array<std::array<Scalar_, 4>, 3> powers{};
                for (size_t f = 0; f < nFeat; ++f) {
                    Admit(fit.sigmas_[f] > 0.0, "Invalid AMC JIT regression scale");
                    powers[f][0] = one;
                    const auto z = (features[f] - AddAmcPassiveParam(path, fit.means_[f])) * AddAmcPassiveParam(path, 1.0 / fit.sigmas_[f]);
                    for (int p = 1; p <= fit.basisDegree_; ++p)
                        powers[f][p] = powers[f][p - 1] * z;
                }
                return powers;
            }

            Scalar_ EvaluateAmcMultivariate(Path_* path, const Values_& features, const ExerciseRegression_& fit, Scalar_ zero, Scalar_ one) {
                const auto powers = BuildAmcFeaturePowers(path, features, fit, one);
                const size_t nFeat = features.size();
                auto acc = zero;
                for (size_t term = 0; term < fit.coefficients_.size(); ++term) {
                    auto value = AddAmcPassiveParam(path, fit.coefficients_[term]);
                    for (size_t f = 0; f < nFeat; ++f)
                        if (const size_t deg = fit.powers_[term][f]; deg > 0)
                            value = value * powers[f][deg];
                    acc = acc + value;
                }
                return acc;
            }

            Scalar_ EvaluateAmcRegression(Path_* path, const Values_& features, const ExerciseRegression_& fit, Scalar_ zero, Scalar_ one) {
                if (!fit.powers_.empty())
                    return EvaluateAmcMultivariate(path, features, fit, zero, one);
                if (fit.coefficients_.empty())
                    return zero;
                if (fit.coefficients_.size() == 1)
                    return AddAmcPassiveParam(path, fit.coefficients_[0]);
                Admit(!features.empty() && fit.sigma_ > 0.0, "Invalid AMC JIT regression scale");
                const auto z = (features[0] - AddAmcPassiveParam(path, fit.mean_)) * AddAmcPassiveParam(path, 1.0 / fit.sigma_);
                auto acc = zero;
                for (size_t j = fit.coefficients_.size(); j-- > 0;)
                    acc = acc * z + AddAmcPassiveParam(path, fit.coefficients_[j]);
                return acc;
            }

            Values_ CollectAmcDayFeatures(const Path_& path,
                                          const State_& state,
                                          const JitAmcExerciseDay_& day,
                                          const JitAmcPolicyDay_& policy,
                                          size_t factors) {
                Values_ feats;
                feats.reserve(policy.columns_.size());
                const auto& gsrState = path.gsrStates_.at(day.stateSample_);
                for (const size_t col : policy.columns_) {
                    Admit(col < factors || col - factors < day.knownSlots_.size(), "Invalid AMC JIT feature column");
                    feats.push_back(col < factors ? gsrState.at(col) : state.vars_.at(day.knownSlots_[col - factors]));
                }
                return feats;
            }

            Scalar_ LowerAmcSmoothValue(Path_* path,
                                        const State_& state,
                                        const Vector_<JitAmcExerciseDay_>& days,
                                        const Vector_<JitAmcPolicyDay_>& policy,
                                        std::optional<size_t> selectedSlot,
                                        size_t factors,
                                        double smoothing) {
                auto& g = path->graph_;
                const auto zero = g.Literal(0.0), one = g.Literal(1.0);
                if (selectedSlot)
                    return state.vars_.at(*selectedSlot);
                Admit(smoothing > 0.0 && days.size() == policy.size(), "Invalid AMC JIT smoothing");
                const double half = 0.5 * smoothing, invW = 1.0 / smoothing;
                Scalar_ value = zero;
                for (size_t k = policy.size(); k-- > 0;) {
                    const auto feats = CollectAmcDayFeatures(*path, state, days[k], policy[k], factors);
                    const auto take = EvaluateAmcRegression(path, feats, *policy[k].take_, zero, one);
                    const auto wait = EvaluateAmcRegression(path, feats, *policy[k].wait_, zero, one);
                    const auto w = C2ExerciseRampJit(take, 0.0, invW, zero, one) * C2ExerciseRampJit(take - wait, -half, invW, zero, one);
                    value = value + w * (state.vars_.at(days[k].streamSlot_) - value);
                }
                return value;
            }

            State_ LowerAmcEvents(const PreparedScript_& prepared,
                                  const ScriptCompiled_& program,
                                  const AADBatchSettings_& settings,
                                  Path_* path,
                                  bool secondOrder = false) {
                auto& g = path->graph_;
                const auto zero = g.Literal(0.0), one = g.Literal(1.0);
                const size_t constBase = g.active_ - settings.nConstVars_;
                auto state = InitialEventState(prepared.Product(), &prepared, settings, path, constBase, zero, one);
                for (size_t i = 0; i < program.NodeStreams().size(); ++i) {
                    const size_t sampleId = prepared.Plan().EventToSample()[i];
                    const auto& sample = path->samples_.at(sampleId);
                    EventProgram_ ev{&prepared, nullptr, settings, program.NodeStreams()[i], program.ConstStreams()[i],
                                     path,      sampleId, sample,  zero,                     one,
                                     zero,      zero,     {},      constBase,                false,
                                     nullptr,   nullptr,  nullptr, 0,                        secondOrder};
                    ev.Lower(0, ev.ops_.size(), &state);
                }
                return state;
            }

            AADBatchSettings_ MakeAmcBatchSettings(const PreparedScript_& prepared, const AAD::GSR_<double>& model, size_t nPaths) {
                const auto& sim = prepared.Simulation();
                return {sim.rsg_,
                        sim.useBb_,
                        -1,
                        sim.smooth_,
                        nPaths,
                        model.Parameters().size(),
                        prepared.Product().ConstVarNames().size(),
                        prepared.PayOffIdx(),
                        sim.normalPrecision_,
                        false};
            }

            Path_ BuildAmcBasePath(const PreparedScript_& prepared,
                                   const AAD::GSR_<double>& model,
                                   const AADBatchSettings_& settings,
                                   const Vector_<>& consts,
                                   Vector_<>* inputsOut) {
                auto inputs = BindCoefficients(&model, prepared.TimeLine().size());
                Path_ path(prepared, settings, model, nullptr, &model, inputs, consts);
                AppendActiveInputs(model, true, consts, path.graph_.active_, &inputs);
                *inputsOut = std::move(inputs);
                return path;
            }

            template <class PackT_>
            bool ScatterAmcRecordLane(const JitAmcRecordRequest_& req, const PackT_* row, size_t lane, size_t idx) {
                size_t cursor = 0;
                for (size_t k = 0; k < req.days_.size(); ++k) {
                    auto& feats = *req.featuresOut_[k];
                    for (size_t f = 0; f < feats.size(); ++f) {
                        const double v = row[cursor++][lane];
                        if (!std::isfinite(v))
                            return false;
                        feats[f][idx] = v;
                    }
                    const double take = row[cursor++][lane];
                    const double num = row[cursor++][lane];
                    if (!std::isfinite(take) || !std::isfinite(num))
                        return false;
                    (*req.takeOut_[k])[idx] = take;
                    (*req.numeraireOut_[k])[idx] = num;
                }
                return true;
            }

            template <class PackT_>
            bool ScatterAmcRecordTile(
                const JitAmcRecordRequest_& req, const PackT_* outBuf, size_t packs, size_t basePath, size_t lastLanes, size_t outCount) {
                constexpr size_t LANES = PackLanes<PackT_>();
                for (size_t p = 0; p < packs; ++p) {
                    const size_t lanes = p + 1 == packs ? lastLanes : LANES;
                    const PackT_* row = outBuf + p * outCount;
                    for (size_t l = 0; l < lanes; ++l)
                        if (!ScatterAmcRecordLane(req, row, l, basePath + p * LANES + l))
                            return false;
                }
                return true;
            }

            template <class PackT_>
            bool RunAmcRecordBatch(const JitAmcRecordRequest_& req,
                                   const Kernel_& kernel,
                                   const Vector_<>& inputs,
                                   const std::vector<double>& passiveValues,
                                   size_t normals,
                                   size_t maxTilePacks,
                                   size_t outCount,
                                   const PathBatch_& batch) {
                constexpr size_t LANES = PackLanes<PackT_>();
                const auto& sim = req.prepared_.Simulation();
                auto random = CreateRNG(sim.rsg_, req.model_, sim.useBb_, req.scrambleKey_, sim.normalPrecision_);
                TlsJitLease_<PackT_> lease;
                auto& tls = lease.Get();
                tls.draws_.Resize(normals);
                EnsureAtLeast(&tls.space_, kernel.workspacePacks_);
                EnsureAtLeast(&tls.normalsBuf_, maxTilePacks * std::max<size_t>(1, normals));
                EnsureAtLeast(&tls.outBuf_, maxTilePacks * outCount);
                for (size_t i = 0; i < inputs.size(); ++i)
                    tls.space_[i].fill(inputs[i]);
                kernel.BindPassiveParams(tls.space_.data(), passiveValues);
                kernel.Prepare(tls.space_.data());
                if (random)
                    random->SkipTo(req.offset_ + batch.firstPath_);
                const size_t fullPacks = batch.pathCount_ / LANES;
                for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                    const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                    FillNormalTile(normals, tilePacks, random.get(), &tls.draws_, tls.normalsBuf_.data(), &tls.pack4Buf_);
                    kernel.ForwardBatch(tls.space_.data(), tls.normalsBuf_.data(), tilePacks, tls.outBuf_.data());
                    if (!ScatterAmcRecordTile(req, tls.outBuf_.data(), tilePacks, batch.firstPath_ + done * LANES, LANES, outCount))
                        return false;
                }
                if (const size_t tail = batch.pathCount_ % LANES; tail > 0) {
                    FillTailPack(normals, tail, random.get(), &tls.draws_, tls.normalsBuf_.data());
                    kernel.ForwardBatch(tls.space_.data(), tls.normalsBuf_.data(), 1, tls.outBuf_.data());
                    if (!ScatterAmcRecordTile(req, tls.outBuf_.data(), 1, batch.firstPath_ + fullPacks * LANES, tail, outCount))
                        return false;
                }
                return true;
            }

            template <class PackT_>
            bool RunAmcRecordWorkersTyped(const JitAmcRecordRequest_& req,
                                          const Kernel_& kernel,
                                          const Vector_<>& inputs,
                                          const std::vector<double>& passiveValues,
                                          size_t normals,
                                          size_t maxTilePacks,
                                          size_t outCount) {
                const BatchPlan_ batches(req.nPaths_, 1);
                std::atomic<bool> failed{false};
                RunSimulationBatches(ThreadPool_::GetInstance(), batches, nullptr, [&](size_t, const PathBatch_& batch, std::unique_ptr<Random_>) {
                    if (failed.load(std::memory_order_relaxed))
                        return;
                    if (!RunAmcRecordBatch<PackT_>(req, kernel, inputs, passiveValues, normals, maxTilePacks, outCount, batch))
                        failed.store(true, std::memory_order_relaxed);
                });
                return !failed.load(std::memory_order_relaxed);
            }

            template <class PackT_>
            bool RunAmcHardPriceBatch(const JitAmcPriceRequest_& req,
                                      const Kernel_& kernel,
                                      const Vector_<>& inputs,
                                      const std::vector<double>& passiveValues,
                                      size_t normals,
                                      size_t nDays,
                                      size_t maxTilePacks,
                                      std::optional<uint64_t> key,
                                      size_t offset,
                                      const PathBatch_& batch,
                                      const ChunkPlan_& chunks,
                                      Vector_<>* chunkSums,
                                      HardReplayBatchOut_* out) {
                const auto& sim = req.prepared_.Simulation();
                auto random = CreateRNG(sim.rsg_, req.model_, sim.useBb_, key, sim.normalPrecision_);
                TlsJitLease_<PackT_> lease;
                auto& tls = lease.Get();
                tls.draws_.Resize(normals);
                EnsureAtLeast(&tls.space_, kernel.workspacePacks_);
                EnsureAtLeast(&tls.normalsBuf_, maxTilePacks * std::max<size_t>(1, normals));
                EnsureAtLeast(&tls.outBuf_, maxTilePacks * (1 + nDays));
                for (size_t i = 0; i < inputs.size(); ++i)
                    tls.space_[i].fill(inputs[i]);
                kernel.BindPassiveParams(tls.space_.data(), passiveValues);
                kernel.Prepare(tls.space_.data());
                if (random)
                    random->SkipTo(offset + batch.firstPath_);
                for (size_t first = 0; first < batch.pathCount_; first += chunks.BatchSize()) {
                    const size_t cnt = std::min(chunks.BatchSize(), batch.pathCount_ - first);
                    double cSum = 0.0;
                    if (!RunHardReplayChunk(kernel, normals, nDays, maxTilePacks, cnt, random.get(), &tls.draws_, tls.space_.data(),
                                            tls.normalsBuf_.data(), tls.outBuf_.data(), &tls.pack4Buf_, &cSum, &out->sumSq_, &out->counts_))
                        return false;
                    (*chunkSums)[(batch.firstPath_ + first) / chunks.BatchSize()] = cSum;
                }
                return true;
            }

            template <class PackT_>
            bool RunAmcHardPriceReplicate(const JitAmcPriceRequest_& req,
                                          const Kernel_& kernel,
                                          const Vector_<>& inputs,
                                          const std::vector<double>& passiveValues,
                                          size_t normals,
                                          size_t maxTilePacks,
                                          size_t replicate,
                                          double* repSum,
                                          double* repSumSq,
                                          Vector_<size_t>* counts) {
                const size_t nDays = req.selectedSlot_ ? 0U : req.days_.size();
                const auto key = PricingScrambleKey(req.prepared_.Simulation(), replicate);
                const size_t offset = req.pricingOffset_ + replicate * req.nPaths_;
                const BatchPlan_ batches(req.nPaths_, 1);
                const ChunkPlan_ chunks(req.nPaths_);
                Vector_<> chunkSums(chunks.BatchCount(), 0.0);
                Vector_<HardReplayBatchOut_> outs(batches.BatchCount());
                for (auto& o : outs)
                    o.counts_ = Vector_<size_t>(nDays, 0);
                std::atomic<bool> failed{false};
                RunSimulationBatches(
                    ThreadPool_::GetInstance(), batches, nullptr, [&](size_t idx, const PathBatch_& batch, std::unique_ptr<Random_>) {
                        if (failed.load(std::memory_order_relaxed))
                            return;
                        if (!RunAmcHardPriceBatch<PackT_>(req, kernel, inputs, passiveValues, normals, nDays, maxTilePacks, key, offset, batch,
                                                          chunks, &chunkSums, &outs[idx]))
                            failed.store(true, std::memory_order_relaxed);
                    });
                if (failed.load(std::memory_order_relaxed))
                    return false;
                return ReduceHardReplayOuts(chunkSums, outs, nDays, repSum, repSumSq, counts);
            }

            template <class PackT_>
            void RunAmcAadReplicate(const Path_& path,
                                    const Kernel_& kernel,
                                    const JitAmcAadRequest_& req,
                                    const Vector_<>& inputs,
                                    size_t replicate,
                                    AADBatchValues_* accum) {
                constexpr size_t LANES = PackLanes<PackT_>();
                const auto& graph = path.graph_;
                const auto& sim = req.prepared_.Simulation();
                const auto key = PricingScrambleKey(sim, replicate);
                const size_t offset = req.pricingOffset_ + replicate * req.nPaths_;
                const size_t maxTilePacks = MaxTilePacks(graph.normals_);
                const ChunkPlan_ chunks(req.nPaths_);
                const size_t cap = ChunkPartialCapacity(chunks.BatchCount(), (1 + graph.active_) * sizeof(double));
                OrderedChunkResults_<AADBatchValues_> partials(MakeSimulationPartials(cap, [&] { return AADBatchValues_(graph.active_); }));
                const auto worker = [&](const auto& run) {
                    auto random = CreateRNG(sim.rsg_, req.model_, sim.useBb_, key, sim.normalPrecision_);
                    TlsJitLease_<PackT_> lease;
                    auto& tls = lease.Get();
                    tls.draws_.Resize(graph.normals_);
                    tls.risks_.Resize(graph.active_);
                    EnsureAtLeast(&tls.space_, kernel.workspacePacks_);
                    EnsureAtLeast(&tls.normalsBuf_, maxTilePacks * std::max<size_t>(1, graph.normals_));
                    auto* adjoints = tls.space_.data() + kernel.primalPacks_;
                    tls.space_[kernel.outputSeeds_[0]].fill(1.0);
                    for (size_t i = 0; i < graph.active_; ++i)
                        tls.space_[i].fill(inputs[i]);
                    kernel.BindPassiveParams(tls.space_.data(), path.passiveValues_);
                    kernel.Prepare(tls.space_.data());
                    run([&](const PathBatch_& batch, AADBatchValues_* values, std::unique_ptr<Random_>) {
                        std::fill(tls.risks_.begin(), tls.risks_.end(), 0.0);
                        if (random)
                            random->SkipTo(offset + batch.firstPath_);
                        double total = RunEvaluateFullPacks(graph, kernel, batch.pathCount_ / LANES, maxTilePacks, random.get(), &tls.draws_,
                                                            tls.space_.data(), adjoints, tls.normalsBuf_.data(), &tls.pack4Buf_, &tls.risks_);
                        total += RunEvaluateTailPack(graph, kernel, batch.pathCount_ % LANES, random.get(), &tls.draws_, tls.space_.data(), adjoints,
                                                     tls.normalsBuf_.data(), &tls.risks_);
                        values->aggregated_ = total;
                        for (size_t i = 0; i < graph.active_; ++i) {
                            Admit(std::isfinite(tls.risks_[i]), "Non-finite AMC JIT adjoint");
                            values->risks_[i] = tls.risks_[i];
                        }
                    });
                };
                RunChunkWorkers(ThreadPool_::GetInstance(), chunks, &partials, nullptr, worker, [&](const auto& partial) {
                    accum->aggregated_ += partial.aggregated_;
                    for (size_t i = 0; i < graph.active_; ++i)
                        accum->risks_[i] += partial.risks_[i];
                });
            }

            template <class PackT_>
            bool RunAmcPolicyDiffReplicate(const Path_& path,
                                           const Kernel_& kernel,
                                           const JitAmcPolicyDiffRequest_& req,
                                           const Vector_<>& inputs,
                                           size_t replicate,
                                           double* sumOut) {
                const auto& graph = path.graph_;
                const auto& sim = req.prepared_.Simulation();
                const auto key = PricingScrambleKey(sim, replicate);
                const size_t offset = req.pricingOffset_ + replicate * req.nPaths_;
                const size_t maxTilePacks = MaxTilePacks(graph.normals_);
                const ChunkPlan_ chunks(req.nPaths_);
                const size_t cap = ChunkPartialCapacity(chunks.BatchCount(), sizeof(double));
                OrderedChunkResults_<double> partials(MakeSimulationPartials(cap, [] { return 0.0; }));
                std::atomic<bool> failed{false};
                const auto worker = [&](const auto& run) {
                    auto random = CreateRNG(sim.rsg_, req.model_, sim.useBb_, key, sim.normalPrecision_);
                    TlsJitLease_<PackT_> lease;
                    auto& tls = lease.Get();
                    tls.draws_.Resize(graph.normals_);
                    EnsureAtLeast(&tls.space_, kernel.workspacePacks_);
                    EnsureAtLeast(&tls.normalsBuf_, maxTilePacks * std::max<size_t>(1, graph.normals_));
                    for (size_t i = 0; i < graph.active_; ++i)
                        tls.space_[i].fill(inputs[i]);
                    kernel.BindPassiveParams(tls.space_.data(), path.passiveValues_);
                    kernel.Prepare(tls.space_.data());
                    run([&](const PathBatch_& batch, double* value, std::unique_ptr<Random_>) {
                        if (failed.load(std::memory_order_relaxed))
                            return;
                        const PathBatch_ shifted{offset + batch.firstPath_, batch.pathCount_};
                        if (!RunForwardSumBatch(graph.normals_, kernel, maxTilePacks, shifted, random.get(), &tls.draws_, tls.space_.data(),
                                                tls.normalsBuf_.data(), &tls.pack4Buf_, value))
                            failed.store(true, std::memory_order_relaxed);
                    });
                };
                double sum = 0.0;
                RunChunkWorkers(ThreadPool_::GetInstance(), chunks, &partials, nullptr, worker, [&](double partial) { sum += partial; });
                if (failed.load(std::memory_order_relaxed) || !std::isfinite(sum))
                    return false;
                *sumOut = sum;
                return true;
            }

            void LowerAmcHardOutputs(const JitAmcPriceRequest_& req, const State_& state, Path_* path) {
                auto& g = path->graph_;
                const auto zero = g.Literal(0.0), one = g.Literal(1.0);
                if (req.selectedSlot_) {
                    g.AddOutput(state.vars_.at(*req.selectedSlot_).slot_);
                    return;
                }
                Values_ fired(req.days_.size(), zero);
                Scalar_ exercised = zero, pv = zero;
                for (size_t k = 0; k < req.days_.size(); ++k) {
                    const auto feats = CollectAmcDayFeatures(*path, state, req.days_[k], req.policy_[k], req.factors_);
                    const auto take = EvaluateAmcRegression(path, feats, *req.policy_[k].take_, zero, one);
                    const auto wait = EvaluateAmcRegression(path, feats, *req.policy_[k].wait_, zero, one);
                    const auto want = Select(CmpGt(take, zero), Select(CmpGt(take, wait), one, zero), zero);
                    const auto fire = Select(CmpEq(exercised, zero), want, zero);
                    fired[k] = fire;
                    const auto fireMask = CmpGt(fire, zero);
                    pv = Select(fireMask, state.vars_.at(req.days_[k].streamSlot_), pv);
                    exercised = Select(fireMask, one, exercised);
                }
                g.AddOutput(pv.slot_);
                AppendGraphOutputs(&g, fired);
            }
            void AppendAmcRecordOutputs(const JitAmcRecordRequest_& req, const State_& state, Path_* path) {
                for (const auto& day : req.days_) {
                    const auto& gs = path->gsrStates_.at(day.stateSample_);
                    for (size_t f = 0; f < req.factors_; ++f)
                        path->graph_.AddOutput(gs.at(f).slot_);
                    for (const size_t slot : day.knownSlots_)
                        path->graph_.AddOutput(state.vars_.at(slot).slot_);
                    path->graph_.AddOutput(state.vars_.at(day.streamSlot_).slot_);
                    path->graph_.AddOutput(path->samples_.at(day.stateSample_).numeraire_.slot_);
                }
            }
            bool RunHardReplayReplicates(const JitLsmcHardReplayRequest_& req,
                                         const Kernel_& kernel,
                                         const Vector_<>& inputs,
                                         const std::vector<double>& passiveValues,
                                         size_t normals,
                                         size_t maxTilePacks) {
                const size_t nPaths = req.batchPlan_.PathCount();
                double totalSum = 0.0, totalSumSq = 0.0;
                for (size_t r = 0; r < req.replicates_; ++r) {
                    const auto key =
                        req.replicates_ > 1 ? LsmcPricingScrambleKey(req.replicates_, req.pricingSeed_, r) : req.scrambleKey_;
                    const size_t offset = req.pricingOffset_ + r * nPaths;
                    double repSum = 0.0, repSumSq = 0.0;
                    const bool ok = kernel.lanes_ == 8
                                        ? RunHardReplayWorkersTyped<AAD::Jit::Pack512_>(req, kernel, inputs, passiveValues, normals, maxTilePacks,
                                                                                        offset, key, &repSum, &repSumSq, req.exerciseCountsOut_)
                                        : RunHardReplayWorkersTyped<AAD::Jit::Pack_>(req, kernel, inputs, passiveValues, normals, maxTilePacks,
                                                                                     offset, key, &repSum, &repSumSq, req.exerciseCountsOut_);
                    if (!ok)
                        return false;
                    totalSum += repSum;
                    totalSumSq += repSumSq;
                    if (req.replicates_ > 1 && req.replicateMeansOut_)
                        req.replicateMeansOut_->push_back(repSum / static_cast<double>(nPaths));
                }
                *req.sumOut_ = totalSum;
                *req.sumSqOut_ = totalSumSq;
                return std::isfinite(totalSum) && std::isfinite(totalSumSq);
            }
        } // namespace

        bool TryJitLsmcHardReplay(const JitLsmcHardReplayRequest_& req) {
            using namespace AAD::Jit;
            JitAttempt_ attempt("LSMC.HardReplay", req.execution_);
            try {
                Admit(JitAvailable() && req.compiled_ != nullptr && !req.regressions_.empty(), "Unsupported hard LSMC JIT replay");
                const auto& sim = req.prepared_.Simulation();
                const auto& product = req.prepared_.Product();
                const auto& consts = product.ConstVarValues();
                const AADBatchSettings_ settings{sim.rsg_,
                                                 sim.useBb_,
                                                 -1,
                                                 sim.smooth_,
                                                 req.batchPlan_.PathCount(),
                                                 req.model_.Parameters().size(),
                                                 product.ConstVarNames().size(),
                                                 product.PayOffIdx(),
                                                 sim.normalPrecision_,
                                                 false};
                const auto* rates = dynamic_cast<const AAD::GSR_<double>*>(&req.model_);
                auto inputs = BindCoefficients(rates, req.prepared_.TimeLine().size());
                Path_ path(req.prepared_, settings, req.model_, req.modelData_, rates, inputs, consts);
                RecordLsmcHardReplay(req, settings, &path);
                const auto& graph = path.graph_;
                const auto kernel = CompileWide(graph, EntryProfile_::FORWARD_BATCH);
                const size_t outCount = graph.OutputCount();
                const size_t maxTilePacks = MaxTilePacks(std::max(graph.normals_, outCount));
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), std::max<size_t>(1, req.batchPlan_.BatchCount()));
                const size_t bytes =
                    (kernel.workspacePacks_ + maxTilePacks * (std::max<size_t>(1, graph.normals_) + outCount)) * kernel.lanes_ * sizeof(double);
                Admit(bytes * workers <= 64U * 1024U * 1024U, "JIT hard replay memory limit");
                attempt.Compiled(kernel, bytes);
                AppendActiveInputs(req.model_, rates != nullptr, consts, graph.active_, &inputs);
                return attempt.Finish(RunHardReplayReplicates(req, kernel, inputs, path.passiveValues_, graph.normals_, maxTilePacks));
            } catch (const Unsupported_& unsupported) {
                return attempt.Fallback(unsupported.reason_);
            }
        }

        bool TryJitAmcRecord(const JitAmcRecordRequest_& req) {
            using namespace AAD::Jit;
            JitAttempt_ attempt("AMC.Training");
            try {
                if (req.prepared_.Simulation().aadEngine_ == "AADET")
                    return attempt.Fallback(nullptr);
                CheckAmcRequest(req.prepared_, false, req.nPaths_);
                Admit(!req.days_.empty(), "Empty AMC exercise schedule");
                const auto& consts = req.constants_ ? *req.constants_ : req.prepared_.Product().ConstVarValues();
                const auto settings = MakeAmcBatchSettings(req.prepared_, req.model_, req.nPaths_);
                Vector_<> inputs;
                auto path = BuildAmcBasePath(req.prepared_, req.model_, settings, consts, &inputs);
                const auto state = LowerAmcEvents(req.prepared_, req.prepared_.CompiledProgram(false), settings, &path);
                AppendAmcRecordOutputs(req, state, &path);
                // Nearly dependent columns can amplify a single rounding difference in direct QR.
                path.graph_.preserveOutputRounding_ =
                    req.nPaths_ <= RegressionQR::DIRECT_QR_ROWS &&
                    (req.factors_ > 1 || std::any_of(req.days_.begin(), req.days_.end(), [](const auto& day) { return !day.knownSlots_.empty(); }));
                const auto kernel = CompileWide(path.graph_, EntryProfile_::FORWARD_BATCH);
                const size_t outCount = path.graph_.OutputCount();
                const size_t maxTilePacks = MaxTilePacks(std::max(path.graph_.normals_, outCount));
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), BatchPlan_(req.nPaths_, 1).BatchCount());
                const size_t bytes =
                    (kernel.workspacePacks_ + maxTilePacks * (std::max<size_t>(1, path.graph_.normals_) + outCount)) * kernel.lanes_ * sizeof(double);
                Admit(bytes * std::max<size_t>(1, workers) <= 64U * 1024U * 1024U, "AMC JIT record memory limit");
                attempt.Compiled(kernel, bytes);
                if (kernel.lanes_ == 8)
                    return attempt.Finish(RunAmcRecordWorkersTyped<AAD::Jit::Pack512_>(req, kernel, inputs, path.passiveValues_, path.graph_.normals_,
                                                                                       maxTilePacks, outCount));
                return attempt.Finish(RunAmcRecordWorkersTyped<AAD::Jit::Pack_>(req, kernel, inputs, path.passiveValues_, path.graph_.normals_,
                                                                                maxTilePacks, outCount));
            } catch (const Unsupported_& unsupported) {
                return attempt.Fallback(unsupported.reason_);
            }
        }

        bool TryJitAmcPrice(const JitAmcPriceRequest_& req) {
            using namespace AAD::Jit;
            JitAttempt_ attempt("AMC.Price", req.execution_);
            try {
                if (req.prepared_.Simulation().aadEngine_ == "AADET")
                    return attempt.Fallback(nullptr);
                CheckAmcRequest(req.prepared_, false, req.nPaths_);
                const auto& consts = req.prepared_.Product().ConstVarValues();
                const auto settings = MakeAmcBatchSettings(req.prepared_, req.model_, req.nPaths_);
                Vector_<> inputs;
                auto path = BuildAmcBasePath(req.prepared_, req.model_, settings, consts, &inputs);
                const auto state = LowerAmcEvents(req.prepared_, req.prepared_.CompiledProgram(false), settings, &path);
                LowerAmcHardOutputs(req, state, &path);
                const auto& g = path.graph_;
                const auto kernel = CompileWide(g, EntryProfile_::FORWARD_BATCH);
                const size_t outCount = g.OutputCount();
                const size_t maxTilePacks = MaxTilePacks(std::max(g.normals_, outCount));
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), BatchPlan_(req.nPaths_, 1).BatchCount());
                const size_t bytes =
                    (kernel.workspacePacks_ + maxTilePacks * (std::max<size_t>(1, g.normals_) + outCount)) * kernel.lanes_ * sizeof(double);
                Admit(bytes * std::max<size_t>(1, workers) <= 64U * 1024U * 1024U, "AMC JIT price memory limit");
                attempt.Compiled(kernel, bytes);
                double totalSum = 0.0, totalSumSq = 0.0;
                Vector_<size_t> totalCounts(req.days_.size(), 0);
                Vector_<> repMeans;
                for (size_t r = 0; r < req.replicates_; ++r) {
                    double repSum = 0.0, repSumSq = 0.0;
                    const bool ok = kernel.lanes_ == 8
                                        ? RunAmcHardPriceReplicate<AAD::Jit::Pack512_>(req, kernel, inputs, path.passiveValues_, g.normals_,
                                                                                       maxTilePacks, r, &repSum, &repSumSq, &totalCounts)
                                        : RunAmcHardPriceReplicate<AAD::Jit::Pack_>(req, kernel, inputs, path.passiveValues_, g.normals_,
                                                                                    maxTilePacks, r, &repSum, &repSumSq, &totalCounts);
                    if (!ok)
                        return attempt.Finish(false);
                    totalSum += repSum;
                    totalSumSq += repSumSq;
                    if (req.replicates_ > 1)
                        repMeans.push_back(repSum / static_cast<double>(req.nPaths_));
                }
                *req.sumOut_ = totalSum;
                *req.sumSqOut_ = totalSumSq;
                *req.exerciseCountsOut_ = std::move(totalCounts);
                *req.replicateMeansOut_ = std::move(repMeans);
                return attempt.Finish(true);
            } catch (const Unsupported_& unsupported) {
                return attempt.Fallback(unsupported.reason_);
            }
        }

        bool TryJitAmcPriceAad(const JitAmcAadRequest_& req) {
            using namespace AAD::Jit;
            JitAttempt_ attempt("AMC.AAD", req.execution_, true);
            try {
                if (req.prepared_.Simulation().aadEngine_ == "AADET")
                    return attempt.Fallback(nullptr);
                CheckAmcRequest(req.prepared_, true, req.nPaths_);
                const auto start = std::chrono::steady_clock::now();
                const auto& consts = req.prepared_.Product().ConstVarValues();
                const auto settings = MakeAmcBatchSettings(req.prepared_, req.model_, req.nPaths_);
                Vector_<> inputs;
                auto path = BuildAmcBasePath(req.prepared_, req.model_, settings, consts, &inputs);
                const auto state = LowerAmcEvents(req.prepared_, req.prepared_.CompiledProgram(true), settings, &path);
                path.graph_.root_ =
                    LowerAmcSmoothValue(&path, state, req.days_, req.policy_, req.selectedSlot_, req.factors_, req.smoothing_).slot_;
                const auto& graph = path.graph_;
                const auto kernel = CompileWide(graph, EntryProfile_::AAD_BATCH);
                if (!kernel.cacheHit_)
                    AAD::Jit::CountCompile(kernel.codeBytes_, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), ChunkPlan_(req.nPaths_).BatchCount());
                const size_t bytes =
                    (kernel.workspacePacks_ + MaxTilePacks(graph.normals_) * std::max<size_t>(1, graph.normals_)) * kernel.lanes_ * sizeof(double) +
                    graph.active_ * sizeof(double);
                Admit(bytes * std::max<size_t>(1, workers) <= 64U * 1024U * 1024U, "AMC JIT AAD memory limit");
                attempt.Compiled(kernel, bytes);
                AADBatchValues_ accum(graph.active_);
                for (size_t r = 0; r < req.replicates_; ++r) {
                    if (kernel.lanes_ == 8)
                        RunAmcAadReplicate<AAD::Jit::Pack512_>(path, kernel, req, inputs, r, &accum);
                    else
                        RunAmcAadReplicate<AAD::Jit::Pack_>(path, kernel, req, inputs, r, &accum);
                }
                const double denom = static_cast<double>(req.nPaths_ * req.replicates_);
                for (double& risk : accum.risks_)
                    risk /= denom;
                PullbackRates(req.prepared_, req.modelData_, settings, accum.risks_, req.risksOut_);
                *req.aggregatedOut_ = accum.aggregated_ / static_cast<double>(req.replicates_);
                AAD::Jit::CountSweep(true);
                return attempt.Finish(true);
            } catch (const Unsupported_& unsupported) {
                *req.aggregatedOut_ = 0.0;
                std::fill(req.risksOut_->begin(), req.risksOut_->end(), 0.0);
                return attempt.Fallback(unsupported.reason_);
            }
        }

        bool TryJitAmcPolicyDiff(const JitAmcPolicyDiffRequest_& req) {
            using namespace AAD::Jit;
            JitAttempt_ attempt("AMC.PolicyDiff");
            try {
                if (req.prepared_.Simulation().aadEngine_ == "AADET")
                    return attempt.Fallback(nullptr);
                CheckAmcRequest(req.prepared_, false, req.nPaths_);
                const auto& consts = req.constants_ ? *req.constants_ : req.prepared_.Product().ConstVarValues();
                const auto settings = MakeAmcBatchSettings(req.prepared_, req.model_, req.nPaths_);
                Vector_<> inputs;
                auto path = BuildAmcBasePath(req.prepared_, req.model_, settings, consts, &inputs);
                const auto state = LowerAmcEvents(req.prepared_, req.prepared_.CompiledProgram(false), settings, &path);
                const auto retrained =
                    LowerAmcSmoothValue(&path, state, req.days_, req.retrained_, req.selectedSlot_, req.factors_, req.smoothing_);
                const auto frozen = LowerAmcSmoothValue(&path, state, req.days_, req.frozen_, req.selectedSlot_, req.factors_, req.smoothing_);
                path.graph_.root_ = (retrained - frozen).slot_;
                const auto& graph = path.graph_;
                const auto kernel = CompileWide(graph, EntryProfile_::FORWARD_BATCH_SUM);
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), ChunkPlan_(req.nPaths_).BatchCount());
                const size_t bytes =
                    (kernel.workspacePacks_ + MaxTilePacks(graph.normals_) * std::max<size_t>(1, graph.normals_)) * kernel.lanes_ * sizeof(double);
                Admit(bytes * std::max<size_t>(1, workers) <= 64U * 1024U * 1024U, "AMC JIT policy diff memory limit");
                attempt.Compiled(kernel, bytes);
                double sum = 0.0;
                for (size_t r = 0; r < req.replicates_; ++r) {
                    double repSum = 0.0;
                    const bool ok = kernel.lanes_ == 8
                                        ? RunAmcPolicyDiffReplicate<AAD::Jit::Pack512_>(path, kernel, req, inputs, r, &repSum)
                                        : RunAmcPolicyDiffReplicate<AAD::Jit::Pack_>(path, kernel, req, inputs, r, &repSum);
                    if (!ok)
                        return attempt.Finish(false);
                    sum += repSum;
                }
                *req.diffOut_ = sum / static_cast<double>(req.replicates_ * req.nPaths_);
                return attempt.Finish(std::isfinite(*req.diffOut_));
            } catch (const Unsupported_& unsupported) {
                return attempt.Fallback(unsupported.reason_);
            }
        }

        bool TryJitAmcSecondOrder(const JitAmcSecondOrderRequest_& req) {
            using namespace AAD::Jit;
            try {
                if (req.prepared_.Simulation().aadEngine_ == "AADET") {
                    Detail::ReportJit("AMC.SecondOrder", req.result_->aad_);
                    return false;
                }
                CheckAmcRequest(req.prepared_, true, req.nPaths_);
                Admit(ResolveSweep(false, 1) && !req.secondOrderCols_.empty(), "Unsupported AMC second-order JIT");
                Admit(!req.prepared_.Simulation().lsmcSecondOrderRecordingCapacityBudgetBytes_.has_value(), "AMC second-order capacity budget");
                const auto start = std::chrono::steady_clock::now();
                const auto& consts = req.prepared_.Product().ConstVarValues();
                const auto settings = MakeAmcBatchSettings(req.prepared_, req.model_, req.nPaths_);
                const auto coeffs = BindCoefficients(&req.model_, req.prepared_.TimeLine().size());
                Path_ path(&req.prepared_, req.prepared_.TimeLine(), settings, req.model_, &req.modelData_, &req.model_, coeffs, consts, true);
                const auto state = LowerAmcEvents(req.prepared_, req.prepared_.CompiledProgram(true), settings, &path, true);
                path.graph_.root_ =
                    LowerAmcSmoothValue(&path, state, req.days_, req.policy_, req.selectedSlot_, req.factors_, req.smoothing_).slot_;
                Vector_<> inputs;
                AppendActiveInputs(req.model_, false, consts, path.graph_.active_, &inputs);
                ExecuteSecondOrderChunks(path, req.model_, inputs, settings, req.secondOrderCols_, req.pricingOffset_, req.replicates_,
                                         req.prepared_.Simulation().lsmcPricingSeed_, start, req.result_);
                Detail::ReportJit("AMC.SecondOrder", req.result_->aad_);
                return true;
            } catch (const Unsupported_& unsupported) {
                req.result_->aggregated_ = 0.0;
                std::fill(req.result_->risks_.begin(), req.result_->risks_.end(), 0.0);
                std::fill(req.result_->secondOrderRisks_.begin(), req.result_->secondOrderRisks_.end(), 0.0);
                SetFallbackExecution(unsupported.reason_, &req.result_->aad_);
                Detail::ReportJit("AMC.SecondOrder", req.result_->aad_);
                return false;
            }
        }

        bool TryJitLsmcTraining(const JitLsmcTrainingRequest_& req) {
            using namespace AAD::Jit;
            JitAttempt_ attempt("LSMC.Training");
            try {
                CheckTrainingRequest(req);
                const auto& simulation = req.prepared_.Simulation();
                const auto& product = req.prepared_.Product();
                const auto& consts = req.constValues_ ? *req.constValues_ : product.ConstVarValues();
                const AADBatchSettings_ settings{simulation.rsg_,
                                                 simulation.useBb_,
                                                 -1,
                                                 simulation.smooth_,
                                                 req.batchPlan_.PathCount(),
                                                 req.model_.Parameters().size(),
                                                 product.ConstVarNames().size(),
                                                 product.PayOffIdx(),
                                                 simulation.normalPrecision_,
                                                 false};
                const auto* rates = dynamic_cast<const AAD::GSR_<double>*>(&req.model_);
                auto inputs = BindCoefficients(rates, req.prepared_.TimeLine().size());
                Path_ path(req.prepared_, settings, req.model_, req.modelData_, rates, inputs, consts);
                RecordLsmcTraining(req, settings, &path);
                const auto& graph = path.graph_;
                const auto kernel = CompileWide(graph, EntryProfile_::FORWARD_BATCH);
                const size_t outCount = graph.OutputCount();
                const size_t maxTilePacks = MaxTilePacks(std::max(graph.normals_, outCount));
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), std::max<size_t>(1, req.batchPlan_.BatchCount()));
                const size_t packBytes = kernel.lanes_ * sizeof(double);
                const size_t bytes = (kernel.workspacePacks_ + maxTilePacks * (std::max<size_t>(1, graph.normals_) + outCount)) * packBytes;
                Admit(bytes * workers <= 64 * 1024 * 1024, "JIT training memory limit");
                attempt.Compiled(kernel, bytes);
                AppendActiveInputs(req.model_, rates, consts, graph.active_, &inputs);
                if (req.batchPlan_.BatchCount() == 0)
                    return attempt.Finish(true);
                if (kernel.lanes_ == 8)
                    return attempt.Finish(RunTrainingWorkersTyped<AAD::Jit::Pack512_>(req, kernel, inputs, path.passiveValues_, graph.normals_,
                                                                                      maxTilePacks, outCount));
                return attempt.Finish(
                    RunTrainingWorkersTyped<AAD::Jit::Pack_>(req, kernel, inputs, path.passiveValues_, graph.normals_, maxTilePacks, outCount));
            } catch (const Unsupported_& unsupported) {
                return attempt.Fallback(unsupported.reason_);
            }
        }

        bool TryJitLsmcValue(const JitLsmcValueRequest_& req) {
            using namespace AAD::Jit;
            JitAttempt_ attempt("LSMC.PolicyValue");
            try {
                const auto& simulation = req.prepared_.Simulation();
                const auto& product = req.prepared_.Product();
                const auto& consts = req.constValues_ ? *req.constValues_ : product.ConstVarValues();
                const AADBatchSettings_ settings{simulation.rsg_,
                                                 simulation.useBb_,
                                                 -1,
                                                 simulation.smooth_,
                                                 req.nPaths_,
                                                 req.model_.Parameters().size(),
                                                 product.ConstVarNames().size(),
                                                 product.PayOffIdx(),
                                                 simulation.normalPrecision_,
                                                 simulation.usePassiveConstants_};
                CheckPath(product, &req.prepared_, req.compiled_, settings, &req.exercise_);
                const auto* rates = dynamic_cast<const AAD::GSR_<double>*>(&req.model_);
                auto inputs = BindCoefficients(rates, req.prepared_.TimeLine().size());
                Path_ path(req.prepared_, settings, req.model_, &req.modelData_, rates, inputs, consts);
                Record(product, &req.prepared_, &req.modelData_, *req.compiled_, settings, &req.exercise_, &path);
                const auto& graph = path.graph_;
                const auto kernel = CompileWide(graph, EntryProfile_::FORWARD_BATCH);
                const size_t workers = std::min(ThreadPool_::GetInstance()->NumThreads(), ChunkPlan_(settings.nPaths_).BatchCount());
                const size_t maxTilePacks = MaxTilePacks(graph.normals_);
                const size_t packBytes = kernel.lanes_ * sizeof(double);
                const size_t bytes = (kernel.workspacePacks_ + maxTilePacks * (std::max<size_t>(1, graph.normals_) + 1)) * packBytes;
                Admit(bytes * workers <= 64 * 1024 * 1024, "JIT value memory limit");
                attempt.Compiled(kernel, bytes);
                AppendActiveInputs(req.model_, rates, consts, graph.active_, &inputs);
                const auto count =
                    req.exercise_.replicates_ > 1 ? req.exercise_.replicates_ : static_cast<size_t>(simulation.lsmcRqmcReplicates_.value_or(1));
                const auto seed = req.exercise_.pricingSeed_ ? req.exercise_.pricingSeed_ : simulation.lsmcPricingSeed_;
                double sum = 0.0;
                for (size_t r = 0; r < count; ++r) {
                    const PricingStream_ stream{req.exercise_.offset_ + r * req.nPaths_, LsmcPricingScrambleKey(count, seed, r), true};
                    double value = 0.0;
                    if (!EvaluateForwardValue(path, kernel, req.model_, inputs, settings, stream, &value))
                        return attempt.Finish(false);
                    sum += value;
                }
                *req.value_ = sum / static_cast<double>(count);
                return attempt.Finish(std::isfinite(*req.value_));
            } catch (const Unsupported_& unsupported) {
                return attempt.Fallback(unsupported.reason_);
            }
        }

        namespace {
            struct PortfolioRowSlice_ {
                size_t constOffset_ = 0;
                size_t constCount_ = 0;
            };

            struct PortfolioRows_ {
                std::vector<size_t> seeds_;
                std::vector<size_t> row_;
                std::vector<PortfolioRowSlice_> slices_;

                PortfolioRows_(const Kernel_& kernel,
                               bool jacobian,
                               const Vector_<size_t>& outputEvaluators,
                               const std::vector<size_t>& constOffsets,
                               const std::vector<size_t>& constCounts) {
                    if (!jacobian)
                        return;
                    // Live outputs share a slot only when graph simplification proved them identical.
                    const auto& outputs = kernel.outputs_;
                    row_.reserve(outputs.size());
                    seeds_.reserve(outputs.size());
                    slices_.reserve(outputs.size());
                    for (size_t k = 0; k < outputs.size(); ++k) {
                        const auto it = std::find(outputs.begin(), outputs.begin() + k, outputs[k]);
                        const size_t first = static_cast<size_t>(it - outputs.begin());
                        if (first == k) {
                            seeds_.push_back(kernel.outputSeeds_[k]);
                            const size_t t = outputEvaluators[k];
                            slices_.push_back({constOffsets[t], constCounts[t]});
                        }
                        row_.push_back(first == k ? seeds_.size() - 1 : row_[first]);
                    }
                }
            };

            struct PortfolioPlan_ {
                const PreparedScript_* rep_;
                Handle_<ModelData_> modelData_;
                std::unique_ptr<AAD::Model_<double>> model_;
                const AAD::GSR_<double>* rates_ = nullptr;
                std::vector<size_t> constOffsets_;
                std::vector<size_t> constCounts_;
                size_t modelActive_ = 0;
                size_t totalConsts_ = 0;
                Vector_<> inputs_;
                Path_ path_;
                Kernel_ kernel_;
                size_t maxTilePacks_ = 1;
                PortfolioRows_ rows_;
            };

            void CheckPortfolioTrade(const PreparedScript_& trade) {
                Admit(trade.Product().PastEvents().empty() || trade.Product().VectorValues().empty(),
                      "Portfolio vector history requires ordered reduction");
                Admit(!trade.Product().ContainsExercise() && trade.Simulation().compiled_.value_or(DEFAULT_COMPILED),
                      "Unsupported portfolio trade");
            }

            void CheckPortfolioContext(const JitPortfolioSelection_& sel, bool passive) {
                Admit(JitAvailable() && !sel.tradePositions_.empty() && !sel.outputs_.empty(), "Native portfolio JIT unavailable");
                Admit(!AAD::ProfilingActive() && (passive || !AAD::HasCallerRecording()), "Native recording context");
            }

            void CheckPortfolioTrades(const JitPortfolioSelection_& sel, bool passive = false) {
                CheckPortfolioContext(sel, passive);
                const auto& sim = sel.portfolio_.Trades()[sel.tradePositions_.front()].Simulation();
                const bool aadOk = passive || sim.enableAad_;
                Admit(aadOk && sim.compiled_.value_or(DEFAULT_COMPILED), "Unsupported portfolio JIT settings");
                for (const size_t pos : sel.tradePositions_)
                    CheckPortfolioTrade(sel.portfolio_.Trades()[pos]);
            }

            void LowerPortfolioTrades(const JitPortfolioSelection_& sel,
                                      const ModelData_& modelData,
                                      size_t modelActive,
                                      const std::vector<size_t>& constOffsets,
                                      bool passive,
                                      Path_* path) {
                auto& graph = path->graph_;
                const auto zero = graph.Literal(0.0), one = graph.Literal(1.0);
                const auto* pair = dynamic_cast<const CorrelatedBSModelData_*>(&modelData);
                std::vector<State_> states(sel.tradePositions_.size());
                for (size_t t = 0; t < sel.tradePositions_.size(); ++t) {
                    const auto& trade = sel.portfolio_.Trades()[sel.tradePositions_[t]];
                    const auto& product = trade.Product();
                    const auto& sim = trade.Simulation();
                    const auto& program = trade.CompiledProgram(!passive);
                    const AADBatchSettings_ ts{sim.rsg_, sim.useBb_, -1, sim.smooth_, 1, 0, product.ConstVarNames().size(), product.PayOffIdx()};
                    const size_t cBase = modelActive + constOffsets[t];
                    auto& st = states[t];
                    st = InitialEventState(product, &trade, ts, path, cBase, zero, one);
                    for (size_t i = 0; i < program.NodeStreams().size(); ++i) {
                        const size_t sampleId = trade.Plan().EventToSample()[i];
                        const auto& sample = path->samples_.at(sampleId);
                        EventProgram_ event{&trade, pair, ts,   program.NodeStreams()[i], program.ConstStreams()[i], path,  sampleId,
                                            sample, zero, one,  zero,                     zero,                      {},    cBase,
                                            false};
                        event.Lower(0, event.ops_.size(), &st);
                    }
                }
                for (size_t k = 0; k < sel.outputs_.size(); ++k) {
                    const size_t evalIdx = sel.outputEvaluators_[k];
                    graph.AddOutput(states[evalIdx].vars_.at(sel.outputs_[k].coordinate_.slot_).slot_);
                }
            }

            size_t CollectPortfolioConstants(const JitPortfolioSelection_& sel,
                                             std::vector<size_t>* constOffsets,
                                             std::vector<size_t>* constCounts,
                                             Vector_<>* allConsts) {
                size_t totalConsts = 0;
                for (const size_t pos : sel.tradePositions_) {
                    const auto& cv = sel.portfolio_.Trades()[pos].Product().ConstVarValues();
                    constOffsets->push_back(totalConsts);
                    constCounts->push_back(cv.size());
                    totalConsts += cv.size();
                    for (const double v : cv)
                        allConsts->push_back(v);
                }
                return totalConsts;
            }

            size_t CheckPortfolioWorkerMemory(const Kernel_& kernel,
                                              const Graph_& graph,
                                              size_t maxTilePacks,
                                              size_t uniqueSeeds,
                                              bool jacobian,
                                              bool passive) {
                const size_t rows = graph.OutputCount();
                const size_t workers = std::max<size_t>(1, ThreadPool_::GetInstance()->NumThreads());
                const size_t packBytes = kernel.lanes_ * sizeof(double);
                const size_t tileSpan = std::max<size_t>(1, graph.normals_);
                const size_t bytes = (kernel.workspacePacks_ + maxTilePacks * tileSpan) * packBytes;
                Admit(bytes * workers <= 64 * 1024 * 1024, "Portfolio JIT worker memory limit");
                if (passive)
                    return bytes + rows * packBytes;
                const size_t perActive = jacobian ? uniqueSeeds * (packBytes + sizeof(double)) : sizeof(double);
                return bytes + rows * packBytes + graph.active_ * perActive;
            }

            PortfolioPlan_ BuildPortfolioPlan(const JitPortfolioSelection_& sel, bool jacobian, bool passive = false) {
                const auto start = std::chrono::steady_clock::now();
                CheckPortfolioTrades(sel, passive);
                const auto& rep = sel.portfolio_.Trades()[sel.tradePositions_.front()];
                const auto& sim = rep.Simulation();
                const auto modelData = sel.portfolio_.Portfolio()->Models()[sel.portfolio_.Groups()[sel.group_].modelOwner_];
                auto model = CreateModel<double>(modelData);
                model->Allocate(rep.TimeLine(), rep.DefLine());
                model->Init(rep.TimeLine(), rep.DefLine());
                if (sel.modelInputs_)
                    sel.modelInputs_->ValidateExtent(model->Parameters().size());
                const auto* rates = dynamic_cast<const AAD::GSR_<double>*>(model.get());
                Admit(passive || !rates || !AAD::Tape()->multi_, "GSR portfolio pullback requires scalar tape mode");
                std::vector<size_t> constOffsets, constCounts;
                Vector_<> allConsts;
                const size_t totalConsts = CollectPortfolioConstants(sel, &constOffsets, &constCounts, &allConsts);
                const AADBatchSettings_ settings{
                    sim.rsg_, sim.useBb_, -1, sim.smooth_, 1, model->Parameters().size(), totalConsts, 0, sim.normalPrecision_, false};
                auto inputs = BindCoefficients(rates, rep.TimeLine().size());
                Path_ path(rep, settings, *model, modelData.get(), rates, inputs, allConsts);
                const size_t modelActive = path.graph_.active_ - totalConsts;
                LowerPortfolioTrades(sel, *modelData, modelActive, constOffsets, passive, &path);
                path.graph_.portfolio_ = !passive;
                const EntryProfile_ profile = passive ? EntryProfile_::FORWARD_BATCH_SUM : EntryProfile_::ALL;
                const auto kernel = CompileWide(path.graph_, profile);
                const size_t maxTilePacks = MaxTilePacks(path.graph_.normals_);
                PortfolioRows_ unique(kernel, jacobian, sel.outputEvaluators_, constOffsets, constCounts);
                const size_t totalBytes = CheckPortfolioWorkerMemory(kernel, path.graph_, maxTilePacks, unique.seeds_.size(), jacobian, passive);
                *sel.execution_ =
                    MakeJitExecution(kernel, totalBytes, std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
                if (passive)
                    sel.execution_->engine_.clear();
                AppendActiveInputs(*model, rates, allConsts, path.graph_.active_, &inputs);
                return {&rep,
                        modelData,
                        std::move(model),
                        rates,
                        std::move(constOffsets),
                        std::move(constCounts),
                        modelActive,
                        totalConsts,
                        std::move(inputs),
                        std::move(path),
                        kernel,
                        maxTilePacks,
                        std::move(unique)};
            }

            Vector_<> PullbackPortfolioModelRow(const PortfolioPlan_& plan, const Vector_<>& rawRisks) {
                if (!plan.rates_)
                    return Vector_<>(rawRisks.begin(), rawRisks.begin() + static_cast<ptrdiff_t>(plan.modelActive_));
                const auto& sim = plan.rep_->Simulation();
                const AADBatchSettings_ settings{sim.rsg_,
                                                 sim.useBb_,
                                                 -1,
                                                 sim.smooth_,
                                                 1,
                                                 plan.model_->Parameters().size(),
                                                 plan.totalConsts_,
                                                 0,
                                                 sim.normalPrecision_,
                                                 false};
                Vector_<> pulled(plan.model_->Parameters().size() + plan.totalConsts_, 0.0);
                PullbackRates(*plan.rep_, *plan.modelData_, settings, rawRisks, &pulled);
                return Vector_<>(pulled.begin(), pulled.begin() + static_cast<ptrdiff_t>(plan.model_->Parameters().size()));
            }

            Vector_<> ProjectPortfolioVector(const Vector_<>& src, size_t offset, size_t count, const PortfolioInputColumns_* columns) {
                const size_t n = columns ? columns->Size() : count;
                Vector_<> dst;
                dst.reserve(n);
                for (size_t col = 0; col < n; ++col)
                    dst.push_back(src[offset + (columns ? columns->Original(col) : col)]);
                return dst;
            }

            void WritePortfolioMatrixRow(Matrix_<double>* dst,
                                         size_t row,
                                         const Vector_<>& src,
                                         size_t offset,
                                         size_t count,
                                         const PortfolioInputColumns_* columns) {
                const size_t n = columns ? columns->Size() : count;
                for (size_t col = 0; col < n; ++col)
                    (*dst)(static_cast<int>(row), static_cast<int>(col)) = src[offset + (columns ? columns->Original(col) : col)];
            }

            template <class R_> void FillPortfolioCounters(size_t paths, size_t tradeCount, const Vector_<size_t>& positions, R_* result) {
                result->tradePositions_ = positions;
                result->generatedScenarios_ = paths;
                result->evaluatorCalls_ = paths * tradeCount;
                result->suffixReversals_ = paths;
                result->prefixReversals_ = 1;
            }

            template <class PackT_> void ZeroPackBuffer(std::vector<PackT_>* buf) {
                for (auto& pack : *buf)
                    pack.fill(0.0);
            }

            template <class PackT_> void SumComponentLanes(const std::vector<PackT_>& outAcc, size_t lanes, Vector_<double>* componentSums) {
                for (size_t k = 0; k < outAcc.size(); ++k)
                    for (size_t lane = 0; lane < lanes; ++lane)
                        (*componentSums)[k] += outAcc[k][lane];
            }

            template <class PackT_>
            void SumJacobianSlice(size_t nOut,
                                  size_t active,
                                  size_t lanes,
                                  const std::vector<PackT_>& outAcc,
                                  const std::vector<PackT_>& rowAdjoints,
                                  Vector_<double>* componentSums,
                                  std::vector<Vector_<double>>* rowRisks) {
                SumComponentLanes(outAcc, lanes, componentSums);
                for (size_t k = 0; k < nOut; ++k)
                    SumLanes(active, lanes, rowAdjoints.data() + k * active, &(*rowRisks)[k]);
            }

            template <class PackT_>
            void RunWeightedPacks(const PortfolioPlan_& plan,
                                  const PathBatch_& batch,
                                  Random_* random,
                                  Vector_<>* draws,
                                  std::vector<PackT_>* space,
                                  std::vector<PackT_>* normalsBuf,
                                  std::vector<PackT_>* outAcc,
                                  std::vector<AAD::Jit::Pack_>* pack4Buf,
                                  Vector_<double>* componentSums,
                                  Vector_<double>* risks) {
                constexpr size_t LANES = PackLanes<PackT_>();
                const auto& graph = plan.path_.graph_;
                const auto& kernel = plan.kernel_;
                auto* adjoints = space->data() + kernel.primalPacks_;
                std::fill(risks->begin(), risks->end(), 0.0);
                std::fill(componentSums->begin(), componentSums->end(), 0.0);
                if (random)
                    random->SkipNormalTo(batch.firstPath_);
                const size_t fullPacks = batch.pathCount_ / LANES;
                if (fullPacks > 0) {
                    kernel.ClearAdjoints(space->data());
                    ZeroPackBuffer(outAcc);
                    for (size_t done = 0; done < fullPacks; done += plan.maxTilePacks_) {
                        const size_t tilePacks = std::min(plan.maxTilePacks_, fullPacks - done);
                        FillNormalTile(graph.normals_, tilePacks, random, draws, normalsBuf->data(), pack4Buf);
                        Admit(kernel.RunBatch(space->data(), normalsBuf->data(), tilePacks, outAcc->data()) == 0, "Invalid portfolio JIT batch");
                    }
                    SumComponentLanes(*outAcc, LANES, componentSums);
                    SumLanes(graph.active_, LANES, adjoints, risks);
                }
                if (const size_t tail = batch.pathCount_ % LANES; tail > 0) {
                    kernel.ClearAdjoints(space->data());
                    ZeroPackBuffer(outAcc);
                    FillTailPack(graph.normals_, tail, random, draws, normalsBuf->data());
                    Admit(kernel.RunBatch(space->data(), normalsBuf->data(), 1, outAcc->data()) == 0, "Invalid portfolio JIT tail");
                    SumComponentLanes(*outAcc, tail, componentSums);
                    SumLanes(graph.active_, tail, adjoints, risks);
                }
            }

            template <class PackT_>
            void AccumulateAdjointRange(size_t begin, size_t count, size_t lanes, const PackT_* src, PackT_* dst) {
                for (size_t j = begin; j < begin + count; ++j)
                    for (size_t lane = 0; lane < lanes; ++lane)
                        dst[j][lane] += src[j][lane];
            }

            template <class PackT_>
            void EvaluateJacobianPack(const PortfolioPlan_& plan,
                                      const PackT_* normals,
                                      size_t lanes,
                                      std::vector<PackT_>* space,
                                      std::vector<PackT_>* outAcc,
                                      std::vector<PackT_>* rowAdjoints) {
                const auto& graph = plan.path_.graph_;
                const auto& kernel = plan.kernel_;
                const size_t nOut = graph.OutputCount();
                if (graph.normals_ > 0)
                    std::copy_n(normals, graph.normals_, space->data() + graph.active_);
                kernel.Forward(space->data());
                kernel.Validate(space->data(), lanes);
                for (size_t k = 0; k < nOut; ++k)
                    for (size_t lane = 0; lane < lanes; ++lane)
                        (*outAcc)[k][lane] += (*space)[kernel.outputs_[k]][lane];
                const auto* adjoints = space->data() + kernel.primalPacks_;
                const auto& seeds = plan.rows_.seeds_;
                for (size_t k = 0; k < seeds.size(); ++k) {
                    kernel.ClearAdjoints(space->data());
                    if (k > 0)
                        (*space)[seeds[k - 1]].fill(0.0);
                    (*space)[seeds[k]].fill(1.0);
                    kernel.Reverse(space->data());
                    auto* dst = rowAdjoints->data() + k * graph.active_;
                    AccumulateAdjointRange(0, plan.modelActive_, lanes, adjoints, dst);
                    const auto& slice = plan.rows_.slices_[k];
                    AccumulateAdjointRange(plan.modelActive_ + slice.constOffset_, slice.constCount_, lanes, adjoints, dst);
                }
                (*space)[seeds.back()].fill(0.0);
            }

            template <class PackT_>
            void RunJacobianFullPacks(const PortfolioPlan_& plan,
                                      size_t fullPacks,
                                      Random_* random,
                                      Vector_<>* draws,
                                      std::vector<PackT_>* space,
                                      std::vector<PackT_>* normalsBuf,
                                      std::vector<PackT_>* outAcc,
                                      std::vector<PackT_>* rowAdjoints,
                                      std::vector<AAD::Jit::Pack_>* pack4Buf,
                                      Vector_<double>* componentSums,
                                      std::vector<Vector_<double>>* rowRisks) {
                constexpr size_t LANES = PackLanes<PackT_>();
                const auto& graph = plan.path_.graph_;
                plan.kernel_.ClearAdjoints(space->data());
                ZeroPackBuffer(outAcc);
                ZeroPackBuffer(rowAdjoints);
                for (size_t done = 0; done < fullPacks; done += plan.maxTilePacks_) {
                    const size_t tilePacks = std::min(plan.maxTilePacks_, fullPacks - done);
                    FillNormalTile(graph.normals_, tilePacks, random, draws, normalsBuf->data(), pack4Buf);
                    for (size_t p = 0; p < tilePacks; ++p)
                        EvaluateJacobianPack(plan, normalsBuf->data() + p * graph.normals_, LANES, space, outAcc, rowAdjoints);
                }
                SumJacobianSlice(rowRisks->size(), graph.active_, LANES, *outAcc, *rowAdjoints, componentSums, rowRisks);
            }

            template <class PackT_>
            void RunJacobianPacks(const PortfolioPlan_& plan,
                                  const PathBatch_& batch,
                                  Random_* random,
                                  Vector_<>* draws,
                                  std::vector<PackT_>* space,
                                  std::vector<PackT_>* normalsBuf,
                                  std::vector<PackT_>* outAcc,
                                  std::vector<PackT_>* rowAdjoints,
                                  std::vector<AAD::Jit::Pack_>* pack4Buf,
                                  Vector_<double>* componentSums,
                                  std::vector<Vector_<double>>* rowRisks) {
                constexpr size_t LANES = PackLanes<PackT_>();
                const auto& graph = plan.path_.graph_;
                std::fill(componentSums->begin(), componentSums->end(), 0.0);
                for (auto& r : *rowRisks)
                    std::fill(r.begin(), r.end(), 0.0);
                if (rowRisks->size() == 1) {
                    (*space)[plan.kernel_.outputSeeds_[0]].fill(1.0);
                    RunWeightedPacks(plan, batch, random, draws, space, normalsBuf, outAcc, pack4Buf, componentSums, &(*rowRisks)[0]);
                    return;
                }
                if (random)
                    random->SkipNormalTo(batch.firstPath_);
                if (const size_t fullPacks = batch.pathCount_ / LANES; fullPacks > 0)
                    RunJacobianFullPacks(plan, fullPacks, random, draws, space, normalsBuf, outAcc, rowAdjoints, pack4Buf, componentSums, rowRisks);
                if (const size_t tail = batch.pathCount_ % LANES; tail > 0) {
                    plan.kernel_.ClearAdjoints(space->data());
                    ZeroPackBuffer(outAcc);
                    ZeroPackBuffer(rowAdjoints);
                    FillTailPack(graph.normals_, tail, random, draws, normalsBuf->data());
                    EvaluateJacobianPack(plan, normalsBuf->data(), tail, space, outAcc, rowAdjoints);
                    SumJacobianSlice(rowRisks->size(), graph.active_, tail, *outAcc, *rowAdjoints, componentSums, rowRisks);
                }
            }

            void ValidateFiniteRow(const Vector_<double>& row) {
                for (const double v : row)
                    Admit(std::isfinite(v), "Non-finite portfolio JIT risk");
            }

            void BuildJacobianResultMatrices(const JitPortfolioSelection_& sel,
                                             const PortfolioPlan_& plan,
                                             size_t width,
                                             const std::vector<Vector_<double>>& rowRisks,
                                             PortfolioJacobianBatchResult_* result) {
                const size_t nModelCols = sel.modelInputs_ ? sel.modelInputs_->Size() : plan.model_->Parameters().size();
                result->modelGradientSums_ = Matrix_<double>(static_cast<int>(width), static_cast<int>(nModelCols), 0.0);
                result->constantGradientSums_.reserve(sel.tradePositions_.size());
                for (size_t t = 0; t < sel.tradePositions_.size(); ++t) {
                    const auto* cols = sel.gradients_ ? &sel.gradients_->Constants(sel.tradePositions_[t]) : nullptr;
                    const size_t nCols = cols ? cols->Size() : plan.constCounts_[t];
                    result->constantGradientSums_.emplace_back(static_cast<int>(width), static_cast<int>(nCols), 0.0);
                }
                for (size_t k = 0; k < sel.outputs_.size(); ++k) {
                    ValidateFiniteRow(rowRisks[plan.rows_.row_[k]]);
                    const auto modelGrad = PullbackPortfolioModelRow(plan, rowRisks[plan.rows_.row_[k]]);
                    WritePortfolioMatrixRow(&result->modelGradientSums_, k, modelGrad, 0, modelGrad.size(), sel.modelInputs_);
                    for (size_t t = 0; t < sel.tradePositions_.size(); ++t) {
                        const auto* cols = sel.gradients_ ? &sel.gradients_->Constants(sel.tradePositions_[t]) : nullptr;
                        WritePortfolioMatrixRow(&result->constantGradientSums_[t], k, rowRisks[plan.rows_.row_[k]],
                                                plan.modelActive_ + plan.constOffsets_[t], plan.constCounts_[t], cols);
                    }
                }
            }

            template <class PackT_>
            void RunPortfolioWeightedTyped(
                const JitPortfolioSelection_& sel,
                const PortfolioPlan_& plan,
                const std::function<void(const std::function<PortfolioWeightedBatchResult_(const PathBatch_&)>&)>& consume) {
                const auto& graph = plan.path_.graph_;
                const auto& sim = plan.rep_->Simulation();
                auto random = CreateRNG(sim.rsg_, *plan.model_, sim.useBb_, std::nullopt, sim.normalPrecision_);
                TlsJitLease_<PackT_> lease;
                auto& tls = lease.Get();
                tls.draws_.Resize(graph.normals_);
                tls.risks_.Resize(graph.active_);
                EnsureAtLeast(&tls.space_, plan.kernel_.workspacePacks_);
                EnsureAtLeast(&tls.normalsBuf_, plan.maxTilePacks_ * std::max<size_t>(1, graph.normals_));
                tls.outBuf_.resize(graph.OutputCount());
                for (size_t i = 0; i < graph.active_; ++i)
                    tls.space_[i].fill(plan.inputs_[i]);
                plan.kernel_.BindPassiveParams(tls.space_.data(), plan.path_.passiveValues_);
                plan.kernel_.Prepare(tls.space_.data());
                for (size_t k = 0; k < sel.weights_.size(); ++k)
                    tls.space_[plan.kernel_.outputSeeds_[k]].fill(sel.weights_[k]);
                consume([&](const PathBatch_& batch) {
                    PortfolioWeightedBatchResult_ result(sel.outputs_.size());
                    RunWeightedPacks(plan, batch, random.get(), &tls.draws_, &tls.space_, &tls.normalsBuf_, &tls.outBuf_, &tls.pack4Buf_,
                                     &result.componentSums_, &tls.risks_);
                    double weighted = 0.0;
                    for (size_t k = 0; k < sel.outputs_.size(); ++k) {
                        Admit(std::isfinite(result.componentSums_[k]), "Non-finite portfolio component");
                        weighted += sel.weights_[k] * result.componentSums_[k];
                    }
                    Admit(std::isfinite(weighted), "Non-finite portfolio weighted sum");
                    ValidateFiniteRow(tls.risks_);
                    result.weightedSum_ = weighted;
                    const auto modelGrad = PullbackPortfolioModelRow(plan, tls.risks_);
                    result.modelGradientSums_ = ProjectPortfolioVector(modelGrad, 0, modelGrad.size(), sel.modelInputs_);
                    result.constantGradientSums_.reserve(sel.tradePositions_.size());
                    for (size_t t = 0; t < sel.tradePositions_.size(); ++t) {
                        const auto* cols = sel.gradients_ ? &sel.gradients_->Constants(sel.tradePositions_[t]) : nullptr;
                        result.constantGradientSums_.push_back(
                            ProjectPortfolioVector(tls.risks_, plan.modelActive_ + plan.constOffsets_[t], plan.constCounts_[t], cols));
                    }
                    FillPortfolioCounters(batch.pathCount_, sel.tradePositions_.size(), sel.tradePositions_, &result);
                    return result;
                });
            }

            template <class PackT_>
            void RunPortfolioJacobianTyped(
                const JitPortfolioSelection_& sel,
                const PortfolioPlan_& plan,
                size_t width,
                const std::function<void(const std::function<PortfolioJacobianBatchResult_(const PathBatch_&)>&)>& consume) {
                const auto& graph = plan.path_.graph_;
                const auto& sim = plan.rep_->Simulation();
                auto random = CreateRNG(sim.rsg_, *plan.model_, sim.useBb_, std::nullopt, sim.normalPrecision_);
                TlsJitLease_<PackT_> lease;
                auto& tls = lease.Get();
                tls.draws_.Resize(graph.normals_);
                EnsureAtLeast(&tls.space_, plan.kernel_.workspacePacks_);
                EnsureAtLeast(&tls.normalsBuf_, plan.maxTilePacks_ * std::max<size_t>(1, graph.normals_));
                tls.outBuf_.resize(graph.OutputCount());
                tls.rowAdjoints_.resize(plan.rows_.seeds_.size() * graph.active_);
                std::vector<Vector_<double>> rowRisks(plan.rows_.seeds_.size(), Vector_<double>(graph.active_, 0.0));
                for (size_t i = 0; i < graph.active_; ++i)
                    tls.space_[i].fill(plan.inputs_[i]);
                plan.kernel_.BindPassiveParams(tls.space_.data(), plan.path_.passiveValues_);
                plan.kernel_.Prepare(tls.space_.data());
                plan.kernel_.ClearSeeds(tls.space_.data());
                consume([&](const PathBatch_& batch) {
                    PortfolioJacobianBatchResult_ result(sel.outputs_.size());
                    RunJacobianPacks(plan, batch, random.get(), &tls.draws_, &tls.space_, &tls.normalsBuf_, &tls.outBuf_, &tls.rowAdjoints_,
                                     &tls.pack4Buf_, &result.componentSums_, &rowRisks);
                    for (const double c : result.componentSums_)
                        Admit(std::isfinite(c), "Non-finite portfolio component");
                    BuildJacobianResultMatrices(sel, plan, width, rowRisks, &result);
                    FillPortfolioCounters(batch.pathCount_, sel.tradePositions_.size(), sel.tradePositions_, &result);
                    return result;
                });
            }
            template <class PackT_>
            void RunPassivePacks(const PortfolioPlan_& plan,
                                 const PathBatch_& batch,
                                 Random_* random,
                                 Vector_<>* draws,
                                 std::vector<PackT_>* space,
                                 std::vector<PackT_>* normalsBuf,
                                 std::vector<PackT_>* outAcc,
                                 std::vector<AAD::Jit::Pack_>* pack4Buf,
                                 Vector_<double>* componentSums) {
                constexpr size_t LANES = PackLanes<PackT_>();
                const auto& graph = plan.path_.graph_;
                std::fill(componentSums->begin(), componentSums->end(), 0.0);
                if (random)
                    random->SkipNormalTo(batch.firstPath_);
                const size_t fullPacks = batch.pathCount_ / LANES;
                if (fullPacks > 0) {
                    ZeroPackBuffer(outAcc);
                    for (size_t done = 0; done < fullPacks; done += plan.maxTilePacks_) {
                        const size_t tilePacks = std::min(plan.maxTilePacks_, fullPacks - done);
                        FillNormalTile(graph.normals_, tilePacks, random, draws, normalsBuf->data(), pack4Buf);
                        Admit(plan.kernel_.ForwardBatchSum(space->data(), normalsBuf->data(), tilePacks, outAcc->data()) == 0,
                              "Invalid passive portfolio JIT batch");
                    }
                    SumComponentLanes(*outAcc, LANES, componentSums);
                }
                if (const size_t tail = batch.pathCount_ % LANES; tail > 0) {
                    ZeroPackBuffer(outAcc);
                    FillTailPack(graph.normals_, tail, random, draws, normalsBuf->data());
                    Admit(plan.kernel_.ForwardBatchSum(space->data(), normalsBuf->data(), 1, outAcc->data()) == 0,
                          "Invalid passive portfolio JIT tail");
                    SumComponentLanes(*outAcc, tail, componentSums);
                }
            }

            template <class PackT_>
            void RunPortfolioPassiveTyped(
                const JitPortfolioSelection_& sel,
                const PortfolioPlan_& plan,
                const std::function<void(const std::function<PortfolioWeightedBatchResult_(const PathBatch_&)>&)>& consume) {
                const auto& graph = plan.path_.graph_;
                const auto& sim = plan.rep_->Simulation();
                auto random = CreateRNG(sim.rsg_, *plan.model_, sim.useBb_, std::nullopt, sim.normalPrecision_);
                TlsJitLease_<PackT_> lease;
                auto& tls = lease.Get();
                tls.draws_.Resize(graph.normals_);
                EnsureAtLeast(&tls.space_, plan.kernel_.workspacePacks_);
                EnsureAtLeast(&tls.normalsBuf_, plan.maxTilePacks_ * std::max<size_t>(1, graph.normals_));
                tls.outBuf_.resize(graph.OutputCount());
                for (size_t i = 0; i < graph.active_; ++i)
                    tls.space_[i].fill(plan.inputs_[i]);
                plan.kernel_.BindPassiveParams(tls.space_.data(), plan.path_.passiveValues_);
                plan.kernel_.Prepare(tls.space_.data());
                consume([&](const PathBatch_& batch) {
                    PortfolioWeightedBatchResult_ result(sel.outputs_.size());
                    RunPassivePacks(plan, batch, random.get(), &tls.draws_, &tls.space_, &tls.normalsBuf_, &tls.outBuf_, &tls.pack4Buf_,
                                    &result.componentSums_);
                    double weighted = 0.0;
                    for (size_t k = 0; k < sel.outputs_.size(); ++k) {
                        Admit(std::isfinite(result.componentSums_[k]), "Non-finite passive portfolio component");
                        weighted += sel.weights_[k] * result.componentSums_[k];
                    }
                    Admit(std::isfinite(weighted), "Non-finite passive portfolio weighted sum");
                    result.weightedSum_ = weighted;
                    result.tradePositions_ = sel.tradePositions_;
                    result.generatedScenarios_ = batch.pathCount_;
                    result.evaluatorCalls_ = batch.pathCount_ * sel.tradePositions_.size();
                    return result;
                });
            }

            struct SplitJacobianEntry_ {
                size_t tradeIdx_ = 0;
                size_t constCount_ = 0;
                Vector_<> inputs_;
                std::vector<double> passiveValues_;
                Kernel_ kernel_;
                size_t active_ = 0;
            };

            struct SplitJacobianPlan_ {
                const PreparedScript_* rep_ = nullptr;
                Handle_<ModelData_> modelData_;
                std::unique_ptr<AAD::Model_<double>> model_;
                const AAD::GSR_<double>* rates_ = nullptr;
                std::vector<size_t> constCounts_;
                size_t modelActive_ = 0;
                size_t normals_ = 0;
                size_t maxTilePacks_ = 1;
                size_t lanes_ = 4;
                std::vector<SplitJacobianEntry_> entries_;
                std::vector<size_t> outputToEntry_;
            };

            struct SplitJacobianStats_ {
                size_t totalCodeBytes_ = 0;
                size_t totalWorkspacePacks_ = 0;
                size_t forwardSpills_ = 0;
                size_t reverseSpills_ = 0;
                bool allCacheHit_ = true;
            };

            std::optional<Path_> TryBuildSplitLoopedPath(const PreparedScript_& rep,
                                                         const PreparedScript_& trade,
                                                         size_t outSlot,
                                                         const AAD::Model_<double>& model,
                                                         const ModelData_& modelData,
                                                         const AAD::GSR_<double>* rates,
                                                         const ScriptCompiled_& program,
                                                         const AADBatchSettings_& settings,
                                                         const Vector_<>& baseCoeffs) {
                if (outSlot != trade.PayOffIdx() || trade.TimeLine() != rep.TimeLine())
                    return std::nullopt;
                auto looped = TryBuildLoopedPath(trade.Product(), trade, model, modelData, rates, program, settings, baseCoeffs);
                if (!looped || looped->pullback_ != PullbackKind_::NONE || looped->graph_.normals_ != model.SimDim())
                    return std::nullopt;
                looped->graph_.checkpoint_ = trade.Simulation().jitCheckpoint_ && !looped->graph_.loopCalls_.empty();
                return looped;
            }

            std::optional<SplitJacobianEntry_> BuildSplitOutputEntry(const PreparedScript_& rep,
                                                                     const PreparedScript_& trade,
                                                                     size_t tradeIdx,
                                                                     size_t outSlot,
                                                                     const AAD::Model_<double>& model,
                                                                     const ModelData_& modelData,
                                                                     const AAD::GSR_<double>* rates,
                                                                     const Vector_<>& baseCoeffs,
                                                                     SplitJacobianStats_* stats) {
                const auto& product = trade.Product();
                const auto& sim = trade.Simulation();
                const auto& cv = product.ConstVarValues();
                const AADBatchSettings_ settings{
                    sim.rsg_, sim.useBb_, -1, sim.smooth_, 1, model.Parameters().size(), cv.size(), outSlot, sim.normalPrecision_, false};
                auto inputs = baseCoeffs;
                const auto& program = trade.CompiledProgram(true);
                auto path = TryBuildSplitLoopedPath(rep, trade, outSlot, model, modelData, rates, program, settings, inputs);
                if (!path) {
                    if (rep.TimeLine().size() > 16)
                        return std::nullopt;
                    path.emplace(rep, settings, model, &modelData, rates, inputs, cv);
                    auto& graph = path->graph_;
                    const size_t modelActive = graph.active_ - cv.size();
                    const auto zero = graph.Literal(0.0), one = graph.Literal(1.0);
                    const auto* pair = dynamic_cast<const CorrelatedBSModelData_*>(&modelData);
                    auto st = InitialEventState(product, &trade, settings, &*path, modelActive, zero, one);
                    for (size_t i = 0; i < program.NodeStreams().size(); ++i) {
                        const size_t sampleId = trade.Plan().EventToSample()[i];
                        const auto& sample = path->samples_.at(sampleId);
                        EventProgram_ event{&trade, pair, settings, program.NodeStreams()[i], program.ConstStreams()[i], &*path, sampleId,
                                            sample, zero, one,      zero,                     zero,                      {},     modelActive,
                                            false};
                        event.Lower(0, event.ops_.size(), &st);
                    }
                    graph.root_ = st.vars_.at(outSlot).slot_;
                }
                const auto kernel = CompileWide(path->graph_, EntryProfile_::AAD_BATCH);
                AppendActiveInputs(model, rates != nullptr, cv, path->graph_.active_, &inputs);
                stats->totalCodeBytes_ += kernel.codeBytes_;
                stats->totalWorkspacePacks_ += kernel.workspacePacks_;
                stats->allCacheHit_ = stats->allCacheHit_ && kernel.cacheHit_;
                stats->forwardSpills_ += kernel.forwardSpills_;
                stats->reverseSpills_ += kernel.reverseSpills_;
                return SplitJacobianEntry_{tradeIdx, cv.size(), std::move(inputs), std::move(path->passiveValues_), kernel, path->graph_.active_};
            }

            bool BuildSplitEntries(const JitPortfolioSelection_& sel,
                                   const PreparedScript_& rep,
                                   const AAD::Model_<double>& model,
                                   const ModelData_& modelData,
                                   const AAD::GSR_<double>* rates,
                                   const Vector_<>& baseCoeffs,
                                   std::vector<SplitJacobianEntry_>* entries,
                                   std::vector<size_t>* outputToEntry,
                                   SplitJacobianStats_* stats) {
                std::vector<std::pair<size_t, size_t>> uniqueKeys;
                for (size_t k = 0; k < sel.outputs_.size(); ++k) {
                    const std::pair<size_t, size_t> key{sel.outputEvaluators_[k], sel.outputs_[k].coordinate_.slot_};
                    const auto it = std::find(uniqueKeys.begin(), uniqueKeys.end(), key);
                    if (it != uniqueKeys.end()) {
                        outputToEntry->push_back(static_cast<size_t>(it - uniqueKeys.begin()));
                        continue;
                    }
                    uniqueKeys.push_back(key);
                    outputToEntry->push_back(entries->size());
                    const auto& trade = sel.portfolio_.Trades()[sel.tradePositions_[key.first]];
                    auto built = BuildSplitOutputEntry(rep, trade, key.first, key.second, model, modelData, rates, baseCoeffs, stats);
                    if (!built)
                        return false;
                    entries->push_back(std::move(*built));
                }
                const size_t lanes = entries->front().kernel_.lanes_;
                for (const auto& e : *entries)
                    Admit(e.kernel_.lanes_ == lanes, "Mixed split portfolio lane widths");
                return true;
            }

            bool ShouldUseSplitJacobian(const JitPortfolioSelection_& sel, const PreparedScript_& rep) {
                const bool longPathOk = rep.TimeLine().size() <= 16 || sel.outputs_.size() >= 8;
                return sel.outputs_.size() >= 2 && sel.outputs_.size() <= 32 && sel.portfolio_.PathCount() >= 2048 && longPathOk;
            }

            std::optional<SplitJacobianPlan_> TryBuildSplitJacobianPlan(const JitPortfolioSelection_& sel) {
                const auto& rep = sel.portfolio_.Trades()[sel.tradePositions_.front()];
                if (!ShouldUseSplitJacobian(sel, rep))
                    return std::nullopt;
                const auto start = std::chrono::steady_clock::now();
                CheckPortfolioTrades(sel, false);
                const auto modelData = sel.portfolio_.Portfolio()->Models()[sel.portfolio_.Groups()[sel.group_].modelOwner_];
                auto model = CreateModel<double>(modelData);
                model->Allocate(rep.TimeLine(), rep.DefLine());
                model->Init(rep.TimeLine(), rep.DefLine());
                if (sel.modelInputs_)
                    sel.modelInputs_->ValidateExtent(model->Parameters().size());
                const auto* rates = dynamic_cast<const AAD::GSR_<double>*>(model.get());
                Admit(!rates || !AAD::Tape()->multi_, "GSR portfolio pullback requires scalar tape mode");
                const auto baseCoeffs = BindCoefficients(rates, rep.TimeLine().size());
                const size_t modelActive = rates ? baseCoeffs.size() : model->Parameters().size();
                std::vector<size_t> constCounts;
                for (const size_t pos : sel.tradePositions_)
                    constCounts.push_back(sel.portfolio_.Trades()[pos].Product().ConstVarValues().size());
                std::vector<size_t> outputToEntry;
                std::vector<SplitJacobianEntry_> entries;
                SplitJacobianStats_ stats;
                if (!BuildSplitEntries(sel, rep, *model, *modelData, rates, baseCoeffs, &entries, &outputToEntry, &stats))
                    return std::nullopt;
                const size_t lanes = entries.front().kernel_.lanes_;
                const size_t normals = model->SimDim();
                const size_t maxTilePacks = MaxTilePacks(normals);
                const size_t workers = std::max<size_t>(1, ThreadPool_::GetInstance()->NumThreads());
                const size_t bytes = (stats.totalWorkspacePacks_ + maxTilePacks * std::max<size_t>(1, normals)) * lanes * sizeof(double);
                Admit(bytes * workers <= 64 * 1024 * 1024, "Split portfolio JIT memory limit");
                const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
                *sel.execution_ = {"JIT",
                                   "",
                                   stats.totalCodeBytes_,
                                   bytes,
                                   elapsed,
                                   stats.allCacheHit_,
                                   IsaName(entries.front().kernel_.isa_),
                                   lanes,
                                   stats.forwardSpills_,
                                   stats.reverseSpills_};
                return SplitJacobianPlan_{&rep,        modelData,  std::move(model), rates, std::move(constCounts), modelActive,
                                          normals,     maxTilePacks, lanes,          std::move(entries), std::move(outputToEntry)};
            }

            Vector_<> PullbackSplitModelRow(const SplitJacobianPlan_& plan, const Vector_<>& rawRisks) {
                if (!plan.rates_)
                    return Vector_<>(rawRisks.begin(), rawRisks.begin() + static_cast<ptrdiff_t>(plan.modelActive_));
                const auto& sim = plan.rep_->Simulation();
                const AADBatchSettings_ settings{
                    sim.rsg_, sim.useBb_, -1, sim.smooth_, 1, plan.model_->Parameters().size(), 0, 0, sim.normalPrecision_, false};
                Vector_<> pulled(plan.model_->Parameters().size(), 0.0);
                PullbackRates(*plan.rep_, *plan.modelData_, settings, rawRisks, &pulled);
                return pulled;
            }

            template <class PackT_>
            void ReduceSplitEntryPack(const SplitJacobianEntry_& entry,
                                      const PackT_& payoff,
                                      const std::vector<PackT_>& space,
                                      size_t lanes,
                                      double* entrySum,
                                      Vector_<double>* entryRisk) {
                for (size_t lane = 0; lane < lanes; ++lane)
                    *entrySum += payoff[lane];
                SumLanes(entry.active_, lanes, space.data() + entry.kernel_.primalPacks_, entryRisk);
            }

            template <class PackT_>
            void RunSplitJacobianFullPacks(const SplitJacobianPlan_& plan,
                                           size_t fullPacks,
                                           Random_* random,
                                           Vector_<>* draws,
                                           std::vector<std::vector<PackT_>>* spaces,
                                           std::vector<PackT_>* normalsBuf,
                                           std::vector<AAD::Jit::Pack_>* pack4Buf,
                                           std::vector<double>* entrySums,
                                           std::vector<Vector_<double>>* entryRisks) {
                constexpr size_t LANES = PackLanes<PackT_>();
                const size_t nEntries = plan.entries_.size();
                std::vector<PackT_> payAccs(nEntries);
                for (size_t e = 0; e < nEntries; ++e) {
                    payAccs[e].fill(0.0);
                    plan.entries_[e].kernel_.ClearAdjoints((*spaces)[e].data());
                }
                for (size_t done = 0; done < fullPacks; done += plan.maxTilePacks_) {
                    const size_t tilePacks = std::min(plan.maxTilePacks_, fullPacks - done);
                    FillNormalTile(plan.normals_, tilePacks, random, draws, normalsBuf->data(), pack4Buf);
                    for (size_t e = 0; e < nEntries; ++e)
                        Admit(plan.entries_[e].kernel_.RunBatch((*spaces)[e].data(), normalsBuf->data(), tilePacks, &payAccs[e]) == 0,
                              "Invalid split portfolio JIT batch");
                }
                for (size_t e = 0; e < nEntries; ++e)
                    ReduceSplitEntryPack(plan.entries_[e], payAccs[e], (*spaces)[e], LANES, &(*entrySums)[e], &(*entryRisks)[e]);
            }

            template <class PackT_>
            void RunSplitJacobianTail(const SplitJacobianPlan_& plan,
                                      size_t tail,
                                      Random_* random,
                                      Vector_<>* draws,
                                      std::vector<std::vector<PackT_>>* spaces,
                                      std::vector<PackT_>* normalsBuf,
                                      std::vector<double>* entrySums,
                                      std::vector<Vector_<double>>* entryRisks) {
                FillTailPack(plan.normals_, tail, random, draws, normalsBuf->data());
                for (size_t e = 0; e < plan.entries_.size(); ++e) {
                    PackT_ tailPay{};
                    tailPay.fill(0.0);
                    plan.entries_[e].kernel_.ClearAdjoints((*spaces)[e].data());
                    Admit(plan.entries_[e].kernel_.RunBatch((*spaces)[e].data(), normalsBuf->data(), 1, &tailPay) == 0,
                          "Invalid split portfolio JIT tail");
                    ReduceSplitEntryPack(plan.entries_[e], tailPay, (*spaces)[e], tail, &(*entrySums)[e], &(*entryRisks)[e]);
                }
            }

            template <class PackT_>
            void RunSplitJacobianEntries(const SplitJacobianPlan_& plan,
                                         const PathBatch_& batch,
                                         Random_* random,
                                         Vector_<>* draws,
                                         std::vector<std::vector<PackT_>>* spaces,
                                         std::vector<PackT_>* normalsBuf,
                                         std::vector<AAD::Jit::Pack_>* pack4Buf,
                                         std::vector<double>* entrySums,
                                         std::vector<Vector_<double>>* entryRisks) {
                constexpr size_t LANES = PackLanes<PackT_>();
                std::fill(entrySums->begin(), entrySums->end(), 0.0);
                for (auto& r : *entryRisks)
                    std::fill(r.begin(), r.end(), 0.0);
                if (random)
                    random->SkipNormalTo(batch.firstPath_);
                if (const size_t fullPacks = batch.pathCount_ / LANES; fullPacks > 0)
                    RunSplitJacobianFullPacks(plan, fullPacks, random, draws, spaces, normalsBuf, pack4Buf, entrySums, entryRisks);
                if (const size_t tail = batch.pathCount_ % LANES; tail > 0)
                    RunSplitJacobianTail(plan, tail, random, draws, spaces, normalsBuf, entrySums, entryRisks);
            }

            void BuildSplitJacobianMatrices(const JitPortfolioSelection_& sel,
                                            const SplitJacobianPlan_& plan,
                                            size_t width,
                                            const std::vector<double>& entrySums,
                                            const std::vector<Vector_<double>>& entryRisks,
                                            PortfolioJacobianBatchResult_* result) {
                const size_t nModelCols = sel.modelInputs_ ? sel.modelInputs_->Size() : plan.model_->Parameters().size();
                result->modelGradientSums_ = Matrix_<double>(static_cast<int>(width), static_cast<int>(nModelCols), 0.0);
                result->constantGradientSums_.reserve(sel.tradePositions_.size());
                for (size_t t = 0; t < sel.tradePositions_.size(); ++t) {
                    const auto* cols = sel.gradients_ ? &sel.gradients_->Constants(sel.tradePositions_[t]) : nullptr;
                    const size_t nCols = cols ? cols->Size() : plan.constCounts_[t];
                    result->constantGradientSums_.emplace_back(static_cast<int>(width), static_cast<int>(nCols), 0.0);
                }
                for (size_t k = 0; k < sel.outputs_.size(); ++k) {
                    const size_t e = plan.outputToEntry_[k];
                    Admit(std::isfinite(entrySums[e]), "Non-finite portfolio component");
                    result->componentSums_[k] = entrySums[e];
                    ValidateFiniteRow(entryRisks[e]);
                    const auto modelGrad = PullbackSplitModelRow(plan, entryRisks[e]);
                    WritePortfolioMatrixRow(&result->modelGradientSums_, k, modelGrad, 0, modelGrad.size(), sel.modelInputs_);
                    const size_t t = plan.entries_[e].tradeIdx_;
                    const auto* cols = sel.gradients_ ? &sel.gradients_->Constants(sel.tradePositions_[t]) : nullptr;
                    WritePortfolioMatrixRow(&result->constantGradientSums_[t], k, entryRisks[e], plan.modelActive_, plan.constCounts_[t], cols);
                }
            }

            template <class PackT_>
            void RunSplitJacobianTyped(
                const JitPortfolioSelection_& sel,
                const SplitJacobianPlan_& plan,
                size_t width,
                const std::function<void(const std::function<PortfolioJacobianBatchResult_(const PathBatch_&)>&)>& consume) {
                const auto& sim = plan.rep_->Simulation();
                auto random = CreateRNG(sim.rsg_, *plan.model_, sim.useBb_, std::nullopt, sim.normalPrecision_);
                TlsJitLease_<PackT_> lease;
                auto& tls = lease.Get();
                tls.draws_.Resize(plan.normals_);
                EnsureAtLeast(&tls.normalsBuf_, plan.maxTilePacks_ * std::max<size_t>(1, plan.normals_));
                std::vector<std::vector<PackT_>> spaces(plan.entries_.size());
                std::vector<double> entrySums(plan.entries_.size(), 0.0);
                std::vector<Vector_<double>> entryRisks(plan.entries_.size());
                for (size_t e = 0; e < plan.entries_.size(); ++e) {
                    const auto& entry = plan.entries_[e];
                    spaces[e].resize(entry.kernel_.workspacePacks_);
                    entryRisks[e].Resize(entry.active_);
                    for (size_t i = 0; i < entry.active_; ++i)
                        spaces[e][i].fill(entry.inputs_[i]);
                    entry.kernel_.BindPassiveParams(spaces[e].data(), entry.passiveValues_);
                    entry.kernel_.Prepare(spaces[e].data());
                    spaces[e][entry.kernel_.outputSeeds_[0]].fill(1.0);
                }
                consume([&](const PathBatch_& batch) {
                    PortfolioJacobianBatchResult_ result(sel.outputs_.size());
                    RunSplitJacobianEntries(plan, batch, random.get(), &tls.draws_, &spaces, &tls.normalsBuf_, &tls.pack4Buf_, &entrySums,
                                            &entryRisks);
                    BuildSplitJacobianMatrices(sel, plan, width, entrySums, entryRisks, &result);
                    FillPortfolioCounters(batch.pathCount_, sel.tradePositions_.size(), sel.tradePositions_, &result);
                    return result;
                });
            }

            template <class PackT_> struct SegmentedJitWorkspaceImpl_ final : SegmentedJitWorkspace_ {
                std::vector<PackT_> space_;
                std::vector<PackT_> normalsBuf_;
                std::vector<AAD::Jit::Pack_> pack4Buf_;
            };

            template <class PackT_> class SegmentedJitKernelImpl_ final : public SegmentedJitKernel_ {
                Kernel_ kernel_;
                Vector_<> inputs_;
                std::vector<double> passiveValues_;
                std::vector<double> loopStepParams_;
                size_t active_ = 0;
                size_t normals_ = 0;
                size_t maxTilePacks_ = 1;

                void ReducePayoffAndRisk(const PackT_& payoff, size_t lanes, const PackT_* adjoints, double* total, Vector_<>* grad) const {
                    for (size_t lane = 0; lane < lanes; ++lane)
                        *total += payoff[lane];
                    SumLanes(active_, lanes, adjoints, grad);
                }

                bool RunFullPacks(size_t fullPacks,
                                  Random_* random,
                                  Vector_<>* gaussian,
                                  SegmentedJitWorkspaceImpl_<PackT_>* ws,
                                  double* total,
                                  Vector_<>* grad) const {
                    constexpr size_t LANES = PackLanes<PackT_>();
                    auto* adjoints = ws->space_.data() + kernel_.primalPacks_;
                    kernel_.ClearAdjoints(ws->space_.data());
                    PackT_ payoffAcc{};
                    payoffAcc.fill(0.0);
                    for (size_t done = 0; done < fullPacks; done += maxTilePacks_) {
                        const size_t tilePacks = std::min(maxTilePacks_, fullPacks - done);
                        FillNormalTile(normals_, tilePacks, random, gaussian, ws->normalsBuf_.data(), &ws->pack4Buf_);
                        if (kernel_.RunBatch(ws->space_.data(), ws->normalsBuf_.data(), tilePacks, &payoffAcc) != 0)
                            return false;
                    }
                    ReducePayoffAndRisk(payoffAcc, LANES, adjoints, total, grad);
                    return true;
                }

                bool RunTailPack(size_t tail,
                                 Random_* random,
                                 Vector_<>* gaussian,
                                 SegmentedJitWorkspaceImpl_<PackT_>* ws,
                                 double* total,
                                 Vector_<>* grad) const {
                    auto* adjoints = ws->space_.data() + kernel_.primalPacks_;
                    kernel_.ClearAdjoints(ws->space_.data());
                    PackT_ tailPayoff{};
                    tailPayoff.fill(0.0);
                    FillTailPack(normals_, tail, random, gaussian, ws->normalsBuf_.data());
                    if (kernel_.RunBatch(ws->space_.data(), ws->normalsBuf_.data(), 1, &tailPayoff) != 0)
                        return false;
                    ReducePayoffAndRisk(tailPayoff, tail, adjoints, total, grad);
                    return true;
                }

            public:
                SegmentedJitKernelImpl_(Kernel_ kernel,
                                        Vector_<> inputs,
                                        std::vector<double> passiveValues,
                                        std::vector<double> loopStepParams,
                                        size_t active,
                                        size_t normals)
                    : kernel_(kernel), inputs_(std::move(inputs)), passiveValues_(std::move(passiveValues)),
                      loopStepParams_(std::move(loopStepParams)), active_(active), normals_(normals), maxTilePacks_(MaxTilePacks(normals)) {}

                [[nodiscard]] std::unique_ptr<SegmentedJitWorkspace_> CreateWorkspace() const override {
                    auto ws = std::make_unique<SegmentedJitWorkspaceImpl_<PackT_>>();
                    ws->space_.resize(kernel_.workspacePacks_);
                    ws->normalsBuf_.resize(maxTilePacks_ * std::max<size_t>(1, normals_));
                    for (size_t i = 0; i < active_; ++i)
                        ws->space_[i].fill(inputs_[i]);
                    kernel_.BindPassiveParams(ws->space_.data(), passiveValues_);
                    kernel_.BindLoopStepParams(ws->space_.data(), loopStepParams_);
                    kernel_.Prepare(ws->space_.data());
                    ws->space_[kernel_.outputSeeds_[0]].fill(1.0);
                    return ws;
                }

                bool EvaluateBatch(const PathBatch_& batch,
                                   Random_* random,
                                   Vector_<>* gaussian,
                                   SegmentedJitWorkspace_* workspace,
                                   double* valueOut,
                                   Vector_<>* gradientOut) const override {
                    constexpr size_t LANES = PackLanes<PackT_>();
                    auto* ws = static_cast<SegmentedJitWorkspaceImpl_<PackT_>*>(workspace);
                    if (random)
                        random->SkipNormalTo(batch.firstPath_);
                    double total = 0.0;
                    if (const size_t fullPacks = batch.pathCount_ / LANES; fullPacks > 0)
                        if (!RunFullPacks(fullPacks, random, gaussian, ws, &total, gradientOut))
                            return false;
                    if (const size_t tail = batch.pathCount_ % LANES; tail > 0)
                        if (!RunTailPack(tail, random, gaussian, ws, &total, gradientOut))
                            return false;
                    *valueOut = total;
                    return true;
                }

                [[nodiscard]] size_t TapeBytes() const override { return kernel_.workspacePacks_ * sizeof(PackT_); }
                [[nodiscard]] size_t CheckpointBytes() const override { return kernel_.primalPacks_ * sizeof(PackT_); }
            };

            bool IsSegmentedJitEligible(const PreparedScript_& prepared,
                                        const Vector_<>& parameters,
                                        const SegmentedMonteCarloSettings_& settings) {
                if (!JitAvailable() || !AAD::CaptureEngine().jit_ || AAD::ProfilingActive() || AAD::HasCallerRecording())
                    return false;
                const auto& product = prepared.Product();
                if (product.ContainsExercise() || prepared.TimeLine().empty())
                    return false;
                return parameters.size() == 4 + product.ConstVarNames().size();
            }
        } // namespace

        std::shared_ptr<const SegmentedJitKernel_> TryCompileSegmentedJit(const PreparedScript_& prepared,
                                                                          const Vector_<>& parameters,
                                                                          const SegmentedMonteCarloSettings_& settings) {
            using namespace AAD::Jit;
            try {
                if (!IsSegmentedJitEligible(prepared, parameters, settings))
                    return nullptr;
                const auto& product = prepared.Product();
                const BSModelData_ data("", parameters[0], parameters[1], parameters[2], parameters[3]);
                AAD::BlackScholes_<double> model(parameters[0], parameters[1], parameters[2], parameters[3]);
                model.Allocate(prepared.TimeLine(), prepared.DefLine());
                model.Init(prepared.TimeLine(), prepared.DefLine());
                const Vector_<> constVals(parameters.begin() + 4, parameters.end());
                const AADBatchSettings_ batchSettings{settings.rsg_,
                                                      settings.useBb_,
                                                      -1,
                                                      prepared.Simulation().smooth_,
                                                      32,
                                                      4,
                                                      constVals.size(),
                                                      prepared.PayOffIdx(),
                                                      settings.normalPrecision_,
                                                      false};
                const auto& program = prepared.CompiledProgram(true);
                auto looped = TryBuildLoopedPath(product, prepared, model, data, nullptr, program, batchSettings, {});
                if (!looped) {
                    looped.emplace(prepared, batchSettings, model, &data, nullptr, Vector_<>{}, constVals);
                    Record(product, &prepared, &data, program, batchSettings, nullptr, &*looped);
                }
                auto& path = *looped;
                path.graph_.checkpoint_ = !path.graph_.loopCalls_.empty();
                path.graph_.runtimeStepParams_ = !path.graph_.loopCalls_.empty();
                auto loopStepParams = CollectLoopStepParams(path.graph_);
                const auto kernel = CompileWide(path.graph_, EntryProfile_::AAD_BATCH);
                if (kernel.lanes_ == 8)
                    return std::make_shared<SegmentedJitKernelImpl_<AAD::Jit::Pack512_>>(
                        kernel, parameters, std::move(path.passiveValues_), std::move(loopStepParams), path.graph_.active_, path.graph_.normals_);
                return std::make_shared<SegmentedJitKernelImpl_<AAD::Jit::Pack_>>(
                    kernel, parameters, std::move(path.passiveValues_), std::move(loopStepParams), path.graph_.active_, path.graph_.normals_);
            } catch (const Unsupported_&) {
                return nullptr;
            }
        }

        bool TryJitPortfolioPassiveBatches(
            const JitPortfolioSelection_& sel,
            const std::function<void(const std::function<PortfolioWeightedBatchResult_(const PathBatch_&)>&)>& consume) {
            using namespace AAD::Jit;
            try {
                const auto plan = BuildPortfolioPlan(sel, false, true);
                if (plan.kernel_.lanes_ == 8)
                    RunPortfolioPassiveTyped<AAD::Jit::Pack512_>(sel, plan, consume);
                else
                    RunPortfolioPassiveTyped<AAD::Jit::Pack_>(sel, plan, consume);
                RecordExecutionHit();
                return true;
            } catch (const Unsupported_& unsupported) {
                *sel.execution_ = {};
                sel.execution_->fallback_ = unsupported.reason_;
                RecordExecutionFallback(unsupported.reason_);
                return false;
            }
        }

        bool TryJitPortfolioWeightedBatches(
            const JitPortfolioSelection_& sel,
            const std::function<void(const std::function<PortfolioWeightedBatchResult_(const PathBatch_&)>&)>& consume) {
            using namespace AAD::Jit;
            try {
                const auto plan = BuildPortfolioPlan(sel, false);
                if (plan.kernel_.lanes_ == 8)
                    RunPortfolioWeightedTyped<AAD::Jit::Pack512_>(sel, plan, consume);
                else
                    RunPortfolioWeightedTyped<AAD::Jit::Pack_>(sel, plan, consume);
                RecordExecutionHit();
                return true;
            } catch (const Unsupported_& unsupported) {
                *sel.execution_ = {};
                sel.execution_->fallback_ = unsupported.reason_;
                RecordExecutionFallback(unsupported.reason_);
                return false;
            }
        }

        bool TryJitPortfolioJacobianBatches(
            const JitPortfolioSelection_& sel,
            size_t width,
            const std::function<void(const std::function<PortfolioJacobianBatchResult_(const PathBatch_&)>&)>& consume) {
            using namespace AAD::Jit;
            try {
                if (auto split = TryBuildSplitJacobianPlan(sel)) {
                    if (split->lanes_ == 8)
                        RunSplitJacobianTyped<AAD::Jit::Pack512_>(sel, *split, width, consume);
                    else
                        RunSplitJacobianTyped<AAD::Jit::Pack_>(sel, *split, width, consume);
                    RecordExecutionHit();
                    return true;
                }
                const auto plan = BuildPortfolioPlan(sel, true);
                if (plan.kernel_.lanes_ == 8)
                    RunPortfolioJacobianTyped<AAD::Jit::Pack512_>(sel, plan, width, consume);
                else
                    RunPortfolioJacobianTyped<AAD::Jit::Pack_>(sel, plan, width, consume);
                RecordExecutionHit();
                return true;
            } catch (const Unsupported_& unsupported) {
                *sel.execution_ = {};
                sel.execution_->fallback_ = unsupported.reason_;
                RecordExecutionFallback(unsupported.reason_);
                return false;
            }
        }
    } // namespace Detail
} // namespace Dal::Script

namespace Dal::CalibrationMcInternal {
    struct CalibrationMcJitPlan_ {
        std::vector<double> passiveValues_;
        AAD::Jit::Kernel_ kernel_;
        size_t nActive_ = 0;
        size_t nCoeffs_ = 0;
        size_t nConstVars_ = 0;
        size_t nNormals_ = 0;
        size_t nParams_ = 0;
        bool aad_ = false;
        Script::AadExecution_ execution_;
    };

    namespace {
        using namespace Dal::Script;
        using namespace Dal::Script::Detail;
        using namespace Dal::AAD::Jit;

        std::unique_ptr<AAD::GSR_<double>> BuildCalibrationGsrDouble(const Script::PreparedScript_& script, const Handle_<ModelData_>& data) {
            auto model = CreateModel<double>(data);
            auto* gsr = dynamic_cast<AAD::GSR_<double>*>(model.get());
            Admit(gsr != nullptr, "Unsupported CalibrationMC JIT model");
            model->Allocate(script.TimeLine(), script.DefLine());
            model->Init(script.TimeLine(), script.DefLine());
            model.release();
            return std::unique_ptr<AAD::GSR_<double>>(gsr);
        }

        Vector_<> ExtractCalibrationInputs(const Script::PreparedScript_& script, const AAD::GSR_<double>& gsr) {
            Vector_<> inputs;
            AAD::GsrJitAccess_::Visit(gsr, [&](double value) {
                Admit(inputs.size() < MAX_SLOTS, "GSR coefficient limit");
                inputs.push_back(value);
            });
            const auto& constVals = script.Product().ConstVarValues();
            for (const double value : constVals)
                inputs.push_back(value);
            return inputs;
        }

        const char* CalibrationJitExclusion(const Script::PreparedScript_& script, const CalibrationMcSettings_& settings) {
            if (!AAD::Jit::Available())
                return "JIT unavailable";
            if (!script.Product().PastEvents().empty() || script.Product().ContainsExercise())
                return "CalibrationMC history or exercise";
            if (settings.retainPaths_)
                return "CalibrationMC retained paths";
            if (!settings.compiled_)
                return "Compiled script disabled";
            if (AAD::ProfilingActive())
                return "AAD profiling";
            if (settings.aad_ && (AAD::HasCallerRecording() || AAD::Tape()->multi_ || AAD::Tape()->numAdj_ != 1))
                return "CalibrationMC recording context";
            return nullptr;
        }

        std::shared_ptr<const CalibrationMcJitPlan_> BuildCalibrationMcPlan(const Script::PreparedScript_& script,
                                                                            const Handle_<ModelData_>& data,
                                                                            const CalibrationMcSettings_& settings,
                                                                            const AAD::GSR_<double>& gsr,
                                                                            const Vector_<>& coeffsOnly) {
            const auto start = std::chrono::steady_clock::now();
            const String_ rsg("mrg32");
            const auto& constVals = script.Product().ConstVarValues();
            const AADBatchSettings_ bs{rsg,
                                       false,
                                       static_cast<int>(script.MaxNestedIfs()),
                                       script.Simulation().smooth_,
                                       1,
                                       gsr.Parameters().size(),
                                       constVals.size(),
                                       script.PayOffIdx(),
                                       "Precise",
                                       false};
            const auto& program = script.CompiledProgram();
            auto looped = TryBuildGsrLoopPath(script.Product(), script, gsr, *data, program, bs, coeffsOnly);
            if (!looped) {
                looped.emplace(script, bs, gsr, data.get(), &gsr, coeffsOnly, constVals);
                Record(script.Product(), &script, data.get(), program, bs, nullptr, &*looped);
            }
            const auto& graph = looped->graph_;
            auto kernel = CompileWide(graph, settings.aad_ ? EntryProfile_::AAD_BATCH : EntryProfile_::FORWARD_BATCH_SUM);
            const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            if (!kernel.cacheHit_)
                AAD::Jit::CountCompile(kernel.codeBytes_, elapsed);
            auto plan = std::make_shared<CalibrationMcJitPlan_>();
            const size_t bytes =
                (kernel.workspacePacks_ + MaxTilePacks(graph.normals_) * std::max<size_t>(1, graph.normals_)) * kernel.lanes_ * sizeof(double) +
                graph.active_ * sizeof(double);
            plan->execution_ = MakeJitExecution(kernel, bytes, elapsed);
            if (!settings.aad_)
                plan->execution_.engine_.clear();
            ReportJit("CalibrationMC.Prepare", plan->execution_);
            plan->passiveValues_ = std::move(looped->passiveValues_);
            plan->kernel_ = std::move(kernel);
            plan->nActive_ = graph.active_;
            plan->nCoeffs_ = coeffsOnly.size();
            plan->nConstVars_ = constVals.size();
            plan->nNormals_ = graph.normals_;
            plan->nParams_ = gsr.Parameters().size();
            plan->aad_ = settings.aad_;
            return plan;
        }

        template <class PackT_>
        void RunCalibForwardRange(const CalibrationMcJitPlan_& plan,
                                  const CalibrationMcBatch_& range,
                                  size_t maxTilePacks,
                                  PseudoRandom_* rng,
                                  Vector_<>* draws,
                                  PackT_* space,
                                  PackT_* normalsBuf,
                                  std::vector<AAD::Jit::Pack_>* pack4Buf,
                                  double* meanOut) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const auto& kernel = plan.kernel_;
            rng->SkipNormalTo(range.firstPath_);
            double total = 0.0;
            const size_t fullPacks = range.pathCount_ / LANES;
            if (fullPacks > 0) {
                PackT_ acc{};
                acc.fill(0.0);
                for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                    const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                    FillNormalTile(plan.nNormals_, tilePacks, rng, draws, normalsBuf, pack4Buf);
                    Admit(kernel.ForwardBatchSum(space, normalsBuf, tilePacks, &acc) == 0, "Invalid CalibrationMC JIT batch");
                }
                for (size_t l = 0; l < LANES; ++l)
                    total += acc[l];
            }
            if (const size_t tail = range.pathCount_ % LANES; tail > 0) {
                PackT_ tailAcc{};
                tailAcc.fill(0.0);
                FillTailPack(plan.nNormals_, tail, rng, draws, normalsBuf);
                Admit(kernel.ForwardBatchSum(space, normalsBuf, 1, &tailAcc) == 0, "Invalid CalibrationMC JIT tail");
                for (size_t l = 0; l < tail; ++l)
                    total += tailAcc[l];
            }
            Admit(std::isfinite(total), "Non-finite CalibrationMC JIT mean");
            *meanOut = total / static_cast<double>(range.pathCount_);
        }

        template <class PackT_>
        double RunCalibAadFullPacks(const CalibrationMcJitPlan_& plan,
                                    size_t fullPacks,
                                    size_t maxTilePacks,
                                    PseudoRandom_* rng,
                                    Vector_<>* draws,
                                    PackT_* space,
                                    PackT_* adjoints,
                                    PackT_* normalsBuf,
                                    std::vector<AAD::Jit::Pack_>* pack4Buf,
                                    Vector_<>* rawRisksOut) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            if (fullPacks == 0)
                return 0.0;
            const auto& kernel = plan.kernel_;
            for (size_t i = 0; i < plan.nActive_; ++i)
                adjoints[i].fill(0.0);
            PackT_ acc{};
            acc.fill(0.0);
            for (size_t done = 0; done < fullPacks; done += maxTilePacks) {
                const size_t tilePacks = std::min(maxTilePacks, fullPacks - done);
                FillNormalTile(plan.nNormals_, tilePacks, rng, draws, normalsBuf, pack4Buf);
                if (kernel.RunBatch(space, normalsBuf, tilePacks, &acc) != 0) {
                    kernel.Validate(space, LANES);
                    throw Unsupported_{"Invalid CalibrationMC JIT AAD batch"};
                }
            }
            SumLanes(plan.nActive_, LANES, adjoints, rawRisksOut);
            return SumPackLanes(acc, LANES);
        }

        template <class PackT_>
        double RunCalibAadTailPack(const CalibrationMcJitPlan_& plan,
                                   size_t tail,
                                   PseudoRandom_* rng,
                                   Vector_<>* draws,
                                   PackT_* space,
                                   PackT_* adjoints,
                                   PackT_* normalsBuf,
                                   Vector_<>* rawRisksOut) {
            if (tail == 0)
                return 0.0;
            const auto& kernel = plan.kernel_;
            for (size_t i = 0; i < plan.nActive_; ++i)
                adjoints[i].fill(0.0);
            PackT_ tailAcc{};
            tailAcc.fill(0.0);
            FillTailPack(plan.nNormals_, tail, rng, draws, normalsBuf);
            if (kernel.RunBatch(space, normalsBuf, 1, &tailAcc) != 0) {
                kernel.Validate(space, tail);
                throw Unsupported_{"Invalid CalibrationMC JIT AAD tail"};
            }
            SumLanes(plan.nActive_, tail, adjoints, rawRisksOut);
            return SumPackLanes(tailAcc, tail);
        }

        template <class PackT_>
        void RunCalibAadRange(const CalibrationMcJitPlan_& plan,
                              const CalibrationMcBatch_& range,
                              size_t maxTilePacks,
                              PseudoRandom_* rng,
                              Vector_<>* draws,
                              PackT_* space,
                              PackT_* adjoints,
                              PackT_* normalsBuf,
                              std::vector<AAD::Jit::Pack_>* pack4Buf,
                              double* meanOut,
                              Vector_<>* rawRisksOut) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            rng->SkipNormalTo(range.firstPath_);
            rawRisksOut->Resize(plan.nActive_);
            std::fill(rawRisksOut->begin(), rawRisksOut->end(), 0.0);
            double total = RunCalibAadFullPacks(plan, range.pathCount_ / LANES, maxTilePacks, rng, draws, space, adjoints, normalsBuf, pack4Buf,
                                                rawRisksOut);
            total += RunCalibAadTailPack(plan, range.pathCount_ % LANES, rng, draws, space, adjoints, normalsBuf, rawRisksOut);
            const double invCount = 1.0 / static_cast<double>(range.pathCount_);
            Admit(std::isfinite(total), "Non-finite CalibrationMC JIT AAD mean");
            *meanOut = total * invCount;
            for (size_t i = 0; i < plan.nActive_; ++i) {
                (*rawRisksOut)[i] *= invCount;
                Admit(std::isfinite((*rawRisksOut)[i]), "Non-finite CalibrationMC JIT AAD risk");
            }
            AAD::Jit::CountSweep(true);
        }

        template <class PackT_>
        void RunSingleCalibRange(const CalibrationMcJitPlan_& plan,
                                 const CalibrationMcSettings_& settings,
                                 const CalibrationMcBatch_& range,
                                 size_t maxTilePacks,
                                 PseudoRandom_* rng,
                                 TlsJitBuffers_<PackT_>* tls,
                                 PackT_* adjoints,
                                 double* meanOut,
                                 Vector_<>* rawRisksOut) {
            if (settings.aad_)
                RunCalibAadRange(plan, range, maxTilePacks, rng, &tls->draws_, tls->space_.data(), adjoints, tls->normalsBuf_.data(),
                                 &tls->pack4Buf_, meanOut, rawRisksOut);
            else
                RunCalibForwardRange(plan, range, maxTilePacks, rng, &tls->draws_, tls->space_.data(), tls->normalsBuf_.data(), &tls->pack4Buf_,
                                     meanOut);
        }

        template <class PackT_>
        void PrepareCalibTls(const CalibrationMcJitPlan_& plan,
                             const CalibrationMcSettings_& settings,
                             const Vector_<>& inputs,
                             size_t maxTilePacks,
                             TlsJitBuffers_<PackT_>* tls,
                             PackT_** adjointsOut) {
            const auto& kernel = plan.kernel_;
            tls->draws_.Resize(plan.nNormals_);
            EnsureAtLeast(&tls->space_, kernel.workspacePacks_);
            EnsureAtLeast(&tls->normalsBuf_, maxTilePacks * std::max<size_t>(1, plan.nNormals_));
            for (size_t i = 0; i < plan.nActive_; ++i)
                tls->space_[i].fill(inputs[i]);
            kernel.BindPassiveParams(tls->space_.data(), plan.passiveValues_);
            kernel.Prepare(tls->space_.data());
            *adjointsOut = settings.aad_ ? tls->space_.data() + kernel.primalPacks_ : nullptr;
            if (*adjointsOut)
                tls->space_[kernel.outputSeeds_[0]].fill(1.0);
        }

        template <class PackT_>
        void RunCalibWorkerLoop(const CalibrationMcJitPlan_& plan,
                                const CalibrationMcSettings_& settings,
                                const Vector_<>& inputs,
                                const Vector_<CalibrationMcBatch_>& ranges,
                                size_t maxTilePacks,
                                std::atomic<size_t>* nextRange,
                                std::atomic<bool>* failed,
                                Vector_<>* means,
                                std::vector<Vector_<>>* rawRisks) {
            auto rng = New(RNGType_("MRG32"), settings.seed_, plan.nNormals_, true);
            TlsJitLease_<PackT_> lease;
            PackT_* adjoints = nullptr;
            PrepareCalibTls(plan, settings, inputs, maxTilePacks, &lease.Get(), &adjoints);
            try {
                while (!failed->load(std::memory_order_relaxed)) {
                    const size_t r = nextRange->fetch_add(1, std::memory_order_relaxed);
                    if (r >= ranges.size())
                        break;
                    Vector_<>* riskDst = settings.aad_ ? &(*rawRisks)[r] : nullptr;
                    RunSingleCalibRange(plan, settings, ranges[r], maxTilePacks, rng.get(), &lease.Get(), adjoints, &(*means)[r], riskDst);
                }
            } catch (const Unsupported_&) {
                failed->store(true, std::memory_order_relaxed);
            } catch (const Exception_&) {
                failed->store(true, std::memory_order_relaxed);
            }
        }

        template <class F_> void DispatchCalibWorkers(ThreadPool_* pool, size_t nThreads, const F_& worker) {
            if (nThreads <= 1) {
                worker();
                return;
            }
            pool->ParallelFor(
                nThreads,
                [&](size_t begin, size_t end) {
                    for (size_t t = begin; t < end; ++t)
                        worker();
                },
                1U);
        }

        template <class PackT_>
        void ExecuteCalibRangesTyped(const CalibrationMcJitPlan_& plan,
                                     const CalibrationMcSettings_& settings,
                                     const Vector_<>& inputs,
                                     const Vector_<CalibrationMcBatch_>& ranges,
                                     Vector_<>* means,
                                     std::vector<Vector_<>>* rawRisks) {
            const size_t maxTilePacks = MaxTilePacks(plan.nNormals_);
            const size_t workerBytes = plan.execution_.workspaceBytesPerWorker_;
            auto* pool = ThreadPool_::GetInstance();
            const size_t nThreads = std::min(pool->NumThreads(), ranges.size());
            Admit(workerBytes * std::max<size_t>(1, nThreads) <= 64U * 1024U * 1024U, "CalibrationMC JIT worker memory limit");
            means->Resize(ranges.size());
            if (settings.aad_)
                rawRisks->resize(ranges.size());
            std::atomic<size_t> nextRange{0};
            std::atomic<bool> failed{false};
            DispatchCalibWorkers(pool, nThreads, [&] {
                RunCalibWorkerLoop<PackT_>(plan, settings, inputs, ranges, maxTilePacks, &nextRange, &failed, means, rawRisks);
            });
            Admit(!failed.load(std::memory_order_relaxed), "CalibrationMC JIT batch failed");
        }

        std::unique_ptr<AAD::GSR_<AAD::Number_>> BuildCalibrationGsrActive(const ModelData_& data) {
            if (const auto* basis = dynamic_cast<const GSRBasisModelData_*>(&data))
                return std::make_unique<AAD::GSR_<AAD::Number_>>(*basis);
            if (const auto* multi = dynamic_cast<const MultiFactorGSRModelData_*>(&data))
                return std::make_unique<AAD::GSR_<AAD::Number_>>(*multi);
            if (const auto* single = dynamic_cast<const GSRModelData_*>(&data))
                return std::make_unique<AAD::GSR_<AAD::Number_>>(*single);
            throw Unsupported_{"Unsupported GSR data"};
        }

        void PullbackCalibrationMcBatches(const Script::PreparedScript_& script,
                                          const ModelData_& data,
                                          const Vector_<size_t>& columns,
                                          size_t nCoeffs,
                                          const std::vector<Vector_<>>& batchRawRisks,
                                          CalibrationMcResult_* result) {
            AAD::RecordingScope_ recording;
            auto model = BuildCalibrationGsrActive(data);
            model->Allocate(script.TimeLine(), script.DefLine());
            AAD::Rewind(*AAD::Tape());
            for (auto* p : model->Parameters())
                AAD::PutOnTape(*p);
            recording.StartRecording();
            model->Init(script.TimeLine(), script.DefLine());
            recording.FinishRecording();
            const size_t nodes = AAD::Tape()->nodes_.Size();
            if (nodes > result->peakTapeNodes_) {
                result->peakTapeNodes_ = nodes;
                result->peakTapeBytes_ = std::max(result->peakTapeBytes_, AAD::MeasureTape(*AAD::Tape()).capacityBytes_);
            }
            std::vector<AAD::Number_> coeffs;
            coeffs.reserve(nCoeffs);
            AAD::GsrJitAccess_::Visit(*model, [&](AAD::Number_ coefficient) { coeffs.push_back(coefficient); });
            Admit(coeffs.size() == nCoeffs, "Inconsistent CalibrationMC GSR coefficients");
            for (size_t b = 0; b < batchRawRisks.size(); ++b) {
                recording.ClearAdjoints();
                for (size_t i = 0; i < nCoeffs; ++i)
                    if (!coeffs[i].IsPassive())
                        AAD::NativeOperations_::AddSeed(coeffs[i], batchRawRisks[b][i]);
                recording.Reverse();
                auto& derivs = result->batches_[b].derivatives_;
                derivs.Resize(columns.size());
                for (size_t j = 0; j < columns.size(); ++j) {
                    const double d = AAD::NativeOperations_::ReadAdjoint(*model->Parameters()[columns[j]]);
                    Admit(std::isfinite(d), "Non-finite CalibrationMC GSR sensitivity");
                    derivs[j] = d;
                }
            }
            recording.Close();
        }
        bool PlanMatchesCalibrationRun(const std::shared_ptr<const CalibrationMcJitPlan_>& plan,
                                       const CalibrationMcSettings_& settings,
                                       size_t nActive,
                                       size_t nCoeffs,
                                       const AAD::GSR_<double>& gsr) {
            return plan && plan->aad_ == settings.aad_ && plan->nActive_ == nActive && plan->nCoeffs_ == nCoeffs &&
                   plan->nNormals_ == gsr.SimDim() && plan->nParams_ == gsr.Parameters().size();
        }

        void ExecuteCalibPlan(const CalibrationMcJitPlan_& plan,
                              const CalibrationMcSettings_& settings,
                              const Vector_<>& inputs,
                              const Vector_<CalibrationMcBatch_>& ranges,
                              Vector_<>* means,
                              std::vector<Vector_<>>* rawRisks) {
            if (plan.kernel_.lanes_ == 8)
                ExecuteCalibRangesTyped<AAD::Jit::Pack512_>(plan, settings, inputs, ranges, means, rawRisks);
            else
                ExecuteCalibRangesTyped<AAD::Jit::Pack_>(plan, settings, inputs, ranges, means, rawRisks);
        }
        void StoreCalibMeans(const Vector_<>& means, size_t nCols, CalibrationMcResult_* result) {
            result->batches_.clear();
            result->batches_.reserve(means.size());
            for (const double m : means)
                result->batches_.push_back({m, Vector_<>(nCols, 0.0)});
        }
    } // namespace

    std::shared_ptr<const CalibrationMcJitPlan_>
    PrepareCalibrationMcJitPlan(const Script::PreparedScript_& script, const Handle_<ModelData_>& data, const CalibrationMcSettings_& settings) {
        if (!AAD::CaptureEngine().jit_ || CalibrationJitExclusion(script, settings))
            return nullptr;
        try {
            const auto gsr = BuildCalibrationGsrDouble(script, data);
            Vector_<> coeffsOnly;
            AAD::GsrJitAccess_::Visit(*gsr, [&](double value) {
                Admit(coeffsOnly.size() < MAX_SLOTS, "GSR coefficient limit");
                coeffsOnly.push_back(value);
            });
            return BuildCalibrationMcPlan(script, data, settings, *gsr, coeffsOnly);
        } catch (const Unsupported_&) {
            return nullptr;
        } catch (const Exception_&) {
            return nullptr;
        }
    }

    bool TryJitCalibrationMc(const Script::PreparedScript_& script,
                             const Handle_<ModelData_>& data,
                             const CalibrationMcSettings_& settings,
                             const std::shared_ptr<const CalibrationMcJitPlan_>& cachedPlan,
                             CalibrationMcResult_* result) {
        result->aad_ = {};
        if (settings.aad_)
            result->aad_.engine_ = "AADET";
        if (!AAD::CaptureEngine().jit_ || result->ranges_.empty())
            return false;
        if (const auto* reason = CalibrationJitExclusion(script, settings)) {
            result->aad_.fallback_ = reason;
            AAD::Jit::RecordExecutionFallback(reason);
            if (settings.aad_)
                result->aad_.engine_ = Script::Detail::SweepEngine();
            return false;
        }
        try {
            const auto gsr = BuildCalibrationGsrDouble(script, data);
            const auto columns = CalibrationMcParameterColumns(gsr->ParameterLabels(), settings.parameterLabels_);
            const auto inputs = ExtractCalibrationInputs(script, *gsr);
            const size_t nCoeffs = inputs.size() - script.Product().ConstVarValues().size();
            auto plan = PlanMatchesCalibrationRun(cachedPlan, settings, inputs.size(), nCoeffs, *gsr)
                            ? cachedPlan
                            : BuildCalibrationMcPlan(script, data, settings, *gsr,
                                                     Vector_<>(inputs.begin(), inputs.begin() + static_cast<std::ptrdiff_t>(nCoeffs)));
            Vector_<> means;
            std::vector<Vector_<>> rawRisks;
            ExecuteCalibPlan(*plan, settings, inputs, result->ranges_, &means, &rawRisks);
            StoreCalibMeans(means, columns.size(), result);
            if (settings.aad_)
                PullbackCalibrationMcBatches(script, *data, columns, nCoeffs, rawRisks, result);
            result->aad_ = plan->execution_;
            if (plan == cachedPlan) {
                result->aad_.planReused_ = true;
                result->aad_.compileSeconds_ = 0.0;
            }
            AAD::Jit::RecordExecutionHit();
            return true;
        } catch (const Unsupported_& unsupported) {
            result->aad_.fallback_ = unsupported.reason_;
            AAD::Jit::RecordExecutionFallback(unsupported.reason_);
        } catch (const Exception_&) {
            result->aad_.fallback_ = "CalibrationMC execution failed";
            AAD::Jit::RecordExecutionFallback("CalibrationMC execution failed");
        }
        if (settings.aad_)
            result->aad_.engine_ = Script::Detail::SweepEngine();
        result->batches_.clear();
        return false;
    }
} // namespace Dal::CalibrationMcInternal
