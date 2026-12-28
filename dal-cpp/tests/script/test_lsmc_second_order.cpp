#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <sstream>

#include <dal/indice/index.hpp>
#include <dal/indice/index/ir.hpp>
#include <dal/math/aad/profiling.hpp>
#include <dal/math/aad/tapecapacity.hpp>
#include <dal/model/gsrdata.hpp>
#include <dal/platform/initall.hpp>
#include <dal/protocol/conventions.hpp>
#include <dal/script/detail/lsmcsecondorder.hpp>
#include <dal/script/simulation.hpp>
#include <dal/time/dateincrement.hpp>
#include <dal/time/schedules.hpp>

#include "../math/aad/second_order_test_support.hpp"

using namespace Dal;
using namespace Dal::Script;

namespace {
    using Dual = AAD::ForwardOverReverseNumber_;

    AAD::ForwardOverReverseResult_ At(double x, const AAD::NativeDirectionalFunction_& payoff) {
        AAD::ForwardOverReverseRequest_ request;
        request.directions_ = Matrix_<>(1, 1, 1.0);
        return AAD::EvaluateForwardOverReverse(payoff, {x}, request);
    }

    struct Fixture_ {
        Handle_<ScriptProductData_> product_;
        Handle_<ModelData_> model_;
        ScriptValuationSettings_ valuation_;
        MonteCarloSettings_ settings_;
    };

    Fixture_ Put() {
        const Date_ today(2026, 10, 10);
        const Date_ first(2027, 4, 10), last(2027, 10, 10);
        Fixture_ fixture{Handle_<ScriptProductData_>(new ScriptProductData_("bermudan_put", {Cell_("K"), Cell_(first), Cell_(last)},
                                                                            {"100", "EXERCISE MAX(K - spot(), 0)", "EXERCISE MAX(K - spot(), 0)"})),
                         Handle_<ModelData_>(new BSModelData_("bs", 100.0, 0.2, 0.05, 0.0)),
                         {},
                         {}};
        fixture.valuation_.evaluationDate_ = today;
        fixture.settings_.smooth_ = 2.0;
        fixture.settings_.lsmcTrainingPaths_ = 4096;
        fixture.settings_.secondOrderInputs_ = {"spot", "vol"};
        return fixture;
    }

    String_ SwaptionPayoff(const char* start, const char* tenor, const char* coupons) {
        return String_("s = FIX(IR[USD,SWAP,") + tenor + "," + start + "]) a = 0.5 * (" + coupons + ") ";
    }

    Fixture_ Swaption(double g = 0.01) {
        const Date_ today(2026, 9, 28), horizon(2034, 9, 28);
        const Date_ first(2027, 9, 28), last(2028, 9, 28);
        const double years = (horizon - today) / DAYS_PER_YEAR;
        Matrix_<> projection(1, 2, 0.0);
        projection(0, 1) = -0.03 * years;
        const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "USD", {today, horizon}, {0.0, -0.02 * years}, {"3M"}, projection));
        const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today}, {g}, {today}, {1.0}));
        ScriptProductSettings_ contract;
        contract.regressionFeatures_ = {"VAR[s]"};
        const auto firstPayoff = SwaptionPayoff(
            "2027-09-28", "2Y", "FIX(IR[USD,DF,2028-03-28]) + FIX(IR[USD,DF,2028-09-28]) + FIX(IR[USD,DF,2029-03-28]) + FIX(IR[USD,DF,2029-09-28])");
        const auto lastPayoff = SwaptionPayoff("2028-09-28", "1Y", "FIX(IR[USD,DF,2029-03-28]) + FIX(IR[USD,DF,2029-09-28])");
        Fixture_ fixture{Handle_<ScriptProductData_>(new ScriptProductData_(
                             "bermudan_swaption", {Cell_("K"), Cell_(first), Cell_(last)},
                             {"0.03", firstPayoff + "EXERCISE MAX((s-K)*a, 0)", lastPayoff + "pay PAYS MAX((s-K)*a, 0)"}, contract)),
                         Handle_<ModelData_>(new GSRModelData_("gsr", curve, vol)),
                         {},
                         {}};
        fixture.valuation_.evaluationDate_ = today;
        fixture.settings_.smooth_ = 2e-4;
        fixture.settings_.lsmcTrainingPaths_ = 4096;
        fixture.settings_.secondOrderInputs_ = {"g:2026-09-28", "logdf:OIS:2034-09-28", "K"};
        return fixture;
    }

    SimResults_ Evaluate(const Fixture_& fixture, size_t paths) {
        return MCSimulation<AAD::Number_>(*fixture.product_, fixture.model_, paths, fixture.valuation_, fixture.settings_);
    }

    PreparedScript_ PrepareAad(const Fixture_& fixture) {
        auto model = CreateModel<double>(fixture.model_);
        return PrepareScript(*fixture.product_, model.get(), fixture.valuation_, fixture.settings_);
    }

    struct ReplayThreads_ {
        ThreadPool_* pool_ = ThreadPool_::GetInstance();
        size_t previous_ = pool_->NumThreads();
        explicit ReplayThreads_(size_t count) { pool_->Start(count, true); }
        ~ReplayThreads_() { pool_->Start(previous_, true); }
    };

    template <class F_> size_t RequiredBudget(const F_& evaluate, size_t cap) {
        try {
            (void)evaluate();
            return cap;
        } catch (const Exception_& error) {
            const std::string message(error.what());
            constexpr char REQUIRED[] = "Tape capacity budget exceeded [required=";
            const auto pos = message.find(REQUIRED);
            if (pos == std::string::npos)
                throw;
            const auto limitPos = message.find("limit=", pos);
            if (limitPos == std::string::npos)
                throw;
            const auto limit = static_cast<size_t>(std::stoull(message.substr(limitPos + 6)));
            EXPECT_TRUE(limit == cap || (cap >= AAD::TapeCleanupCapacityBytes() && limit == cap - AAD::TapeCleanupCapacityBytes()));
            const auto required = static_cast<size_t>(std::stoull(message.substr(pos + sizeof(REQUIRED) - 1)));
            return required + (cap - limit);
        }
    }

    void ExpectUnsupportedBeforeTraining(const Fixture_& fixture, const char* fragment) {
        AAD::ProfilingData_ profile;
        std::optional<AAD::ProfilingScope_> measure;
        if (AAD::ProfilingAvailable())
            measure.emplace(&profile);
        try {
            (void)Evaluate(fixture, 65);
            FAIL() << "expected an unsupported request";
        } catch (const ScriptError_& error) {
            const std::string message(error.what());
            ASSERT_NE(message.find("UnsupportedSecondOrder"), std::string::npos);
            ASSERT_NE(message.find(fragment), std::string::npos);
        }
        measure.reset();
        if (AAD::ProfilingAvailable())
            ASSERT_EQ(profile.Phase(AAD::AADProfilingPhase_::Value_::LSM_TRAIN).calls_, 0U);
    }

    long double ReferencePositivePart(long double x, long double width) {
        if (x <= 0)
            return 0;
        if (x >= width)
            return x;
        const long double t = x / width;
        return width * (6 * std::pow(t, 3) - 8 * std::pow(t, 4) + 3 * std::pow(t, 5));
    }

    long double ReferenceGate(long double x) {
        const long double t = std::clamp(x, 0.0L, 1.0L);
        return 6 * std::pow(t, 5) - 15 * std::pow(t, 4) + 10 * std::pow(t, 3);
    }

    long double Predict(const ExerciseEventStats_& day, long double feature) {
        if (day.coefficients_.size() <= 1)
            return day.coefficients_.empty() ? 0.0L : day.coefficients_[0];
        const auto z = (feature - day.normalizationMeans_[0]) / day.normalizationSigmas_[0];
        long double sum = 0;
        for (size_t term = 0; term < day.coefficients_.size(); ++term)
            sum += day.coefficients_[term] * std::pow(z, day.basisPowers_[term][0]);
        return sum;
    }

    struct RateTerms_ {
        struct Floating_ {
            long double start_, end_, payment_, couponToLiborAccrual_;
        };
        Vector_<std::pair<long double, long double>> fixed_;
        Vector_<Floating_> floating_;
        Vector_<long double> annuityDates_;
    };

    struct GaussianState_ {
        long double g_, h_, discount_, projection_, t_ = 0, x_ = 0, logDiscount_ = 0;

        void Advance(long double time, double z) {
            const auto dt = time - t_;
            const auto step = g_ * std::sqrt(dt);
            const auto factor = h_ * dt;
            const auto discountNormal = 0.5L * factor * step;
            logDiscount_ += discount_ * dt - 0.5L * g_ * g_ * factor * t_ * (h_ * t_ + factor) - 0.5L * discountNormal * discountNormal -
                            factor * x_ - discountNormal * z;
            x_ += step * z;
            t_ = time;
        }

        long double BondLog(long double maturity) const {
            const auto span = maturity - t_;
            const auto loading = h_ * span;
            return discount_ * span - loading * (x_ + 0.5L * g_ * g_ * t_ * h_ * maturity);
        }

        long double Rate(const RateTerms_& terms) const {
            long double fixed = 0, floating = 0;
            for (const auto& [payment, accrual] : terms.fixed_)
                fixed += accrual * std::exp(BondLog(payment));
            for (const auto& coupon : terms.floating_) {
                const auto logRatio = (projection_ - discount_) * (coupon.start_ - coupon.end_) + BondLog(coupon.start_) - BondLog(coupon.end_);
                floating += coupon.couponToLiborAccrual_ * std::expm1(logRatio) * std::exp(BondLog(coupon.payment_));
            }
            return floating / fixed;
        }
    };

    long double Time(const Date_& today, const Date_& date) { return static_cast<long double>(date - today) / 365; }

    void AddSwapCoupons(const Date_& today, const Date_& event, const Index::Swap_& swap, RateTerms_* terms) {
        const auto start = swap.StartDate(DateTime_(event, 0.0));
        const auto maturity = Date::ParseIncrement(swap.tenor_)->FwdFrom(start);
        const auto schedules = [&](const auto& convention) {
            return MakeSchedulePeriods(start, maturity, convention.paymentFrequency_, convention.accrualHolidays_, 0, Holidays::None(),
                                       convention.paymentLag_, convention.paymentHolidays_, DateGeneration_("Forward"),
                                       convention.businessDayConvention_, convention.paymentConvention_, convention.endOfMonth_);
        };
        const auto& fixed = Ccy::Conventions::SwapFixedLeg()(swap.ccy_);
        for (const auto& p : schedules(fixed))
            terms->fixed_.emplace_back(Time(today, p.paymentDate_), fixed.dayBasis_(p.accrualStart_, p.accrualEnd_, p.dayCountContext_.get()));
        const auto& floating = Ccy::Conventions::SwapFloatLeg()(swap.ccy_);
        const auto& libor = Ccy::Conventions::LiborDayBasis()(swap.ccy_);
        for (const auto& p : schedules(floating)) {
            const double accrual = floating.dayBasis_(p.accrualStart_, p.accrualEnd_, p.dayCountContext_.get());
            terms->floating_.push_back({Time(today, p.accrualStart_), Time(today, p.accrualEnd_), Time(today, p.paymentDate_),
                                        accrual / libor(p.accrualStart_, p.accrualEnd_, nullptr)});
        }
    }

    struct Reference_ {
        const Fixture_& fixture_;
        PreparedScript_ prepared_;
        LsmcDiagnostics_ policy_;
        Vector_<Vector_<>> normals_;
        bool rates_;
        Vector_<String_> axis_;
        Vector_<> point_;
        RateTerms_ rateTerms_[2];

        static PreparedScript_ Prepare(const Fixture_& fixture) {
            auto simulation = fixture.settings_;
            simulation.secondOrderInputs_.clear();
            auto model = CreateModel<double>(fixture.model_);
            return PrepareScript(*fixture.product_, model.get(), fixture.valuation_, simulation);
        }

        explicit Reference_(const Fixture_& fixture, size_t paths, bool rates)
            : fixture_(fixture), prepared_(Prepare(fixture)), normals_(paths), rates_(rates) {
            auto model = CreateModel<double>(fixture.model_);
            model->Allocate(prepared_.TimeLine(), prepared_.DefLine());
            model->Init(prepared_.TimeLine(), prepared_.DefLine());
            (void)MCLsmcSimulation(prepared_, model.get(), paths, &policy_);
            auto random = CreateRNG("sobol", *model, false);
            random->SkipNormalTo(policy_.trainingPaths_ + policy_.validationPaths_);
            for (auto& path : normals_) {
                path.Resize(model->SimDim());
                random->FillNormal(&path);
            }
            axis_ = Vector::Join(model->ParameterLabels(), prepared_.ConstVarNames());
            for (const auto* p : model->Parameters())
                point_.push_back(*p);
            point_.Append(prepared_.Product().ConstVarValues());
            if (rates_)
                for (size_t e = 0; e != 2; ++e)
                    ReadRateTerms(e);
        }

        void ReadRateTerms(size_t e) {
            const auto sample = prepared_.Plan().EventToSample()[e];
            const auto event = prepared_.Plan().SampleDates()[sample];
            const auto& names = prepared_.DefLine()[sample].indexNames_;
            for (const auto& name : names) {
                const Handle_<Index_> index(Index::Parse(name));
                if (const auto* swap = dynamic_cast<const Index::Swap_*>(index.get()))
                    AddSwapCoupons(prepared_.EvaluationDate(), event, *swap, &rateTerms_[e]);
                else if (const auto* df = dynamic_cast<const Index::DF_*>(index.get()))
                    rateTerms_[e].annuityDates_.push_back(Time(prepared_.EvaluationDate(), df->Maturity(DateTime_(event, 0.0))));
            }
        }

        long double
        DiscountedExercise(size_t e, long double h, long double feature, long double discount, long double hold, size_t* transition) const {
            const long double width = fixture_.settings_.smooth_;
            if (rates_ && e == 1)
                return h * discount;
            const auto prediction = Predict(policy_.events_[e], feature);
            const long double degree = ReferenceGate(0.5L + (h - prediction) / width) * ReferenceGate(h / width);
            if (transition && e == 0 && degree > 0 && degree < 1)
                ++*transition;
            return degree * h * discount + (1 - degree) * hold;
        }

        long double RatePath(const Vector_<>& point, const Vector_<>& normals, size_t* transition) const {
            const Date_ today = prepared_.EvaluationDate();
            const auto horizon = Time(today, Date_(2034, 9, 28));
            GaussianState_ state{point[2], point[3], point[0] / horizon, point[1] / horizon};
            long double payoffs[2], features[2], discounts[2];
            for (size_t e = 0; e != 2; ++e) {
                state.Advance(Time(today, prepared_.EventDates()[e]), normals[e]);
                discounts[e] = std::exp(state.logDiscount_);
                features[e] = state.Rate(rateTerms_[e]);
                long double annuity = 0;
                for (auto payment : rateTerms_[e].annuityDates_)
                    annuity += 0.5L * std::exp(state.BondLog(payment));
                payoffs[e] = ReferencePositivePart((features[e] - point.back()) * annuity, fixture_.settings_.smooth_);
            }
            return DiscountedExercise(0, payoffs[0], features[0], discounts[0], payoffs[1] * discounts[1], transition);
        }

        long double Price(const Vector_<>& point, size_t* transition = nullptr) const {
            if (rates_) {
                long double sum = 0, correction = 0;
                for (const auto& z : normals_) {
                    const auto addend = RatePath(point, z, transition) - correction;
                    const auto total = sum + addend;
                    correction = (total - sum) - addend;
                    sum = total;
                }
                return sum / normals_.size();
            }
            auto model = CreateModel<double>(fixture_.model_);
            for (size_t i = 0; i < model->Parameters().size(); ++i)
                *model->Parameters()[i] = point[i];
            model->Allocate(prepared_.TimeLine(), prepared_.DefLine());
            model->Init(prepared_.TimeLine(), prepared_.DefLine());
            AAD::Scenario_<> scenario;
            AllocatePath(prepared_.DefLine(), scenario);
            InitializePath(scenario);
            const long double width = fixture_.settings_.smooth_;
            const auto& samples = prepared_.Plan().EventToSample();
            long double sum = 0;
            for (const auto& z : normals_) {
                model->GeneratePath(z, &scenario);
                long double discounted = 0;
                for (size_t e = 2; e-- > 0;) {
                    const auto& sample = scenario[samples[e]];
                    const long double feature = sample.spot_;
                    const long double h = ReferencePositivePart(point.back() - feature, width);
                    discounted = DiscountedExercise(e, h, feature, 1.0L / sample.numeraire_, discounted, transition);
                }
                sum += discounted;
            }
            return sum / normals_.size();
        }
    };

    std::pair<double, double> Difference(const Reference_& ref, size_t axis, double step, long double base) {
        Vector_<> point = ref.point_;
        const auto at = [&](int multiple) {
            point[axis] = ref.point_[axis] + multiple * step;
            return ref.Price(point) - base;
        };
        const auto mm = at(-2), m = at(-1), p = at(1), pp = at(2);
        return {static_cast<double>((mm - 8 * m + 8 * p - pp) / (12 * step)), static_cast<double>((-mm + 16 * m + 16 * p - pp) / (12 * step * step))};
    }

    double ReferenceStep(const String_& name, bool rates) {
        if (!rates)
            return name == "spot" ? 0.025 : 1e-4;
        return name == "K" ? 1e-6 : 5e-6;
    }

    void CheckReference(const Fixture_& fixture, bool rates) {
        constexpr size_t PATHS = 4096;
        const auto result = Evaluate(fixture, PATHS);
        const Reference_ reference(fixture, PATHS, rates);
        size_t transition = 0;
        const auto base = reference.Price(reference.point_, &transition);
        ASSERT_GT(transition, 0U);
        ASSERT_GT(reference.policy_.events_[0].exerciseRate_, 0.0);
        ASSERT_LT(reference.policy_.events_[0].exerciseRate_, 1.0);
        ASSERT_NEAR(result.aggregated_ / PATHS, static_cast<double>(base), 2e-12);
        ASSERT_EQ(result.SecondOrderNames(), fixture.settings_.secondOrderInputs_);
        std::ostringstream evidence;
        evidence.precision(15);
        evidence << "PV=" << static_cast<double>(base) << ", transition=" << transition;
        for (size_t axis = 0; axis < reference.axis_.size(); ++axis) {
            const auto& name = reference.axis_[axis];
            const double step = ReferenceStep(name, rates);
            const auto medium = Difference(reference, axis, step / 2, base);
            const auto fine = Difference(reference, axis, step / 4, base);
            SCOPED_TRACE(name.c_str());
            ASSERT_NEAR(result[name], fine.first, 1e-5 + 5e-4 * std::abs(fine.first));
            if (std::find(result.SecondOrderNames().begin(), result.SecondOrderNames().end(), name) == result.SecondOrderNames().end())
                continue;
            const double tolerance = 1e-5 + 5e-4 * std::abs(fine.second);
            ASSERT_NEAR(medium.second, fine.second, tolerance / 4.0);
            ASSERT_NEAR(result.SecondOrder(name), fine.second, tolerance);
            const auto coarse = Difference(reference, axis, step, base);
            evidence << ", " << name << "=" << result[name] << "/" << result.SecondOrder(name) << " [step " << step << ": " << coarse.second << "/"
                     << medium.second << "/" << fine.second << "]";
        }
        testing::Test::RecordProperty("numeric_reference", evidence.str());
    }
} // namespace

TEST(LsmcSecondOrderTest, TestC2EndpointsAndFrozenExerciseMidpoint) {
    const struct {
        AAD::NativeDirectionalFunction_ payoff_;
        double left_, right_, endSlope_;
    } cases[] = {
        {[](auto*, const Vector_<Dual>& x) { return Script::Detail::C2PositivePart(x[0], 1.0); }, 0.0, 1.0, 1.0},
        {[](auto*, const Vector_<Dual>& x) { return Script::Detail::C2ExerciseRamp(x[0], 0.0, 1.0, 1.0); }, 0.0, 1.0, 0.0},
        {[](auto*, const Vector_<Dual>& x) { return Script::Detail::C2ExerciseRamp(x[0], -0.5, 0.5, 1.0); }, -0.5, 0.5, 0.0},
    };
    for (const auto& test : cases) {
        for (double offset : {-1e-8, 0.0, 1e-8}) {
            const auto left = At(test.left_ + offset, test.payoff_);
            const auto right = At(test.right_ + offset, test.payoff_);
            ASSERT_NEAR(left.Value(), 0.0, 1.1e-7);
            ASSERT_NEAR(right.Value(), 1.0, 1.1e-7);
            ASSERT_NEAR(left.Gradient()[0], 0.0, 1e-10);
            ASSERT_NEAR(right.Gradient()[0], test.endSlope_, 1e-10);
            ASSERT_NEAR(left.HessianProducts()(0, 0), 0.0, 5e-6);
            ASSERT_NEAR(right.HessianProducts()(0, 0), 0.0, 5e-6);
        }
    }
    const auto midpoint = At(1.0, [](auto*, const Vector_<Dual>& x) { return Script::Detail::C2ExerciseBlend(x[0], Dual(1.0), Dual(0.0), 1.0); });
    ASSERT_DOUBLE_EQ(midpoint.Value(), 0.5);
    ASSERT_DOUBLE_EQ(midpoint.Gradient()[0], 2.375);
    ASSERT_DOUBLE_EQ(midpoint.HessianProducts()(0, 0), 3.75);
}

TEST(LsmcSecondOrderTest, TestSameDayCashFlowAndActiveNumeraire) {
    const auto result = At(0.0, [](auto*, const Vector_<Dual>& v) {
        const auto& x = v[0];
        const auto d0 = exp(-x) / 2.0;
        const auto d1 = exp(-2.0 * x) / 3.0;
        const auto d2 = exp(-3.0 * x) / 4.0;
        const auto value = Script::Detail::C2ExerciseBlend(1.0 + x, 1.0 + x / 2.0 + x * x / 4.0, 3.0 + 8.0 * d2 / d1, 1.0);
        return 2.0 * d0 + value * d1;
    });
    ASSERT_NEAR(result.Value(), 8.0 / 3.0, 1e-14);
    ASSERT_NEAR(result.Gradient()[0], -23.0 / 3.0, 1e-14);
    ASSERT_NEAR(result.HessianProducts()(0, 0), 28.875, 1e-13);
}

TEST(LsmcSecondOrderTest, TestCompiledFrozenReplayUsesTangentKernel) {
    RegisterAll_::Init(1);
    for (auto fixture : {Put(), Swaption()}) {
        fixture.settings_.lsmcRqmcReplicates_ = 2;
        fixture.settings_.lsmcTrainingSeed_ = 7;
        fixture.settings_.lsmcPricingSeed_ = 19;
        fixture.settings_.fullHessian_ = true;
        fixture.settings_.aadEngine_ = "AADET";
        const auto reference = Evaluate(fixture, 1027);
        fixture.settings_.aadEngine_ = "JIT";
        const auto result = Evaluate(fixture, 1027);
        ASSERT_EQ(result.aad_.WholePath(), JitAvailable()) << result.aad_.fallback_.c_str();
        ASSERT_NEAR(result.aggregated_ / 1027., reference.aggregated_ / 1027., 1e-10);
        ASSERT_EQ(result.names_, reference.names_);
        ASSERT_EQ(result.secondOrderNames_, reference.secondOrderNames_);
        ASSERT_EQ(result.secondOrderRisks_.size(), reference.secondOrderRisks_.size());
        for (size_t i = 0; i < result.risks_.size(); ++i)
            ASSERT_NEAR(result.risks_[i], reference.risks_[i], 1e-9 * std::max(1., std::abs(reference.risks_[i])));
        for (size_t i = 0; i < result.secondOrderRisks_.size(); ++i)
            ASSERT_NEAR(result.secondOrderRisks_[i], reference.secondOrderRisks_[i], 1e-8 * std::max(1., std::abs(reference.secondOrderRisks_[i])));
    }
}

TEST(LsmcSecondOrderTest, TestNativeBermudanPutAgainstCommonPathOracle) {
    RegisterAll_::Init(1);
    CheckReference(Put(), false);
}

TEST(LsmcSecondOrderTest, TestNativeGsrSwaptionAgainstCommonPathOracle) {
    RegisterAll_::Init(1);
    CheckReference(Swaption(), true);
}

TEST(LsmcSecondOrderTest, TestGsrDiscountsDelayedSameDayCashFlowWithActiveNumeraire) {
    const Date_ today(2025, 9, 28), event(2026, 9, 28), payment(2027, 9, 28);
    const Handle_<GSRCurveData_> curve(new GSRCurveData_("curve", today, "USD", {today, event, payment}, {0.0, -0.03, -0.06}, {}, Matrix_<>(0, 0)));
    const Handle_<GSRVolData_> vol(new GSRVolData_("vol", {today}, {0.01}, {today}, {1.0}));
    ScriptProductSettings_ contract;
    contract.regressionFeatures_ = {"IR[USD,DF,2027-09-28]"};
    Fixture_ fixture{Handle_<ScriptProductData_>(new ScriptProductData_("", {Cell_(event)}, {"pay PAYS 1 ON 2027-09-28 EXERCISE 0"}, contract)),
                     Handle_<ModelData_>(new GSRModelData_("gsr", curve, vol)),
                     {},
                     {}};
    fixture.valuation_.evaluationDate_ = today;
    fixture.settings_.lsmcTrainingPaths_ = 1;
    fixture.settings_.secondOrderInputs_ = {"g:2025-09-28", "logdf:OIS:2027-09-28"};
    auto random = CreateRNG("sobol", size_t{1}, false);
    random->SkipNormalTo(1);
    Vector_<> gaussian(1);
    random->FillNormal(&gaussian);
    const double g = 0.01, z = gaussian[0];
    const double expected = std::exp(-0.06 - 9.0 / 8.0 * g * g - 1.5 * g * z);
    const double slope = -9.0 / 4.0 * g - 1.5 * z;
    const auto result = Evaluate(fixture, 1);
    ASSERT_NEAR(result.aggregated_, expected, 1e-14);
    ASSERT_NEAR(result["g:2025-09-28"], expected * slope, 1e-13);
    ASSERT_NEAR(result.SecondOrder("g:2025-09-28"), expected * (slope * slope - 9.0 / 4.0), 1e-12);
    ASSERT_NEAR(result["logdf:OIS:2027-09-28"], expected, 1e-13);
    ASSERT_NEAR(result.SecondOrder("logdf:OIS:2027-09-28"), expected, 1e-13);
    fixture.settings_.fullHessian_ = true;
    const auto full = Evaluate(fixture, 1);
    ASSERT_NEAR(full.Hessian("g:2025-09-28", "logdf:OIS:2027-09-28"), expected * slope, 1e-12);
    ASSERT_NEAR(full.Hessian("logdf:OIS:2027-09-28", "g:2025-09-28"), expected * slope, 1e-12);
}

TEST(LsmcSecondOrderTest, TestReplicatesAndTailBatchesReduceInFixedOrder) {
    auto fixture = Put();
    fixture.settings_.lsmcTrainingPaths_ = 256;
    fixture.settings_.lsmcRqmcReplicates_ = 2;
    fixture.settings_.lsmcTrainingSeed_ = 17;
    fixture.settings_.lsmcPricingSeed_ = 29;
    constexpr size_t PATHS = 16385;
    const ReplayThreads_ threads(1);
    if (AAD::ProfilingAvailable()) {
        AAD::ProfilingData_ profile;
        {
            const AAD::ProfilingScope_ measure(&profile);
            ASSERT_FALSE(Evaluate(fixture, PATHS).aad_.WholePath());
        }
        ASSERT_TRUE(profile.complete_);
        ASSERT_EQ(profile.Phase(AAD::AADProfilingPhase_::Value_::LSM_TRAIN).calls_, 1U);
    }
    const auto single = Evaluate(fixture, PATHS);
    ThreadPool_::GetInstance()->Start(2, true);
    const auto multiple = Evaluate(fixture, PATHS);
    ASSERT_EQ(single.aggregated_, multiple.aggregated_);
    ASSERT_EQ(single.risks_, multiple.risks_);
    ASSERT_EQ(single.secondOrderRisks_, multiple.secondOrderRisks_);
    fixture.settings_.secondOrderInputs_ = {"vol"};
    const auto vol = Evaluate(fixture, PATHS);
    ASSERT_EQ(multiple.aggregated_, vol.aggregated_);
    ASSERT_EQ(multiple.risks_, vol.risks_);
    ASSERT_EQ(multiple.SecondOrder("vol"), vol.SecondOrder("vol"));
}

TEST(LsmcSecondOrderTest, TestReplayBudgetIsExactAndFailureDrainsBeforeRecovery) {
    auto fixture = Put();
    fixture.settings_.aadEngine_ = "AADET";
    fixture.settings_.enableAad_ = true;
    fixture.settings_.lsmcTrainingPaths_ = 32;
    constexpr size_t PATHS = 129;
    const ReplayThreads_ threads(1);
    const auto fresh = [&](size_t cap) {
        auto bounded = fixture;
        bounded.settings_.lsmcSecondOrderRecordingCapacityBudgetBytes_ = cap;
        return AAD::SecondOrderTestSupport::RunOnFreshThread([&] { return RequiredBudget([&] { return Evaluate(bounded, PATHS); }, cap); });
    };
    size_t peak = 0;
    for (int retry = 0; retry < 64; ++retry) {
        const size_t required = fresh(peak);
        if (required == peak)
            break;
        ASSERT_GT(required, peak);
        peak = required;
    }
    ASSERT_GT(peak, 0U);
    ASSERT_EQ(fresh(peak), peak);
    ASSERT_GE(fresh(peak - 1), peak);
    testing::Test::RecordProperty("exact_cold_capacity", std::to_string(peak));

    const auto preparedRequest = [&](size_t cap) {
        auto bounded = fixture;
        bounded.settings_.lsmcSecondOrderRecordingCapacityBudgetBytes_ = cap;
        const auto prepared = PrepareAad(bounded);
        return MCSecondOrderSimulation(prepared, bounded.model_, PATHS, bounded.settings_);
    };
    const auto exact = AAD::SecondOrderTestSupport::RunOnFreshThread([&] { return preparedRequest(peak); });
    const auto shortCap =
        AAD::SecondOrderTestSupport::RunOnFreshThread([&] { return RequiredBudget([&] { return preparedRequest(peak - 1); }, peak - 1); });
    ASSERT_EQ(shortCap, peak);
    ThreadPool_::GetInstance()->Start(2, true);
    const auto reference = Evaluate(fixture, PATHS);
    ASSERT_EQ(exact.aggregated_, reference.aggregated_);
    ASSERT_EQ(exact.risks_, reference.risks_);
    ASSERT_EQ(exact.secondOrderRisks_, reference.secondOrderRisks_);
    fixture.settings_.lsmcSecondOrderRecordingCapacityBudgetBytes_ = 0;
    ASSERT_THROW((void)Evaluate(fixture, PATHS), Exception_);
    auto jit = fixture;
    jit.settings_.aadEngine_ = "JIT";
    ASSERT_THROW((void)Evaluate(jit, PATHS), Exception_);
    fixture.settings_.lsmcSecondOrderRecordingCapacityBudgetBytes_.reset();
    const auto recovery = Evaluate(fixture, PATHS);
    ASSERT_EQ(recovery.aggregated_, reference.aggregated_);
    ASSERT_EQ(recovery.risks_, reference.risks_);
    ASSERT_EQ(recovery.secondOrderRisks_, reference.secondOrderRisks_);
}

TEST(LsmcSecondOrderTest, TestPreparedReplayRejectsSettingsConflictsBeforeTraining) {
    auto fixture = Put();
    fixture.settings_.enableAad_ = true;
    fixture.settings_.lsmcTrainingPaths_ = 32;
    fixture.settings_.secondOrderInputs_ = {"spot"};
    const auto prepared = PrepareAad(fixture);
    const auto evaluate = [&](const MonteCarloSettings_& request) { return MCSecondOrderSimulation(prepared, fixture.model_, 65, request); };
    const auto reject = [&](const MonteCarloSettings_& request, const char* fragment) {
        AAD::ProfilingData_ profile;
        {
            std::optional<AAD::ProfilingScope_> measure;
            if (AAD::ProfilingAvailable())
                measure.emplace(&profile);
            try {
                (void)evaluate(request);
                ADD_FAILURE() << "expected a conflict with " << fragment;
            } catch (const ScriptError_& error) {
                EXPECT_NE(std::string(error.what()).find(fragment), std::string::npos);
            }
        }
        if (AAD::ProfilingAvailable())
            EXPECT_EQ(profile.Phase(AAD::AADProfilingPhase_::Value_::LSM_TRAIN).calls_, 0U);
    };
    for (const char* input : {"unknown", "vol"}) {
        SCOPED_TRACE(input);
        auto requested = fixture.settings_;
        requested.secondOrderInputs_ = {input};
        reject(requested, "InvalidSecondOrderInput");
    }
    auto requested = fixture.settings_;
    requested.lsmcSecondOrderRecordingCapacityBudgetBytes_ = 0;
    reject(requested, "lsmcSecondOrderRecordingCapacityBudgetBytes_");
    requested = fixture.settings_;
    requested.smooth_ *= 2;
    reject(requested, "preparation snapshot");

    const auto result = evaluate(fixture.settings_);
    const auto ordinary = Evaluate(fixture, 65);
    EXPECT_EQ(result.SecondOrderNames(), fixture.settings_.secondOrderInputs_);
    EXPECT_EQ(result.aggregated_, ordinary.aggregated_);
    EXPECT_EQ(result.risks_, ordinary.risks_);
    EXPECT_EQ(result.secondOrderRisks_, ordinary.secondOrderRisks_);
    requested = fixture.settings_;
    requested.compiled_.reset();
    EXPECT_EQ(evaluate(requested).secondOrderRisks_, result.secondOrderRisks_);
}

TEST(LsmcSecondOrderTest, TestUnsupportedSettingsAndPayoffsFailBeforeTraining) {
    const auto fixture = Put();
    void (*const options[])(MonteCarloSettings_&) = {
        [](MonteCarloSettings_& s) { s.compiled_ = false; },
        [](MonteCarloSettings_& s) { s.lsmcPolicyRiskMode_ = "RetrainedBump"; },
        [](MonteCarloSettings_& s) { s.smooth_ = 0.0; },
        [](MonteCarloSettings_& s) { s.usePassiveConstants_ = true; },
    };
    for (auto set : options) {
        auto invalid = fixture;
        set(invalid.settings_);
        ExpectUnsupportedBeforeTraining(invalid, "");
    }
    ExpectUnsupportedBeforeTraining(Swaption(0.0), "positive variance");
    for (const char* script : {"EXERCISE 50 IF spot() > 100", "IF spot() > 100 THEN pay PAYS 1 END EXERCISE 100", "EXERCISE MAX(spot(), 1)"}) {
        SCOPED_TRACE(script);
        auto invalid = fixture;
        invalid.product_ = Handle_<ScriptProductData_>(new ScriptProductData_("", {Cell_(Date_(2027, 4, 10))}, {script}));
        ExpectUnsupportedBeforeTraining(invalid, "");
    }
}

namespace {
    void CheckSecondOrderJitVsAadet(Fixture_ fixture, size_t paths, double tol) {
        fixture.settings_.aadEngine_ = "AADET";
        const auto aadet = Evaluate(fixture, paths);
        fixture.settings_.aadEngine_ = "JIT";
        const auto jit = Evaluate(fixture, paths);
        if (AAD::JitAvailable())
            ASSERT_TRUE(jit.aad_.WholePath()) << jit.aad_.fallback_.c_str();
        ASSERT_NEAR(jit.aggregated_, aadet.aggregated_, tol * (1.0 + std::abs(aadet.aggregated_)));
        ASSERT_EQ(jit.risks_.size(), aadet.risks_.size());
        for (size_t i = 0; i < aadet.risks_.size(); ++i)
            ASSERT_NEAR(jit.risks_[i], aadet.risks_[i], tol * (1.0 + std::abs(aadet.risks_[i])));
        ASSERT_EQ(jit.secondOrderRisks_.size(), aadet.secondOrderRisks_.size());
        for (size_t i = 0; i < aadet.secondOrderRisks_.size(); ++i)
            ASSERT_NEAR(jit.secondOrderRisks_[i], aadet.secondOrderRisks_[i], tol * (1.0 + std::abs(aadet.secondOrderRisks_[i])));
    }
} // namespace

TEST(LsmcSecondOrderTest, TestJitSecondOrderMatchesAadetForBsGsrFullHessianAndRqmc) {
    auto bs = Put();
    bs.settings_.lsmcTrainingPaths_ = 512;
    bs.settings_.fullHessian_ = true;
    bs.settings_.lsmcRqmcReplicates_ = 2;
    bs.settings_.lsmcTrainingSeed_ = 17;
    bs.settings_.lsmcPricingSeed_ = 29;
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitVsAadet(bs, 513, 1e-10));

    auto gsr = Swaption();
    gsr.settings_.lsmcTrainingPaths_ = 512;
    gsr.settings_.fullHessian_ = true;
    ASSERT_NO_FATAL_FAILURE(CheckSecondOrderJitVsAadet(gsr, 257, 1e-9));
}
