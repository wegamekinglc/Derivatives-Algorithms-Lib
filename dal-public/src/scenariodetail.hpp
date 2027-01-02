#pragma once

#include <algorithm>
#include <cmath>
#include <set>
#include <vector>

#include <dal-public/src/portfolioscenarios.hpp>
#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/model/blackscholes.hpp>

namespace Dal::ScenarioDetail {
    inline const BSModelData_& BlackScholes(const ScenarioOption_& option) {
        const auto* model = dynamic_cast<const BSModelData_*>(option.model_.get());
        REQUIRE(model, "Spot scenarios require a Black-Scholes model for " + option.id_);
        return *model;
    }

    inline ScenarioOption_& Option(ScenarioPortfolio_* state, const String_& id) {
        for (auto& option : state->options_)
            if (option.id_ == id)
                return option;
        THROW("Unknown scenario equity option " + id);
    }

    inline ScenarioStep_ ApplySpot(const SpotShift_& shift, ScenarioPortfolio_* state) {
        auto& option = Option(state, shift.optionId_);
        const auto& model = BlackScholes(option);
        const double before = model.spot_;
        const double after = before * shift.multiplier_ + shift.amount_;
        REQUIRE(std::isfinite(after) && after > 0.0, "Invalid shifted spot for " + option.id_);
        option.model_.reset(new BSModelData_(model.Name(), after, model.vol_, model.rate_, model.div_));
        return {shift, before, after};
    }

    struct BlackScenarioItem_ {
        double forward_ = 0.0;
        double stdDev_ = 0.0;
        double strike_ = 0.0;
        double discount_ = 0.0;
        bool isCall_ = true;
    };

    inline bool IsPositiveFinite(double value) { return std::isfinite(value) && value > 0.0; }

    inline bool IsValidEuropeanBlackContract(const EquityVanilla_& contract, const Date_& evalDate, bool* isCall) {
        if (contract.exerciseDates_.size() != 1)
            return false;
        *isCall = contract.type_ == OptionType_::Value_::CALL;
        if (!*isCall && contract.type_ != OptionType_::Value_::PUT)
            return false;
        if (!IsPositiveFinite(contract.strike_))
            return false;
        const Date_ expiry = contract.exerciseDates_.front();
        return expiry.IsValid() && expiry > evalDate;
    }

    inline bool IsValidBsModel(const BSModelData_* model) {
        if (!model || !IsPositiveFinite(model->spot_) || !IsPositiveFinite(model->vol_))
            return false;
        return std::isfinite(model->rate_) && std::isfinite(model->div_);
    }

    inline bool TryPrepareEuropeanBlack(const ScenarioOption_& option,
                                        const Handle_<ModelData_>& modelHandle,
                                        const Date_& evalDate,
                                        BlackScenarioItem_* item) {
        bool isCall = true;
        if (!IsValidEuropeanBlackContract(option.contract_, evalDate, &isCall))
            return false;
        const auto* model = dynamic_cast<const BSModelData_*>(modelHandle.get());
        if (!IsValidBsModel(model))
            return false;
        const double t = (option.contract_.exerciseDates_.front() - evalDate) / DAYS_PER_YEAR;
        const double forward = model->spot_ * std::exp((model->rate_ - model->div_) * t);
        const double discount = std::exp(-model->rate_ * t);
        const double stdDev = model->vol_ * std::sqrt(t);
        if (!IsPositiveFinite(forward) || !std::isfinite(discount) || !IsPositiveFinite(stdDev) || IsZero(stdDev))
            return false;
        *item = {forward, stdDev, option.contract_.strike_, discount, isCall};
        return true;
    }

    inline const AAD::Jit::Kernel_* CachedBlackBatchKernel() {
        if (!AAD::Jit::Available())
            return nullptr;
        static const AAD::Jit::Kernel_ kernel = []() {
            using namespace AAD::Jit;
            Graph_ g{0, 5};
            const auto fwd = g.Input(0);
            const auto vol = g.Input(1);
            const auto strike = g.Input(2);
            const auto disc = g.Input(3);
            const auto isCall = g.Input(4);
            const auto dMinus = Log(fwd / strike) / vol - vol * 0.5;
            const auto dPlus = dMinus + vol;
            const auto call = disc * (fwd * Ncdf(dPlus) - strike * Ncdf(dMinus));
            const auto put = disc * (strike * Ncdf(-dMinus) - fwd * Ncdf(-dPlus));
            const auto price = Select(CmpGt(isCall, g.Literal(0.0)), call, put);
            g.AddOutput(price.slot_);
            return CompileWide(g, EntryProfile_::FORWARD_BATCH);
        }();
        return &kernel;
    }

    template <class PackT_>
    inline void PackBlackInputs(const std::vector<BlackScenarioItem_>& items, size_t nPacks, PackT_* normals) {
        constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
        const size_t n = items.size();
        for (size_t p = 0; p < nPacks; ++p) {
            PackT_* dst = normals + p * 5U;
            for (size_t l = 0; l < LANES; ++l) {
                const auto& it = items[std::min(p * LANES + l, n - 1)];
                dst[0][l] = it.forward_;
                dst[1][l] = it.stdDev_;
                dst[2][l] = it.strike_;
                dst[3][l] = it.discount_;
                dst[4][l] = it.isCall_ ? 1.0 : -1.0;
            }
        }
    }

    template <class PackT_>
    inline void EvalBlackBatchTyped(const AAD::Jit::Kernel_& kernel, const std::vector<BlackScenarioItem_>& items, std::vector<double>* prices) {
        constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
        const size_t n = items.size();
        const size_t nPacks = (n + LANES - 1) / LANES;
        thread_local std::vector<PackT_> space;
        thread_local std::vector<PackT_> normals;
        thread_local std::vector<PackT_> outBuf;
        if (space.size() < kernel.workspacePacks_)
            space.resize(kernel.workspacePacks_);
        if (normals.size() < nPacks * 5U)
            normals.resize(nPacks * 5U);
        if (outBuf.size() < nPacks)
            outBuf.resize(nPacks);
        PackBlackInputs(items, nPacks, normals.data());
        kernel.ForwardBatch(space.data(), normals.data(), nPacks, outBuf.data());
        for (size_t i = 0; i < n; ++i)
            (*prices)[i] = outBuf[i / LANES][i % LANES];
    }

    inline void EvalBlackBatchSimd(const std::vector<BlackScenarioItem_>& items, std::vector<double>* prices) {
        prices->resize(items.size());
        if (items.empty())
            return;
        if (const auto* kernel = CachedBlackBatchKernel(); kernel && items.size() >= kernel->lanes_) {
            if (kernel->lanes_ == 8)
                EvalBlackBatchTyped<AAD::Jit::Pack512_>(*kernel, items, prices);
            else
                EvalBlackBatchTyped<AAD::Jit::Pack_>(*kernel, items, prices);
            return;
        }
        for (size_t i = 0; i < items.size(); ++i) {
            const auto& it = items[i];
            const OptionType_ type(it.isCall_ ? OptionType_::Value_::CALL : OptionType_::Value_::PUT);
            (*prices)[i] = it.discount_ * Distribution::BlackOpt(it.forward_, it.stdDev_, it.strike_, type);
        }
    }

    template <class Price_, class Report_> void AddTrade(const String_& id, const Ccy_& currency, const Price_& price, Report_* report) {
        ScenarioTradeResult_ row{id, currency, {}, {}, {}, {}};
        try {
            price(&row);
            REQUIRE(std::isfinite(*row.change_) && std::isfinite(*row.value_), "Nonfinite scenario result");
            auto& total = report->changesByCurrency_[currency.String()];
            const double next = total + *row.change_;
            REQUIRE(std::isfinite(next), String_("Nonfinite scenario total for ") + currency.String());
            total = next;
        } catch (const Exception_& error) {
            row.value_.reset();
            row.change_.reset();
            row.error_ = error.what();
        }
        report->trades_.push_back(std::move(row));
    }

    inline std::set<String_> ValidatePortfolio(const ScenarioPortfolio_& portfolio) {
        REQUIRE(portfolio.market_.valuationTime_.IsValid(), "Invalid scenario valuation time");
        std::set<String_> ids;
        for (const auto& trade : portfolio.swaps_)
            REQUIRE(!trade.instrumentId_.empty() && ids.insert(trade.instrumentId_).second, "Empty or duplicate scenario trade ID");
        for (const auto& option : portfolio.options_) {
            REQUIRE(!option.id_.empty() && ids.insert(option.id_).second, "Empty or duplicate scenario option ID");
            REQUIRE(option.currency_.String(), "Expected a scenario option currency");
        }
        return ids;
    }

    template <class Report_> void RemoveIncompleteTotals(Report_* report) {
        for (const auto& row : report->trades_)
            if (!row.change_)
                report->changesByCurrency_.erase(row.currency_.String());
    }
} // namespace Dal::ScenarioDetail
