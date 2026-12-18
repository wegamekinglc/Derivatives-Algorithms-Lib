#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/curveinstrument.hpp>
#include <dal-public/src/models.hpp>
#include <dal-public/src/quotescenarios.hpp>

#include "lab.hpp"

using namespace Dal;

namespace Lab {
    namespace {
        ScenarioPortfolio_ Positions(const Vector_<Date_>& exercise) {
            ScenarioPortfolio_ book;
            book.market_.valuationTime_ = DateTime_(TODAY, 9);
            book.market_.resultCurrency_ = Ccy_("USD");
            RateLegConvention_ leg;
            leg.paymentFrequency_ = PeriodLength_("3M");
            RateIndexConvention_ index;
            index.forecastTenor_ = leg.paymentFrequency_;
            const FixedFloatTradeTerms_ terms{100000., 0.05, true, leg, leg, index, {"USD-3M", 11, 0}, "usd", "usd"};
            book.swaps_.push_back({"swap", RateInstrumentType_("IRS"), TODAY, TODAY.AddDays(3), END, Ccy_("USD"), IrsTradeTerms_{terms}});
            const auto model = NewBSModelData("BS", 100., 0.2, 0.05, 0.);
            book.options_.push_back({"put", Ccy_("USD"), {OptionType_("PUT"), 100., exercise}, model});
            return book;
        }

        ScenarioCurve_ Curve() {
            CurveCalibrationSpecBuilder_ spec;
            spec.today_ = TODAY;
            spec.ccy_ = "USD";
            spec.curveName_ = "USD-OIS";
            RateLegConvention_ fixed, floating;
            fixed.paymentFrequency_ = PeriodLength_("6M");
            floating.paymentFrequency_ = PeriodLength_("3M");
            RateIndexConvention_ index;
            index.forecastTenor_ = PeriodLength_("12M");
            const auto start = TODAY.AddDays(2);
            for (int year : {2, 5}) {
                const auto maturity = start.AddDays(365 * year);
                spec.knotDates_.push_back(maturity);
                spec.instruments_.push_back(OISSwapNew(TODAY, start, maturity, 0.04, fixed, index, floating));
            }
            return {"usd", spec.Build(), {"2Y", "5Y"}};
        }
    } // namespace

    void Portfolio() {
        auto book = Positions({END});
        const Date_ node(2028, 9, 28);
        book.market_.curveComponents_["usd"] = DiscountLogDFNew("usd", "USD", {TODAY, node}, {0., -0.04});
        const Vector_<ScenarioShift_> small{LogDiscountShift_{"usd", node, -1e-7}, SpotShift_{"put", 1., 1e-5}};
        const auto estimated = EstimatePortfolioChange(book, small);
        const auto full = RevaluePortfolio(book, small);
        Report("linear_change", estimated.changesByCurrency_.at("USD"));
        Check("full_change", full.changesByCurrency_.at("USD"), estimated.changesByCurrency_.at("USD"), 1e-8);

        const SpotShift_ add{"put", 1., 10.}, scale{"put", 0.8, 0.};
        const auto stress = RevaluePortfolio(book, {add, scale});
        Check("add_then_scale", stress.steps_.back().after_, 88.);
        Check("scale_then_add", RevaluePortfolio(book, {scale, add}).steps_.back().after_, 90.);
        Report("stress_change", stress.changesByCurrency_.at("USD"));
    }

    void Refit() {
        QuoteScenarioPortfolio_ book;
        book.paths_ = 4096;
        book.positions_ = Positions({MID, END});
        book.curves_.push_back(Curve());
        const Vector_<QuoteShift_> shifts{RateQuoteShift_{"usd", "2Y", 0.001}, RateQuoteShift_{"usd", "2Y", -0.0002}, SpotShift_{"put", 1., -12.},
                                          VolatilityShift_{"put", 0.02}};
        const auto result = RevaluePortfolioWithRefit(book, shifts);
        Check("shifted_quote", result.steps_[1].after_, 0.0408);
        REQUIRE(result.refittedCurves_.size() == 1 && result.refittedCurves_.front() == "usd", "Expected one USD curve refit");
        REQUIRE(result.retrainedTrades_.size() == 1 && result.retrainedTrades_.front() == "put", "Expected one put policy retrain");
        std::cout << "LAB,curve_refits," << result.refittedCurves_.size() << '\n';
        std::cout << "LAB,policy_retrains," << result.retrainedTrades_.size() << '\n';
        double total = 0.;
        for (const auto& trade : result.trades_) {
            REQUIRE(trade.change_, trade.error_);
            Report(trade.id_ == "swap" ? "swap_change" : "put_change", *trade.change_);
            total += *trade.change_;
        }
        Check("refit_change", result.changesByCurrency_.at("USD"), total);
    }
} // namespace Lab
