#include "bindings.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <pybind11/stl.h>

#include <dal-public/src/curvedata.hpp>
#include <dal-public/src/xvavaluation.hpp>

using namespace Dal;
using namespace pybind11::literals;

namespace {
    struct XvaBuffer_ {
        std::vector<double> data_;
        std::vector<py::ssize_t> shape_;

        XvaBuffer_(const Vector_<>& values, std::vector<py::ssize_t> shape) : data_(values.begin(), values.end()), shape_(std::move(shape)) {}

        py::buffer_info BufferInfo() {
            std::vector<py::ssize_t> strides(shape_.size(), static_cast<py::ssize_t>(sizeof(double)));
            for (size_t i = shape_.size(); i-- > 1;)
                strides[i - 1] = strides[i] * shape_[i];
            return py::buffer_info(data_.data(), sizeof(double), py::format_descriptor<double>::format(),
                                   static_cast<py::ssize_t>(shape_.size()), shape_, strides);
        }

        py::tuple Shape() const {
            py::tuple t(shape_.size());
            for (size_t i = 0; i < shape_.size(); ++i)
                t[i] = shape_[i];
            return t;
        }

        std::uintptr_t DataPtr() const { return reinterpret_cast<std::uintptr_t>(data_.data()); }

        py::object ToList() const {
            if (shape_.empty())
                return py::list();
            if (shape_.size() == 1) {
                py::list out;
                for (double v : data_)
                    out.append(v);
                return out;
            }
            if (shape_.size() == 2) {
                py::list out;
                const size_t rows = static_cast<size_t>(shape_[0]);
                const size_t cols = static_cast<size_t>(shape_[1]);
                for (size_t r = 0; r < rows; ++r) {
                    py::list row;
                    for (size_t c = 0; c < cols; ++c)
                        row.append(data_[r * cols + c]);
                    out.append(std::move(row));
                }
                return out;
            }
            py::list out;
            const size_t d0 = static_cast<size_t>(shape_[0]);
            const size_t d1 = static_cast<size_t>(shape_[1]);
            const size_t d2 = static_cast<size_t>(shape_[2]);
            for (size_t i = 0; i < d0; ++i) {
                py::list plane;
                for (size_t j = 0; j < d1; ++j) {
                    py::list row;
                    for (size_t k = 0; k < d2; ++k)
                        row.append(data_[(i * d1 + j) * d2 + k]);
                    plane.append(std::move(row));
                }
                out.append(std::move(plane));
            }
            return out;
        }
    };

    py::list StringList(const Vector_<String_>& values) {
        py::list out;
        for (const auto& s : values)
            out.append(py::str(s.c_str(), s.size()));
        return out;
    }

    py::list DateList(const Vector_<Date_>& values) {
        py::list out;
        for (const auto& d : values)
            out.append(d);
        return out;
    }

    Vector_<Date_> ReadDates(const py::iterable& items) {
        Vector_<Date_> out;
        for (const auto& item : items)
            out.push_back(py::cast<Date_>(item));
        return out;
    }

    SurvivalCurve_ ReadSurvivalCurve(const Date_& valuationDate, const py::dict& credit) {
        if (credit.contains("flat_hazard"))
            return SurvivalCurve_::Flat(valuationDate, py::cast<double>(credit["flat_hazard"]));
        Vector_<HazardPillar_> pillars;
        for (const auto& item : credit["pillars"]) {
            const auto row = py::cast<py::dict>(item);
            pillars.push_back({py::cast<Date_>(row["through"]), py::cast<double>(row["hazard"])});
        }
        return SurvivalCurve_(valuationDate, pillars);
    }

    CreditPartyInput_ ReadCreditParty(const Date_& valuationDate, const py::dict& credit) {
        CreditPartyInput_ out{ReadSurvivalCurve(valuationDate, credit), 0.4};
        if (credit.contains("recovery_rate"))
            out.recoveryRate_ = py::cast<double>(credit["recovery_rate"]);
        return out;
    }

    CsaTerms_ ReadCsaTerms(const py::dict& src) {
        CsaTerms_ terms;
        terms.nettingSetId_ = String_(py::cast<std::string>(src["netting_set_id"]));
        if (src.contains("collateral_ccy"))
            terms.collateralCcy_ = String_(py::cast<std::string>(src["collateral_ccy"]));
        if (src.contains("threshold")) {
            const double h = py::cast<double>(src["threshold"]);
            terms.counterpartyThreshold_ = h;
            terms.ownThreshold_ = h;
        }
        if (src.contains("counterparty_threshold"))
            terms.counterpartyThreshold_ = py::cast<double>(src["counterparty_threshold"]);
        if (src.contains("own_threshold"))
            terms.ownThreshold_ = py::cast<double>(src["own_threshold"]);
        if (src.contains("mta")) {
            const double m = py::cast<double>(src["mta"]);
            terms.counterpartyMta_ = m;
            terms.ownMta_ = m;
        }
        if (src.contains("counterparty_mta"))
            terms.counterpartyMta_ = py::cast<double>(src["counterparty_mta"]);
        if (src.contains("own_mta"))
            terms.ownMta_ = py::cast<double>(src["own_mta"]);
        if (src.contains("independent_amount"))
            terms.independentAmount_ = py::cast<double>(src["independent_amount"]);
        if (src.contains("initial_balance"))
            terms.initialBalance_ = py::cast<double>(src["initial_balance"]);
        if (src.contains("rounding_increment"))
            terms.roundingIncrement_ = py::cast<double>(src["rounding_increment"]);
        if (src.contains("rounding_mode")) {
            if (py::isinstance<CollateralRoundingMode_>(src["rounding_mode"]))
                terms.roundingMode_ = py::cast<CollateralRoundingMode_>(src["rounding_mode"]);
            else
                terms.roundingMode_ = CollateralRoundingMode_(String_(py::cast<std::string>(src["rounding_mode"])));
        }
        if (src.contains("inside_threshold_policy")) {
            if (py::isinstance<InsideThresholdPolicy_>(src["inside_threshold_policy"]))
                terms.insideThresholdPolicy_ = py::cast<InsideThresholdPolicy_>(src["inside_threshold_policy"]);
            else
                terms.insideThresholdPolicy_ = InsideThresholdPolicy_(String_(py::cast<std::string>(src["inside_threshold_policy"])));
        }
        if (src.contains("waive_mta_on_maturity_release"))
            terms.waiveMtaOnMaturityRelease_ = py::cast<bool>(src["waive_mta_on_maturity_release"]);
        if (src.contains("clamp_effective_date_to_valuation"))
            terms.clampEffectiveDateToValuation_ = py::cast<bool>(src["clamp_effective_date_to_valuation"]);
        if (src.contains("margin_call_boundary")) {
            if (py::isinstance<PaymentBoundary_>(src["margin_call_boundary"]))
                terms.marginCallBoundary_ = py::cast<PaymentBoundary_>(src["margin_call_boundary"]);
            else
                terms.marginCallBoundary_ = PaymentBoundary_(String_(py::cast<std::string>(src["margin_call_boundary"])));
        }
        if (src.contains("mpor_days"))
            terms.mporDays_ = py::cast<int>(src["mpor_days"]);
        if (src.contains("final_maturity_date") && !src["final_maturity_date"].is_none())
            terms.finalMaturityDate_ = py::cast<Date_>(src["final_maturity_date"]);
        if (src.contains("fx_spec") && !src["fx_spec"].is_none()) {
            const auto fxDict = py::cast<py::dict>(src["fx_spec"]);
            CollateralFxSpec_ fx;
            if (fxDict.contains("spot"))
                fx.spot_ = py::cast<double>(fxDict["spot"]);
            if (fxDict.contains("foreign_flat_rate"))
                fx.foreignFlatRate_ = py::cast<double>(fxDict["foreign_flat_rate"]);
            if (fxDict.contains("volatility"))
                fx.volatility_ = py::cast<double>(fxDict["volatility"]);
            if (fxDict.contains("rate_correlations")) {
                for (const auto& r : fxDict["rate_correlations"])
                    fx.rateCorrelations_.push_back(py::cast<double>(r));
            }
            if (fxDict.contains("seed_offset"))
                fx.seedOffset_ = py::cast<int>(fxDict["seed_offset"]);
            terms.fxSpec_ = std::move(fx);
        }
        return terms;
    }

    XvaTrade_ ReadTrade(const py::dict& src) {
        const String_ tradeId(py::cast<std::string>(src["trade_id"]));
        const String_ nettingSetId(py::cast<std::string>(src["netting_set_id"]));

        if (src.contains("prepared_ois")) {
            auto prepared = py::cast<std::shared_ptr<PreparedCompoundedOis_>>(src["prepared_ois"]);
            std::map<Date_, double> fixings;
            if (src.contains("historical_fixings")) {
                for (const auto& kv : py::cast<py::dict>(src["historical_fixings"]))
                    fixings.emplace(py::cast<Date_>(kv.first), py::cast<double>(kv.second));
            }
            const bool telescope = src.contains("use_bank_account_telescoping") && py::cast<bool>(src["use_bank_account_telescoping"]);
            return MakeCompoundedOisTrade(tradeId, nettingSetId, Handle_<PreparedCompoundedOis_>(prepared), fixings, telescope);
        }

        XvaTrade_ trade;
        trade.tradeId_ = tradeId;
        trade.nettingSetId_ = nettingSetId;

        if (src.contains("fixed_coupons")) {
            for (const auto& item : src["fixed_coupons"]) {
                const auto row = py::cast<py::dict>(item);
                trade.fixedCoupons_.push_back({py::cast<Date_>(row["payment_date"]), py::cast<double>(row["amount"])});
            }
        }
        if (src.contains("float_coupons")) {
            for (const auto& item : src["float_coupons"]) {
                const auto row = py::cast<py::dict>(item);
                FloatCouponSpec_ flt;
                flt.fixingDate_ = py::cast<Date_>(row["fixing_date"]);
                flt.accrualStart_ = py::cast<Date_>(row["accrual_start"]);
                flt.accrualEnd_ = py::cast<Date_>(row["accrual_end"]);
                flt.paymentDate_ = py::cast<Date_>(row["payment_date"]);
                flt.notional_ = py::cast<double>(row["notional"]);
                flt.rateAccrual_ = py::cast<double>(row["rate_accrual"]);
                flt.payAccrual_ = row.contains("pay_accrual") ? py::cast<double>(row["pay_accrual"]) : flt.rateAccrual_;
                flt.spread_ = row.contains("spread") ? py::cast<double>(row["spread"]) : 0.0;
                if (row.contains("projection_tenor"))
                    flt.projectionTenor_ = String_(py::cast<std::string>(row["projection_tenor"]));
                if (row.contains("historical_fixing") && !row["historical_fixing"].is_none())
                    flt.historicalFixing_ = py::cast<double>(row["historical_fixing"]);
                trade.floatCoupons_.push_back(std::move(flt));
            }
        }
        if (src.contains("fras")) {
            for (const auto& item : src["fras"]) {
                const auto row = py::cast<py::dict>(item);
                FraSpec_ fra;
                fra.fixingDate_ = py::cast<Date_>(row["fixing_date"]);
                fra.accrualStart_ = py::cast<Date_>(row["accrual_start"]);
                fra.accrualEnd_ = py::cast<Date_>(row["accrual_end"]);
                fra.paymentDate_ = py::cast<Date_>(row["payment_date"]);
                fra.notional_ = py::cast<double>(row["notional"]);
                fra.fixedRate_ = py::cast<double>(row["fixed_rate"]);
                fra.accrual_ = py::cast<double>(row["accrual"]);
                if (row.contains("projection_tenor"))
                    fra.projectionTenor_ = String_(py::cast<std::string>(row["projection_tenor"]));
                if (row.contains("in_advance_discounted"))
                    fra.inAdvanceDiscounted_ = py::cast<bool>(row["in_advance_discounted"]);
                if (row.contains("historical_fixing") && !row["historical_fixing"].is_none())
                    fra.historicalFixing_ = py::cast<double>(row["historical_fixing"]);
                trade.fras_.push_back(std::move(fra));
            }
        }
        if (src.contains("ois_coupons")) {
            for (const auto& item : src["ois_coupons"]) {
                const auto row = py::cast<py::dict>(item);
                OisCouponSpec_ ois;
                ois.accrualStart_ = py::cast<Date_>(row["accrual_start"]);
                ois.accrualEnd_ = py::cast<Date_>(row["accrual_end"]);
                ois.paymentDate_ = py::cast<Date_>(row["payment_date"]);
                ois.notional_ = py::cast<double>(row["notional"]);
                ois.spread_ = row.contains("spread") ? py::cast<double>(row["spread"]) : 0.0;
                ois.useBankAccountTelescoping_ =
                    row.contains("use_bank_account_telescoping") && py::cast<bool>(row["use_bank_account_telescoping"]);
                for (const auto& obsItem : row["observations"]) {
                    const auto obsRow = py::cast<py::dict>(obsItem);
                    OisObservationInput_ obs;
                    obs.rateStart_ = py::cast<Date_>(obsRow["rate_start"]);
                    obs.rateEnd_ = py::cast<Date_>(obsRow["rate_end"]);
                    obs.rateAccrual_ = py::cast<double>(obsRow["rate_accrual"]);
                    obs.compoundingAccrual_ =
                        obsRow.contains("compounding_accrual") ? py::cast<double>(obsRow["compounding_accrual"]) : obs.rateAccrual_;
                    if (obsRow.contains("historical_fixing") && !obsRow["historical_fixing"].is_none())
                        obs.historicalFixing_ = py::cast<double>(obsRow["historical_fixing"]);
                    ois.observations_.push_back(obs);
                }
                trade.oisCoupons_.push_back(std::move(ois));
            }
        }
        return trade;
    }

    XvaEvaluationConfig_ ReadConfig(const py::dict& src) {
        XvaEvaluationConfig_ cfg;
        const Date_ valuationDate = py::cast<Date_>(src["valuation_date"]);
        const auto obsDates = ReadDates(src["observation_dates"]);
        if (src.contains("default_grid") && src.contains("closeout_indices")) {
            cfg.clockGrid_.valuationDate_ = valuationDate;
            cfg.clockGrid_.observationDates_ = obsDates;
            cfg.clockGrid_.defaultGrid_ = ReadDates(src["default_grid"]);
            for (const auto& idx : src["closeout_indices"])
                cfg.clockGrid_.closeoutDateIndex_.push_back(py::cast<size_t>(idx));
        } else if (src.contains("default_grid") && src.contains("mpor_days")) {
            Vector_<Date_> extraCalls;
            if (src.contains("margin_call_dates"))
                extraCalls = ReadDates(src["margin_call_dates"]);
            cfg.clockGrid_ = ExposureClockGrid_::WithMpor(valuationDate, ReadDates(src["default_grid"]), py::cast<int>(src["mpor_days"]), extraCalls);
        } else {
            cfg.clockGrid_ = ExposureClockGrid_::Uniform(valuationDate, obsDates);
        }
        if (src.contains("margin_call_dates") && !(src.contains("default_grid") && src.contains("mpor_days")))
            cfg.clockGrid_.marginCallDates_ = ReadDates(src["margin_call_dates"]);
        if (src.contains("n_paths"))
            cfg.simulation_.nPaths_ = py::cast<size_t>(src["n_paths"]);
        if (src.contains("chunk_size"))
            cfg.simulation_.chunkSize_ = py::cast<size_t>(src["chunk_size"]);
        if (src.contains("path_offset"))
            cfg.simulation_.pathOffset_ = py::cast<size_t>(src["path_offset"]);
        if (src.contains("rsg"))
            cfg.simulation_.rsg_ = String_(py::cast<std::string>(src["rsg"]));
        if (src.contains("seed"))
            cfg.simulation_.seed_ = py::cast<int>(src["seed"]);
        if (src.contains("payment_boundary")) {
            if (py::isinstance<PaymentBoundary_>(src["payment_boundary"]))
                cfg.paymentBoundary_ = py::cast<PaymentBoundary_>(src["payment_boundary"]);
            else
                cfg.paymentBoundary_ = PaymentBoundary_(String_(py::cast<std::string>(src["payment_boundary"])));
        }
        if (src.contains("sign_convention")) {
            if (py::isinstance<XvaSignConvention_>(src["sign_convention"]))
                cfg.signConvention_ = py::cast<XvaSignConvention_>(src["sign_convention"]);
            else
                cfg.signConvention_ = XvaSignConvention_(String_(py::cast<std::string>(src["sign_convention"])));
        }
        if (src.contains("cube_retention")) {
            if (py::isinstance<CubeRetentionPolicy_>(src["cube_retention"]))
                cfg.cubeRetention_ = py::cast<CubeRetentionPolicy_>(src["cube_retention"]);
            else
                cfg.cubeRetention_ = CubeRetentionPolicy_(String_(py::cast<std::string>(src["cube_retention"])));
        }
        if (src.contains("pfe_quantile"))
            cfg.pfeQuantile_ = py::cast<double>(src["pfe_quantile"]);
        if (src.contains("integration_right_weight"))
            cfg.integrationRightWeight_ = py::cast<double>(src["integration_right_weight"]);
        if (src.contains("default_weight_mode")) {
            if (py::isinstance<DefaultWeightMode_>(src["default_weight_mode"]))
                cfg.defaultWeightMode_ = py::cast<DefaultWeightMode_>(src["default_weight_mode"]);
            else
                cfg.defaultWeightMode_ = DefaultWeightMode_(String_(py::cast<std::string>(src["default_weight_mode"])));
        }
        if (src.contains("counterparty_credit") && !src["counterparty_credit"].is_none())
            cfg.counterpartyCredit_ = ReadCreditParty(valuationDate, py::cast<py::dict>(src["counterparty_credit"]));
        if (src.contains("own_credit") && !src["own_credit"].is_none())
            cfg.ownCredit_ = ReadCreditParty(valuationDate, py::cast<py::dict>(src["own_credit"]));
        if (src.contains("csa_agreements") && !src["csa_agreements"].is_none()) {
            for (const auto& item : src["csa_agreements"])
                cfg.csaAgreements_.push_back(ReadCsaTerms(py::cast<py::dict>(item)));
        }
        return cfg;
    }

    py::dict NettingSetDict(const NettingSetResult_& ns, size_t nPaths, size_t nObs) {
        const auto sObs = static_cast<py::ssize_t>(nObs);
        py::dict out;
        out["netting_set_id"] = std::string(ns.nettingSetId_.c_str());
        out["has_csa"] = ns.hasCsa_;
        out["trade_ids"] = StringList(ns.tradeIds_);
        out["ee"] = XvaBuffer_(ns.ee_, {sObs});
        out["ene"] = XvaBuffer_(ns.ene_, {sObs});
        out["discounted_ee"] = XvaBuffer_(ns.discountedEe_, {sObs});
        out["discounted_ene"] = XvaBuffer_(ns.discountedEne_, {sObs});
        out["pfe"] = XvaBuffer_(ns.pfe_, {sObs});
        out["expected_collateral_balance"] = XvaBuffer_(ns.expectedCollateralBalance_, {sObs});
        out["discounted_expected_collateral_balance"] = XvaBuffer_(ns.discountedExpectedCollateralBalance_, {sObs});
        out["cva_period_contributions"] = XvaBuffer_(ns.cvaPeriodContributions_, {static_cast<py::ssize_t>(ns.cvaPeriodContributions_.size())});
        out["dva_period_contributions"] = XvaBuffer_(ns.dvaPeriodContributions_, {static_cast<py::ssize_t>(ns.dvaPeriodContributions_.size())});
        out["cva"] = ns.cva_;
        out["cva_std_error"] = ns.cvaStdError_;
        out["dva"] = ns.dva_;
        out["dva_std_error"] = ns.dvaStdError_;
        out["cva_charge"] = ns.CvaCharge();
        out["dva_benefit"] = ns.DvaBenefit();
        out["total_value_impact"] = ns.TotalValueImpact();
        out["trade_cva_allocation"] = XvaBuffer_(ns.tradeCvaAllocation_, {static_cast<py::ssize_t>(ns.tradeCvaAllocation_.size())});
        out["trade_dva_allocation"] = XvaBuffer_(ns.tradeDvaAllocation_, {static_cast<py::ssize_t>(ns.tradeDvaAllocation_.size())});
        out["collateral_cva_allocation"] = ns.collateralCvaAllocation_;
        out["collateral_dva_allocation"] = ns.collateralDvaAllocation_;
        if (!ns.retainedNettingSetMtm_.empty())
            out["retained_netting_set_mtm"] = XvaBuffer_(ns.retainedNettingSetMtm_, {static_cast<py::ssize_t>(nPaths), sObs});
        if (!ns.retainedCollateralBalance_.empty())
            out["retained_collateral_balance"] = XvaBuffer_(ns.retainedCollateralBalance_, {static_cast<py::ssize_t>(nPaths), sObs});
        return out;
    }

    py::dict ResultDict(const PortfolioXvaResult_& res) {
        const size_t nPaths = res.identity_.pathCount_;
        const size_t nObs = res.observationDates_.size();
        const size_t nTrades = res.tradeIds_.size();
        const auto sObs = static_cast<py::ssize_t>(nObs);

        py::list nettingSets;
        for (const auto& ns : res.nettingSets_)
            nettingSets.append(NettingSetDict(ns, nPaths, nObs));

        py::dict out;
        out["identity"] = std::string(res.identity_.CanonicalSummary().c_str());
        out["sign_convention"] = std::string(res.signConvention_.String());
        out["observation_dates"] = DateList(res.observationDates_);
        out["default_grid"] = DateList(res.defaultGrid_);
        out["trade_ids"] = StringList(res.tradeIds_);
        out["netting_sets"] = std::move(nettingSets);
        out["portfolio_ee"] = XvaBuffer_(res.portfolioEe_, {sObs});
        out["portfolio_ene"] = XvaBuffer_(res.portfolioEne_, {sObs});
        out["portfolio_discounted_ee"] = XvaBuffer_(res.portfolioDiscountedEe_, {sObs});
        out["portfolio_discounted_ene"] = XvaBuffer_(res.portfolioDiscountedEne_, {sObs});
        out["portfolio_pfe"] = XvaBuffer_(res.portfolioPfe_, {sObs});
        out["mean_discount_factors"] = XvaBuffer_(res.meanDiscountFactors_, {sObs});
        out["total_cva"] = res.totalCva_;
        out["total_cva_std_error"] = res.totalCvaStdError_;
        out["total_dva"] = res.totalDva_;
        out["total_dva_std_error"] = res.totalDvaStdError_;
        out["cva_charge"] = res.CvaCharge();
        out["dva_benefit"] = res.DvaBenefit();
        out["total_value_impact"] = res.TotalValueImpact();
        if (!res.retainedTradeCube_.empty())
            out["retained_trade_cube"] =
                XvaBuffer_(res.retainedTradeCube_, {static_cast<py::ssize_t>(nPaths), sObs, static_cast<py::ssize_t>(nTrades)});
        if (!res.retainedDiscountFactors_.empty())
            out["retained_discount_factors"] = XvaBuffer_(res.retainedDiscountFactors_, {static_cast<py::ssize_t>(nPaths), sObs});
        return out;
    }
    py::dict IncrementalResultDict(const IncrementalXvaResult_& res) {
        const auto sObs = static_cast<py::ssize_t>(res.combined_.observationDates_.size());
        py::list nsList;
        for (const auto& ns : res.nettingSets_) {
            py::dict row;
            row["netting_set_id"] = std::string(ns.nettingSetId_.c_str());
            row["base_cva"] = ns.baseCva_;
            row["combined_cva"] = ns.combinedCva_;
            row["incremental_cva"] = ns.incrementalCva_;
            row["incremental_cva_std_error"] = ns.incrementalCvaStdError_;
            row["base_dva"] = ns.baseDva_;
            row["combined_dva"] = ns.combinedDva_;
            row["incremental_dva"] = ns.incrementalDva_;
            row["incremental_dva_std_error"] = ns.incrementalDvaStdError_;
            row["incremental_ee"] = XvaBuffer_(ns.incrementalEe_, {sObs});
            row["incremental_pfe"] = XvaBuffer_(ns.incrementalPfe_, {sObs});
            nsList.append(std::move(row));
        }
        py::dict out;
        out["base"] = ResultDict(res.base_);
        out["combined"] = ResultDict(res.combined_);
        out["incremental_cva"] = res.incrementalCva_;
        out["incremental_cva_std_error"] = res.incrementalCvaStdError_;
        out["incremental_dva"] = res.incrementalDva_;
        out["incremental_dva_std_error"] = res.incrementalDvaStdError_;
        out["incremental_cva_charge"] = res.IncrementalCvaCharge();
        out["incremental_dva_benefit"] = res.IncrementalDvaBenefit();
        out["incremental_value_impact"] = res.IncrementalValueImpact();
        out["incremental_ee"] = XvaBuffer_(res.incrementalEe_, {sObs});
        out["incremental_pfe"] = XvaBuffer_(res.incrementalPfe_, {sObs});
        out["netting_sets"] = std::move(nsList);
        return out;
    }

    Vector_<> ReadDoubleVector(const py::object& obj) {
        if (py::isinstance<XvaBuffer_>(obj)) {
            const auto& buf = py::cast<const XvaBuffer_&>(obj);
            Vector_<> out(buf.data_.size());
            for (size_t i = 0; i < buf.data_.size(); ++i)
                out[i] = buf.data_[i];
            return out;
        }
        Vector_<> out;
        for (const auto& item : py::cast<py::iterable>(obj))
            out.push_back(py::cast<double>(item));
        return out;
    }

    CdsQuoteRiskContext_ ReadCdsQuoteContext(const Date_& defaultValDate, const py::dict& src) {
        CdsQuoteRiskContext_ ctx;
        ctx.schedule_.valuationDate_ = src.contains("valuation_date") ? py::cast<Date_>(src["valuation_date"]) : defaultValDate;
        ctx.schedule_.premiumDates_ = ReadDates(src["premium_dates"]);
        if (src.contains("recovery"))
            ctx.schedule_.recovery_ = py::cast<double>(src["recovery"]);
        if (src.contains("accrue_on_default"))
            ctx.schedule_.accrueOnDefault_ = py::cast<bool>(src["accrue_on_default"]);
        if (src.contains("settlement_days"))
            ctx.schedule_.settlementDays_ = py::cast<int>(src["settlement_days"]);
        for (const auto& item : src["quotes"]) {
            const auto row = py::cast<py::dict>(item);
            ctx.quotes_.push_back({py::cast<Date_>(row["maturity"]), py::cast<double>(row["spread"])});
        }
        if (src.contains("discount_curve") && !src["discount_curve"].is_none()) {
            ctx.discount_ = Handle_<DiscountCurve_>{std::shared_ptr<const DiscountCurve_>(py::cast<std::shared_ptr<DiscountCurve_>>(src["discount_curve"]))};
        } else {
            const double rate = src.contains("flat_discount_rate") ? py::cast<double>(src["flat_discount_rate"]) : 0.0;
            const String_ ccy = src.contains("ccy") ? String_(py::cast<std::string>(src["ccy"])) : String_("EUR");
            Date_ maxDate = ctx.schedule_.valuationDate_.AddDays(365);
            for (const auto& d : ctx.schedule_.premiumDates_)
                if (d > maxDate)
                    maxDate = d;
            const double tMax = static_cast<double>(maxDate - ctx.schedule_.valuationDate_) / 365.0;
            ctx.discount_ = DiscountLogDFNew("cds_flat_discount", ccy, {ctx.schedule_.valuationDate_, maxDate}, {0.0, -rate * tMax});
        }
        return ctx;
    }

    BermudanSwaptionSpec_ ReadBermudan(const py::dict& src) {
        BermudanSwaptionSpec_ spec;
        spec.tradeId_ = String_(py::cast<std::string>(src["trade_id"]));
        spec.nettingSetId_ = String_(py::cast<std::string>(src["netting_set_id"]));
        spec.exerciseDates_ = ReadDates(src["exercise_dates"]);
        for (const auto& item : src["underlying_swaps"])
            spec.underlyingSwaps_.push_back(ReadTrade(py::cast<py::dict>(item)));
        if (src.contains("is_long"))
            spec.isLong_ = py::cast<bool>(src["is_long"]);
        if (src.contains("basis_degree"))
            spec.basisDegree_ = py::cast<int>(src["basis_degree"]);
        if (src.contains("training_paths"))
            spec.trainingPaths_ = py::cast<size_t>(src["training_paths"]);
        if (src.contains("training_seed_offset"))
            spec.trainingSeedOffset_ = py::cast<int>(src["training_seed_offset"]);
        if (src.contains("training_rsg"))
            spec.trainingRsg_ = String_(py::cast<std::string>(src["training_rsg"]));
        return spec;
    }

    py::dict CreditRiskDict(const CreditRiskResult_& res) {
        py::dict out;
        out["cva"] = res.cva_;
        out["dva"] = res.dva_;
        out["cva_counterparty_hazard_delta"] =
            XvaBuffer_(res.cvaCounterpartyHazardDelta_, {static_cast<py::ssize_t>(res.cvaCounterpartyHazardDelta_.size())});
        out["cva_own_hazard_delta"] = XvaBuffer_(res.cvaOwnHazardDelta_, {static_cast<py::ssize_t>(res.cvaOwnHazardDelta_.size())});
        out["cva_counterparty_recovery_delta"] = res.cvaCounterpartyRecoveryDelta_;
        out["dva_own_hazard_delta"] = XvaBuffer_(res.dvaOwnHazardDelta_, {static_cast<py::ssize_t>(res.dvaOwnHazardDelta_.size())});
        out["dva_counterparty_hazard_delta"] =
            XvaBuffer_(res.dvaCounterpartyHazardDelta_, {static_cast<py::ssize_t>(res.dvaCounterpartyHazardDelta_.size())});
        out["dva_own_recovery_delta"] = res.dvaOwnRecoveryDelta_;
        out["cva_counterparty_cds_spread_delta"] =
            XvaBuffer_(res.cvaCounterpartyCdsSpreadDelta_, {static_cast<py::ssize_t>(res.cvaCounterpartyCdsSpreadDelta_.size())});
        out["cva_counterparty_cs01"] = XvaBuffer_(res.cvaCounterpartyCs01_, {static_cast<py::ssize_t>(res.cvaCounterpartyCs01_.size())});
        out["dva_own_cds_spread_delta"] = XvaBuffer_(res.dvaOwnCdsSpreadDelta_, {static_cast<py::ssize_t>(res.dvaOwnCdsSpreadDelta_.size())});
        out["dva_own_cs01"] = XvaBuffer_(res.dvaOwnCs01_, {static_cast<py::ssize_t>(res.dvaOwnCs01_.size())});
        return out;
    }

    py::dict MarketRiskDict(const XvaMarketRiskResult_& res) {
        py::dict out;
        out["cva"] = res.cva_;
        out["dva"] = res.dva_;
        out["parameter_labels"] = StringList(res.parameterLabels_);
        out["cva_sensitivities"] = XvaBuffer_(res.cvaSensitivities_, {static_cast<py::ssize_t>(res.cvaSensitivities_.size())});
        out["dva_sensitivities"] = XvaBuffer_(res.dvaSensitivities_, {static_cast<py::ssize_t>(res.dvaSensitivities_.size())});
        out["max_fd_cva_abs_error"] = res.maxFdCvaAbsError_;
        out["max_fd_cva_rel_error"] = res.maxFdCvaRelError_;
        return out;
    }

    py::dict BermudanDiagnosticsDict(const BermudanAmcDiagnostics_& diag) {
        py::dict out;
        out["trade_id"] = std::string(diag.tradeId_.c_str());
        out["pv"] = diag.pv_;
        out["pv_std_error"] = diag.pvStdError_;
        out["t0_holder_option_value"] = diag.t0HolderOptionValue_;
        out["exercise_rates"] = XvaBuffer_(diag.exerciseRates_, {static_cast<py::ssize_t>(diag.exerciseRates_.size())});
        out["training_paths"] = diag.trainingPaths_;
        out["pricing_paths"] = diag.pricingPaths_;
        return out;
    }

    SpreadCurve_ ReadSpreadCurve(const Date_& valDate, const py::object& src) {
        if (py::isinstance<py::float_>(src) || py::isinstance<py::int_>(src))
            return SpreadCurve_::Flat(valDate, py::cast<double>(src));
        const auto d = py::cast<py::dict>(src);
        if (d.contains("flat_rate"))
            return SpreadCurve_::Flat(valDate, py::cast<double>(d["flat_rate"]));
        SpreadCurve_ c;
        c.valuationDate_ = valDate;
        c.pillarDates_ = ReadDates(d["pillar_dates"]);
        c.rates_ = ReadDoubleVector(d["rates"]);
        return c;
    }

    FundingStoppingRule_ ReadStoppingRule(const py::object& obj) {
        if (py::isinstance<FundingStoppingRule_>(obj))
            return py::cast<FundingStoppingRule_>(obj);
        return FundingStoppingRule_(String_(py::cast<std::string>(obj)));
    }

    FundingCapitalConfig_ ReadFundingCapitalConfig(const Date_& valDate, const py::dict& src) {
        FundingCapitalConfig_ fc;
        if (src.contains("fva") && !src["fva"].is_none()) {
            const auto d = py::cast<py::dict>(src["fva"]);
            fc.fva_.enabled_ = !d.contains("enabled") || py::cast<bool>(d["enabled"]);
            fc.fva_.borrowingSpread_ =
                d.contains("borrowing_spread") ? ReadSpreadCurve(valDate, d["borrowing_spread"]) : SpreadCurve_::Flat(valDate, 0.0);
            fc.fva_.lendingSpread_ =
                d.contains("lending_spread") ? ReadSpreadCurve(valDate, d["lending_spread"]) : SpreadCurve_::Flat(valDate, 0.0);
            if (d.contains("stopping_rule"))
                fc.fva_.stoppingRule_ = ReadStoppingRule(d["stopping_rule"]);
            if (d.contains("base_discount_includes_funding"))
                fc.fva_.baseDiscountIncludesFunding_ = py::cast<bool>(d["base_discount_includes_funding"]);
            if (d.contains("allow_double_count_override"))
                fc.fva_.allowDoubleCountOverride_ = py::cast<bool>(d["allow_double_count_override"]);
        }
        if (src.contains("colva") && !src["colva"].is_none()) {
            const auto d = py::cast<py::dict>(src["colva"]);
            fc.colva_.enabled_ = !d.contains("enabled") || py::cast<bool>(d["enabled"]);
            if (d.contains("default_spread") && !d["default_spread"].is_none())
                fc.colva_.defaultSpread_ = ReadSpreadCurve(valDate, d["default_spread"]);
            if (d.contains("spread_by_netting_set") && !d["spread_by_netting_set"].is_none()) {
                for (const auto& kv : py::cast<py::dict>(d["spread_by_netting_set"]))
                    fc.colva_.spreadByNettingSet_.emplace(String_(py::cast<std::string>(kv.first)),
                                                          ReadSpreadCurve(valDate, py::reinterpret_borrow<py::object>(kv.second)));
            }
            if (d.contains("stopping_rule"))
                fc.colva_.stoppingRule_ = ReadStoppingRule(d["stopping_rule"]);
            if (d.contains("base_discount_is_collateral_curve"))
                fc.colva_.baseDiscountIsCollateralCurve_ = py::cast<bool>(d["base_discount_is_collateral_curve"]);
            if (d.contains("allow_double_count_override"))
                fc.colva_.allowDoubleCountOverride_ = py::cast<bool>(d["allow_double_count_override"]);
        }
        if (src.contains("mva") && !src["mva"].is_none()) {
            const auto d = py::cast<py::dict>(src["mva"]);
            fc.mva_.enabled_ = !d.contains("enabled") || py::cast<bool>(d["enabled"]);
            fc.mva_.imFundingSpread_ =
                d.contains("im_funding_spread") ? ReadSpreadCurve(valDate, d["im_funding_spread"]) : SpreadCurve_::Flat(valDate, 0.0);
            if (d.contains("stopping_rule"))
                fc.mva_.stoppingRule_ = ReadStoppingRule(d["stopping_rule"]);
            if (d.contains("mode")) {
                if (py::isinstance<MvaModelMode_>(d["mode"]))
                    fc.mva_.mode_ = py::cast<MvaModelMode_>(d["mode"]);
                else
                    fc.mva_.mode_ = MvaModelMode_(String_(py::cast<std::string>(d["mode"])));
            }
            if (d.contains("im_scale_factor"))
                fc.mva_.imScaleFactor_ = py::cast<double>(d["im_scale_factor"]);
            if (d.contains("use_pfe_for_static_scale"))
                fc.mva_.usePfeForStaticScale_ = py::cast<bool>(d["use_pfe_for_static_scale"]);
            if (d.contains("static_im_floor"))
                fc.mva_.staticImFloor_ = py::cast<double>(d["static_im_floor"]);
            if (d.contains("initial_dv01"))
                fc.mva_.initialDv01_ = py::cast<double>(d["initial_dv01"]);
            if (d.contains("simm_risk_weight"))
                fc.mva_.simmRiskWeight_ = py::cast<double>(d["simm_risk_weight"]);
            if (d.contains("mpor_days"))
                fc.mva_.mporDays_ = py::cast<int>(d["mpor_days"]);
            if (d.contains("sensitivity_dv01_profile") && !d["sensitivity_dv01_profile"].is_none())
                fc.mva_.sensitivityDv01Profile_ = ReadDoubleVector(d["sensitivity_dv01_profile"]);
        }
        if (src.contains("kva") && !src["kva"].is_none()) {
            const auto d = py::cast<py::dict>(src["kva"]);
            fc.kva_.enabled_ = !d.contains("enabled") || py::cast<bool>(d["enabled"]);
            fc.kva_.hurdleRate_ =
                d.contains("hurdle_rate") ? ReadSpreadCurve(valDate, d["hurdle_rate"]) : SpreadCurve_::Flat(valDate, 0.0);
            if (d.contains("stopping_rule"))
                fc.kva_.stoppingRule_ = ReadStoppingRule(d["stopping_rule"]);
            if (d.contains("mode")) {
                if (py::isinstance<KvaCapitalMode_>(d["mode"]))
                    fc.kva_.mode_ = py::cast<KvaCapitalMode_>(d["mode"]);
                else
                    fc.kva_.mode_ = KvaCapitalMode_(String_(py::cast<std::string>(d["mode"])));
            }
            if (d.contains("capital_ratio"))
                fc.kva_.capitalRatio_ = py::cast<double>(d["capital_ratio"]);
            if (d.contains("alpha_multiplier"))
                fc.kva_.alphaMultiplier_ = py::cast<double>(d["alpha_multiplier"]);
            if (d.contains("rwa_weight"))
                fc.kva_.rwaWeight_ = py::cast<double>(d["rwa_weight"]);
            if (d.contains("custom_capital_profile") && !d["custom_capital_profile"].is_none())
                fc.kva_.customCapitalProfile_ = ReadDoubleVector(d["custom_capital_profile"]);
        }
        return fc;
    }

    MultiCcyGsrFxModel_ ReadMultiCcyModel(const py::dict& src) {
        MultiCcyGsrFxModel_ m;
        m.name_ = src.contains("name") ? String_(py::cast<std::string>(src["name"])) : String_("multiccy");
        m.domesticModel_ = Handle_<ModelData_>{std::shared_ptr<const ModelData_>(py::cast<std::shared_ptr<ModelData_>>(src["domestic_model"]))};
        for (const auto& item : src["foreign_currencies"]) {
            const auto row = py::cast<py::dict>(item);
            ForeignCcySpec_ fc;
            fc.currency_ = String_(py::cast<std::string>(row["currency"]));
            fc.ratesModel_ = Handle_<ModelData_>{std::shared_ptr<const ModelData_>(py::cast<std::shared_ptr<ModelData_>>(row["rates_model"]))};
            fc.fxSpot_ = py::cast<double>(row["fx_spot"]);
            fc.fxVolKnotDates_ = ReadDates(row["fx_vol_knot_dates"]);
            fc.fxVolValues_ = ReadDoubleVector(row["fx_vol_values"]);
            if (row.contains("xccy_basis_log_df") && !row["xccy_basis_log_df"].is_none())
                fc.xccyBasisLogDf_ = ReadDoubleVector(row["xccy_basis_log_df"]);
            m.foreignCurrencies_.push_back(std::move(fc));
        }
        m.jointCorrelation_ = py::cast<Matrix_<>>(src["joint_correlation"]);
        return m;
    }

    MultiCcyXvaTrade_ ReadMultiCcyTrade(const py::dict& src) {
        MultiCcyXvaTrade_ tr;
        tr.tradeId_ = String_(py::cast<std::string>(src["trade_id"]));
        tr.nettingSetId_ = String_(py::cast<std::string>(src["netting_set_id"]));
        if (src.contains("currency_legs") && !src["currency_legs"].is_none()) {
            for (const auto& item : src["currency_legs"]) {
                const auto row = py::cast<py::dict>(item);
                const String_ ccy(py::cast<std::string>(row["currency"]));
                tr.currencyLegs_.push_back({ccy, ReadTrade(py::cast<py::dict>(row["leg"]))});
            }
        }
        if (src.contains("fx_forwards") && !src["fx_forwards"].is_none()) {
            for (const auto& item : src["fx_forwards"]) {
                const auto row = py::cast<py::dict>(item);
                tr.fxForwards_.push_back({String_(py::cast<std::string>(row["foreign_currency"])), py::cast<Date_>(row["maturity_date"]),
                                          py::cast<double>(row["foreign_notional"]), py::cast<double>(row["domestic_notional"])});
            }
        }
        if (src.contains("resetting_foreign_currency") && !src["resetting_foreign_currency"].is_none())
            tr.resettingForeignCurrency_ = String_(py::cast<std::string>(src["resetting_foreign_currency"]));
        if (src.contains("resetting_domestic_coupons") && !src["resetting_domestic_coupons"].is_none()) {
            for (const auto& item : src["resetting_domestic_coupons"]) {
                const auto row = py::cast<py::dict>(item);
                XccyResettingCouponSpec_ rc;
                rc.fxResetDate_ = py::cast<Date_>(row["fx_reset_date"]);
                rc.paymentDate_ = py::cast<Date_>(row["payment_date"]);
                rc.foreignNotionalScale_ = py::cast<double>(row["foreign_notional_scale"]);
                if (row.contains("is_principal_exchange"))
                    rc.isPrincipalExchange_ = py::cast<bool>(row["is_principal_exchange"]);
                if (row.contains("is_floating"))
                    rc.isFloating_ = py::cast<bool>(row["is_floating"]);
                if (row.contains("fixing_date"))
                    rc.fixingDate_ = py::cast<Date_>(row["fixing_date"]);
                if (row.contains("accrual_start"))
                    rc.accrualStart_ = py::cast<Date_>(row["accrual_start"]);
                if (row.contains("accrual_end"))
                    rc.accrualEnd_ = py::cast<Date_>(row["accrual_end"]);
                if (row.contains("fixed_rate_or_spread"))
                    rc.fixedRateOrSpread_ = py::cast<double>(row["fixed_rate_or_spread"]);
                if (row.contains("rate_accrual"))
                    rc.rateAccrual_ = py::cast<double>(row["rate_accrual"]);
                if (row.contains("pay_accrual"))
                    rc.payAccrual_ = py::cast<double>(row["pay_accrual"]);
                if (row.contains("projection_tenor"))
                    rc.projectionTenor_ = String_(py::cast<std::string>(row["projection_tenor"]));
                if (row.contains("historical_reset_fx") && !row["historical_reset_fx"].is_none())
                    rc.historicalResetFx_ = py::cast<double>(row["historical_reset_fx"]);
                if (row.contains("historical_rate_fixing") && !row["historical_rate_fixing"].is_none())
                    rc.historicalRateFixing_ = py::cast<double>(row["historical_rate_fixing"]);
                tr.resettingDomesticCoupons_.push_back(std::move(rc));
            }
        }
        return tr;
    }

    py::dict FullXvaSummaryDict(const FullXvaSummary_& s) {
        py::dict out;
        out["sign_convention"] = std::string(s.signConvention_.String());
        out["base_risk_free_pv"] = s.baseRiskFreePv_;
        out["cva"] = s.cva_;
        out["dva"] = s.dva_;
        out["fca"] = s.fca_;
        out["fba"] = s.fba_;
        out["fva"] = s.fva_;
        out["colva"] = s.colva_;
        out["mva"] = s.mva_;
        out["kva"] = s.kva_;
        out["total_xva_value_impact"] = s.TotalXvaValueImpact();
        out["adjusted_portfolio_value"] = s.AdjustedPortfolioValue();
        out["im_profile"] = XvaBuffer_(s.imProfile_, {static_cast<py::ssize_t>(s.imProfile_.size())});
        out["capital_profile"] = XvaBuffer_(s.capitalProfile_, {static_cast<py::ssize_t>(s.capitalProfile_.size())});
        return out;
    }
} // namespace

void init_bindings_xvaworkflows(py::module_& m) {
    py::class_<XvaBuffer_>(m, "XvaBuffer_", py::buffer_protocol())
        .def_buffer(&XvaBuffer_::BufferInfo)
        .def_property_readonly("shape", &XvaBuffer_::Shape)
        .def_property_readonly("data_ptr", &XvaBuffer_::DataPtr)
        .def("tolist", &XvaBuffer_::ToList);

    py::class_<PaymentBoundary_>(m, "PaymentBoundary_").def("String", &PaymentBoundary_::String);
    m.def("PaymentBoundary_PrePayment", []() { return PaymentBoundary_(PaymentBoundary_::Value_::PrePayment); });
    m.def("PaymentBoundary_PostPayment", []() { return PaymentBoundary_(PaymentBoundary_::Value_::PostPayment); });

    py::class_<XvaSignConvention_>(m, "XvaSignConvention_").def("String", &XvaSignConvention_::String);
    m.def("XvaSignConvention_ValueImpact", []() { return XvaSignConvention_(XvaSignConvention_::Value_::ValueImpact); });
    m.def("XvaSignConvention_ChargePositive", []() { return XvaSignConvention_(XvaSignConvention_::Value_::ChargePositive); });

    py::class_<CubeRetentionPolicy_>(m, "CubeRetentionPolicy_").def("String", &CubeRetentionPolicy_::String);
    m.def("CubeRetentionPolicy_None", []() { return CubeRetentionPolicy_(CubeRetentionPolicy_::Value_::None); });
    m.def("CubeRetentionPolicy_NettingSetOnly", []() { return CubeRetentionPolicy_(CubeRetentionPolicy_::Value_::NettingSetOnly); });
    m.def("CubeRetentionPolicy_FullTradeCube", []() { return CubeRetentionPolicy_(CubeRetentionPolicy_::Value_::FullTradeCube); });

    py::class_<InsideThresholdPolicy_>(m, "InsideThresholdPolicy_").def("String", &InsideThresholdPolicy_::String);
    m.def("InsideThresholdPolicy_RespectMta", []() { return InsideThresholdPolicy_(InsideThresholdPolicy_::Value_::RespectMta); });
    m.def("InsideThresholdPolicy_ZeroInsideThreshold", []() { return InsideThresholdPolicy_(InsideThresholdPolicy_::Value_::ZeroInsideThreshold); });

    py::class_<CollateralRoundingMode_>(m, "CollateralRoundingMode_").def("String", &CollateralRoundingMode_::String);
    m.def("CollateralRoundingMode_None", []() { return CollateralRoundingMode_(CollateralRoundingMode_::Value_::None); });
    m.def("CollateralRoundingMode_Nearest", []() { return CollateralRoundingMode_(CollateralRoundingMode_::Value_::Nearest); });
    m.def("CollateralRoundingMode_Up", []() { return CollateralRoundingMode_(CollateralRoundingMode_::Value_::Up); });
    m.def("CollateralRoundingMode_Down", []() { return CollateralRoundingMode_(CollateralRoundingMode_::Value_::Down); });

    py::class_<DefaultWeightMode_>(m, "DefaultWeightMode_").def("String", &DefaultWeightMode_::String);
    m.def("DefaultWeightMode_Unilateral", []() { return DefaultWeightMode_(DefaultWeightMode_::Value_::Unilateral); });
    m.def("DefaultWeightMode_BilateralFirstToDefault", []() { return DefaultWeightMode_(DefaultWeightMode_::Value_::BilateralFirstToDefault); });

    py::class_<FundingStoppingRule_>(m, "FundingStoppingRule_").def("String", &FundingStoppingRule_::String);
    m.def("FundingStoppingRule_NoDefault", []() { return FundingStoppingRule_(FundingStoppingRule_::Value_::NoDefault); });
    m.def("FundingStoppingRule_CounterpartyDefault", []() { return FundingStoppingRule_(FundingStoppingRule_::Value_::CounterpartyDefault); });
    m.def("FundingStoppingRule_OwnDefault", []() { return FundingStoppingRule_(FundingStoppingRule_::Value_::OwnDefault); });
    m.def("FundingStoppingRule_FirstToDefault", []() { return FundingStoppingRule_(FundingStoppingRule_::Value_::FirstToDefault); });

    py::class_<MvaModelMode_>(m, "MvaModelMode_").def("String", &MvaModelMode_::String);
    m.def("MvaModelMode_StaticScalarScale", []() { return MvaModelMode_(MvaModelMode_::Value_::StaticScalarScale); });
    m.def("MvaModelMode_SensitivitySimmProxy", []() { return MvaModelMode_(MvaModelMode_::Value_::SensitivitySimmProxy); });

    py::class_<KvaCapitalMode_>(m, "KvaCapitalMode_").def("String", &KvaCapitalMode_::String);
    m.def("KvaCapitalMode_ExposureProfileProxy", []() { return KvaCapitalMode_(KvaCapitalMode_::Value_::ExposureProfileProxy); });
    m.def("KvaCapitalMode_CustomProfile", []() { return KvaCapitalMode_(KvaCapitalMode_::Value_::CustomProfile); });

    m.def(
        "EvaluateGsrPortfolioXva",
        [](const std::shared_ptr<ModelData_>& model, const py::iterable& trades, const py::dict& config) {
            Vector_<XvaTrade_> tradeList;
            for (const auto& item : trades)
                tradeList.push_back(ReadTrade(py::cast<py::dict>(item)));
            const auto cfg = ReadConfig(config);
            const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
            PortfolioXvaResult_ result;
            {
                py::gil_scoped_release release;
                result = EvaluateGsrPortfolioXva(handle, tradeList, cfg);
            }
            return ResultDict(result);
        },
        "model"_a, "trades"_a, "config"_a);

    m.def(
        "EvaluateIncrementalGsrPortfolioXva",
        [](const std::shared_ptr<ModelData_>& model, const py::iterable& baseTrades, const py::iterable& incrementalTrades, const py::dict& config) {
            Vector_<XvaTrade_> baseList;
            for (const auto& item : baseTrades)
                baseList.push_back(ReadTrade(py::cast<py::dict>(item)));
            Vector_<XvaTrade_> incrList;
            for (const auto& item : incrementalTrades)
                incrList.push_back(ReadTrade(py::cast<py::dict>(item)));
            const auto cfg = ReadConfig(config);
            const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
            IncrementalXvaResult_ result;
            {
                py::gil_scoped_release release;
                result = EvaluateIncrementalGsrPortfolioXva(handle, baseList, incrList, cfg);
            }
            return IncrementalResultDict(result);
        },
        "model"_a, "base_trades"_a, "incremental_trades"_a, "config"_a);

    m.def(
        "ComputeCreditCurveRisk",
        [](const py::dict& baseResult,
           const py::dict& config,
           const py::object& counterpartyCds,
           const py::object& ownCds) {
            const auto cfg = ReadConfig(config);
            PortfolioXvaResult_ base;
            base.observationDates_ = ReadDates(baseResult["observation_dates"]);
            base.portfolioDiscountedEe_ = ReadDoubleVector(baseResult["portfolio_discounted_ee"]);
            base.portfolioDiscountedEne_ = ReadDoubleVector(baseResult["portfolio_discounted_ene"]);
            std::optional<CdsQuoteRiskContext_> cCds;
            std::optional<CdsQuoteRiskContext_> oCds;
            if (!counterpartyCds.is_none())
                cCds = ReadCdsQuoteContext(cfg.clockGrid_.valuationDate_, py::cast<py::dict>(counterpartyCds));
            if (!ownCds.is_none())
                oCds = ReadCdsQuoteContext(cfg.clockGrid_.valuationDate_, py::cast<py::dict>(ownCds));
            CreditRiskResult_ result;
            {
                py::gil_scoped_release release;
                result = ComputeCreditCurveRisk(base, cfg, cCds, oCds);
            }
            return CreditRiskDict(result);
        },
        "base_result"_a, "config"_a, "counterparty_cds"_a = py::none(), "own_cds"_a = py::none());

    m.def(
        "EvaluateGsrPortfolioXvaMarketRisk",
        [](const std::shared_ptr<ModelData_>& model, const py::iterable& trades, const py::dict& config, const py::object& riskSettings) {
            Vector_<XvaTrade_> tradeList;
            for (const auto& item : trades)
                tradeList.push_back(ReadTrade(py::cast<py::dict>(item)));
            const auto cfg = ReadConfig(config);
            XvaMarketRiskSettings_ settings;
            if (!riskSettings.is_none()) {
                const auto rs = py::cast<py::dict>(riskSettings);
                if (rs.contains("smooth_epsilon"))
                    settings.smoothEpsilon_ = py::cast<double>(rs["smooth_epsilon"]);
                if (rs.contains("verify_with_finite_diff"))
                    settings.verifyWithFiniteDiff_ = py::cast<bool>(rs["verify_with_finite_diff"]);
                if (rs.contains("fd_bump"))
                    settings.fdBump_ = py::cast<double>(rs["fd_bump"]);
                if (rs.contains("max_fd_checks"))
                    settings.maxFdChecks_ = py::cast<size_t>(rs["max_fd_checks"]);
            }
            const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
            XvaMarketRiskResult_ result;
            {
                py::gil_scoped_release release;
                result = EvaluateGsrPortfolioXvaMarketRisk(handle, tradeList, cfg, settings);
            }
            return MarketRiskDict(result);
        },
        "model"_a, "trades"_a, "config"_a, "risk_settings"_a = py::none());

    m.def(
        "EvaluateBermudanSwaptionExposure",
        [](const std::shared_ptr<ModelData_>& model, const py::dict& bermudan, const py::dict& config) {
            const auto spec = ReadBermudan(bermudan);
            const auto cfg = ReadConfig(config);
            const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
            BermudanExposureResult_ result;
            {
                py::gil_scoped_release release;
                result = EvaluateBermudanSwaptionExposure(handle, spec, cfg);
            }
            const auto nPaths = static_cast<py::ssize_t>(result.exposure_.NumPaths());
            const auto nObs = static_cast<py::ssize_t>(result.exposure_.NumObservationDates());
            py::dict out;
            out["identity"] = std::string(result.exposure_.identity_.CanonicalSummary().c_str());
            out["observation_dates"] = DateList(result.exposure_.observationDates_);
            out["mtm"] = XvaBuffer_(result.exposure_.mtm_, {nPaths, nObs});
            out["discount_factors"] = XvaBuffer_(result.exposure_.discountFactors_, {nPaths, nObs});
            out["diagnostics"] = BermudanDiagnosticsDict(result.diagnostics_);
            return out;
        },
        "model"_a, "bermudan"_a, "config"_a);

    m.def(
        "EvaluateGsrPortfolioWithBermudansXva",
        [](const std::shared_ptr<ModelData_>& model, const py::iterable& linearTrades, const py::iterable& bermudans, const py::dict& config) {
            Vector_<XvaTrade_> linearList;
            for (const auto& item : linearTrades)
                linearList.push_back(ReadTrade(py::cast<py::dict>(item)));
            Vector_<BermudanSwaptionSpec_> bermList;
            for (const auto& item : bermudans)
                bermList.push_back(ReadBermudan(py::cast<py::dict>(item)));
            const auto cfg = ReadConfig(config);
            const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
            PortfolioWithBermudansResult_ result;
            {
                py::gil_scoped_release release;
                result = EvaluateGsrPortfolioWithBermudansXva(handle, linearList, bermList, cfg);
            }
            py::list diags;
            for (const auto& d : result.bermudanDiagnostics_)
                diags.append(BermudanDiagnosticsDict(d));
            py::dict out;
            out["xva"] = ResultDict(result.xva_);
            out["bermudan_diagnostics"] = std::move(diags);
            return out;
        },
        "model"_a, "linear_trades"_a, "bermudans"_a, "config"_a);

    m.def(
        "EvaluateMultiCcyPortfolioXva",
        [](const py::dict& multiCcyModel, const py::iterable& trades, const py::dict& config) {
            const auto mdl = ReadMultiCcyModel(multiCcyModel);
            Vector_<MultiCcyXvaTrade_> tradeList;
            for (const auto& item : trades)
                tradeList.push_back(ReadMultiCcyTrade(py::cast<py::dict>(item)));
            const auto cfg = ReadConfig(config);
            PortfolioXvaResult_ result;
            MultiCcyDiagnostics_ diag;
            {
                py::gil_scoped_release release;
                result = EvaluateMultiCcyPortfolioXva(mdl, tradeList, cfg, &diag);
            }
            py::dict out = ResultDict(result);
            py::dict dOut;
            dOut["foreign_currencies"] = StringList(diag.foreignCurrencies_);
            py::list meanFx, anaFx, meanBank;
            for (size_t i = 0; i < diag.foreignCurrencies_.size(); ++i) {
                const auto sObs = static_cast<py::ssize_t>(diag.observationDates_.size());
                meanFx.append(XvaBuffer_(diag.meanDiscountedFx_[i], {sObs}));
                anaFx.append(XvaBuffer_(diag.analyticDiscountedFx_[i], {sObs}));
                meanBank.append(XvaBuffer_(diag.meanDiscountedForeignBankAccount_[i], {sObs}));
            }
            dOut["mean_discounted_fx"] = std::move(meanFx);
            dOut["analytic_discounted_fx"] = std::move(anaFx);
            dOut["mean_discounted_foreign_bank_account"] = std::move(meanBank);
            out["multiccy_diagnostics"] = std::move(dOut);
            return out;
        },
        "model"_a, "trades"_a, "config"_a);

    m.def(
        "EvaluateFundingAndCapitalXva",
        [](const py::dict& creditResult, const py::dict& creditConfig, const py::dict& fcConfig, double baseRiskFreePv) {
            const auto cfg = ReadConfig(creditConfig);
            const auto fc = ReadFundingCapitalConfig(cfg.clockGrid_.valuationDate_, fcConfig);
            PortfolioXvaResult_ res;
            res.signConvention_ = cfg.signConvention_;
            res.observationDates_ = ReadDates(creditResult["observation_dates"]);
            res.portfolioEe_ = ReadDoubleVector(creditResult["portfolio_ee"]);
            res.portfolioEne_ = ReadDoubleVector(creditResult["portfolio_ene"]);
            res.portfolioDiscountedEe_ = ReadDoubleVector(creditResult["portfolio_discounted_ee"]);
            res.portfolioDiscountedEne_ = ReadDoubleVector(creditResult["portfolio_discounted_ene"]);
            res.portfolioPfe_ = ReadDoubleVector(creditResult["portfolio_pfe"]);
            if (creditResult.contains("mean_discount_factors"))
                res.meanDiscountFactors_ = ReadDoubleVector(creditResult["mean_discount_factors"]);
            res.totalCva_ = py::cast<double>(creditResult["total_cva"]);
            res.totalDva_ = py::cast<double>(creditResult["total_dva"]);
            if (creditResult.contains("netting_sets")) {
                for (const auto& item : creditResult["netting_sets"]) {
                    const auto nsDict = py::cast<py::dict>(item);
                    NettingSetResult_ ns;
                    ns.nettingSetId_ = String_(py::cast<std::string>(nsDict["netting_set_id"]));
                    ns.hasCsa_ = py::cast<bool>(nsDict["has_csa"]);
                    if (nsDict.contains("discounted_expected_collateral_balance"))
                        ns.discountedExpectedCollateralBalance_ = ReadDoubleVector(nsDict["discounted_expected_collateral_balance"]);
                    res.nettingSets_.push_back(std::move(ns));
                }
            }
            FullXvaSummary_ summary;
            {
                py::gil_scoped_release release;
                summary = EvaluateFundingAndCapitalXva(res, cfg, fc, baseRiskFreePv);
            }
            return FullXvaSummaryDict(summary);
        },
        "credit_result"_a, "credit_config"_a, "fc_config"_a, "base_risk_free_pv"_a = 0.0);
}
