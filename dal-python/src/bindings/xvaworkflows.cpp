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
            if (shape_.size() == 1)
                return ToList1D();
            if (shape_.size() == 2)
                return ToList2D();
            return ToList3D();
        }

    private:
        py::list ToList1D() const {
            py::list out;
            for (double v : data_)
                out.append(v);
            return out;
        }

        py::list ToList2D() const {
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

        py::list ToList3D() const {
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

    template <class T_>
    void ReadOpt(const py::dict& d, const char* key, T_* dst) {
        if (d.contains(key) && !d[key].is_none())
            *dst = py::cast<T_>(d[key]);
    }

    void ReadOptString(const py::dict& d, const char* key, String_* dst) {
        if (d.contains(key) && !d[key].is_none())
            *dst = String_(py::cast<std::string>(d[key]));
    }

    template <class EnumT_>
    void ReadOptEnum(const py::dict& d, const char* key, EnumT_* dst) {
        if (!d.contains(key) || d[key].is_none())
            return;
        if (py::isinstance<EnumT_>(d[key]))
            *dst = py::cast<EnumT_>(d[key]);
        else
            *dst = EnumT_(String_(py::cast<std::string>(d[key])));
    }

    template <class T_>
    void ReadOptOptional(const py::dict& d, const char* key, std::optional<T_>* dst) {
        if (d.contains(key) && !d[key].is_none())
            *dst = py::cast<T_>(d[key]);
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

    void ReadOptDoubleVec(const py::dict& d, const char* key, Vector_<>* dst) {
        if (d.contains(key) && !d[key].is_none())
            *dst = ReadDoubleVector(d[key]);
    }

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

    CollateralFxSpec_ ReadCollateralFxSpec(const py::dict& fxDict) {
        CollateralFxSpec_ fx;
        ReadOpt(fxDict, "spot", &fx.spot_);
        ReadOpt(fxDict, "foreign_flat_rate", &fx.foreignFlatRate_);
        ReadOpt(fxDict, "volatility", &fx.volatility_);
        ReadOptDoubleVec(fxDict, "rate_correlations", &fx.rateCorrelations_);
        ReadOpt(fxDict, "seed_offset", &fx.seedOffset_);
        return fx;
    }

    CsaTerms_ ReadCsaTerms(const py::dict& src) {
        CsaTerms_ terms;
        terms.nettingSetId_ = String_(py::cast<std::string>(src["netting_set_id"]));
        ReadOptString(src, "collateral_ccy", &terms.collateralCcy_);
        double symThresh = -1.0;
        ReadOpt(src, "threshold", &symThresh);
        if (symThresh >= 0.0)
            terms.counterpartyThreshold_ = terms.ownThreshold_ = symThresh;
        ReadOpt(src, "counterparty_threshold", &terms.counterpartyThreshold_);
        ReadOpt(src, "own_threshold", &terms.ownThreshold_);
        double symMta = -1.0;
        ReadOpt(src, "mta", &symMta);
        if (symMta >= 0.0)
            terms.counterpartyMta_ = terms.ownMta_ = symMta;
        ReadOpt(src, "counterparty_mta", &terms.counterpartyMta_);
        ReadOpt(src, "own_mta", &terms.ownMta_);
        ReadOpt(src, "independent_amount", &terms.independentAmount_);
        ReadOpt(src, "initial_balance", &terms.initialBalance_);
        ReadOpt(src, "rounding_increment", &terms.roundingIncrement_);
        ReadOptEnum(src, "rounding_mode", &terms.roundingMode_);
        ReadOptEnum(src, "inside_threshold_policy", &terms.insideThresholdPolicy_);
        ReadOpt(src, "waive_mta_on_maturity_release", &terms.waiveMtaOnMaturityRelease_);
        ReadOpt(src, "clamp_effective_date_to_valuation", &terms.clampEffectiveDateToValuation_);
        ReadOptEnum(src, "margin_call_boundary", &terms.marginCallBoundary_);
        ReadOpt(src, "mpor_days", &terms.mporDays_);
        ReadOptOptional(src, "final_maturity_date", &terms.finalMaturityDate_);
        if (src.contains("fx_spec") && !src["fx_spec"].is_none())
            terms.fxSpec_ = ReadCollateralFxSpec(py::cast<py::dict>(src["fx_spec"]));
        return terms;
    }

    FloatCouponSpec_ ReadFloatCoupon(const py::dict& row) {
        FloatCouponSpec_ flt;
        flt.fixingDate_ = py::cast<Date_>(row["fixing_date"]);
        flt.accrualStart_ = py::cast<Date_>(row["accrual_start"]);
        flt.accrualEnd_ = py::cast<Date_>(row["accrual_end"]);
        flt.paymentDate_ = py::cast<Date_>(row["payment_date"]);
        flt.notional_ = py::cast<double>(row["notional"]);
        flt.rateAccrual_ = py::cast<double>(row["rate_accrual"]);
        flt.payAccrual_ = flt.rateAccrual_;
        ReadOpt(row, "pay_accrual", &flt.payAccrual_);
        ReadOpt(row, "spread", &flt.spread_);
        ReadOptString(row, "projection_tenor", &flt.projectionTenor_);
        ReadOptOptional(row, "historical_fixing", &flt.historicalFixing_);
        return flt;
    }

    FraSpec_ ReadFraSpec(const py::dict& row) {
        FraSpec_ fra;
        fra.fixingDate_ = py::cast<Date_>(row["fixing_date"]);
        fra.accrualStart_ = py::cast<Date_>(row["accrual_start"]);
        fra.accrualEnd_ = py::cast<Date_>(row["accrual_end"]);
        fra.paymentDate_ = py::cast<Date_>(row["payment_date"]);
        fra.notional_ = py::cast<double>(row["notional"]);
        fra.fixedRate_ = py::cast<double>(row["fixed_rate"]);
        fra.accrual_ = py::cast<double>(row["accrual"]);
        ReadOptString(row, "projection_tenor", &fra.projectionTenor_);
        ReadOpt(row, "in_advance_discounted", &fra.inAdvanceDiscounted_);
        ReadOptOptional(row, "historical_fixing", &fra.historicalFixing_);
        return fra;
    }

    OisCouponSpec_ ReadOisCoupon(const py::dict& row) {
        OisCouponSpec_ ois;
        ois.accrualStart_ = py::cast<Date_>(row["accrual_start"]);
        ois.accrualEnd_ = py::cast<Date_>(row["accrual_end"]);
        ois.paymentDate_ = py::cast<Date_>(row["payment_date"]);
        ois.notional_ = py::cast<double>(row["notional"]);
        ReadOpt(row, "spread", &ois.spread_);
        ReadOpt(row, "use_bank_account_telescoping", &ois.useBankAccountTelescoping_);
        for (const auto& obsItem : row["observations"]) {
            const auto obsRow = py::cast<py::dict>(obsItem);
            OisObservationInput_ obs;
            obs.rateStart_ = py::cast<Date_>(obsRow["rate_start"]);
            obs.rateEnd_ = py::cast<Date_>(obsRow["rate_end"]);
            obs.rateAccrual_ = py::cast<double>(obsRow["rate_accrual"]);
            obs.compoundingAccrual_ = obs.rateAccrual_;
            ReadOpt(obsRow, "compounding_accrual", &obs.compoundingAccrual_);
            ReadOptOptional(obsRow, "historical_fixing", &obs.historicalFixing_);
            ois.observations_.push_back(obs);
        }
        return ois;
    }

    XvaTrade_ ReadPreparedOisTrade(const String_& tradeId, const String_& nettingSetId, const py::dict& src) {
        auto prepared = py::cast<std::shared_ptr<PreparedCompoundedOis_>>(src["prepared_ois"]);
        std::map<Date_, double> fixings;
        if (src.contains("historical_fixings")) {
            for (const auto& kv : py::cast<py::dict>(src["historical_fixings"]))
                fixings.emplace(py::cast<Date_>(kv.first), py::cast<double>(kv.second));
        }
        bool telescope = false;
        ReadOpt(src, "use_bank_account_telescoping", &telescope);
        return MakeCompoundedOisTrade(tradeId, nettingSetId, Handle_<PreparedCompoundedOis_>(prepared), fixings, telescope);
    }

    template <class VecT_, class ReadFn_>
    void AppendDictList(const py::dict& src, const char* key, const ReadFn_& reader, VecT_* dst) {
        if (!src.contains(key) || src[key].is_none())
            return;
        for (const auto& item : src[key])
            dst->push_back(reader(py::cast<py::dict>(item)));
    }

    XvaTrade_ ReadTrade(const py::dict& src) {
        const String_ tradeId(py::cast<std::string>(src["trade_id"]));
        const String_ nettingSetId(py::cast<std::string>(src["netting_set_id"]));
        if (src.contains("prepared_ois"))
            return ReadPreparedOisTrade(tradeId, nettingSetId, src);

        XvaTrade_ trade;
        trade.tradeId_ = tradeId;
        trade.nettingSetId_ = nettingSetId;
        AppendDictList(src, "fixed_coupons", [](const py::dict& row) {
            return FixedCouponSpec_{py::cast<Date_>(row["payment_date"]), py::cast<double>(row["amount"])};
        }, &trade.fixedCoupons_);
        AppendDictList(src, "float_coupons", ReadFloatCoupon, &trade.floatCoupons_);
        AppendDictList(src, "fras", ReadFraSpec, &trade.fras_);
        AppendDictList(src, "ois_coupons", ReadOisCoupon, &trade.oisCoupons_);
        return trade;
    }

    ExposureClockGrid_ ReadExplicitClockGrid(const Date_& valuationDate, const Vector_<Date_>& obsDates, const py::dict& src) {
        ExposureClockGrid_ g;
        g.valuationDate_ = valuationDate;
        g.observationDates_ = obsDates;
        g.defaultGrid_ = ReadDates(src["default_grid"]);
        for (const auto& idx : src["closeout_indices"])
            g.closeoutDateIndex_.push_back(py::cast<size_t>(idx));
        if (src.contains("margin_call_dates"))
            g.marginCallDates_ = ReadDates(src["margin_call_dates"]);
        return g;
    }

    ExposureClockGrid_ ReadClockGrid(const Date_& valuationDate, const py::dict& src) {
        const auto obsDates = ReadDates(src["observation_dates"]);
        if (src.contains("default_grid") && src.contains("closeout_indices"))
            return ReadExplicitClockGrid(valuationDate, obsDates, src);
        if (src.contains("default_grid") && src.contains("mpor_days")) {
            Vector_<Date_> extraCalls = src.contains("margin_call_dates") ? ReadDates(src["margin_call_dates"]) : Vector_<Date_>{};
            return ExposureClockGrid_::WithMpor(valuationDate, ReadDates(src["default_grid"]), py::cast<int>(src["mpor_days"]), extraCalls);
        }
        auto g = ExposureClockGrid_::Uniform(valuationDate, obsDates);
        if (src.contains("margin_call_dates"))
            g.marginCallDates_ = ReadDates(src["margin_call_dates"]);
        return g;
    }

    XvaEvaluationConfig_ ReadConfig(const py::dict& src) {
        XvaEvaluationConfig_ cfg;
        const Date_ valuationDate = py::cast<Date_>(src["valuation_date"]);
        cfg.clockGrid_ = ReadClockGrid(valuationDate, src);
        ReadOpt(src, "n_paths", &cfg.simulation_.nPaths_);
        ReadOpt(src, "chunk_size", &cfg.simulation_.chunkSize_);
        ReadOpt(src, "path_offset", &cfg.simulation_.pathOffset_);
        ReadOptString(src, "rsg", &cfg.simulation_.rsg_);
        ReadOpt(src, "seed", &cfg.simulation_.seed_);
        ReadOptEnum(src, "payment_boundary", &cfg.paymentBoundary_);
        ReadOptEnum(src, "sign_convention", &cfg.signConvention_);
        ReadOptEnum(src, "cube_retention", &cfg.cubeRetention_);
        ReadOpt(src, "pfe_quantile", &cfg.pfeQuantile_);
        ReadOpt(src, "integration_right_weight", &cfg.integrationRightWeight_);
        ReadOptEnum(src, "default_weight_mode", &cfg.defaultWeightMode_);
        if (src.contains("counterparty_credit") && !src["counterparty_credit"].is_none())
            cfg.counterpartyCredit_ = ReadCreditParty(valuationDate, py::cast<py::dict>(src["counterparty_credit"]));
        if (src.contains("own_credit") && !src["own_credit"].is_none())
            cfg.ownCredit_ = ReadCreditParty(valuationDate, py::cast<py::dict>(src["own_credit"]));
        if (src.contains("csa_agreements") && !src["csa_agreements"].is_none())
            for (const auto& item : src["csa_agreements"])
                cfg.csaAgreements_.push_back(ReadCsaTerms(py::cast<py::dict>(item)));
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

    Handle_<DiscountCurve_> BuildCdsDiscountCurve(const CdsSchedule_& sched, const py::dict& src) {
        if (src.contains("discount_curve") && !src["discount_curve"].is_none())
            return Handle_<DiscountCurve_>{std::shared_ptr<const DiscountCurve_>(py::cast<std::shared_ptr<DiscountCurve_>>(src["discount_curve"]))};
        double rate = 0.0;
        ReadOpt(src, "flat_discount_rate", &rate);
        String_ ccy("EUR");
        ReadOptString(src, "ccy", &ccy);
        Date_ maxDate = sched.valuationDate_.AddDays(365);
        for (const auto& d : sched.premiumDates_)
            if (d > maxDate)
                maxDate = d;
        const double tMax = static_cast<double>(maxDate - sched.valuationDate_) / 365.0;
        return DiscountLogDFNew("cds_flat_discount", ccy, {sched.valuationDate_, maxDate}, {0.0, -rate * tMax});
    }

    CdsQuoteRiskContext_ ReadCdsQuoteContext(const Date_& defaultValDate, const py::dict& src) {
        CdsQuoteRiskContext_ ctx;
        ctx.schedule_.valuationDate_ = defaultValDate;
        ReadOpt(src, "valuation_date", &ctx.schedule_.valuationDate_);
        ctx.schedule_.premiumDates_ = ReadDates(src["premium_dates"]);
        ReadOpt(src, "recovery", &ctx.schedule_.recovery_);
        ReadOpt(src, "accrue_on_default", &ctx.schedule_.accrueOnDefault_);
        ReadOpt(src, "settlement_days", &ctx.schedule_.settlementDays_);
        for (const auto& item : src["quotes"]) {
            const auto row = py::cast<py::dict>(item);
            ctx.quotes_.push_back({py::cast<Date_>(row["maturity"]), py::cast<double>(row["spread"])});
        }
        ctx.discount_ = BuildCdsDiscountCurve(ctx.schedule_, src);
        return ctx;
    }

    BermudanSwaptionSpec_ ReadBermudan(const py::dict& src) {
        BermudanSwaptionSpec_ spec;
        spec.tradeId_ = String_(py::cast<std::string>(src["trade_id"]));
        spec.nettingSetId_ = String_(py::cast<std::string>(src["netting_set_id"]));
        spec.exerciseDates_ = ReadDates(src["exercise_dates"]);
        for (const auto& item : src["underlying_swaps"])
            spec.underlyingSwaps_.push_back(ReadTrade(py::cast<py::dict>(item)));
        ReadOpt(src, "is_long", &spec.isLong_);
        ReadOpt(src, "basis_degree", &spec.basisDegree_);
        ReadOpt(src, "training_paths", &spec.trainingPaths_);
        ReadOpt(src, "training_seed_offset", &spec.trainingSeedOffset_);
        ReadOptString(src, "training_rsg", &spec.trainingRsg_);
        return spec;
    }

    py::dict AadDiagnosticsDict(const XvaAadDiagnostics_& diag) {
        py::dict out;
        out["used_compiled_jit"] = diag.usedCompiledJit_;
        out["jit_lanes"] = diag.jitLanes_;
        out["jit_code_bytes"] = diag.jitCodeBytes_;
        out["jit_compile_seconds"] = diag.jitCompileSeconds_;
        out["aad_engine"] = std::string(diag.aadEngine_.c_str());
        out["fallback_reason"] = std::string(diag.fallbackReason_.c_str());
        out["jit_segments"] = diag.jitSegments_;
        return out;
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
        out["aad_diagnostics"] = AadDiagnosticsDict(res.aadDiagnostics_);
        return out;
    }

    py::dict MarketRiskDict(const XvaMarketRiskResult_& res) {
        py::dict out;
        out["cva"] = res.cva_;
        out["dva"] = res.dva_;
        out["fva"] = res.fva_;
        out["colva"] = res.colva_;
        out["total_xva_value_impact"] = res.totalXvaValueImpact_;
        out["parameter_labels"] = StringList(res.parameterLabels_);
        out["cva_sensitivities"] = XvaBuffer_(res.cvaSensitivities_, {static_cast<py::ssize_t>(res.cvaSensitivities_.size())});
        out["dva_sensitivities"] = XvaBuffer_(res.dvaSensitivities_, {static_cast<py::ssize_t>(res.dvaSensitivities_.size())});
        out["fva_sensitivities"] = XvaBuffer_(res.fvaSensitivities_, {static_cast<py::ssize_t>(res.fvaSensitivities_.size())});
        out["colva_sensitivities"] = XvaBuffer_(res.colvaSensitivities_, {static_cast<py::ssize_t>(res.colvaSensitivities_.size())});
        out["total_xva_sensitivities"] = XvaBuffer_(res.totalXvaSensitivities_, {static_cast<py::ssize_t>(res.totalXvaSensitivities_.size())});
        out["max_fd_cva_abs_error"] = res.maxFdCvaAbsError_;
        out["max_fd_cva_rel_error"] = res.maxFdCvaRelError_;
        out["aad_diagnostics"] = AadDiagnosticsDict(res.aadDiagnostics_);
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

    void ReadOptSpread(const Date_& valDate, const py::dict& d, const char* key, SpreadCurve_* dst) {
        if (d.contains(key) && !d[key].is_none())
            *dst = ReadSpreadCurve(valDate, d[key]);
    }

    FvaConfig_ ReadFvaConfig(const Date_& valDate, const py::dict& d) {
        FvaConfig_ cfg;
        cfg.enabled_ = true;
        ReadOpt(d, "enabled", &cfg.enabled_);
        cfg.borrowingSpread_ = SpreadCurve_::Flat(valDate, 0.0);
        cfg.lendingSpread_ = SpreadCurve_::Flat(valDate, 0.0);
        ReadOptSpread(valDate, d, "borrowing_spread", &cfg.borrowingSpread_);
        ReadOptSpread(valDate, d, "lending_spread", &cfg.lendingSpread_);
        ReadOptEnum(d, "stopping_rule", &cfg.stoppingRule_);
        ReadOpt(d, "base_discount_includes_funding", &cfg.baseDiscountIncludesFunding_);
        ReadOpt(d, "allow_double_count_override", &cfg.allowDoubleCountOverride_);
        return cfg;
    }

    ColvaConfig_ ReadColvaConfig(const Date_& valDate, const py::dict& d) {
        ColvaConfig_ cfg;
        cfg.enabled_ = true;
        ReadOpt(d, "enabled", &cfg.enabled_);
        ReadOptSpread(valDate, d, "default_spread", &cfg.defaultSpread_);
        if (d.contains("spread_by_netting_set") && !d["spread_by_netting_set"].is_none()) {
            for (const auto& kv : py::cast<py::dict>(d["spread_by_netting_set"]))
                cfg.spreadByNettingSet_.emplace(String_(py::cast<std::string>(kv.first)),
                                                ReadSpreadCurve(valDate, py::reinterpret_borrow<py::object>(kv.second)));
        }
        ReadOptEnum(d, "stopping_rule", &cfg.stoppingRule_);
        ReadOpt(d, "base_discount_is_collateral_curve", &cfg.baseDiscountIsCollateralCurve_);
        ReadOpt(d, "allow_double_count_override", &cfg.allowDoubleCountOverride_);
        return cfg;
    }

    MvaConfig_ ReadMvaConfig(const Date_& valDate, const py::dict& d) {
        MvaConfig_ cfg;
        cfg.enabled_ = true;
        ReadOpt(d, "enabled", &cfg.enabled_);
        cfg.imFundingSpread_ = SpreadCurve_::Flat(valDate, 0.0);
        ReadOptSpread(valDate, d, "im_funding_spread", &cfg.imFundingSpread_);
        ReadOptEnum(d, "stopping_rule", &cfg.stoppingRule_);
        ReadOptEnum(d, "mode", &cfg.mode_);
        ReadOpt(d, "im_scale_factor", &cfg.imScaleFactor_);
        ReadOpt(d, "use_pfe_for_static_scale", &cfg.usePfeForStaticScale_);
        ReadOpt(d, "static_im_floor", &cfg.staticImFloor_);
        ReadOpt(d, "initial_dv01", &cfg.initialDv01_);
        ReadOpt(d, "simm_risk_weight", &cfg.simmRiskWeight_);
        ReadOpt(d, "mpor_days", &cfg.mporDays_);
        ReadOptDoubleVec(d, "sensitivity_dv01_profile", &cfg.sensitivityDv01Profile_);
        return cfg;
    }

    KvaConfig_ ReadKvaConfig(const Date_& valDate, const py::dict& d) {
        KvaConfig_ cfg;
        cfg.enabled_ = true;
        ReadOpt(d, "enabled", &cfg.enabled_);
        cfg.hurdleRate_ = SpreadCurve_::Flat(valDate, 0.0);
        ReadOptSpread(valDate, d, "hurdle_rate", &cfg.hurdleRate_);
        ReadOptEnum(d, "stopping_rule", &cfg.stoppingRule_);
        ReadOptEnum(d, "mode", &cfg.mode_);
        ReadOpt(d, "capital_ratio", &cfg.capitalRatio_);
        ReadOpt(d, "alpha_multiplier", &cfg.alphaMultiplier_);
        ReadOpt(d, "rwa_weight", &cfg.rwaWeight_);
        ReadOptDoubleVec(d, "custom_capital_profile", &cfg.customCapitalProfile_);
        return cfg;
    }

    bool HasNonNone(const py::dict& d, const char* key) { return d.contains(key) && !d[key].is_none(); }

    FundingCapitalConfig_ ReadFundingCapitalConfig(const Date_& valDate, const py::dict& src) {
        FundingCapitalConfig_ fc;
        if (HasNonNone(src, "fva"))
            fc.fva_ = ReadFvaConfig(valDate, py::cast<py::dict>(src["fva"]));
        if (HasNonNone(src, "colva"))
            fc.colva_ = ReadColvaConfig(valDate, py::cast<py::dict>(src["colva"]));
        if (HasNonNone(src, "mva"))
            fc.mva_ = ReadMvaConfig(valDate, py::cast<py::dict>(src["mva"]));
        if (HasNonNone(src, "kva"))
            fc.kva_ = ReadKvaConfig(valDate, py::cast<py::dict>(src["kva"]));
        return fc;
    }

    MultiCcyGsrFxModel_ ReadMultiCcyModel(const py::dict& src) {
        MultiCcyGsrFxModel_ m;
        m.name_ = String_("multiccy");
        ReadOptString(src, "name", &m.name_);
        m.domesticModel_ = Handle_<ModelData_>{std::shared_ptr<const ModelData_>(py::cast<std::shared_ptr<ModelData_>>(src["domestic_model"]))};
        for (const auto& item : src["foreign_currencies"]) {
            const auto row = py::cast<py::dict>(item);
            ForeignCcySpec_ fc;
            fc.currency_ = String_(py::cast<std::string>(row["currency"]));
            fc.ratesModel_ = Handle_<ModelData_>{std::shared_ptr<const ModelData_>(py::cast<std::shared_ptr<ModelData_>>(row["rates_model"]))};
            fc.fxSpot_ = py::cast<double>(row["fx_spot"]);
            fc.fxVolKnotDates_ = ReadDates(row["fx_vol_knot_dates"]);
            fc.fxVolValues_ = ReadDoubleVector(row["fx_vol_values"]);
            ReadOptDoubleVec(row, "xccy_basis_log_df", &fc.xccyBasisLogDf_);
            m.foreignCurrencies_.push_back(std::move(fc));
        }
        if (src.contains("joint_correlation") && !src["joint_correlation"].is_none())
            m.jointCorrelation_ = py::cast<Matrix_<>>(src["joint_correlation"]);
        return m;
    }

    XccyResettingCouponSpec_ ReadResettingCoupon(const py::dict& row) {
        XccyResettingCouponSpec_ rc;
        rc.fxResetDate_ = py::cast<Date_>(row["fx_reset_date"]);
        rc.paymentDate_ = py::cast<Date_>(row["payment_date"]);
        rc.foreignNotionalScale_ = py::cast<double>(row["foreign_notional_scale"]);
        ReadOpt(row, "is_principal_exchange", &rc.isPrincipalExchange_);
        ReadOpt(row, "is_floating", &rc.isFloating_);
        ReadOpt(row, "fixing_date", &rc.fixingDate_);
        ReadOpt(row, "accrual_start", &rc.accrualStart_);
        ReadOpt(row, "accrual_end", &rc.accrualEnd_);
        ReadOpt(row, "fixed_rate_or_spread", &rc.fixedRateOrSpread_);
        ReadOpt(row, "rate_accrual", &rc.rateAccrual_);
        ReadOpt(row, "pay_accrual", &rc.payAccrual_);
        ReadOptString(row, "projection_tenor", &rc.projectionTenor_);
        ReadOptOptional(row, "historical_reset_fx", &rc.historicalResetFx_);
        ReadOptOptional(row, "historical_rate_fixing", &rc.historicalRateFixing_);
        return rc;
    }

    std::pair<String_, XvaTrade_> ReadCcyLegPair(const py::dict& row) {
        return {String_(py::cast<std::string>(row["currency"])), ReadTrade(py::cast<py::dict>(row["leg"]))};
    }

    FxForwardSpec_ ReadFxForwardSpec(const py::dict& row) {
        return {String_(py::cast<std::string>(row["foreign_currency"])), py::cast<Date_>(row["maturity_date"]),
                py::cast<double>(row["foreign_notional"]), py::cast<double>(row["domestic_notional"])};
    }

    MultiCcyXvaTrade_ ReadMultiCcyTrade(const py::dict& src) {
        MultiCcyXvaTrade_ tr;
        tr.tradeId_ = String_(py::cast<std::string>(src["trade_id"]));
        tr.nettingSetId_ = String_(py::cast<std::string>(src["netting_set_id"]));
        AppendDictList(src, "currency_legs", ReadCcyLegPair, &tr.currencyLegs_);
        AppendDictList(src, "fx_forwards", ReadFxForwardSpec, &tr.fxForwards_);
        ReadOptString(src, "resetting_foreign_currency", &tr.resettingForeignCurrency_);
        AppendDictList(src, "resetting_domestic_coupons", ReadResettingCoupon, &tr.resettingDomesticCoupons_);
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
    class XvaPortfolioBuilder_ {
        Vector_<XvaTrade_> trades_;

        static void ReadInt32Span(const py::buffer& buf, const int32_t** ptr, size_t* n) {
            const py::buffer_info info = buf.request();
            REQUIRE(info.ndim == 1 && info.itemsize == sizeof(int32_t), "XvaPortfolioBuilder: expected contiguous 1D int32 buffer");
            *ptr = static_cast<const int32_t*>(info.ptr);
            *n = static_cast<size_t>(info.shape[0]);
        }

        static void ReadDoubleSpan(const py::buffer& buf, const double** ptr, size_t* n) {
            const py::buffer_info info = buf.request();
            REQUIRE(info.ndim == 1 && info.itemsize == sizeof(double), "XvaPortfolioBuilder: expected contiguous 1D float64 buffer");
            *ptr = static_cast<const double*>(info.ptr);
            *n = static_cast<size_t>(info.shape[0]);
        }

    public:
        size_t AddTrade(const std::string& tradeId, const std::string& nettingSetId) {
            XvaTrade_ tr;
            tr.tradeId_ = String_(tradeId);
            tr.nettingSetId_ = String_(nettingSetId);
            trades_.push_back(std::move(tr));
            return trades_.size() - 1;
        }

        size_t AddVanillaSwap(const std::string& tradeId,
                              const std::string& nettingSetId,
                              const Date_& startDate,
                              int numPeriods,
                              int periodDays,
                              double notional,
                              double fixedRate,
                              bool payFixed) {
            REQUIRE(numPeriods > 0 && periodDays > 0, "XvaPortfolioBuilder: numPeriods and periodDays must be positive");
            XvaTrade_ tr;
            tr.tradeId_ = String_(tradeId);
            tr.nettingSetId_ = String_(nettingSetId);
            const double sgn = payFixed ? 1.0 : -1.0;
            const double acc = static_cast<double>(periodDays) / 365.0;
            for (int p = 0; p < numPeriods; ++p) {
                const Date_ s = startDate.AddDays(p * periodDays);
                const Date_ e = startDate.AddDays((p + 1) * periodDays);
                tr.fixedCoupons_.push_back({e, -sgn * notional * fixedRate * acc});
                tr.floatCoupons_.push_back({s, s, e, e, sgn * notional, acc, acc, 0.0, String_(), std::nullopt});
            }
            trades_.push_back(std::move(tr));
            return trades_.size() - 1;
        }

        void AddFixedCouponsColumnar(const Date_& baseDate,
                                     const py::buffer& tradeIndices,
                                     const py::buffer& payDayOffsets,
                                     const py::buffer& amounts) {
            const int32_t *tPtr = nullptr, *dPtr = nullptr;
            const double* aPtr = nullptr;
            size_t nT = 0, nD = 0, nA = 0;
            ReadInt32Span(tradeIndices, &tPtr, &nT);
            ReadInt32Span(payDayOffsets, &dPtr, &nD);
            ReadDoubleSpan(amounts, &aPtr, &nA);
            REQUIRE(nT == nD && nT == nA, "XvaPortfolioBuilder: fixed coupon column length mismatch");
            for (size_t i = 0; i < nT; ++i) {
                const size_t idx = static_cast<size_t>(tPtr[i]);
                REQUIRE(idx < trades_.size(), "XvaPortfolioBuilder: trade index out of range");
                trades_[idx].fixedCoupons_.push_back({baseDate.AddDays(dPtr[i]), aPtr[i]});
            }
        }

        void AddFloatCouponsColumnar(const Date_& baseDate,
                                     const py::buffer& tradeIndices,
                                     const py::buffer& fixDayOffsets,
                                     const py::buffer& startDayOffsets,
                                     const py::buffer& endDayOffsets,
                                     const py::buffer& payDayOffsets,
                                     const py::buffer& notionals,
                                     const py::buffer& rateAccruals,
                                     const py::buffer& payAccruals,
                                     const py::buffer& spreads) {
            const int32_t *tPtr = nullptr, *fPtr = nullptr, *sPtr = nullptr, *ePtr = nullptr, *pPtr = nullptr;
            const double *nPtr = nullptr, *raPtr = nullptr, *paPtr = nullptr, *spPtr = nullptr;
            size_t sizes[9] = {};
            ReadInt32Span(tradeIndices, &tPtr, &sizes[0]);
            ReadInt32Span(fixDayOffsets, &fPtr, &sizes[1]);
            ReadInt32Span(startDayOffsets, &sPtr, &sizes[2]);
            ReadInt32Span(endDayOffsets, &ePtr, &sizes[3]);
            ReadInt32Span(payDayOffsets, &pPtr, &sizes[4]);
            ReadDoubleSpan(notionals, &nPtr, &sizes[5]);
            ReadDoubleSpan(rateAccruals, &raPtr, &sizes[6]);
            ReadDoubleSpan(payAccruals, &paPtr, &sizes[7]);
            ReadDoubleSpan(spreads, &spPtr, &sizes[8]);
            const size_t nT = sizes[0];
            for (size_t k = 1; k < 9; ++k)
                REQUIRE(sizes[k] == nT, "XvaPortfolioBuilder: float coupon column length mismatch");
            for (size_t i = 0; i < nT; ++i) {
                const size_t idx = static_cast<size_t>(tPtr[i]);
                REQUIRE(idx < trades_.size(), "XvaPortfolioBuilder: trade index out of range");
                trades_[idx].floatCoupons_.push_back({baseDate.AddDays(fPtr[i]), baseDate.AddDays(sPtr[i]), baseDate.AddDays(ePtr[i]),
                                                      baseDate.AddDays(pPtr[i]), nPtr[i], raPtr[i], paPtr[i], spPtr[i], String_(), std::nullopt});
            }
        }

        size_t Size() const { return trades_.size(); }
        void Clear() { trades_.clear(); }
        const Vector_<XvaTrade_>& Trades() const { return trades_; }
    };

    Vector_<XvaTrade_> ReadTradesFromObj(const py::object& obj) {
        if (py::isinstance<XvaPortfolioBuilder_>(obj))
            return py::cast<const XvaPortfolioBuilder_&>(obj).Trades();
        Vector_<XvaTrade_> out;
        for (const auto& item : py::cast<py::iterable>(obj))
            out.push_back(ReadTrade(py::cast<py::dict>(item)));
        return out;
    }

    XvaMarketRiskSettings_ ReadMarketRiskSettings(const Date_& valDate, const py::object& riskSettings) {
        XvaMarketRiskSettings_ settings;
        if (riskSettings.is_none())
            return settings;
        const auto rs = py::cast<py::dict>(riskSettings);
        ReadOpt(rs, "smooth_epsilon", &settings.smoothEpsilon_);
        ReadOpt(rs, "csa_smooth_epsilon", &settings.csaSmoothEpsilon_);
        ReadOpt(rs, "verify_with_finite_diff", &settings.verifyWithFiniteDiff_);
        ReadOpt(rs, "fd_bump", &settings.fdBump_);
        ReadOpt(rs, "max_fd_checks", &settings.maxFdChecks_);
        ReadOpt(rs, "max_obs_per_segment", &settings.maxObsPerSegment_);
        if (HasNonNone(rs, "funding_capital"))
            settings.fundingCapital_ = ReadFundingCapitalConfig(valDate, py::cast<py::dict>(rs["funding_capital"]));
        if (HasNonNone(rs, "wwr_coupling")) {
            const auto wd = py::cast<py::dict>(rs["wwr_coupling"]);
            FactorWwrSpec_ w;
            ReadOptDoubleVec(wd, "counterparty_beta", &w.counterpartyBeta_);
            ReadOptDoubleVec(wd, "own_beta", &w.ownBeta_);
            settings.wwrCoupling_ = std::move(w);
        }
        return settings;
    }

    XvaSecondOrderRiskSettings_ ReadSecondOrderSettings(const py::object& obj) {
        XvaSecondOrderRiskSettings_ s;
        if (obj.is_none())
            return s;
        const auto d = py::cast<py::dict>(obj);
        ReadOpt(d, "smooth_epsilon", &s.smoothEpsilon_);
        ReadOpt(d, "csa_smooth_epsilon", &s.csaSmoothEpsilon_);
        ReadOpt(d, "compute_dva", &s.computeDva_);
        ReadOpt(d, "verify_with_finite_diff", &s.verifyWithFiniteDiff_);
        ReadOpt(d, "fd_bump", &s.fdBump_);
        ReadOpt(d, "max_fd_checks", &s.maxFdChecks_);
        if (HasNonNone(d, "tangent_parameter_indices")) {
            for (const auto& item : py::cast<py::iterable>(d["tangent_parameter_indices"]))
                s.tangentParameterIndices_.push_back(py::cast<size_t>(item));
        }
        return s;
    }

    py::dict SecondOrderRiskDict(const XvaSecondOrderRiskResult_& res) {
        py::dict out;
        out["value"] = res.value_;
        out["all_parameter_labels"] = StringList(res.allParameterLabels_);
        out["first_order_sensitivities"] =
            XvaBuffer_(res.firstOrderSensitivities_, {static_cast<py::ssize_t>(res.firstOrderSensitivities_.size())});
        py::list tIdx;
        for (const size_t i : res.tangentParameterIndices_)
            tIdx.append(i);
        out["tangent_parameter_indices"] = std::move(tIdx);
        out["tangent_parameter_labels"] = StringList(res.tangentParameterLabels_);
        Vector_<> flat(static_cast<size_t>(res.crossGamma_.Rows() * res.crossGamma_.Cols()));
        for (int r = 0; r < res.crossGamma_.Rows(); ++r)
            for (int c = 0; c < res.crossGamma_.Cols(); ++c)
                flat[static_cast<size_t>(r * res.crossGamma_.Cols() + c)] = res.crossGamma_(r, c);
        out["cross_gamma"] =
            XvaBuffer_(flat, {static_cast<py::ssize_t>(res.crossGamma_.Rows()), static_cast<py::ssize_t>(res.crossGamma_.Cols())});
        out["max_fd_abs_error"] = res.maxFdAbsError_;
        out["max_fd_rel_error"] = res.maxFdRelError_;
        out["aad_diagnostics"] = AadDiagnosticsDict(res.aadDiagnostics_);
        return out;
    }

    py::dict FullProfileRiskDict(const FullXvaProfileRiskResult_& res) {
        py::dict out;
        out["cva"] = res.cva_;
        out["dva"] = res.dva_;
        out["fca"] = res.fca_;
        out["fba"] = res.fba_;
        out["fva"] = res.fva_;
        out["colva"] = res.colva_;
        out["mva"] = res.mva_;
        out["kva"] = res.kva_;
        out["total_xva_value_impact"] = res.totalXvaValueImpact_;
        out["parameter_labels"] = StringList(res.parameterLabels_);
        out["total_xva_sensitivities"] = XvaBuffer_(res.totalXvaSensitivities_, {static_cast<py::ssize_t>(res.totalXvaSensitivities_.size())});
        out["cva_sensitivities"] = XvaBuffer_(res.cvaSensitivities_, {static_cast<py::ssize_t>(res.cvaSensitivities_.size())});
        out["dva_sensitivities"] = XvaBuffer_(res.dvaSensitivities_, {static_cast<py::ssize_t>(res.dvaSensitivities_.size())});
        out["fva_sensitivities"] = XvaBuffer_(res.fvaSensitivities_, {static_cast<py::ssize_t>(res.fvaSensitivities_.size())});
        out["colva_sensitivities"] = XvaBuffer_(res.colvaSensitivities_, {static_cast<py::ssize_t>(res.colvaSensitivities_.size())});
        out["mva_sensitivities"] = XvaBuffer_(res.mvaSensitivities_, {static_cast<py::ssize_t>(res.mvaSensitivities_.size())});
        out["kva_sensitivities"] = XvaBuffer_(res.kvaSensitivities_, {static_cast<py::ssize_t>(res.kvaSensitivities_.size())});
        out["total_counterparty_cs01"] = XvaBuffer_(res.totalCounterpartyCs01_, {static_cast<py::ssize_t>(res.totalCounterpartyCs01_.size())});
        out["total_own_cs01"] = XvaBuffer_(res.totalOwnCs01_, {static_cast<py::ssize_t>(res.totalOwnCs01_.size())});
        out["aad_diagnostics"] = AadDiagnosticsDict(res.aadDiagnostics_);
        return out;
    }

    py::dict AllocationResultDict(const PortfolioTradeAllocationResult_& res) {
        py::dict out;
        out["method"] = res.method_ == XvaAllocationMethod_::Euler ? "Euler" : "AumannShapley";
        out["total_cva"] = res.totalCva_;
        out["total_dva"] = res.totalDva_;
        py::list nsList;
        for (const auto& ns : res.nettingSets_) {
            py::dict d;
            d["netting_set_id"] = std::string(ns.nettingSetId_.c_str());
            d["trade_ids"] = StringList(ns.tradeIds_);
            d["netting_set_cva"] = ns.nettingSetCva_;
            d["netting_set_dva"] = ns.nettingSetDva_;
            d["baseline_collateral_cva"] = ns.baselineCollateralCva_;
            d["baseline_collateral_dva"] = ns.baselineCollateralDva_;
            d["trade_cva_allocation"] = XvaBuffer_(ns.tradeCvaAllocation_, {static_cast<py::ssize_t>(ns.tradeCvaAllocation_.size())});
            d["trade_dva_allocation"] = XvaBuffer_(ns.tradeDvaAllocation_, {static_cast<py::ssize_t>(ns.tradeDvaAllocation_.size())});
            d["residual_cva"] = ns.residualCva_;
            d["residual_dva"] = ns.residualDva_;
            nsList.append(std::move(d));
        }
        out["netting_sets"] = std::move(nsList);
        return out;
    }

    Vector_<ParRateQuoteInstrument_> ReadParRateInstruments(const py::iterable& items) {
        Vector_<ParRateQuoteInstrument_> out;
        for (const auto& item : items) {
            const auto d = py::cast<py::dict>(item);
            ParRateQuoteInstrument_ inst;
            inst.instrumentId_ = String_(py::cast<std::string>(d["instrument_id"]));
            if (HasNonNone(d, "start_date"))
                inst.startDate_ = py::cast<Date_>(d["start_date"]);
            inst.maturityDate_ = py::cast<Date_>(d["maturity_date"]);
            if (HasNonNone(d, "payment_dates"))
                inst.paymentDates_ = ReadDates(d["payment_dates"]);
            ReadOptDoubleVec(d, "accruals", &inst.accruals_);
            ReadOpt(d, "is_swap", &inst.isSwap_);
            ReadOptString(d, "projection_tenor", &inst.projectionTenor_);
            out.push_back(std::move(inst));
        }
        return out;
    }

    py::dict PyEvaluateGsrPortfolioXva(const std::shared_ptr<ModelData_>& model, const py::object& trades, const py::dict& config) {
        const auto tradeList = ReadTradesFromObj(trades);
        const auto cfg = ReadConfig(config);
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        PortfolioXvaResult_ result;
        {
            py::gil_scoped_release release;
            result = EvaluateGsrPortfolioXva(handle, tradeList, cfg);
        }
        return ResultDict(result);
    }

    py::dict PyEvaluateIncrementalGsrPortfolioXva(const std::shared_ptr<ModelData_>& model,
                                                  const py::object& baseTrades,
                                                  const py::object& incrementalTrades,
                                                  const py::dict& config) {
        const auto baseList = ReadTradesFromObj(baseTrades);
        const auto incrList = ReadTradesFromObj(incrementalTrades);
        const auto cfg = ReadConfig(config);
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        IncrementalXvaResult_ result;
        {
            py::gil_scoped_release release;
            result = EvaluateIncrementalGsrPortfolioXva(handle, baseList, incrList, cfg);
        }
        return IncrementalResultDict(result);
    }

    py::dict PyComputeCreditCurveRisk(const py::dict& baseResult,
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
    }

    py::dict PyComputeFullXvaProfileRisk(const py::dict& baseResult,
                                         const py::dict& config,
                                         const py::dict& fcConfig,
                                         const py::object& counterpartyCds,
                                         const py::object& ownCds) {
        const auto cfg = ReadConfig(config);
        const auto fc = ReadFundingCapitalConfig(cfg.clockGrid_.valuationDate_, fcConfig);
        PortfolioXvaResult_ base;
        base.signConvention_ = cfg.signConvention_;
        base.observationDates_ = ReadDates(baseResult["observation_dates"]);
        base.portfolioEe_ = ReadDoubleVector(baseResult["portfolio_ee"]);
        base.portfolioEne_ = ReadDoubleVector(baseResult["portfolio_ene"]);
        base.portfolioDiscountedEe_ = ReadDoubleVector(baseResult["portfolio_discounted_ee"]);
        base.portfolioDiscountedEne_ = ReadDoubleVector(baseResult["portfolio_discounted_ene"]);
        base.portfolioPfe_ = ReadDoubleVector(baseResult["portfolio_pfe"]);
        ReadOptDoubleVec(baseResult, "mean_discount_factors", &base.meanDiscountFactors_);
        base.totalCva_ = py::cast<double>(baseResult["total_cva"]);
        base.totalDva_ = py::cast<double>(baseResult["total_dva"]);
        if (baseResult.contains("netting_sets")) {
            for (const auto& item : baseResult["netting_sets"]) {
                const auto nsDict = py::cast<py::dict>(item);
                NettingSetResult_ ns;
                ns.nettingSetId_ = String_(py::cast<std::string>(nsDict["netting_set_id"]));
                ns.hasCsa_ = py::cast<bool>(nsDict["has_csa"]);
                ReadOptDoubleVec(nsDict, "discounted_expected_collateral_balance", &ns.discountedExpectedCollateralBalance_);
                base.nettingSets_.push_back(std::move(ns));
            }
        }
        std::optional<CdsQuoteRiskContext_> cCds, oCds;
        if (!counterpartyCds.is_none())
            cCds = ReadCdsQuoteContext(cfg.clockGrid_.valuationDate_, py::cast<py::dict>(counterpartyCds));
        if (!ownCds.is_none())
            oCds = ReadCdsQuoteContext(cfg.clockGrid_.valuationDate_, py::cast<py::dict>(ownCds));
        FullXvaProfileRiskResult_ result;
        {
            py::gil_scoped_release release;
            result = ComputeFullXvaProfileRisk(base, cfg, fc, cCds, oCds);
        }
        return FullProfileRiskDict(result);
    }

    py::dict PyEvaluateGsrPortfolioXvaMarketRisk(const std::shared_ptr<ModelData_>& model,
                                                 const py::object& trades,
                                                 const py::dict& config,
                                                 const py::object& riskSettings) {
        const auto tradeList = ReadTradesFromObj(trades);
        const auto cfg = ReadConfig(config);
        const auto settings = ReadMarketRiskSettings(cfg.clockGrid_.valuationDate_, riskSettings);
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        XvaMarketRiskResult_ result;
        {
            py::gil_scoped_release release;
            result = EvaluateGsrPortfolioXvaMarketRisk(handle, tradeList, cfg, settings);
        }
        return MarketRiskDict(result);
    }

    py::dict PyEvaluateMultiCcyPortfolioXvaMarketRisk(const py::dict& multiCcyModel,
                                                      const py::iterable& trades,
                                                      const py::dict& config,
                                                      const py::object& riskSettings) {
        const auto mdl = ReadMultiCcyModel(multiCcyModel);
        Vector_<MultiCcyXvaTrade_> tradeList;
        for (const auto& item : trades)
            tradeList.push_back(ReadMultiCcyTrade(py::cast<py::dict>(item)));
        const auto cfg = ReadConfig(config);
        const auto settings = ReadMarketRiskSettings(cfg.clockGrid_.valuationDate_, riskSettings);
        XvaMarketRiskResult_ result;
        {
            py::gil_scoped_release release;
            result = EvaluateMultiCcyPortfolioXvaMarketRisk(mdl, tradeList, cfg, settings);
        }
        return MarketRiskDict(result);
    }

    py::dict PyEvaluatePortfolioWithBermudansMarketRisk(const std::shared_ptr<ModelData_>& model,
                                                        const py::object& linearTrades,
                                                        const py::iterable& bermudans,
                                                        const py::dict& config,
                                                        const py::object& riskSettings) {
        const auto linearList = ReadTradesFromObj(linearTrades);
        Vector_<BermudanSwaptionSpec_> bermList;
        for (const auto& item : bermudans)
            bermList.push_back(ReadBermudan(py::cast<py::dict>(item)));
        const auto cfg = ReadConfig(config);
        const auto settings = ReadMarketRiskSettings(cfg.clockGrid_.valuationDate_, riskSettings);
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        XvaMarketRiskResult_ result;
        {
            py::gil_scoped_release release;
            result = EvaluatePortfolioWithBermudansMarketRisk(handle, linearList, bermList, cfg, settings);
        }
        return MarketRiskDict(result);
    }

    py::dict PyEvaluateGsrPortfolioXvaSecondOrderRisk(const std::shared_ptr<ModelData_>& model,
                                                      const py::object& trades,
                                                      const py::dict& config,
                                                      const py::object& settings) {
        const auto tradeList = ReadTradesFromObj(trades);
        const auto cfg = ReadConfig(config);
        const auto so = ReadSecondOrderSettings(settings);
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        XvaSecondOrderRiskResult_ result;
        {
            py::gil_scoped_release release;
            result = EvaluateGsrPortfolioXvaSecondOrderRisk(handle, tradeList, cfg, so);
        }
        return SecondOrderRiskDict(result);
    }

    py::dict PyEvaluateMultiCcyPortfolioXvaSecondOrderRisk(const py::dict& multiCcyModel,
                                                           const py::iterable& trades,
                                                           const py::dict& config,
                                                           const py::object& settings) {
        const auto mdl = ReadMultiCcyModel(multiCcyModel);
        Vector_<MultiCcyXvaTrade_> tradeList;
        for (const auto& item : trades)
            tradeList.push_back(ReadMultiCcyTrade(py::cast<py::dict>(item)));
        const auto cfg = ReadConfig(config);
        const auto so = ReadSecondOrderSettings(settings);
        XvaSecondOrderRiskResult_ result;
        {
            py::gil_scoped_release release;
            result = EvaluateMultiCcyPortfolioXvaSecondOrderRisk(mdl, tradeList, cfg, so);
        }
        return SecondOrderRiskDict(result);
    }

    std::shared_ptr<NettingSetSnapshot_> PyBuildGsrNettingSetSnapshot(const std::shared_ptr<ModelData_>& model,
                                                                      const py::object& baseTrades,
                                                                      const py::dict& config,
                                                                      const py::object& extraSimDates) {
        const auto tradeList = ReadTradesFromObj(baseTrades);
        const auto cfg = ReadConfig(config);
        Vector_<Date_> extra;
        if (!extraSimDates.is_none())
            extra = ReadDates(py::cast<py::iterable>(extraSimDates));
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        NettingSetSnapshot_ snap;
        {
            py::gil_scoped_release release;
            snap = BuildGsrNettingSetSnapshot(handle, tradeList, cfg, extra);
        }
        return std::make_shared<NettingSetSnapshot_>(std::move(snap));
    }

    py::dict PyEvaluateFastIncrementalFromSnapshot(const std::shared_ptr<NettingSetSnapshot_>& snapshot, const py::object& candidateTrades) {
        REQUIRE(bool(snapshot), "InvalidSnapshotIncremental: null snapshot");
        const auto candList = ReadTradesFromObj(candidateTrades);
        IncrementalXvaResult_ result;
        {
            py::gil_scoped_release release;
            result = EvaluateFastIncrementalFromSnapshot(*snapshot, candList);
        }
        return IncrementalResultDict(result);
    }

    py::dict PyComputeXvaTradeAllocation(const std::shared_ptr<ModelData_>& model,
                                         const py::object& trades,
                                         const py::dict& config,
                                         const py::object& settings) {
        const auto tradeList = ReadTradesFromObj(trades);
        const auto cfg = ReadConfig(config);
        XvaTradeAllocationSettings_ as;
        if (!settings.is_none()) {
            const auto d = py::cast<py::dict>(settings);
            if (HasNonNone(d, "method")) {
                if (py::isinstance<XvaAllocationMethod_>(d["method"]))
                    as.method_ = py::cast<XvaAllocationMethod_>(d["method"]);
                else {
                    const std::string m = py::cast<std::string>(d["method"]);
                    as.method_ = (m == "Euler" || m == "euler") ? XvaAllocationMethod_::Euler : XvaAllocationMethod_::AumannShapley;
                }
            }
            ReadOpt(d, "quadrature_order", &as.quadratureOrder_);
            ReadOpt(d, "csa_smooth_epsilon", &as.csaSmoothEpsilon_);
            ReadOpt(d, "exact_efficiency_reconciliation", &as.exactEfficiencyReconciliation_);
        }
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        PortfolioTradeAllocationResult_ result;
        {
            py::gil_scoped_release release;
            result = ComputeXvaTradeAllocation(handle, tradeList, cfg, as);
        }
        return AllocationResultDict(result);
    }

    const GSRCurveData_& ExtractGsrCurveForJacobian(const std::shared_ptr<ModelData_>& model) {
        if (const auto* g1 = dynamic_cast<const GSRModelData_*>(model.get())) {
            if (g1->curve_)
                return *g1->curve_;
        } else if (const auto* gm = dynamic_cast<const MultiFactorGSRModelData_*>(model.get())) {
            if (gm->curve_)
                return *gm->curve_;
        }
        THROW("InvalidParCurveJacobian: requires GSRModelData_ or MultiFactorGSRModelData_");
    }

    py::dict PyBootstrapParSwapCurveJacobian(const std::shared_ptr<ModelData_>& model, const py::iterable& instruments) {
        const auto insts = ReadParRateInstruments(instruments);
        const GSRCurveData_& curve = ExtractGsrCurveForJacobian(model);
        ParCurveJacobianResult_ jac;
        {
            py::gil_scoped_release release;
            jac = BootstrapParSwapCurveJacobian(curve, insts);
        }
        py::dict out;
        out["instrument_ids"] = StringList(jac.instrumentIds_);
        out["par_rates"] = XvaBuffer_(jac.parRates_, {static_cast<py::ssize_t>(jac.parRates_.size())});
        out["invertible"] = jac.invertible_;
        auto matBuf = [](const Matrix_<>& m) {
            Vector_<> flat(static_cast<size_t>(m.Rows() * m.Cols()));
            for (int r = 0; r < m.Rows(); ++r)
                for (int c = 0; c < m.Cols(); ++c)
                    flat[static_cast<size_t>(r * m.Cols() + c)] = m(r, c);
            return XvaBuffer_(flat, {static_cast<py::ssize_t>(m.Rows()), static_cast<py::ssize_t>(m.Cols())});
        };
        out["d_par_rate_d_log_df"] = matBuf(jac.dParRateDLogDf_);
        out["d_log_df_d_par_rate"] = matBuf(jac.dLogDfDParRate_);
        out["aad_diagnostics"] = AadDiagnosticsDict(jac.aadDiagnostics_);
        return out;
    }

    py::dict PyBootstrapCdsHazardJacobian(const Date_& valDate, const py::dict& cdsCtxDict) {
        const auto ctx = ReadCdsQuoteContext(valDate, cdsCtxDict);
        CdsHazardJacobian_ jac;
        {
            py::gil_scoped_release release;
            jac = BootstrapCdsHazardJacobian(ctx.schedule_, ctx.quotes_, *ctx.discount_);
        }
        Vector_<Date_> dates;
        Vector_<> hazVals;
        for (const auto& hp : jac.hazards_) {
            dates.push_back(hp.through_);
            hazVals.push_back(hp.hazard_);
        }
        py::dict out;
        out["pillar_dates"] = DateList(dates);
        out["hazards"] = XvaBuffer_(hazVals, {static_cast<py::ssize_t>(hazVals.size())});
        out["used_compiled_jit"] = jac.usedCompiledJit_;
        Vector_<> flat(static_cast<size_t>(jac.dHazardDSpread_.Rows() * jac.dHazardDSpread_.Cols()));
        for (int r = 0; r < jac.dHazardDSpread_.Rows(); ++r)
            for (int c = 0; c < jac.dHazardDSpread_.Cols(); ++c)
                flat[static_cast<size_t>(r * jac.dHazardDSpread_.Cols() + c)] = jac.dHazardDSpread_(r, c);
        out["d_hazard_d_spread"] = XvaBuffer_(
            flat, {static_cast<py::ssize_t>(jac.dHazardDSpread_.Rows()), static_cast<py::ssize_t>(jac.dHazardDSpread_.Cols())});
        return out;
    }

    py::dict PyAggregatePrecomputedExposures(const py::dict& exposureChunk, const py::dict& config) {
        const auto cfg = ReadConfig(config);
        TradeExposureChunk_ chunk;
        chunk.observationDates_ = ReadDates(exposureChunk["observation_dates"]);
        for (const auto& s : py::cast<py::iterable>(exposureChunk["trade_ids"]))
            chunk.tradeIds_.push_back(String_(py::cast<std::string>(s)));
        for (const auto& s : py::cast<py::iterable>(exposureChunk["netting_set_ids"]))
            chunk.nettingSetIds_.push_back(String_(py::cast<std::string>(s)));
        chunk.mtm_ = ReadDoubleVector(exposureChunk["mtm"]);
        chunk.discountFactors_ = ReadDoubleVector(exposureChunk["discount_factors"]);
        chunk.identity_.modelDigest_ = String_("precomputed");
        chunk.identity_.numeraireCcy_ = String_("EUR");
        chunk.identity_.simGrid_ = chunk.observationDates_;
        chunk.identity_.rngSignature_ = String_("precomputed");
        chunk.identity_.pathCount_ = chunk.NumPaths();
        chunk.identity_.boundary_ = cfg.paymentBoundary_;
        PortfolioXvaResult_ res;
        {
            py::gil_scoped_release release;
            res = AggregatePrecomputedExposures(chunk, cfg);
        }
        return ResultDict(res);
    }

    py::dict PyEvaluateBermudanSwaptionExposure(const std::shared_ptr<ModelData_>& model, const py::dict& bermudan, const py::dict& config) {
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
    }

    py::dict PyEvaluateGsrPortfolioWithBermudansXva(const std::shared_ptr<ModelData_>& model,
                                                    const py::object& linearTrades,
                                                    const py::iterable& bermudans,
                                                    const py::dict& config) {
        const auto linearList = ReadTradesFromObj(linearTrades);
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
    }

    py::dict PyEvaluateMultiCcyPortfolioXva(const py::dict& multiCcyModel, const py::iterable& trades, const py::dict& config) {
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
    }

    PortfolioXvaResult_ ReadCreditResultForFunding(const py::dict& creditResult, const XvaEvaluationConfig_& cfg) {
        PortfolioXvaResult_ res;
        res.signConvention_ = cfg.signConvention_;
        res.observationDates_ = ReadDates(creditResult["observation_dates"]);
        res.portfolioEe_ = ReadDoubleVector(creditResult["portfolio_ee"]);
        res.portfolioEne_ = ReadDoubleVector(creditResult["portfolio_ene"]);
        res.portfolioDiscountedEe_ = ReadDoubleVector(creditResult["portfolio_discounted_ee"]);
        res.portfolioDiscountedEne_ = ReadDoubleVector(creditResult["portfolio_discounted_ene"]);
        res.portfolioPfe_ = ReadDoubleVector(creditResult["portfolio_pfe"]);
        ReadOptDoubleVec(creditResult, "mean_discount_factors", &res.meanDiscountFactors_);
        res.totalCva_ = py::cast<double>(creditResult["total_cva"]);
        res.totalDva_ = py::cast<double>(creditResult["total_dva"]);
        if (creditResult.contains("netting_sets")) {
            for (const auto& item : creditResult["netting_sets"]) {
                const auto nsDict = py::cast<py::dict>(item);
                NettingSetResult_ ns;
                ns.nettingSetId_ = String_(py::cast<std::string>(nsDict["netting_set_id"]));
                ns.hasCsa_ = py::cast<bool>(nsDict["has_csa"]);
                ReadOptDoubleVec(nsDict, "discounted_expected_collateral_balance", &ns.discountedExpectedCollateralBalance_);
                res.nettingSets_.push_back(std::move(ns));
            }
        }
        return res;
    }

    py::dict PyEvaluateFundingAndCapitalXva(const py::dict& creditResult,
                                            const py::dict& creditConfig,
                                            const py::dict& fcConfig,
                                            double baseRiskFreePv) {
        const auto cfg = ReadConfig(creditConfig);
        const auto fc = ReadFundingCapitalConfig(cfg.clockGrid_.valuationDate_, fcConfig);
        const auto res = ReadCreditResultForFunding(creditResult, cfg);
        FullXvaSummary_ summary;
        {
            py::gil_scoped_release release;
            summary = EvaluateFundingAndCapitalXva(res, cfg, fc, baseRiskFreePv);
        }
        return FullXvaSummaryDict(summary);
    }

    void BindXvaEnums(py::module_& m) {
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
    }

    // -------------------- Phase 7 Python Bindings --------------------

    EquityVolModel_ ParsePyEquityVolModel(const std::string& s) {
        if (s == "BlackScholes" || s == "bs")
            return EquityVolModel_::BlackScholes;
        if (s == "DupireLocalVol" || s == "dupire")
            return EquityVolModel_::DupireLocalVol;
        if (s == "Cev" || s == "cev")
            return EquityVolModel_::Cev;
        THROW("InvalidCrossAssetEquity: unknown vol_model '" + String_(s) + "'");
    }

    EquityComponentSpec_ ReadPyEquityComponent(const py::dict& d) {
        EquityComponentSpec_ sp;
        sp.equityId_ = String_(py::cast<std::string>(d["equity_id"]));
        sp.currency_ = String_(py::cast<std::string>(d["currency"]));
        ReadOpt(d, "spot", &sp.spot_);
        ReadOpt(d, "dividend_yield", &sp.dividendYield_);
        if (d.contains("vol_model"))
            sp.volModel_ = ParsePyEquityVolModel(py::cast<std::string>(d["vol_model"]));
        if (d.contains("vol_knot_dates"))
            sp.volKnotDates_ = ReadDates(d["vol_knot_dates"]);
        ReadOptDoubleVec(d, "vol_values", &sp.volValues_);
        if (d.contains("local_vol_surface") && !d["local_vol_surface"].is_none())
            sp.localVolSurface_ = Handle_<LocalVolSurfaceData_>(py::cast<std::shared_ptr<LocalVolSurfaceData_>>(d["local_vol_surface"]));
        ReadOpt(d, "cev_beta", &sp.cevBeta_);
        ReadOpt(d, "min_local_vol", &sp.minLocalVol_);
        ReadOpt(d, "max_local_vol", &sp.maxLocalVol_);
        return sp;
    }

    InflationComponentSpec_ ReadPyInflationComponent(const py::dict& d) {
        InflationComponentSpec_ sp;
        sp.indexId_ = String_(py::cast<std::string>(d["index_id"]));
        sp.currency_ = String_(py::cast<std::string>(d["currency"]));
        ReadOpt(d, "initial_index", &sp.initialIndex_);
        sp.realRatesModel_ = Handle_<ModelData_>(py::cast<std::shared_ptr<ModelData_>>(d["real_rates_model"]));
        sp.cpiVolKnotDates_ = ReadDates(d["cpi_vol_knot_dates"]);
        sp.cpiVolValues_ = ReadDoubleVector(d["cpi_vol_values"]);
        return sp;
    }

    CrossAssetHybridModel_ ReadPyCrossAssetModel(const py::dict& src) {
        CrossAssetHybridModel_ m;
        ReadOptString(src, "name", &m.name_);
        m.ratesFx_ = ReadMultiCcyModel(py::cast<py::dict>(src["rates_fx"]));
        if (src.contains("equities"))
            for (const auto& item : py::cast<py::iterable>(src["equities"]))
                m.equities_.push_back(ReadPyEquityComponent(py::cast<py::dict>(item)));
        if (src.contains("inflations"))
            for (const auto& item : py::cast<py::iterable>(src["inflations"]))
                m.inflations_.push_back(ReadPyInflationComponent(py::cast<py::dict>(item)));
        if (src.contains("joint_correlation") && !src["joint_correlation"].is_none())
            m.jointCorrelation_ = py::cast<Matrix_<>>(src["joint_correlation"]);
        ReadOpt(src, "max_step_days", &m.maxStepDays_);
        return m;
    }

    CapFloorCouponSpec_ ReadPyCapFloor(const py::dict& d) {
        CapFloorCouponSpec_ c;
        c.currency_ = String_(py::cast<std::string>(d["currency"]));
        c.fixingDate_ = py::cast<Date_>(d["fixing_date"]);
        c.accrualStart_ = py::cast<Date_>(d["accrual_start"]);
        c.accrualEnd_ = py::cast<Date_>(d["accrual_end"]);
        c.paymentDate_ = py::cast<Date_>(d["payment_date"]);
        c.notional_ = py::cast<double>(d["notional"]);
        c.strike_ = py::cast<double>(d["strike"]);
        ReadOpt(d, "rate_accrual", &c.rateAccrual_);
        ReadOpt(d, "pay_accrual", &c.payAccrual_);
        ReadOpt(d, "is_cap", &c.isCap_);
        ReadOpt(d, "is_long", &c.isLong_);
        ReadOptString(d, "projection_tenor", &c.projectionTenor_);
        ReadOptOptional(d, "historical_fixing", &c.historicalFixing_);
        return c;
    }

    EuropeanSwaptionSpec_ ReadPyEuroSwaption(const py::dict& d) {
        EuropeanSwaptionSpec_ s;
        s.currency_ = String_(py::cast<std::string>(d["currency"]));
        s.expiryDate_ = py::cast<Date_>(d["expiry_date"]);
        s.fixedPayDates_ = ReadDates(d["fixed_pay_dates"]);
        s.fixedAccruals_ = ReadDoubleVector(d["fixed_accruals"]);
        s.floatFixDates_ = ReadDates(d["float_fix_dates"]);
        s.floatStartDates_ = ReadDates(d["float_start_dates"]);
        s.floatEndDates_ = ReadDates(d["float_end_dates"]);
        s.floatPayDates_ = ReadDates(d["float_pay_dates"]);
        s.floatAccruals_ = ReadDoubleVector(d["float_accruals"]);
        s.notional_ = py::cast<double>(d["notional"]);
        s.strike_ = py::cast<double>(d["strike"]);
        ReadOpt(d, "is_payer", &s.isPayer_);
        ReadOpt(d, "is_long", &s.isLong_);
        ReadOpt(d, "physical_settlement", &s.physicalSettlement_);
        ReadOptString(d, "projection_tenor", &s.projectionTenor_);
        return s;
    }

    InflationSwapSpec_ ReadPyInflationSwap(const py::dict& d) {
        InflationSwapSpec_ s;
        s.indexId_ = String_(py::cast<std::string>(d["index_id"]));
        ReadOpt(d, "is_year_on_year", &s.isYearOnYear_);
        s.notional_ = py::cast<double>(d["notional"]);
        s.fixedRate_ = py::cast<double>(d["fixed_rate"]);
        ReadOpt(d, "base_index", &s.baseIndex_);
        ReadOpt(d, "zcis_tenor_years", &s.zcisTenorYears_);
        if (d.contains("maturity_date"))
            s.maturityDate_ = py::cast<Date_>(d["maturity_date"]);
        if (d.contains("period_start_dates"))
            s.periodStartDates_ = ReadDates(d["period_start_dates"]);
        if (d.contains("period_end_dates"))
            s.periodEndDates_ = ReadDates(d["period_end_dates"]);
        if (d.contains("period_pay_dates"))
            s.periodPayDates_ = ReadDates(d["period_pay_dates"]);
        ReadOptDoubleVec(d, "period_accruals", &s.periodAccruals_);
        ReadOpt(d, "receive_inflation", &s.receiveInflation_);
        return s;
    }

    FxOptionSpec_ ReadPyFxOption(const py::dict& d) {
        FxOptionSpec_ o;
        o.foreignCurrency_ = String_(py::cast<std::string>(d["foreign_currency"]));
        o.expiryDate_ = py::cast<Date_>(d["expiry_date"]);
        o.paymentDate_ = py::cast<Date_>(d["payment_date"]);
        o.foreignNotional_ = py::cast<double>(d["foreign_notional"]);
        o.strike_ = py::cast<double>(d["strike"]);
        ReadOpt(d, "is_call", &o.isCall_);
        ReadOpt(d, "is_long", &o.isLong_);
        return o;
    }

    EquityOptionSpec_ ReadPyEquityOption(const py::dict& d) {
        EquityOptionSpec_ o;
        o.equityId_ = String_(py::cast<std::string>(d["equity_id"]));
        o.expiryDate_ = py::cast<Date_>(d["expiry_date"]);
        o.paymentDate_ = py::cast<Date_>(d["payment_date"]);
        o.notionalUnits_ = py::cast<double>(d["notional_units"]);
        o.strike_ = py::cast<double>(d["strike"]);
        ReadOpt(d, "is_call", &o.isCall_);
        ReadOpt(d, "is_long", &o.isLong_);
        return o;
    }

    CdsTradeSpec_ ReadPyCdsTrade(const py::dict& d, const Date_& valDate) {
        CdsTradeSpec_ c{String_(py::cast<std::string>(d["currency"])),
                        ReadSurvivalCurve(valDate, py::cast<py::dict>(d["reference_survival"])),
                        0.4,
                        py::cast<double>(d["notional"]),
                        py::cast<double>(d["running_spread"]),
                        ReadDates(d["fee_start_dates"]),
                        ReadDates(d["fee_end_dates"]),
                        ReadDoubleVector(d["fee_accruals"]),
                        true,
                        true};
        ReadOpt(d, "reference_recovery", &c.referenceRecovery_);
        ReadOpt(d, "is_protection_buyer", &c.isProtectionBuyer_);
        ReadOpt(d, "weight_by_reference_survival", &c.weightByReferenceSurvival_);
        return c;
    }

    void ReadPyCrossTradeOptions(const py::dict& src, const Date_& valDate, CrossAssetXvaTrade_* tr) {
        AppendDictList(src, "cap_floor_coupons", ReadPyCapFloor, &tr->capFloorCoupons_);
        AppendDictList(src, "european_swaptions", ReadPyEuroSwaption, &tr->europeanSwaptions_);
        AppendDictList(src, "fx_options", ReadPyFxOption, &tr->fxOptions_);
        AppendDictList(src, "equity_options", ReadPyEquityOption, &tr->equityOptions_);
        AppendDictList(src, "inflation_swaps", ReadPyInflationSwap, &tr->inflationSwaps_);
        AppendDictList(src, "cds_trades", [&](const py::dict& d) { return ReadPyCdsTrade(d, valDate); }, &tr->cdsTrades_);
    }

    CrossAssetXvaTrade_ ReadPyCrossTrade(const py::dict& src, const Date_& valDate) {
        CrossAssetXvaTrade_ tr;
        tr.tradeId_ = String_(py::cast<std::string>(src["trade_id"]));
        tr.nettingSetId_ = String_(py::cast<std::string>(src["netting_set_id"]));
        if (src.contains("currency_legs"))
            for (const auto& item : py::cast<py::iterable>(src["currency_legs"]))
                tr.currencyLegs_.push_back(ReadCcyLegPair(py::cast<py::dict>(item)));
        if (src.contains("fx_forwards"))
            for (const auto& item : py::cast<py::iterable>(src["fx_forwards"]))
                tr.fxForwards_.push_back(ReadFxForwardSpec(py::cast<py::dict>(item)));
        if (src.contains("equity_forwards"))
            for (const auto& item : py::cast<py::iterable>(src["equity_forwards"])) {
                const auto d = py::cast<py::dict>(item);
                tr.equityForwards_.push_back({String_(py::cast<std::string>(d["equity_id"])), py::cast<Date_>(d["maturity_date"]),
                                              py::cast<double>(d["notional_units"]), py::cast<double>(d["strike"])});
            }
        ReadPyCrossTradeOptions(src, valDate, &tr);
        return tr;
    }

    ScriptExoticSpec_ ReadPyScriptSpec(const py::dict& d) {
        ScriptExoticSpec_ sp;
        sp.tradeId_ = String_(py::cast<std::string>(d["trade_id"]));
        sp.nettingSetId_ = String_(py::cast<std::string>(d["netting_set_id"]));
        sp.product_ = Handle_<Script::ScriptProductData_>(py::cast<std::shared_ptr<Script::ScriptProductData_>>(d["product"]));
        if (d.contains("state_variable_features"))
            for (const auto& s : py::cast<py::iterable>(d["state_variable_features"]))
                sp.stateVariableFeatures_.push_back(String_(py::cast<std::string>(s)));
        ReadOpt(d, "is_long", &sp.isLong_);
        ReadOpt(d, "basis_degree", &sp.basisDegree_);
        ReadOpt(d, "training_paths", &sp.trainingPaths_);
        ReadOpt(d, "training_seed_offset", &sp.trainingSeedOffset_);
        ReadOptString(d, "training_rsg", &sp.trainingRsg_);
        return sp;
    }

    py::dict ScriptDiagDict(const ScriptAmcDiagnostics_& d) {
        py::dict out;
        out["trade_id"] = std::string(d.tradeId_.c_str());
        out["t0_pv"] = d.t0Pv_;
        out["t0_pv_std_error"] = d.t0PvStdError_;
        out["training_paths"] = d.trainingPaths_;
        out["pricing_paths"] = d.pricingPaths_;
        const auto sObs = static_cast<py::ssize_t>(d.observationDates_.size());
        out["mean_predicted_mtm"] = XvaBuffer_(d.meanPredictedMtm_, {sObs});
        out["mean_realized_mtm"] = XvaBuffer_(d.meanRealizedMtm_, {sObs});
        out["out_of_sample_rmse"] = XvaBuffer_(d.outOfSampleRmse_, {sObs});
        return out;
    }

    CirPlusPlusCreditSpec_ ReadPyCirSpec(const Date_& valDate, const py::dict& d) {
        CirPlusPlusCreditSpec_ sp;
        sp.targetSurvival_ = ReadSurvivalCurve(valDate, py::cast<py::dict>(d["target_survival"]));
        ReadOpt(d, "recovery_rate", &sp.recoveryRate_);
        ReadOpt(d, "y0", &sp.y0_);
        ReadOpt(d, "kappa", &sp.kappa_);
        ReadOpt(d, "theta", &sp.theta_);
        ReadOpt(d, "xi", &sp.xi_);
        ReadOptDoubleVec(d, "market_correlations", &sp.marketCorrelations_);
        ReadOpt(d, "max_step_years", &sp.maxStepYears_);
        ReadOpt(d, "seed_offset", &sp.seedOffset_);
        ReadOpt(d, "calibrate_empirical_survival", &sp.calibrateEmpiricalSurvival_);
        return sp;
    }

    SimultaneousDefaultConvention_ ParsePySimultaneousRule(const std::string& s) {
        if (s.empty() || s == "Proportional")
            return SimultaneousDefaultConvention_::Proportional;
        if (s == "CounterpartyFirst")
            return SimultaneousDefaultConvention_::CounterpartyFirst;
        if (s == "OwnFirst")
            return SimultaneousDefaultConvention_::OwnFirst;
        if (s == "NoCloseoutLoss")
            return SimultaneousDefaultConvention_::NoCloseoutLoss;
        THROW("InvalidCorrelatedBilateral: unknown convention '" + String_(s) + "'");
    }

    py::dict PyEvaluateCrossAssetPortfolioXva(const py::dict& crossModel, const py::iterable& trades, const py::dict& config) {
        const auto cfg = ReadConfig(config);
        const auto mdl = ReadPyCrossAssetModel(crossModel);
        Vector_<CrossAssetXvaTrade_> trList;
        for (const auto& item : trades)
            trList.push_back(ReadPyCrossTrade(py::cast<py::dict>(item), cfg.clockGrid_.valuationDate_));
        PortfolioXvaResult_ res;
        CrossAssetDiagnostics_ diag;
        {
            py::gil_scoped_release release;
            res = EvaluateCrossAssetPortfolioXva(mdl, trList, cfg, &diag);
        }
        py::dict out = ResultDict(res);
        py::dict dOut;
        dOut["max_fx_martingale_error"] = XvaBuffer_(diag.maxFxMartingaleError_, {static_cast<py::ssize_t>(diag.maxFxMartingaleError_.size())});
        dOut["max_equity_martingale_error"] =
            XvaBuffer_(diag.maxEquityMartingaleError_, {static_cast<py::ssize_t>(diag.maxEquityMartingaleError_.size())});
        dOut["max_cpi_martingale_error"] = XvaBuffer_(diag.maxCpiMartingaleError_, {static_cast<py::ssize_t>(diag.maxCpiMartingaleError_.size())});
        out["cross_asset_diagnostics"] = std::move(dOut);
        return out;
    }

    py::dict PyEvaluatePortfolioWithScriptExoticsXva(const std::shared_ptr<ModelData_>& model, const py::iterable& scripts, const py::dict& config) {
        const auto cfg = ReadConfig(config);
        Vector_<ScriptExoticSpec_> spList;
        for (const auto& item : scripts)
            spList.push_back(ReadPyScriptSpec(py::cast<py::dict>(item)));
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        PortfolioWithScriptExoticsResult_ res;
        {
            py::gil_scoped_release release;
            res = EvaluatePortfolioWithScriptExoticsXva(handle, spList, cfg);
        }
        py::list diags;
        for (const auto& d : res.scriptDiagnostics_)
            diags.append(ScriptDiagDict(d));
        py::dict out;
        out["xva"] = ResultDict(res.xva_);
        out["script_diagnostics"] = std::move(diags);
        return out;
    }

    py::dict PyEvaluateGsrPortfolioCirWwrXva(const std::shared_ptr<ModelData_>& model,
                                             const py::object& trades,
                                             const py::dict& config,
                                             const py::object& cptyCir,
                                             const py::object& ownCir) {
        const auto trList = ReadTradesFromObj(trades);
        const auto cfg = ReadConfig(config);
        std::optional<CirPlusPlusCreditSpec_> cSp, oSp;
        if (!cptyCir.is_none())
            cSp = ReadPyCirSpec(cfg.clockGrid_.valuationDate_, py::cast<py::dict>(cptyCir));
        if (!ownCir.is_none())
            oSp = ReadPyCirSpec(cfg.clockGrid_.valuationDate_, py::cast<py::dict>(ownCir));
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        PortfolioXvaResult_ res;
        CirPlusPlusWwrResult_ diag;
        {
            py::gil_scoped_release release;
            res = EvaluateGsrPortfolioCirWwrXva(handle, trList, cfg, cSp, oSp, &diag);
        }
        py::dict out = ResultDict(res);
        out["max_counterparty_survival_error"] = diag.maxCounterpartySurvivalError_;
        out["max_own_survival_error"] = diag.maxOwnSurvivalError_;
        return out;
    }

    py::dict PyEvaluateCorrelatedBilateralXva(const std::shared_ptr<ModelData_>& model,
                                              const py::object& trades,
                                              const py::dict& config,
                                              double commonShockFraction,
                                              const std::string& convention) {
        const auto trList = ReadTradesFromObj(trades);
        auto cfg = ReadConfig(config);
        cfg.defaultWeightMode_ = DefaultWeightMode_::Value_::BilateralFirstToDefault;
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        CorrelatedBilateralXvaResult_ res;
        {
            py::gil_scoped_release release;
            const auto base = EvaluateGsrPortfolioXva(handle, trList, cfg);
            res = EvaluateCorrelatedBilateralXva(base, cfg, {0.0, commonShockFraction, ParsePySimultaneousRule(convention)});
        }
        py::dict out;
        out["cva"] = res.cva_;
        out["dva"] = res.dva_;
        out["total_bilateral_impact"] = res.totalBilateralImpact_;
        out["simultaneous_cva_component"] = res.simultaneousCvaComponent_;
        out["simultaneous_dva_component"] = res.simultaneousDvaComponent_;
        return out;
    }

    py::dict PyEvaluateReplacementCloseoutXva(const std::shared_ptr<ModelData_>& model,
                                              const py::object& trades,
                                              const py::dict& config,
                                              bool replacementCloseout) {
        const auto trList = ReadTradesFromObj(trades);
        auto cfg = ReadConfig(config);
        cfg.cubeRetention_ = CubeRetentionPolicy_::Value_::NettingSetOnly;
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        ReplacementCloseoutResult_ res;
        {
            py::gil_scoped_release release;
            const auto base = EvaluateGsrPortfolioXva(handle, trList, cfg);
            res = EvaluateReplacementCloseoutXva(
                base, cfg, replacementCloseout ? CloseoutValuationMode_::ReplacementCloseout : CloseoutValuationMode_::RiskFreeCloseout);
        }
        py::dict out;
        out["risk_free_cva"] = res.riskFreeCva_;
        out["risk_free_dva"] = res.riskFreeDva_;
        out["replacement_cva"] = res.replacementCva_;
        out["replacement_dva"] = res.replacementDva_;
        out["cva_closeout_adjustment"] = res.cvaCloseoutAdjustment_;
        out["dva_closeout_adjustment"] = res.dvaCloseoutAdjustment_;
        return out;
    }

    SimmRiskClass_ ParsePySimmClass(const std::string& s) {
        if (s == "FX")
            return SimmRiskClass_::Fx;
        if (s == "Equity")
            return SimmRiskClass_::Equity;
        if (s == "CreditQualifying" || s == "Credit")
            return SimmRiskClass_::CreditQualifying;
        if (s == "Inflation")
            return SimmRiskClass_::Inflation;
        return SimmRiskClass_::InterestRate;
    }

    py::dict PyComputeStaticSimmIm(const py::iterable& sensitivities, double riskWeightScale) {
        Vector_<SimmSensitivityEntry_> list;
        for (const auto& item : sensitivities) {
            const auto d = py::cast<py::dict>(item);
            SimmSensitivityEntry_ e;
            std::string rc = "IR";
            ReadOpt(d, "risk_class", &rc);
            e.riskClass_ = ParsePySimmClass(rc);
            ReadOptString(d, "bucket", &e.bucket_);
            ReadOpt(d, "tenor_years", &e.tenorYears_);
            ReadOpt(d, "amount", &e.amount_);
            list.push_back(e);
        }
        auto params = SimmParams_::IsdaV26();
        params.riskWeightScale_ = riskWeightScale;
        const auto res = ComputeStaticSimmIm(list, params);
        py::dict out;
        out["total_im"] = res.totalIm_;
        out["ir_im"] = res.irIm_;
        out["fx_im"] = res.fxIm_;
        out["equity_im"] = res.equityIm_;
        out["credit_im"] = res.creditIm_;
        out["inflation_im"] = res.inflationIm_;
        return out;
    }

    DynamicSimmMvaConfig_ ReadPyDynamicSimmConfig(const Date_& valDate, const py::object& obj) {
        DynamicSimmMvaConfig_ cfg;
        if (obj.is_none())
            return cfg;
        const auto d = py::cast<py::dict>(obj);
        std::string mode = "AnalyticForwardDelta";
        ReadOpt(d, "mode", &mode);
        cfg.mode_ = mode == "AmcRegressionForwardDelta" ? DynamicSimmMode_::AmcRegressionForwardDelta
                                                        : DynamicSimmMode_::AnalyticForwardDelta;
        if (d.contains("im_funding_spread") && !d["im_funding_spread"].is_none())
            cfg.imFundingSpread_ = ReadSpreadCurve(valDate, d["im_funding_spread"]);
        ReadOptEnum(d, "stopping_rule", &cfg.stoppingRule_);
        ReadOpt(d, "bilateral_im", &cfg.bilateralIm_);
        ReadOpt(d, "im_threshold", &cfg.imThreshold_);
        ReadOpt(d, "amc_degree", &cfg.amcDegree_);
        ReadOpt(d, "im_quantile_level", &cfg.imQuantileLevel_);
        ReadOpt(d, "retain_pathwise_im", &cfg.retainPathwiseIm_);
        ReadOpt(d, "risk_weight_scale", &cfg.simmParams_.riskWeightScale_);
        return cfg;
    }

    py::dict PyEvaluateDynamicSimmMva(const std::shared_ptr<ModelData_>& model,
                                      const py::object& trades,
                                      const py::dict& config,
                                      const py::object& simmConfig,
                                      bool computeRisk) {
        const auto trList = ReadTradesFromObj(trades);
        const auto cfg = ReadConfig(config);
        const auto sCfg = ReadPyDynamicSimmConfig(cfg.clockGrid_.valuationDate_, simmConfig);
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        DynamicSimmMvaResult_ res;
        DynamicSimmMvaRiskResult_ risk;
        {
            py::gil_scoped_release release;
            res = EvaluateDynamicSimmMva(handle, trList, cfg, sCfg);
            if (computeRisk)
                risk = ComputeDynamicSimmMvaRisk(res, cfg, sCfg);
        }
        py::dict out;
        out["mva"] = res.mva_;
        out["t0_im"] = res.t0Im_;
        out["peak_expected_im"] = res.peakExpectedIm_;
        out["peak_quantile_im"] = res.peakQuantileIm_;
        out["observation_dates"] = DateList(res.observationDates_);
        out["expected_posted_im"] = XvaBuffer_(res.expectedPostedImProfile_, {static_cast<py::ssize_t>(res.expectedPostedImProfile_.size())});
        out["expected_received_im"] =
            XvaBuffer_(res.expectedReceivedImProfile_, {static_cast<py::ssize_t>(res.expectedReceivedImProfile_.size())});
        out["discounted_expected_posted_im"] = XvaBuffer_(
            res.discountedExpectedPostedImProfile_, {static_cast<py::ssize_t>(res.discountedExpectedPostedImProfile_.size())});
        out["quantile_posted_im"] = XvaBuffer_(res.quantilePostedImProfile_, {static_cast<py::ssize_t>(res.quantilePostedImProfile_.size())});
        if (computeRisk) {
            out["risk_labels"] = StringList(risk.parameterLabels_);
            out["mva_sensitivities"] = XvaBuffer_(risk.mvaSensitivities_, {static_cast<py::ssize_t>(risk.mvaSensitivities_.size())});
            out["aad_diagnostics"] = AadDiagnosticsDict(risk.aadDiagnostics_);
        }
        return out;
    }

    SaCcrAssetClass_ ParsePySaCcrClass(const std::string& s) {
        if (s == "FX")
            return SaCcrAssetClass_::Fx;
        if (s == "Credit")
            return SaCcrAssetClass_::Credit;
        if (s == "Equity")
            return SaCcrAssetClass_::Equity;
        if (s == "Commodity")
            return SaCcrAssetClass_::Commodity;
        return SaCcrAssetClass_::InterestRate;
    }

    py::dict PyComputeSaCcrEad(const py::iterable& trades, const py::object& marginObj, double alpha) {
        Vector_<SaCcrTradeInput_> list;
        for (const auto& item : trades) {
            const auto d = py::cast<py::dict>(item);
            SaCcrTradeInput_ tr;
            ReadOptString(d, "trade_id", &tr.tradeId_);
            ReadOptString(d, "netting_set_id", &tr.nettingSetId_);
            std::string ac = "IR";
            ReadOpt(d, "asset_class", &ac);
            tr.assetClass_ = ParsePySaCcrClass(ac);
            ReadOptString(d, "hedging_set", &tr.hedgingSet_);
            ReadOpt(d, "adjusted_notional", &tr.adjustedNotional_);
            ReadOpt(d, "supervisory_delta", &tr.supervisoryDelta_);
            ReadOpt(d, "start_years", &tr.startYears_);
            ReadOpt(d, "end_years", &tr.endYears_);
            ReadOpt(d, "maturity_factor", &tr.maturityFactor_);
            ReadOpt(d, "supervisory_factor_override", &tr.supervisoryFactorOverride_);
            ReadOpt(d, "current_mtm", &tr.currentMtm_);
            list.push_back(tr);
        }
        SaCcrMarginTerms_ marg;
        if (!marginObj.is_none()) {
            const auto md = py::cast<py::dict>(marginObj);
            ReadOpt(md, "is_margined", &marg.isMargined_);
            ReadOpt(md, "current_collateral", &marg.currentCollateral_);
            ReadOpt(md, "threshold", &marg.threshold_);
            ReadOpt(md, "mta", &marg.mta_);
            ReadOpt(md, "nica", &marg.nica_);
            ReadOpt(md, "mpor_business_days", &marg.mporBusinessDays_);
        }
        const auto res = ComputeSaCcrEad(list, marg, alpha);
        py::dict out;
        out["replacement_cost"] = res.replacementCost_;
        out["add_on_aggregate"] = res.addOnAggregate_;
        out["multiplier"] = res.multiplier_;
        out["pfe"] = res.pfe_;
        out["ead"] = res.ead_;
        out["ir_add_on"] = res.irAddOn_;
        out["fx_add_on"] = res.fxAddOn_;
        out["credit_add_on"] = res.creditAddOn_;
        out["equity_add_on"] = res.equityAddOn_;
        out["commodity_add_on"] = res.commodityAddOn_;
        return out;
    }

    py::dict PyComputeBaCvaCapital(const py::iterable& cps, const py::object& idxObj, double beta) {
        Vector_<BaCvaCounterpartyInput_> cpList;
        for (const auto& item : cps) {
            const auto d = py::cast<py::dict>(item);
            BaCvaCounterpartyInput_ c;
            ReadOptString(d, "counterparty_id", &c.counterpartyId_);
            ReadOpt(d, "risk_weight", &c.riskWeight_);
            ReadOpt(d, "ead", &c.ead_);
            ReadOpt(d, "effective_maturity_years", &c.effectiveMaturityYears_);
            ReadOpt(d, "single_name_hedge_notional", &c.singleNameHedgeNotional_);
            ReadOpt(d, "single_name_hedge_maturity", &c.singleNameHedgeMaturity_);
            ReadOpt(d, "single_name_hedge_corr", &c.singleNameHedgeCorr_);
            cpList.push_back(c);
        }
        Vector_<BaCvaIndexHedgeInput_> idxList;
        if (!idxObj.is_none()) {
            for (const auto& item : py::cast<py::iterable>(idxObj)) {
                const auto d = py::cast<py::dict>(item);
                BaCvaIndexHedgeInput_ ih;
                ReadOpt(d, "risk_weight", &ih.riskWeight_);
                ReadOpt(d, "notional", &ih.notional_);
                ReadOpt(d, "maturity_years", &ih.maturityYears_);
                idxList.push_back(ih);
            }
        }
        const auto res = ComputeBaCvaCapital(cpList, idxList, beta);
        py::dict out;
        out["k_reduced"] = res.kReduced_;
        out["k_hedged"] = res.kHedged_;
        out["k_full"] = res.kFull_;
        return out;
    }

    py::dict PyComputeSaCvaCapital(const py::iterable& sens, double mCva) {
        Vector_<SaCvaSensitivity_> list;
        for (const auto& item : sens) {
            const auto d = py::cast<py::dict>(item);
            SaCvaSensitivity_ s;
            ReadOptString(d, "risk_class", &s.riskClass_);
            ReadOptString(d, "bucket", &s.bucket_);
            ReadOpt(d, "delta_sensitivity", &s.deltaSensitivity_);
            ReadOpt(d, "vega_sensitivity", &s.vegaSensitivity_);
            ReadOpt(d, "risk_weight_override", &s.riskWeightOverride_);
            list.push_back(s);
        }
        const auto res = ComputeSaCvaCapital(list, mCva);
        py::dict out;
        out["total_capital"] = res.totalCapital_;
        out["delta_capital"] = res.deltaCapital_;
        out["vega_capital"] = res.vegaCapital_;
        out["ir_capital"] = res.irCapital_;
        out["fx_capital"] = res.fxCapital_;
        out["credit_capital"] = res.creditCapital_;
        out["equity_capital"] = res.equityCapital_;
        return out;
    }

    py::dict PyComputeImmCcrCapital(const py::iterable& obsDates, const py::object& eeProf, const py::object& cfgObj) {
        ImmCapitalConfig_ cfg;
        if (!cfgObj.is_none()) {
            const auto d = py::cast<py::dict>(cfgObj);
            ReadOpt(d, "alpha", &cfg.alpha_);
            ReadOpt(d, "pd", &cfg.pd_);
            ReadOpt(d, "lgd", &cfg.lgd_);
            ReadOpt(d, "effective_maturity_years", &cfg.effectiveMaturityYears_);
            ReadOpt(d, "is_large_fi", &cfg.isLargeFinancialInstitution_);
        }
        const auto res = ComputeImmCcrCapital(ReadDates(obsDates), ReadDoubleVector(eeProf), cfg);
        py::dict out;
        out["effective_epe"] = res.effectiveEpe_;
        out["ead"] = res.ead_;
        out["effective_maturity"] = res.effectiveMaturity_;
        out["irb_risk_weight"] = res.irbRiskWeight_;
        out["ccr_capital"] = res.ccrCapital_;
        out["effective_ee_profile"] = XvaBuffer_(res.effectiveEeProfile_, {static_cast<py::ssize_t>(res.effectiveEeProfile_.size())});
        return out;
    }

    RegulatoryCapitalMode_ ParsePyCapitalMode(const std::string& s) {
        if (s == "SaCcrIrb")
            return RegulatoryCapitalMode_::SaCcrIrb;
        if (s == "ImmIrb")
            return RegulatoryCapitalMode_::ImmIrb;
        if (s == "BaCva")
            return RegulatoryCapitalMode_::BaCva;
        if (s == "SaCva")
            return RegulatoryCapitalMode_::SaCva;
        return RegulatoryCapitalMode_::CombinedImmPlusBaCva;
    }

    RecursiveXvaConfig_ ReadPyRecursiveConfig(const Date_& valDate, const py::object& obj) {
        RecursiveXvaConfig_ rc;
        if (obj.is_none())
            return rc;
        const auto d = py::cast<py::dict>(obj);
        std::string mode = "CombinedImmPlusBaCva";
        ReadOpt(d, "capital_mode", &mode);
        rc.capitalMode_ = ParsePyCapitalMode(mode);
        ReadOpt(d, "pd", &rc.immConfig_.pd_);
        ReadOpt(d, "lgd", &rc.immConfig_.lgd_);
        ReadOpt(d, "ba_cva_risk_weight", &rc.baCvaRiskWeight_);
        ReadOpt(d, "capital_hurdle_rate", &rc.capitalHurdleRate_);
        ReadOpt(d, "capital_funding_offset_fraction", &rc.capitalFundingOffsetFraction_);
        if (d.contains("borrowing_spread") && !d["borrowing_spread"].is_none())
            rc.borrowingSpread_ = ReadSpreadCurve(valDate, d["borrowing_spread"]);
        if (d.contains("lending_spread") && !d["lending_spread"].is_none())
            rc.lendingSpread_ = ReadSpreadCurve(valDate, d["lending_spread"]);
        if (d.contains("im_funding_spread") && !d["im_funding_spread"].is_none())
            rc.imFundingSpread_ = ReadSpreadCurve(valDate, d["im_funding_spread"]);
        ReadOptDoubleVec(d, "posted_im_profile", &rc.postedImProfile_);
        return rc;
    }

    py::dict PyEvaluateRegulatoryKvaAndRecursiveXva(const std::shared_ptr<ModelData_>& model,
                                                    const py::object& trades,
                                                    const py::dict& config,
                                                    const py::object& recConfigObj) {
        const auto trList = ReadTradesFromObj(trades);
        const auto cfg = ReadConfig(config);
        const auto recCfg = ReadPyRecursiveConfig(cfg.clockGrid_.valuationDate_, recConfigObj);
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        RecursiveXvaResult_ res;
        {
            py::gil_scoped_release release;
            const auto base = EvaluateGsrPortfolioXva(handle, trList, cfg);
            const auto sa = BuildSaCcrInputsFromXvaTrades(trList, cfg.clockGrid_.valuationDate_, "EUR");
            res = EvaluateRegulatoryKvaAndRecursiveXva(base, cfg, recCfg, sa);
        }
        py::dict out;
        out["cva"] = res.cva_;
        out["dva"] = res.dva_;
        out["uncoupled_fva"] = res.uncoupledFva_;
        out["coupled_fva"] = res.coupledFva_;
        out["mva"] = res.mva_;
        out["kva"] = res.kva_;
        out["total_xva_value_impact"] = res.totalXvaValueImpact_;
        out["t0_regulatory_capital"] = res.t0RegulatoryCapital_;
        out["funding_capital_relief"] = res.fundingCapitalRelief_;
        out["iterations"] = res.iterations_;
        out["converged"] = res.converged_;
        out["final_residual"] = res.finalResidual_;
        out["regulatory_capital_profile"] =
            XvaBuffer_(res.regulatoryCapitalProfile_, {static_cast<py::ssize_t>(res.regulatoryCapitalProfile_.size())});
        out["coupled_funding_profile"] =
            XvaBuffer_(res.coupledFundingProfile_, {static_cast<py::ssize_t>(res.coupledFundingProfile_.size())});
        return out;
    }

    CollateralAssetSpec_ ReadPyCollateralAsset(const Date_& valDate, const py::dict& d) {
        CollateralAssetSpec_ a;
        ReadOptString(d, "asset_id", &a.assetId_);
        ReadOptString(d, "currency", &a.currency_);
        ReadOpt(d, "asset_haircut", &a.assetHaircut_);
        ReadOpt(d, "fx_mismatch_haircut", &a.fxMismatchHaircut_);
        if (d.contains("carry_spread") && !d["carry_spread"].is_none())
            a.carrySpread_ = ReadSpreadCurve(valDate, d["carry_spread"]);
        return a;
    }

    py::dict PySelectCheapestToDeliverCollateral(const py::iterable& assets, const Date_& date) {
        Vector_<CollateralAssetSpec_> list;
        for (const auto& item : assets)
            list.push_back(ReadPyCollateralAsset(date, py::cast<py::dict>(item)));
        const auto sel = SelectCheapestToDeliverCollateral(list, date);
        py::dict out;
        out["posted_asset_index"] = sel.postedAssetIndex_;
        out["received_asset_index"] = sel.receivedAssetIndex_;
        out["posted_asset_id"] = std::string(sel.postedAssetId_.c_str());
        out["received_asset_id"] = std::string(sel.receivedAssetId_.c_str());
        out["posted_effective_carry"] = sel.postedEffectiveCarry_;
        out["received_effective_carry"] = sel.receivedEffectiveCarry_;
        out["ctd_optionality_spread"] = sel.ctdOptionalitySpread_;
        return out;
    }

    AdvancedCsaSpec_ ReadPyAdvancedCsa(const Date_& valDate, const py::dict& d) {
        AdvancedCsaSpec_ adv;
        String_ nsId("NS1");
        double th = 0.0, mta = 0.0;
        int mpor = 0;
        ReadOptString(d, "netting_set_id", &nsId);
        ReadOpt(d, "threshold", &th);
        ReadOpt(d, "mta", &mta);
        ReadOpt(d, "mpor_days", &mpor);
        adv.baseVmCsa_ = CsaTerms_::Symmetric(nsId, th, mta, mpor);
        ReadOpt(d, "enable_ctd", &adv.enableCheapestToDeliver_);
        ReadOpt(d, "vm_rehypothecable", &adv.vmRehypothecable_);
        ReadOpt(d, "im_segregated", &adv.imSegregated_);
        if (d.contains("eligible_assets") && !d["eligible_assets"].is_none()) {
            for (const auto& item : py::cast<py::iterable>(d["eligible_assets"]))
                adv.eligibleAssets_.push_back(ReadPyCollateralAsset(valDate, py::cast<py::dict>(item)));
        }
        ReadOptDoubleVec(d, "posted_im", &adv.postedImProfileOrCube_);
        ReadOptDoubleVec(d, "received_im", &adv.receivedImProfileOrCube_);
        if (d.contains("dispute_policy") && !d["dispute_policy"].is_none()) {
            const auto dp = py::cast<py::dict>(d["dispute_policy"]);
            ReadOpt(dp, "enabled", &adv.disputePolicy_.enabled_);
            ReadOpt(dp, "dispute_threshold_amount", &adv.disputePolicy_.disputeThresholdAmount_);
            ReadOpt(dp, "dispute_lag_days", &adv.disputePolicy_.disputeLagDays_);
            ReadOpt(dp, "undisputed_delivery_fraction", &adv.disputePolicy_.undisputedDeliveryFraction_);
        }
        return adv;
    }

    py::dict PyEvaluateAdvancedCollateralXva(const std::shared_ptr<ModelData_>& model,
                                             const py::object& trades,
                                             const py::dict& config,
                                             const py::dict& advCsaDict) {
        const auto trList = ReadTradesFromObj(trades);
        auto cfg = ReadConfig(config);
        cfg.cubeRetention_ = CubeRetentionPolicy_::Value_::NettingSetOnly;
        const auto adv = ReadPyAdvancedCsa(cfg.clockGrid_.valuationDate_, advCsaDict);
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        AdvancedCollateralXvaResult_ res;
        {
            py::gil_scoped_release release;
            const auto base = EvaluateGsrPortfolioXva(handle, trList, cfg);
            res = EvaluateAdvancedCollateralXva(base, cfg, adv);
        }
        py::dict out;
        out["netting_set_id"] = std::string(res.nettingSetId_.c_str());
        out["cva"] = res.cva_;
        out["dva"] = res.dva_;
        out["fva"] = res.fva_;
        out["colva"] = res.colva_;
        out["mva"] = res.mva_;
        out["total_xva_value_impact"] = res.totalXvaValueImpact_;
        out["cva_without_im_or_haircut"] = res.cvaWithoutImOrHaircut_;
        out["cva_im_benefit"] = res.cvaImBenefit_;
        out["cva_haircut_cost"] = res.cvaHaircutCost_;
        out["cva_dispute_cost"] = res.cvaDisputeCost_;
        out["ctd_colva_optionality"] = res.ctdColvaOptionality_;
        out["dispute_event_count"] = res.disputeEventCount_;
        out["ee_profile"] = XvaBuffer_(res.eeProfile_, {static_cast<py::ssize_t>(res.eeProfile_.size())});
        out["ene_profile"] = XvaBuffer_(res.eneProfile_, {static_cast<py::ssize_t>(res.eneProfile_.size())});
        return out;
    }

    py::bytes PySerializeNettingSetSnapshot(const std::shared_ptr<NettingSetSnapshot_>& snap, bool compactFloat32) {
        REQUIRE(bool(snap), "InvalidNettingSetSnapshot: null snapshot");
        const auto mode = compactFloat32 ? BinaryPrecisionMode_::Float32Compact : BinaryPrecisionMode_::Float64Lossless;
        std::vector<std::uint8_t> raw;
        {
            py::gil_scoped_release release;
            raw = SerializeNettingSetSnapshot(*snap, mode);
        }
        return py::bytes(reinterpret_cast<const char*>(raw.data()), raw.size());
    }

    std::shared_ptr<NettingSetSnapshot_> PyDeserializeNettingSetSnapshot(const py::bytes& data,
                                                                         const std::shared_ptr<ModelData_>& model,
                                                                         const py::dict& config,
                                                                         bool verifyModelDigest) {
        const auto cfg = ReadConfig(config);
        const std::string s = data;
        const std::vector<std::uint8_t> raw(s.begin(), s.end());
        const Handle_<ModelData_> handle{std::shared_ptr<const ModelData_>(model)};
        NettingSetSnapshot_ snap;
        {
            py::gil_scoped_release release;
            snap = DeserializeNettingSetSnapshot(raw, handle, cfg, verifyModelDigest);
        }
        return std::make_shared<NettingSetSnapshot_>(std::move(snap));
    }
} // namespace

void init_bindings_xvaworkflows(py::module_& m) {
    py::class_<XvaBuffer_>(m, "XvaBuffer_", py::buffer_protocol())
        .def_buffer(&XvaBuffer_::BufferInfo)
        .def_property_readonly("shape", &XvaBuffer_::Shape)
        .def_property_readonly("data_ptr", &XvaBuffer_::DataPtr)
        .def("tolist", &XvaBuffer_::ToList);

    py::class_<XvaPortfolioBuilder_>(m, "XvaPortfolioBuilder_")
        .def(py::init<>())
        .def("add_trade", &XvaPortfolioBuilder_::AddTrade, "trade_id"_a, "netting_set_id"_a)
        .def("add_vanilla_swap", &XvaPortfolioBuilder_::AddVanillaSwap, "trade_id"_a, "netting_set_id"_a, "start_date"_a, "num_periods"_a,
             "period_days"_a, "notional"_a, "fixed_rate"_a, "pay_fixed"_a)
        .def("add_fixed_coupons_columnar", &XvaPortfolioBuilder_::AddFixedCouponsColumnar, "base_date"_a, "trade_indices"_a, "pay_day_offsets"_a,
             "amounts"_a)
        .def("add_float_coupons_columnar", &XvaPortfolioBuilder_::AddFloatCouponsColumnar, "base_date"_a, "trade_indices"_a, "fix_day_offsets"_a,
             "start_day_offsets"_a, "end_day_offsets"_a, "pay_day_offsets"_a, "notionals"_a, "rate_accruals"_a, "pay_accruals"_a, "spreads"_a)
        .def("size", &XvaPortfolioBuilder_::Size)
        .def("clear", &XvaPortfolioBuilder_::Clear);

    py::class_<NettingSetSnapshot_, std::shared_ptr<NettingSetSnapshot_>>(m, "NettingSetSnapshot_")
        .def_property_readonly("num_paths", [](const NettingSetSnapshot_& s) { return s.numPaths_; })
        .def_property_readonly("num_factors", [](const NettingSetSnapshot_& s) { return s.numFactors_; })
        .def_property_readonly("memory_bytes", &NettingSetSnapshot_::MemoryBytes)
        .def_property_readonly("netting_set_ids", [](const NettingSetSnapshot_& s) { return StringList(s.nettingSetIds_); });

    py::enum_<XvaAllocationMethod_>(m, "XvaAllocationMethod_")
        .value("Euler", XvaAllocationMethod_::Euler)
        .value("AumannShapley", XvaAllocationMethod_::AumannShapley);

    BindXvaEnums(m);

    m.def("EvaluateGsrPortfolioXva", &PyEvaluateGsrPortfolioXva, "model"_a, "trades"_a, "config"_a);
    m.def("EvaluateIncrementalGsrPortfolioXva", &PyEvaluateIncrementalGsrPortfolioXva, "model"_a, "base_trades"_a, "incremental_trades"_a, "config"_a);
    m.def("ComputeCreditCurveRisk", &PyComputeCreditCurveRisk, "base_result"_a, "config"_a, "counterparty_cds"_a = py::none(), "own_cds"_a = py::none());
    m.def("ComputeFullXvaProfileRisk", &PyComputeFullXvaProfileRisk, "base_result"_a, "config"_a, "fc_config"_a,
          "counterparty_cds"_a = py::none(), "own_cds"_a = py::none());
    m.def("EvaluateGsrPortfolioXvaMarketRisk", &PyEvaluateGsrPortfolioXvaMarketRisk, "model"_a, "trades"_a, "config"_a, "risk_settings"_a = py::none());
    m.def("EvaluateMultiCcyPortfolioXvaMarketRisk", &PyEvaluateMultiCcyPortfolioXvaMarketRisk, "model"_a, "trades"_a, "config"_a,
          "risk_settings"_a = py::none());
    m.def("EvaluatePortfolioWithBermudansMarketRisk", &PyEvaluatePortfolioWithBermudansMarketRisk, "model"_a, "linear_trades"_a, "bermudans"_a,
          "config"_a, "risk_settings"_a = py::none());
    m.def("EvaluateGsrPortfolioXvaSecondOrderRisk", &PyEvaluateGsrPortfolioXvaSecondOrderRisk, "model"_a, "trades"_a, "config"_a,
          "settings"_a = py::none());
    m.def("EvaluateMultiCcyPortfolioXvaSecondOrderRisk", &PyEvaluateMultiCcyPortfolioXvaSecondOrderRisk, "model"_a, "trades"_a, "config"_a,
          "settings"_a = py::none());
    m.def("BuildGsrNettingSetSnapshot", &PyBuildGsrNettingSetSnapshot, "model"_a, "base_trades"_a, "config"_a, "extra_sim_dates"_a = py::none());
    m.def("EvaluateFastIncrementalFromSnapshot", &PyEvaluateFastIncrementalFromSnapshot, "snapshot"_a, "candidate_trades"_a);
    m.def("ComputeXvaTradeAllocation", &PyComputeXvaTradeAllocation, "model"_a, "trades"_a, "config"_a, "settings"_a = py::none());
    m.def("BootstrapParSwapCurveJacobian", &PyBootstrapParSwapCurveJacobian, "model"_a, "instruments"_a);
    m.def("BootstrapCdsHazardJacobian", &PyBootstrapCdsHazardJacobian, "valuation_date"_a, "cds_context"_a);
    m.def("AggregatePrecomputedExposures", &PyAggregatePrecomputedExposures, "exposure_chunk"_a, "config"_a);
    m.def("EvaluateBermudanSwaptionExposure", &PyEvaluateBermudanSwaptionExposure, "model"_a, "bermudan"_a, "config"_a);
    m.def("EvaluateGsrPortfolioWithBermudansXva", &PyEvaluateGsrPortfolioWithBermudansXva, "model"_a, "linear_trades"_a, "bermudans"_a, "config"_a);
    m.def("EvaluateMultiCcyPortfolioXva", &PyEvaluateMultiCcyPortfolioXva, "model"_a, "trades"_a, "config"_a);
    m.def("EvaluateFundingAndCapitalXva", &PyEvaluateFundingAndCapitalXva, "credit_result"_a, "credit_config"_a, "fc_config"_a, "base_risk_free_pv"_a = 0.0);
    m.def("CirAnalyticSurvival", &CirAnalyticSurvival, "y0"_a, "kappa"_a, "theta"_a, "xi"_a, "t"_a);
    m.def("EvaluateCrossAssetPortfolioXva", &PyEvaluateCrossAssetPortfolioXva, "model"_a, "trades"_a, "config"_a);
    m.def("EvaluatePortfolioWithScriptExoticsXva", &PyEvaluatePortfolioWithScriptExoticsXva, "model"_a, "scripts"_a, "config"_a);
    m.def("EvaluateGsrPortfolioCirWwrXva", &PyEvaluateGsrPortfolioCirWwrXva, "model"_a, "trades"_a, "config"_a,
          "counterparty_cir"_a = py::none(), "own_cir"_a = py::none());
    m.def("EvaluateCorrelatedBilateralXva", &PyEvaluateCorrelatedBilateralXva, "model"_a, "trades"_a, "config"_a,
          py::arg("common_shock_fraction") = 0.0, py::arg("convention") = "Proportional");
    m.def("EvaluateReplacementCloseoutXva", &PyEvaluateReplacementCloseoutXva, "model"_a, "trades"_a, "config"_a,
          py::arg("replacement_closeout") = true);
    m.def("ComputeStaticSimmIm", &PyComputeStaticSimmIm, py::arg("sensitivities"), py::arg("risk_weight_scale") = 1.0);
    m.def("EvaluateDynamicSimmMva", &PyEvaluateDynamicSimmMva, py::arg("model"), py::arg("trades"), py::arg("config"),
          py::arg("simm_config") = py::none(), py::arg("compute_risk") = false);
    m.def("ComputeSaCcrEad", &PyComputeSaCcrEad, py::arg("trades"), py::arg("margin") = py::none(), py::arg("alpha") = 1.4);
    m.def("ComputeBaCvaCapital", &PyComputeBaCvaCapital, py::arg("counterparties"), py::arg("index_hedges") = py::none(),
          py::arg("beta") = 0.25);
    m.def("ComputeSaCvaCapital", &PyComputeSaCvaCapital, py::arg("sensitivities"), py::arg("m_cva") = 1.0);
    m.def("ComputeImmCcrCapital", &PyComputeImmCcrCapital, py::arg("observation_dates"), py::arg("ee_profile"),
          py::arg("config") = py::none());
    m.def("EvaluateRegulatoryKvaAndRecursiveXva", &PyEvaluateRegulatoryKvaAndRecursiveXva, py::arg("model"), py::arg("trades"),
          py::arg("config"), py::arg("recursive_config") = py::none());
    m.def("SelectCheapestToDeliverCollateral", &PySelectCheapestToDeliverCollateral, py::arg("assets"), py::arg("date"));
    m.def("EvaluateAdvancedCollateralXva", &PyEvaluateAdvancedCollateralXva, py::arg("model"), py::arg("trades"), py::arg("config"),
          py::arg("advanced_csa"));
    m.def("SerializeNettingSetSnapshot", &PySerializeNettingSetSnapshot, py::arg("snapshot"),
          py::arg("compact_float32") = false);
    m.def("DeserializeNettingSetSnapshot", &PyDeserializeNettingSetSnapshot, py::arg("data"), py::arg("model"),
          py::arg("config"), py::arg("verify_model_digest") = true);
}
