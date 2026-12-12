//
// Created by wegam on 2022/5/7.
//

#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <string>

#include <dal/platform/platform.hpp>

#include <dal/math/aad/native.hpp>
#include <dal/math/aad/recording.hpp>
#include <dal/math/analytics/vanilla.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/math/operators.hpp>

using namespace Dal;

namespace {
    double BlackAtmOracle(double forward, double vol) {
        return forward * std::erf(vol / (2.0 * std::sqrt(2.0)));
    }

    void CheckBlackRoundTrip(double forward, double strike, const OptionType_& type, double price, double vol, double guess = 0.0) {
        const double implied = Distribution::BlackIV(forward, strike, type, price, guess);
        ASSERT_NEAR(implied, vol, 1e-6);
        const double repriced = Distribution::BlackOpt(forward, implied, strike, type);
        const double timeValue = price - type.Payout(forward, strike);
        ASSERT_NEAR((repriced - price) / timeValue, 0.0, 5e-6);
    }

    double BachelierOracleFromMoneyness(double moneyness, double vol, const OptionType_& type) {
        const double d = moneyness / vol;
        const double cdf = 0.5 * std::erfc(-d / std::sqrt(2.0));
        const double pdf = std::exp(-0.5 * d * d) / 2.5066282746310002;
        const double call = moneyness * cdf + vol * pdf;
        const double put = call - moneyness;
        switch (type.Switch()) {
        case OptionType_::Value_::CALL:
            return call;
        case OptionType_::Value_::PUT:
            return put;
        case OptionType_::Value_::STRADDLE:
            return call + put;
        default:
            return 0.0;
        }
    }

    double BachelierOracle(double forward, double vol, double strike, const OptionType_& type) {
        return BachelierOracleFromMoneyness(forward - strike, vol, type);
    }
} // namespace

TEST(DistributionTest, TestBlackOptionPrice) {
    const auto vol = 0.2;
    const auto T = 2.0;
    const auto forward = 110.0;
    const auto dean_vol = vol * sqrt(T);
    DistributionBlack_ black(forward, dean_vol);

    auto call_price = black.OptionPrice(120.0, OptionType_("Call"));
    ASSERT_NEAR(call_price, 8.53592506, 1e-6);

    auto put_price = black.OptionPrice(120.0, OptionType_("Put"));
    ASSERT_NEAR(put_price, 18.53592506, 1e-6);

    auto straddle_price = black.OptionPrice(120.0, OptionType_("Straddle"));
    ASSERT_NEAR(straddle_price, 27.07185013, 1e-6);
}

TEST(DistributionTest, TestBlackOptionIV) {
    const auto vol = 0.2;
    const auto T = 2.0;
    const auto forward = 110.0;
    const auto strike = 120.0;
    const auto dean_vol = vol * sqrt(T);
    DistributionBlack_ black(forward, dean_vol);

    auto call_price = black.OptionPrice(strike, OptionType_("Call"));
    auto call_iv = Distribution::BlackIV(forward, strike, OptionType_("Call"), call_price);
    ASSERT_NEAR(call_iv, vol * sqrt(T), 1e-6);

    auto put_price = black.OptionPrice(strike, OptionType_("Put"));
    auto put_iv = Distribution::BlackIV(forward, strike, OptionType_("Put"), put_price);
    ASSERT_NEAR(put_iv, vol * sqrt(T), 1e-6);

    auto straddle_price = black.OptionPrice(120.0, OptionType_("Straddle"));
    auto straddle_iv = Distribution::BlackIV(forward, strike, OptionType_("Straddle"), straddle_price);
    ASSERT_NEAR(straddle_iv, vol * sqrt(T), 1e-6);
}

TEST(DistributionTest, TestBlackIntrinsicHasZeroImpliedVol) {
    const OptionType_ types[] = {OptionType_("Call"), OptionType_("Put"), OptionType_("Straddle")};
    for (const auto& type : types) {
        const double price = type.Payout(100.0, 1000000.0);
        ASSERT_DOUBLE_EQ(Distribution::BlackIV(100.0, 1000000.0, type, price), 0.0);
        ASSERT_DOUBLE_EQ(Distribution::BlackIV(100.0, 1000000.0, type, price, 0.5), 0.0);
    }
    ASSERT_DOUBLE_EQ(AAD::BlackScholesIVol(100.0, 1000000.0, 0.0, 4.0), 0.0);
}

TEST(DistributionTest, TestBlackStraddleIVAtPriceResolution) {
    const OptionType_ straddle("Straddle");
    const double forward = 100.0;
    struct Quote_ {
        double strike_;
        double vol_;
        double price_;
    };
    const Quote_ quotes[] = {{132.27513227513228, 0.070710678118654766, 32.275273468213769},
                             {161.29032258064515, 0.094868329805051388, 61.290323624295198},
                             {161.29032258064515, 0.11401754250991381, 61.290409061133502}};
    for (const auto& quote : quotes) {
        SCOPED_TRACE(testing::Message() << quote.strike_ << " " << quote.vol_);
        const double modelPrice = Distribution::BlackOpt(forward, quote.vol_, quote.strike_, straddle);
        for (double price : {modelPrice, quote.price_}) {
            const double implied = Distribution::BlackIV(forward, quote.strike_, straddle, price);
            ASSERT_NEAR(implied, quote.vol_, 2e-9);
            ASSERT_NEAR(Distribution::BlackOpt(forward, implied, quote.strike_, straddle), price, 2e-12);
        }
    }
}

TEST(DistributionTest, TestBlackDeepOutOfTheMoneyIV) {
    const OptionType_ call("Call");
    const double vol = 0.025;
    const double price = Distribution::BlackOpt(100.0, vol, 200.0, call);
    ASSERT_NEAR(price / 2.1647059319773522e-170, 1.0, 1e-8);
    CheckBlackRoundTrip(100.0, 200.0, call, price, vol);
}

TEST(DistributionTest, TestBlackLargeStraddleIVWithOverflowingTrials) {
    const OptionType_ straddle("Straddle");
    const double forward = 1e308;
    const double vol = 2.0;
    const double price = Distribution::BlackOpt(forward, vol, forward, straddle);
    ASSERT_NEAR(price / forward, 1.3653789842741716, 1e-12);
    ASSERT_TRUE(std::isinf(Distribution::BlackOpt(forward, 4.0, forward, straddle)));
    CheckBlackRoundTrip(forward, forward, straddle, price, vol);
}

TEST(DistributionTest, TestBlackSmallPositiveAtmPrice) {
    const double vol = 0.2;
    for (double scale : {1e-7, 1e-10, 1e-200}) {
        for (const OptionType_& type : {OptionType_("Call"), OptionType_("Put"), OptionType_("Straddle")}) {
            SCOPED_TRACE(testing::Message() << scale << " " << type.String());
            const double expected = BlackAtmOracle(scale, vol) * (type.Switch() == OptionType_::Value_::STRADDLE ? 2.0 : 1.0);
            const double price = Distribution::BlackOpt(scale, vol, scale, type);
            ASSERT_NEAR(price / expected, 1.0, 1e-10);
            ASSERT_DOUBLE_EQ(Distribution::BlackOpt(scale, 0.0, scale, type), 0.0);
        }
    }
}

TEST(DistributionTest, TestBlackSmallPositiveAtmIV) {
    const double vol = 0.2;
    for (double scale : {1e-10, 1e-7, 1e-200}) {
        for (const OptionType_& type : {OptionType_("Call"), OptionType_("Put"), OptionType_("Straddle")}) {
            SCOPED_TRACE(testing::Message() << scale << " " << type.String());
            const double expected = BlackAtmOracle(scale, vol) * (type.Switch() == OptionType_::Value_::STRADDLE ? 2.0 : 1.0);
            ASSERT_NO_FATAL_FAILURE(CheckBlackRoundTrip(scale, scale, type, expected, vol));
            ASSERT_NO_FATAL_FAILURE(CheckBlackRoundTrip(scale, scale, type, Distribution::BlackOpt(scale, vol, scale, type), vol));
        }
    }
    const double tiny = 1e-200;
    CheckBlackRoundTrip(tiny, tiny, OptionType_("Call"), BlackAtmOracle(tiny, vol), vol, 0.65);
}

TEST(DistributionTest, TestBlackSmallPositiveOffAtmIV) {
    const double forward = 1e-10;
    const double strike = 1.2e-10;
    const OptionType_ put("Put");
    const double normalStrike = strike / forward;
    for (double vol : {0.2, 0.032}) {
        SCOPED_TRACE(vol);
        const double dMinus = -std::log(normalStrike) / vol - 0.5 * vol;
        const double cdfMinus = 0.5 * std::erfc(-dMinus / std::sqrt(2.0));
        const double cdfPlus = 0.5 * std::erfc(-(dMinus + vol) / std::sqrt(2.0));
        const double timeValue = forward * (cdfPlus - normalStrike * cdfMinus);
        ASSERT_NO_FATAL_FAILURE(CheckBlackRoundTrip(forward, strike, put, (strike - forward) + timeValue, vol));
    }
}

TEST(DistributionTest, TestBlackSmallPositiveUnattainableQuote) {
    ASSERT_THROW(
        {
            try {
                Distribution::BlackIV(1e-10, 1e-10, OptionType_("Call"), 2e-10);
            } catch (const Dal::Exception_& error) {
                EXPECT_NE(std::string(error.what()).find("exhausted iterations in BlackIV"), std::string::npos);
                throw;
            }
        },
        Dal::Exception_);
}

TEST(DistributionTest, TestBlackLegacyPriceBoundaries) {
    const double vol = 0.2;
    const OptionType_ call("Call"), put("Put"), straddle("Straddle");
    for (const OptionType_& type : {call, put, straddle}) {
        const double expected = BlackAtmOracle(-1.0, vol) * (type.Switch() == OptionType_::Value_::STRADDLE ? 2.0 : 1.0);
        const double negativePrice = Distribution::BlackOpt(-1.0, vol, -1.0, type);
        ASSERT_NEAR(negativePrice / expected, 1.0, 1e-10);
        ASSERT_DOUBLE_EQ(Distribution::BlackOpt(-1e-8, vol, -1e-8, type), 0.0);
        ASSERT_DOUBLE_EQ(Distribution::BlackIV(-1.0, -1.0, type, 0.0), 0.0);
        ASSERT_THROW(Distribution::BlackIV(-1.0, -1.0, type, negativePrice), Dal::Exception_);
        for (double strike : {80.0, 100.0, 120.0})
            ASSERT_DOUBLE_EQ(Distribution::BlackOpt(100.0, 0.0, strike, type), type.Payout(100.0, strike));
    }
    ASSERT_DOUBLE_EQ(Distribution::BlackOpt(0.0, vol, 1.0, put), 1.0);
    ASSERT_DOUBLE_EQ(Distribution::BlackOpt(1.0, vol, -1.0, call), 2.0);
}

TEST(DistributionTest, TestBlackSmallPositiveAadVega) {
    const double forward = 1e-10;
    const double vol = 0.2;
    AAD::RecordingScope_ recording;
    AAD::Number_ activeVol;
    recording.RegisterInput(activeVol, vol);
    recording.StartRecording();
    const AAD::Number_ atm = forward;
    auto price = Distribution::BlackOpt(atm, activeVol, atm, OptionType_("Call"));
    ASSERT_NEAR(Value(price) / BlackAtmOracle(forward, vol), 1.0, 1e-10);
    recording.FinishRecording();
    AAD::NativeOperations_::SetSeed(price, 1.0, 0);
    recording.Reverse();
    ASSERT_NEAR(AAD::NativeOperations_::ReadAdjoint(activeVol, 0) / (forward * NPDF(vol / 2.0)), 1.0, 1e-10);
    recording.Close();
}

TEST(DistributionTest, TestBlackSmallPositiveAnnualizedRoundTrip) {
    const double forward = 1e-10;
    const double maturity = 0.25;
    const double annualVol = 0.4;
    const double price = BlackAtmOracle(forward, 0.2);
    ASSERT_NEAR(AAD::BlackScholes(forward, forward, annualVol, maturity) / price, 1.0, 1e-10);
    ASSERT_NEAR(AAD::BlackScholesIVol(forward, forward, price, maturity), annualVol, 1e-6);
    ASSERT_THROW(AAD::BlackScholesIVol(forward, forward, price, 0.0), Dal::Exception_);
}

TEST(DistributionTest, TestZeroVolGreeksUseDistributionLimits) {
    const OptionType_ types[] = {OptionType_("Call"), OptionType_("Put"), OptionType_("Straddle")};
    for (const auto& type : types) {
        const auto black = Distribution::BlackGreeks(100.0, 0.0, 100.0, type);
        const auto bachelier = Distribution::BachelierGreeks(100.0, 0.0, 100.0, type);
        const double delta = type.Switch() == OptionType_::Value_::CALL ? 0.5 : type.Switch() == OptionType_::Value_::PUT ? -0.5 : 0.0;
        const double vegaScale = type.Switch() == OptionType_::Value_::STRADDLE ? 2.0 : 1.0;
        ASSERT_DOUBLE_EQ(black[0], delta);
        ASSERT_DOUBLE_EQ(bachelier[0], delta);
        ASSERT_DOUBLE_EQ(black[1], vegaScale * 100.0 * NPDF(0.0));
        ASSERT_DOUBLE_EQ(bachelier[1], vegaScale * NPDF(0.0));
    }
    for (const double strike : {80.0, 120.0}) {
        const OptionType_ call("Call");
        const double delta = strike < 100.0 ? 1.0 : 0.0;
        ASSERT_DOUBLE_EQ(Distribution::BlackGreeks(100.0, 0.0, strike, call)[0], delta);
        ASSERT_DOUBLE_EQ(Distribution::BlackGreeks(100.0, 0.0, strike, call)[1], 0.0);
        ASSERT_DOUBLE_EQ(Distribution::BachelierGreeks(100.0, 0.0, strike, call)[0], delta);
        ASSERT_DOUBLE_EQ(Distribution::BachelierGreeks(100.0, 0.0, strike, call)[1], 0.0);
    }
}

TEST(DistributionTest, TestBlackParameterDerivatives) {
    const auto vol = 0.2;
    const auto T = 2.0;
    const auto forward = 110.0;
    const auto strike = 120.0;
    const auto dean_vol = vol * sqrt(T);

    DistributionBlack_ black(forward, dean_vol);
    auto call_greeks = black.ParameterDerivatives(strike, OptionType_("Call"), {"delta", "vega", "volvega"});
    ASSERT_NEAR(call_greeks["delta"], 0.43399572, 1e-6);
    ASSERT_NEAR(call_greeks["vega"], 43.28165607, 1e-6);
    ASSERT_NEAR(call_greeks["volvega"], 12.241901, 1e-6);

    auto put_greeks = black.ParameterDerivatives(strike, OptionType_("Put"), {"delta", "vega", "volvega"});
    ASSERT_NEAR(put_greeks["delta"], -0.56600428, 1e-6);
    ASSERT_NEAR(put_greeks["vega"], 43.28165607, 1e-6);
    ASSERT_NEAR(put_greeks["volvega"], 12.241901, 1e-6);

    auto straddle_greeks = black.ParameterDerivatives(strike, OptionType_("Straddle"), {"delta", "vega", "volvega"});
    ASSERT_NEAR(straddle_greeks["delta"], call_greeks["delta"] + put_greeks["delta"], 1e-6);
    ASSERT_NEAR(straddle_greeks["vega"], call_greeks["vega"] + put_greeks["vega"], 1e-6);
    ASSERT_NEAR(straddle_greeks["volvega"], call_greeks["volvega"] + put_greeks["volvega"], 1e-6);
}

TEST(DistributionTest, TestBachelierOptionPrice) {
    const auto vol = 22.0;
    const auto T = 2.0;
    const auto forward = 110.0;
    const auto dean_vol = vol * sqrt(T);
    DistributionBachelier_ bachelier(forward, dean_vol);

    auto call_price = bachelier.OptionPrice(120.0, OptionType_("Call"));
    ASSERT_NEAR(call_price, 8.047832538, 1e-6);

    auto put_price = bachelier.OptionPrice(120.0, OptionType_("Put"));
    ASSERT_NEAR(put_price, 18.04783254, 1e-6);

    auto straddle_price = bachelier.OptionPrice(120.0, OptionType_("Straddle"));
    ASSERT_NEAR(straddle_price, 26.09566508, 1e-6);
}

TEST(DistributionTest, TestBachelierOptionIV) {
    const auto vol = 22.0;
    const auto T = 2.0;
    const auto forward = 110.0;
    const auto strike = 120.0;
    const auto dean_vol = vol * sqrt(T);
    DistributionBachelier_ bachelier(forward, dean_vol);

    auto call_price = bachelier.OptionPrice(strike, OptionType_("Call"));
    auto call_iv = Distribution::BachelierIV(forward, strike, OptionType_("Call"), call_price);
    ASSERT_NEAR(call_iv, vol * sqrt(T), 1e-6);

    auto put_price = bachelier.OptionPrice(strike, OptionType_("Put"));
    auto put_iv = Distribution::BachelierIV(forward, strike, OptionType_("Put"), put_price);
    ASSERT_NEAR(put_iv, vol * sqrt(T), 1e-6);

    auto straddle_price = bachelier.OptionPrice(120.0, OptionType_("Straddle"));
    auto straddle_iv = Distribution::BachelierIV(forward, strike, OptionType_("Straddle"), straddle_price);
    ASSERT_NEAR(straddle_iv, vol * sqrt(T), 1e-6);
}

TEST(DistributionTest, TestBachelierRealForwardStrikeRoundTrips) {
    struct Case_ {
        double forward_;
        double strike_;
    };
    const Case_ cases[] = {{110.0, 120.0}, {-110.0, -120.0}, {0.0, 10.0}, {10.0, 0.0}, {-10.0, 10.0}, {10.0, -10.0}};
    const OptionType_ types[] = {OptionType_("Call"), OptionType_("Put"), OptionType_("Straddle")};
    const double vol = 31.0;

    for (const auto& testCase : cases) {
        for (const auto& type : types) {
            const double price = Distribution::BachelierOpt(testCase.forward_, vol, testCase.strike_, type);
            const double expected = BachelierOracle(testCase.forward_, vol, testCase.strike_, type);
            ASSERT_NEAR(price, expected, 1e-12) << "forward=" << testCase.forward_ << " strike=" << testCase.strike_;
            ASSERT_GT(price, type.Payout(testCase.forward_, testCase.strike_));
            ASSERT_NEAR(Distribution::BachelierIV(testCase.forward_, testCase.strike_, type, price), vol, 1e-8);
        }

        const OptionType_ call("Call");
        const double callPrice = Distribution::BachelierOpt(testCase.forward_, vol, testCase.strike_, call);
        ASSERT_NEAR(Distribution::BachelierIV(testCase.forward_, testCase.strike_, call, callPrice, 0.5 * vol), vol, 1e-8);
    }
}

TEST(DistributionTest, TestBachelierIVRepricesAcrossMoneynessAndScale) {
    for (const auto& type : {OptionType_("Call"), OptionType_("Put"), OptionType_("Straddle")}) {
        for (const double vol : {1e-140, 0.01, 1e140}) {
            for (const double distance : {-3.0, -2.4, -0.5, 0.0, 0.5, 2.4, 3.0}) {
                const double strike = distance * vol;
                const double price = Distribution::BachelierOpt(0.0, vol, strike, type);
                const double timeValue = price - type.Payout(0.0, strike);
                ASSERT_GT(timeValue, 0.0);
                const double implied = Distribution::BachelierIV(0.0, strike, type, price);
                ASSERT_NEAR(implied / vol, 1.0, 1e-10);
                const double repriced = Distribution::BachelierOpt(0.0, implied, strike, type);
                ASSERT_LE(std::abs(repriced - price), 1e-10 * timeValue);
            }
        }
    }
}

TEST(DistributionTest, TestBachelierIVRepricesSmallTailPremiums) {
    const OptionType_ call("Call"), put("Put");
    const double vol = 0.01;
    for (const double spread : {0.06, 0.07, 0.12, 0.28}) {
        const double premium = BachelierOracleFromMoneyness(-spread, vol, call);
        ASSERT_GT(premium, 0.0);
        for (const auto& type : {call, put}) {
            const double strike = type == call ? spread : -spread;
            const double price = Distribution::BachelierOpt(0.0, vol, strike, type);
            ASSERT_NEAR(price / premium, 1.0, 1e-9);
            for (const double guess : {0.0, 1.0, 1e120}) {
                const double implied = Distribution::BachelierIV(0.0, strike, type, premium, guess);
                ASSERT_NEAR(implied / vol, 1.0, 1e-9);
                ASSERT_NEAR(Distribution::BachelierOpt(0.0, implied, strike, type) / premium, 1.0, 1e-9);
            }
        }
    }
}

TEST(DistributionTest, TestBachelierDeepTailVega) {
    const OptionType_ call("Call");
    const double vol = 0.01;
    const double strike = 0.12;
    const double vega = std::exp(-72.0) / M_SQRT_2_PI;
    ASSERT_NEAR(Distribution::BachelierGreeks(0.0, vol, strike, call)[1] / vega, 1.0, 1e-10);
    AAD::RecordingScope_ recording;
    AAD::Number_ activeVol;
    recording.RegisterInput(activeVol, vol);
    recording.StartRecording();
    auto price = Distribution::BachelierOpt(AAD::Number_(0.0), activeVol, AAD::Number_(strike), call);
    ASSERT_NEAR(Value(price) / BachelierOracleFromMoneyness(-strike, vol, call), 1.0, 1e-10);
    recording.FinishRecording();
    AAD::NativeOperations_::SetSeed(price, 1.0, 0);
    recording.Reverse();
    ASSERT_NEAR(AAD::NativeOperations_::ReadAdjoint(activeVol, 0) / vega, 1.0, 1e-10);
    recording.Close();
}

TEST(DistributionTest, TestBachelierIVShiftedTail) {
    const OptionType_ call("Call");
    const double spread = 0.0625;
    const double vol = spread / 6.0;
    const double premium = BachelierOracleFromMoneyness(-spread, vol, call);
    for (const double forward : {-1e14, 0.0, 1e14}) {
        const double strike = forward + spread;
        ASSERT_DOUBLE_EQ(strike - forward, spread);
        const double implied = Distribution::BachelierIV(forward, strike, call, premium);
        ASSERT_NEAR(implied / vol, 1.0, 1e-9);
        ASSERT_NEAR(Distribution::BachelierOpt(forward, implied, strike, call) / premium, 1.0, 1e-9);
        ASSERT_NEAR(AAD::BachelierIVol(forward, strike, premium, 4.0) / vol, 0.5, 1e-9);
    }
}

TEST(DistributionTest, TestBachelierTinyAtmVolatilityIsPositive) {
    const OptionType_ call("Call");
    const double vol = 1e-16;
    const double premium = vol / M_SQRT_2_PI;
    ASSERT_NEAR(Distribution::BachelierOpt(0.0, vol, 0.0, call) / premium, 1.0, 1e-10);
    ASSERT_NEAR(Distribution::BachelierIV(0.0, 0.0, call, premium) / vol, 1.0, 1e-10);
}

TEST(DistributionTest, TestBachelierRoundedPricesRespectIntrinsic) {
    for (const auto& type : {OptionType_("Call"), OptionType_("Put"), OptionType_("Straddle")}) {
        for (const double strike : {-165.0, -163.0, 161.0, 165.0}) {
            const double premium = Distribution::BachelierOpt(0.0, 20.0, strike, type);
            const double intrinsic = type.Payout(0.0, strike);
            ASSERT_GE(premium, intrinsic);
            if (premium == intrinsic)
                ASSERT_DOUBLE_EQ(Distribution::BachelierIV(0.0, strike, type, premium), 0.0);
        }
    }
}

TEST(DistributionTest, TestBachelierIntrinsicHasZeroImpliedVol) {
    const OptionType_ types[] = {OptionType_("Call"), OptionType_("Put"), OptionType_("Straddle")};
    for (const auto& type : types) {
        const double intrinsic = type.Payout(-10.0, 10.0);
        ASSERT_DOUBLE_EQ(Distribution::BachelierIV(-10.0, 10.0, type, intrinsic), 0.0);
        ASSERT_DOUBLE_EQ(Distribution::BachelierIV(-10.0, 10.0, type, intrinsic, 31.0), 0.0);
    }
}

TEST(DistributionTest, TestBachelierIVIsTranslationInvariant) {
    const double vol = 31.0;
    const double moneyness = -10.0;
    const double shifts[] = {0.0, 1.0e9, 1.0e12, 1.0e14};
    const OptionType_ types[] = {OptionType_("Call"), OptionType_("Put"), OptionType_("Straddle")};

    for (const auto& type : types) {
        const double price = BachelierOracleFromMoneyness(moneyness, vol, type);
        for (const double shift : shifts) {
            const double forward = shift + 110.0;
            const double strike = shift + 120.0;
            ASSERT_DOUBLE_EQ(forward - strike, moneyness);

            const double defaultGuess = Distribution::BachelierIV(forward, strike, type, price);
            const double poorGuess = Distribution::BachelierIV(forward, strike, type, price, 100.0 * vol);
            ASSERT_TRUE(std::isfinite(defaultGuess));
            ASSERT_TRUE(std::isfinite(poorGuess));
            ASSERT_GE(defaultGuess, 0.0);
            ASSERT_GE(poorGuess, 0.0);
            ASSERT_NEAR(defaultGuess, vol, 1.0e-8);
            ASSERT_NEAR(poorGuess, vol, 1.0e-8);
        }
    }
}

TEST(DistributionTest, TestBachelierIVRejectsNonFiniteInputs) {
    const OptionType_ call("Call");
    const double price = BachelierOracleFromMoneyness(-10.0, 31.0, call);
    const double inf = std::numeric_limits<double>::infinity();
    const double nan = std::numeric_limits<double>::quiet_NaN();

    ASSERT_THROW(Distribution::BachelierIV(inf, 120.0, call, price), Dal::Exception_);
    ASSERT_THROW(Distribution::BachelierIV(nan, 120.0, call, price), Dal::Exception_);
    ASSERT_THROW(Distribution::BachelierIV(110.0, inf, call, price), Dal::Exception_);
    ASSERT_THROW(Distribution::BachelierIV(110.0, nan, call, price), Dal::Exception_);
    ASSERT_THROW(Distribution::BachelierIV(110.0, 120.0, call, inf), Dal::Exception_);
    ASSERT_THROW(Distribution::BachelierIV(110.0, 120.0, call, nan), Dal::Exception_);
    ASSERT_THROW(Distribution::BachelierIV(110.0, 120.0, call, price, inf), Dal::Exception_);
    ASSERT_THROW(Distribution::BachelierIV(110.0, 120.0, call, price, nan), Dal::Exception_);
}

TEST(DistributionTest, TestBachelierIVThrowsWhenFiniteUpperBracketCannotBeFound) {
    const double maxPrice = std::numeric_limits<double>::max();
    ASSERT_THROW(Distribution::BachelierIV(0.0, 0.0, OptionType_("Call"), maxPrice), Dal::Exception_);
}

TEST(DistributionTest, TestBachelierIVUsesLastFiniteBracket) {
    const double vol = 1.7e308;
    const double premium = vol / M_SQRT_2_PI;
    const OptionType_ call("Call");
    const double implied = Distribution::BachelierIV(0.0, 0.0, call, premium);
    ASSERT_NEAR(implied / vol, 1.0, 1e-10);
    ASSERT_NEAR(Distribution::BachelierOpt(0.0, implied, 0.0, call) / premium, 1.0, 1e-10);
}

TEST(DistributionTest, TestBachelierParameterDerivatives) {
    const auto vol = 22.0;
    const auto T = 2.0;
    const auto forward = 110.0;
    const auto strike = 120.0;
    const auto dean_vol = vol * sqrt(T);

    DistributionBachelier_ bachelier(forward, dean_vol);
    auto call_greeks = bachelier.ParameterDerivatives(strike, OptionType_("Call"), {"delta", "vega", "volvega"});
    ASSERT_NEAR(call_greeks["delta"], 0.373949029, 1e-6);
    ASSERT_NEAR(call_greeks["vega"], 0.378858905, 1e-6);
    ASSERT_NEAR(call_greeks["volvega"], dean_vol * 0.378858905, 1e-6);

    auto put_greeks = bachelier.ParameterDerivatives(strike, OptionType_("Put"), {"delta", "vega", "volvega"});
    ASSERT_NEAR(put_greeks["delta"], -0.626050971, 1e-6);
    ASSERT_NEAR(put_greeks["vega"], 0.378858905, 1e-6);
    ASSERT_NEAR(put_greeks["volvega"], dean_vol * 0.378858905, 1e-6);

    auto straddle_greeks = bachelier.ParameterDerivatives(strike, OptionType_("Straddle"), {"delta", "vega", "volvega"});
    ASSERT_NEAR(straddle_greeks["delta"], call_greeks["delta"] + put_greeks["delta"], 1e-6);
    ASSERT_NEAR(straddle_greeks["vega"], call_greeks["vega"] + put_greeks["vega"], 1e-6);
    ASSERT_NEAR(straddle_greeks["volvega"], call_greeks["volvega"] + put_greeks["volvega"], 1e-6);
}
