#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <type_traits>

#include <dal/calibration/validation_internal.hpp>
#include <dal/curve/ccpbasis.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/script/event.hpp>

namespace Dal {
    namespace {
        void ValidateSchedule(const Vector_<CcpPeriod_>& periods) {
            Date_ lastEnd, lastPayment;
            for (const auto& p : periods) {
                REQUIRE(p.start_.IsValid() && p.start_ < p.end_, "Expected a positive CCP accrual period");
                REQUIRE(!lastEnd.IsValid() || lastEnd == p.start_, "Expected consecutive CCP accrual periods");
                REQUIRE(p.end_ <= p.payment_ && lastPayment < p.payment_, "Expected increasing CCP payments on or after accrual end");
                lastEnd = p.end_;
                lastPayment = p.payment_;
            }
        }

        void ValidateSwap(const CcpBasisSwap_& swap) {
            REQUIRE(swap.currency_.String() && CalibrationInternal::ValidId(swap.index_), "Expected a CCP currency and overnight benchmark");
            REQUIRE(std::isfinite(swap.notional_) && swap.notional_ > 0., "Expected a positive finite CCP notional");
            REQUIRE(!swap.periods_.empty(), "Expected at least one CCP period");
            for (const auto& basis : {swap.fixedBasis_, swap.fundingBasis_})
                REQUIRE(basis == DayBasis_("ACT_360") || basis == DayBasis::Act365F(), "Expected ACT/360 or ACT/365F for CCP accruals");
            ValidateSchedule(swap.periods_);
        }

        template <class T_> void ValidateVenue(const CcpBasisSwap_& swap, const CcpVenue_<T_>& v) {
            REQUIRE(CalibrationInternal::ValidId(v.id_), "Expected a CCP identifier");
            REQUIRE(v.index_ == swap.index_, "Mismatched overnight benchmark at " + v.id_);
            REQUIRE(std::isfinite(AAD::Value(v.fixedRate_)), "Invalid fixed rate at " + v.id_);
            REQUIRE(std::isfinite(AAD::Value(v.fundingSpread_)), "Invalid funding spread at " + v.id_);
            REQUIRE(v.discount_ && v.discount_->ccy_ == swap.currency_, "Missing or wrong currency discount curve at " + v.id_);
            REQUIRE(v.projection_ && v.projection_->ccy_ == swap.currency_, "Missing or wrong currency projection curve at " + v.id_);
        }

        template <class T_> void ValidateMargin(const CcpBasisSwap_& swap, const CcpVenue_<T_>& v) {
            REQUIRE(v.averageMargin_.size() == swap.periods_.size(), "Expected one average margin balance per period at " + v.id_);
            for (const auto& im : v.averageMargin_)
                REQUIRE(std::isfinite(AAD::Value(im)) && AAD::Value(im) >= 0., "Expected finite nonnegative initial margin at " + v.id_);
        }

        template <class T_> void ValidateMarket(const CcpBasisSwap_& swap, const CcpBasisMarket_<T_>& m) {
            REQUIRE(m.today_.IsValid() && m.today_ <= swap.periods_.front().start_, "Expected valuation on or before the first CCP accrual");
            REQUIRE(m.receive_.id_ != m.pay_.id_, "Expected two different CCP identifiers");
            ValidateVenue(swap, m.receive_);
            ValidateVenue(swap, m.pay_);
            ValidateMargin(swap, m.receive_);
            ValidateMargin(swap, m.pay_);
        }

        template <class T_> struct Leg_ {
            T_ annuity_{0.}, swap_{0.}, base_{0.}, funding_{0.}, net_{0.};
        };

        template <class T_> T_ Factor(const Tape::DiscountCurve_<T_>& curve, const Date_& start, const Date_& end) {
            const T_ df = curve(start, end);
            REQUIRE(std::isfinite(AAD::Value(df)) && AAD::Value(df) > 0., "Expected a positive finite CCP curve factor");
            return df;
        }

        template <class T_> struct Observation_ {
            T_ receiveDf_, payDf_, receiveReturn_, payReturn_;
        };

        template <class T_> Observation_<T_> Observe(const CcpBasisMarket_<T_>& m, const CcpPeriod_& period) {
            const auto discount = [&](const auto& v) { return Factor(*v.discount_, m.today_, period.payment_); };
            const auto growth = [&](const auto& v) -> T_ { return 1. / Factor(*v.projection_, period.start_, period.end_) - 1.; };
            return {discount(m.receive_), discount(m.pay_), growth(m.receive_), growth(m.pay_)};
        }

        template <class T_> CcpBasisResult_<T_> Explain(const CcpBasisMarket_<T_>& m, const Leg_<T_>& r, const Leg_<T_>& p) {
            REQUIRE(AAD::Value(r.annuity_) > 0. && AAD::Value(p.annuity_) > 0., "Expected positive CCP annuities");
            const T_ quoted = m.receive_.fixedRate_ - m.pay_.fixedRate_;
            const T_ cost = r.funding_ + p.funding_;
            const T_ discount = p.base_ - r.base_, projection = p.swap_ - p.base_;
            const T_ gross = r.swap_ + p.swap_;
            const CcpBasisResult_<T_> result{r.annuity_,
                                             p.annuity_,
                                             quoted,
                                             cost / r.annuity_,
                                             (cost - discount - projection) / r.annuity_,
                                             quoted * r.annuity_,
                                             discount,
                                             projection,
                                             r.funding_,
                                             p.funding_,
                                             gross,
                                             r.net_ + p.net_};
            for (const auto* value : {&result.receiveAnnuity_, &result.payAnnuity_, &result.quotedBasis_, &result.fundingBasis_,
                                      &result.breakEvenBasis_, &result.quotePv_, &result.discountPv_, &result.projectionPv_,
                                      &result.receiveFundingPv_, &result.payFundingPv_, &result.grossPv_, &result.netPv_})
                REQUIRE(std::isfinite(AAD::Value(*value)), "Nonfinite CCP basis result");
            return result;
        }
    } // namespace

    template <class T_> CcpBasisResult_<T_> ValueCcpBasis(const CcpBasisSwap_& swap, const CcpBasisMarket_<T_>& market) {
        ValidateSwap(swap);
        ValidateMarket(swap, market);
        Leg_<T_> r, p;
        for (size_t i = 0; i < swap.periods_.size(); ++i) {
            const auto& period = swap.periods_[i];
            const auto obs = Observe(market, period);
            const double fixed = swap.notional_ * swap.fixedBasis_(period.start_, period.end_, nullptr);
            const double funding = swap.fundingBasis_(period.start_, period.end_, nullptr);
            // Reprice the pay-fixed quote with the receive venue's projection on each discount curve.
            const T_ reference = swap.notional_ * obs.receiveReturn_ - fixed * market.pay_.fixedRate_;
            r.annuity_ += fixed * obs.receiveDf_;
            p.annuity_ += fixed * obs.payDf_;
            r.base_ += reference * obs.receiveDf_;
            p.base_ += reference * obs.payDf_;
            r.swap_ += (fixed * market.receive_.fixedRate_ - swap.notional_ * obs.receiveReturn_) * obs.receiveDf_;
            p.swap_ += (swap.notional_ * obs.payReturn_ - fixed * market.pay_.fixedRate_) * obs.payDf_;
            r.funding_ += funding * market.receive_.averageMargin_[i] * market.receive_.fundingSpread_ * obs.receiveDf_;
            p.funding_ += funding * market.pay_.averageMargin_[i] * market.pay_.fundingSpread_ * obs.payDf_;
        }
        r.net_ = r.swap_ - r.funding_;
        p.net_ = p.swap_ - p.funding_;
        return Explain(market, r, p);
    }
    template CcpBasisResult_<> ValueCcpBasis(const CcpBasisSwap_&, const CcpBasisMarket_<>&);
    template CcpBasisResult_<AAD::Number_> ValueCcpBasis(const CcpBasisSwap_&, const CcpBasisMarket_<AAD::Number_>&);

    namespace {
        String_ Suffix(size_t i) { return CalibrationInternal::OrdinalText(i + 1); }

        String_ Statements(const CcpBasisSwap_& swap, const CcpPeriod_& p, size_t i) {
            using CalibrationInternal::NumberText;
            const auto accrual = NumberText(swap.fixedBasis_(p.start_, p.end_, nullptr));
            const auto funding = NumberText(swap.fundingBasis_(p.start_, p.end_, nullptr));
            const auto id = Suffix(i);
            String_ text = "ANNUITY PAYS N*" + accrual;
            text += "\nSWAPPV PAYS SIDE*N*(" + accrual + "*K-G" + id + ")";
            text += "\nBASEPV PAYS N*(R" + id + "-" + accrual + "*KP)";
            text += "\nIMCOST PAYS M" + id + "*" + funding + "*SPREAD";
            return text + "\nNET = SWAPPV-IMCOST";
        }

        Script::ScriptProduct_ Prepare(const CcpBasisSwap_& swap, const Script::ScriptProductData_& source) {
            const auto expected = NewCcpBasisScript(swap);
            REQUIRE(source.Name() == expected->Name() &&
                        std::equal(source.Dates().begin(), source.Dates().end(), expected->Dates().begin(), expected->Dates().end()) &&
                        source.EventTexts() == expected->EventTexts(),
                    "CCP script does not match the swap");
            REQUIRE(source.Settings().defaultIndex_.empty() && source.Settings().regressionFeatures_.empty(), "Unexpected CCP script settings");
            auto product = source.Product();
            product.PartitionEvents(swap.periods_.front().start_);
            product.PreProcess(false, true);
            return product;
        }

        std::map<String_, size_t> Slots(const Vector_<String_>& names) {
            std::map<String_, size_t> slots;
            for (size_t i = 0; i < names.size(); ++i)
                slots.emplace(names[i], i);
            return slots;
        }
    } // namespace

    Handle_<Script::ScriptProductData_> NewCcpBasisScript(const CcpBasisSwap_& swap) {
        ValidateSwap(swap);
        Vector_<Cell_> dates{Cell_("N"), Cell_("SIDE"), Cell_("K"), Cell_("KP"), Cell_("SPREAD")};
        Vector_<String_> text{CalibrationInternal::NumberText(swap.notional_), "1", "0", "0", "0"};
        for (size_t i = 0; i < swap.periods_.size(); ++i)
            for (const auto& key : {"G", "R", "M"}) {
                dates.emplace_back(key + Suffix(i));
                text.push_back("0");
            }
        for (size_t i = 0; i < swap.periods_.size(); ++i) {
            const auto& p = swap.periods_[i];
            dates.emplace_back(p.payment_);
            text.push_back(Statements(swap, p, i));
        }
        const auto name = "CCP." + String_(swap.currency_.String()) + "." + swap.index_ + "." + Date::ToString(swap.periods_.front().start_) + "." +
                          swap.fixedBasis_.String() + "." + swap.fundingBasis_.String();
        return Handle_<Script::ScriptProductData_>(new Script::ScriptProductData_(name, dates, text));
    }

    struct PreparedCcpBasisScript_::Data_ {
        struct PeriodSlots_ {
            size_t growth_, reference_, margin_;
        };
        CcpBasisSwap_ swap_;
        Script::ScriptProduct_ product_;
        Script::ScriptCompiled_ program_;
        size_t side_, rate_, payRate_, spread_, annuity_, leg_, base_, funding_, net_;
        Vector_<PeriodSlots_> periods_;

        Data_(const CcpBasisSwap_& swap, const Script::ScriptProductData_& source)
            : swap_(swap), product_(Prepare(swap, source)), program_(product_.Compile()) {
            const auto input = Slots(product_.ConstVarNames()), output = Slots(product_.VarNames());
            side_ = input.at("SIDE");
            rate_ = input.at("K");
            payRate_ = input.at("KP");
            spread_ = input.at("SPREAD");
            annuity_ = output.at("ANNUITY");
            leg_ = output.at("SWAPPV");
            base_ = output.at("BASEPV");
            funding_ = output.at("IMCOST");
            net_ = output.at("NET");
            for (size_t i = 0; i < swap.periods_.size(); ++i) {
                const auto id = Suffix(i);
                periods_.push_back({input.at("G" + id), input.at("R" + id), input.at("M" + id)});
            }
        }

        template <class T_, class E_>
        Leg_<T_> Evaluate(const CcpBasisMarket_<T_>& m, const Vector_<Observation_<T_>>& observations, bool receive, E_* state) const {
            const auto& v = receive ? m.receive_ : m.pay_;
            auto& inputs = state->ConstVarVals();
            inputs[side_] = receive ? 1. : -1.;
            inputs[rate_] = v.fixedRate_;
            inputs[payRate_] = m.pay_.fixedRate_;
            inputs[spread_] = v.fundingSpread_;
            AAD::Scenario_<T_> path(periods_.size());
            for (size_t i = 0; i < periods_.size(); ++i) {
                const auto& slots = periods_[i];
                const auto& obs = observations[i];
                inputs[slots.growth_] = receive ? obs.receiveReturn_ : obs.payReturn_;
                inputs[slots.reference_] = obs.receiveReturn_;
                inputs[slots.margin_] = v.averageMargin_[i];
                path[i].numeraire_ = 1. / (receive ? obs.receiveDf_ : obs.payDf_);
            }
            if constexpr (std::is_same_v<E_, Script::EvalState_<T_>>)
                program_.Evaluate(path, *state);
            else
                product_.Evaluate(path, *state);
            const auto& pv = state->VarVals();
            return {pv[annuity_], pv[leg_], pv[base_], pv[funding_], pv[net_]};
        }
    };

    PreparedCcpBasisScript_::PreparedCcpBasisScript_(const CcpBasisSwap_& swap, const Script::ScriptProductData_& source)
        : data_(std::make_shared<const Data_>(swap, source)) {}

    template <class T_> CcpBasisResult_<T_> PreparedCcpBasisScript_::Value(const CcpBasisMarket_<T_>& market, bool compiled) const {
        ValidateMarket(data_->swap_, market);
        Vector_<Observation_<T_>> observations;
        observations.reserve(data_->periods_.size());
        for (const auto& period : data_->swap_.periods_)
            observations.push_back(Observe(market, period));
        const auto run = [&](auto state) {
            const auto receive = data_->Evaluate(market, observations, true, &state);
            const auto pay = data_->Evaluate(market, observations, false, &state);
            return Explain(market, receive, pay);
        };
        return compiled ? run(data_->product_.BuildEvalState<T_>()) : run(data_->product_.BuildEvaluator<T_>());
    }
    template CcpBasisResult_<> PreparedCcpBasisScript_::Value(const CcpBasisMarket_<>&, bool) const;
    template CcpBasisResult_<AAD::Number_> PreparedCcpBasisScript_::Value(const CcpBasisMarket_<AAD::Number_>&, bool) const;
} // namespace Dal
