#include "bindings.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <pybind11/stl.h>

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
}
