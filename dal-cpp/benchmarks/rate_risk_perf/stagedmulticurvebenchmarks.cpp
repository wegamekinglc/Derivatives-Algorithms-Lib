#include <cmath>
#include <cstdio>

#include <dal/benchmarks/bench.hpp>
#include <dal/curve/calibration_internal.hpp>
#include <dal/curve/quoteriskaggregation.hpp>
#include <dal/curve/quoteriskmapping.hpp>
#include <dal/curve/ratecashflowpricing_internal.hpp>
#include <dal/curve/ycinstrument.hpp>

#include "stagedmulticurvebenchmarks.hpp"

namespace Dal::RateRiskPerf {
    namespace {
        constexpr int WARMUP = 3, REPEATS = 10;
        const Date_ TODAY(2026, 1, 15);
        const Ccy_ EUR("EUR");

        CurveCalibrationSpec_ Stage(const String_& tenor, int stageIndex, int quoteCount) {
            CurveCalibrationSpec_ stage;
            stage.today_ = TODAY;
            stage.ccy_ = EUR.String();
            stage.curveName_ = stageIndex == 0 ? "ESTR" : "Euribor" + tenor;
            stage.calibrateDiscountCurve_ = stageIndex == 0;
            stage.parameterization_ = CurveParameterization_::Value_::ZERO_RATE;
            stage.knotPolicy_ = CurveKnotPolicy_::Value_::INSTRUMENTS;
            stage.initialGuess_ = stage.calibrateDiscountCurve_ ? 0.025 : 0.005;
            stage.tolerance_ = 1.e-12;
            RateLegConvention_ leg;
            RateIndexConvention_ index;
            if (!stage.calibrateDiscountCurve_) {
                stage.targetTenor_ = PeriodLength_(tenor);
                leg.paymentFrequency_ = index.forecastTenor_ = stage.targetTenor_;
                index.useProjectionCurve_ = true;
            }
            for (int i = quoteCount; i > 0; --i) {
                const auto maturity = Date::AddMonths(TODAY, 12 * i);
                const double quote = 0.025 + 0.0005 * i + 0.001 * stageIndex;
                if (stage.calibrateDiscountCurve_)
                    stage.instruments_.emplace_back(new Deposit_(TODAY, TODAY, maturity, quote, index));
                else
                    stage.instruments_.emplace_back(new Swap_(TODAY, TODAY, maturity, quote, leg, index, leg));
            }
            return stage;
        }

        RateTradeDefinition_ Trade(const CurveCalibrationSpec_& forecast, int tradeIndex) {
            IrsTradeTerms_ terms;
            auto& swap = terms.value_;
            swap.notional_ = 1'000'000.;
            swap.payFixed_ = tradeIndex % 2 == 0;
            swap.contractRate_ = 0.03;
            swap.floatLeg_.paymentFrequency_ = swap.floatIndex_.forecastTenor_ = forecast.targetTenor_;
            swap.fixedLeg_.paymentFrequency_ = PeriodLength_("6M");
            swap.floatIndex_.useProjectionCurve_ = true;
            swap.fixingIdentity_ = {forecast.curveName_, 11, 0};
            swap.forecastComponentKey_ = forecast.curveName_;
            swap.discountComponentKey_ = "ESTR";
            return {"staged-irs-" + String::FromInt(tradeIndex),
                    RateInstrumentType_::Value_::IRS,
                    TODAY,
                    Date::AddMonths(TODAY, 1),
                    Date::AddMonths(TODAY, 18 + tradeIndex % 6),
                    EUR,
                    terms};
        }

        MultiCurveCalibrationResult_ Fit(const MultiCurveCalibrationSpec_& spec, bool legacy, StagedMultiCurveCalibrationRecord_* record) {
            auto result =
                legacy ? CalibrateMultiCurve(spec, record) : CalibrateMultiCurve(spec, StagedQuoteRiskMode_::Value_::SHARED_OIS_DISCOUNT, record);
            REQUIRE(record->unavailableReason_.empty(), record->unavailableStage_ + " " + record->unavailableReason_);
            REQUIRE(record->stages_.size() == spec.stages_.size(), "Every calibration stage must be recorded");
            return result;
        }

        struct Portfolio_ {
            Vector_<RateTradeDefinition_> trades_;
            RatePricingMarket_ market_;
            Vector_<RateQuoteRiskProvenance_> origins_;
        };

        Portfolio_ PreparePortfolio(const StagedMultiCurveCalibrationRecord_& record, int tradeCount) {
            Portfolio_ portfolio;
            portfolio.market_.valuationTime_ = DateTime_(TODAY, 10, 0);
            portfolio.market_.resultCurrency_ = EUR;
            RateQuoteRiskProvenanceConfig_ config{"EUR-shared-discount", {}};
            for (int s = 0; s < static_cast<int>(record.stages_.size()); ++s) {
                const auto& stage = record.stages_[s];
                portfolio.market_.curveComponents_.emplace(stage.spec_.curveName_, stage.curve_);
                config.componentKeyByParameterBlock_.emplace("stage:" + String::FromInt(s), stage.spec_.curveName_);
            }
            portfolio.origins_.push_back(BuildStagedMultiCurveQuoteRiskProvenance(record, portfolio.market_, config));
            const int forecastCount = static_cast<int>(record.stages_.size()) - 1;
            for (int i = 0; i < tradeCount; ++i)
                portfolio.trades_.push_back(Trade(record.stages_[1 + i % forecastCount].spec_, i));
            return portfolio;
        }

        void MeasureCapture(const char* label, const MultiCurveCalibrationSpec_& spec, bool legacy) {
            const int beforeFit = CurveCalibrationInvocationCount();
            const size_t beforeFactors = StagedQuoteRiskFactorizationCount();
            const auto elapsed = Bench::Run(
                label,
                [&] {
                    StagedMultiCurveCalibrationRecord_ record;
                    const auto fitted = Fit(spec, legacy, &record);
                    Bench::DoNotOptimize(&fitted);
                },
                WARMUP, REPEATS);
            const auto expected = (WARMUP + REPEATS) * spec.stages_.size();
            REQUIRE(static_cast<size_t>(CurveCalibrationInvocationCount() - beforeFit) == expected, "Expected one calibration per stage");
            REQUIRE(StagedQuoteRiskFactorizationCount() - beforeFactors == expected, "Expected one factorization per stage");
            Bench::Print(elapsed);
        }

        void MeasureAggregation(const char* label, const Portfolio_& portfolio, size_t quoteCount) {
            const int beforeFit = CurveCalibrationInvocationCount();
            const size_t beforeFactors = StagedQuoteRiskFactorizationCount();
            const int beforeSweeps = RateCashflowPricingInternal::g_nodeSensitivitySweepCount.load(std::memory_order_relaxed);
            double sink = 0.;
            const auto elapsed = Bench::Run(
                label,
                [&] {
                    const auto risk = AggregateRatePortfolioQuoteRisk(portfolio.trades_, portfolio.market_, portfolio.origins_);
                    REQUIRE(risk.provenanceFailures_.empty() && risk.buckets_.size() == quoteCount, "Expected a complete staged quote axis");
                    REQUIRE(risk.meta_.size() == portfolio.trades_.size(), "Expected one eligibility row per trade");
                    for (const auto& meta : risk.meta_)
                        REQUIRE(meta.eligible_, meta.originalNodeRiskReason_);
                    sink += risk.buckets_.front().dv01_ + risk.buckets_.back().dv01_;
                },
                WARMUP, REPEATS);
            REQUIRE(CurveCalibrationInvocationCount() == beforeFit, "Aggregation must reuse fitted curves");
            REQUIRE(StagedQuoteRiskFactorizationCount() == beforeFactors, "Aggregation must reuse stage factors");
            const int sweeps = RateCashflowPricingInternal::g_nodeSensitivitySweepCount.load(std::memory_order_relaxed) - beforeSweeps;
            REQUIRE(sweeps == 2 * (WARMUP + REPEATS) * static_cast<int>(portfolio.trades_.size()),
                    "Expected one discount and one forecast sweep per trade");
            REQUIRE(std::isfinite(sink), "Expected finite staged quote sensitivities");
            Bench::Print(elapsed);
            Bench::DoNotOptimize(&sink);
        }

        void RunCase(const char* captureLabel,
                     const char* aggregationLabel,
                     const Vector_<String_>& tenors,
                     int quoteCount,
                     int tradeCount,
                     bool legacy = false) {
            MultiCurveCalibrationSpec_ spec;
            spec.ccy_ = EUR.String();
            spec.stages_.push_back(Stage("", 0, quoteCount));
            for (int i = 0; i < static_cast<int>(tenors.size()); ++i)
                spec.stages_.push_back(Stage(tenors[i], i + 1, quoteCount));
            MeasureCapture(captureLabel, spec, legacy);
            StagedMultiCurveCalibrationRecord_ record;
            Fit(spec, legacy, &record);
            MeasureAggregation(aggregationLabel, PreparePortfolio(record, tradeCount), quoteCount * spec.stages_.size());
        }
    } // namespace

    void RunStagedMultiCurveBenchmarks() {
        Bench::PrintHeader();
        RunCase("Staged same-currency capture (legacy OIS+6M, 2 quotes/stage)", "Staged same-currency aggregation (legacy OIS+6M, 2 trades)", {"6M"},
                2, 2, true);
        RunCase("Shared discount capture (OIS+3M+6M, 8 quotes/stage)", "Shared discount aggregation (OIS+3M+6M, 24 trades)", {"3M", "6M"}, 8, 24);
        RunCase("Shared discount capture (OIS+1M+3M+6M+12M, 2 quotes/stage)", "Shared discount aggregation (OIS+1M+3M+6M+12M, 8 trades)",
                {"1M", "3M", "6M", "12M"}, 2, 8);
    }
} // namespace Dal::RateRiskPerf
