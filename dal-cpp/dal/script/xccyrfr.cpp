#include <dal/platform/platform.hpp>
#include <dal/platform/strict.hpp>

#include <dal/curve/compoundedoisproduct_internal.hpp>
#include <dal/curve/xccyrfr_internal.hpp>
#include <dal/indice/index/ir.hpp>
#include <dal/script/event.hpp>
#include <dal/script/xccyrfr.hpp>

namespace Dal::XccyRfrInternal {
    String_ Statement(const Plan_& plan, const Payment_& payment) {
        const auto& leg = plan.Terms(payment.foreign_);
        const auto& rows = plan.Leg(payment.foreign_).rows_;
        String_ text = payment.sign_ > 0. ? "PAY PAYS " : "PAY PAYS -";
        text += payment.foreign_ ? "NF" : "ND";
        if (payment.first_ != payment.last_) {
            text += "*(";
            const auto index = [&](size_t i, size_t) {
                const auto& r = rows[i];
                return Index::OvernightObservation_(
                           {leg.currency_, r.fixingIndex_, r.fixingIndex_, r.accrualStart_, r.accrualEnd_, r.rateStart_, r.rateEnd_, leg.basis_})
                    .Name();
            };
            CompoundedOisInternal::AppendProduct(rows, payment.first_, payment.last_, index, &text);
            text += "-1";
            if (payment.spreadAccrual_ > 0.)
                text += "+K*" + CalibrationInternal::NumberText(payment.spreadAccrual_);
            text += ")";
        }
        if (payment.foreign_)
            text += "*SPOT()";
        return text;
    }
} // namespace Dal::XccyRfrInternal

namespace Dal::Script {
    namespace {
        using namespace XccyRfrInternal;
        struct RfrStatement_ {
            const Node_* node_;
            Vector_<int> code_;
            Vector_<> constants_;
        };

        struct Observations_ {
            Vector_<ObservationRequest_> requests_;
            Vector_<> known_;

            void Bind(Node_* node, const Leg_& leg, const Payment_& payment, size_t sample, size_t* cursor) {
                if (auto* fix = dynamic_cast<NodeFix_*>(node)) {
                    const size_t i = (*cursor)++;
                    REQUIRE(i < payment.last_, "Unexpected overnight fixing in XCCY script");
                    const auto& row = leg.rows_[i];
                    const auto* on = dynamic_cast<const Index::OvernightObservation_*>(fix->index_.get());
                    REQUIRE(on && on->Spec().fixingKey_ == row.fixingIndex_ && on->Spec().rateStart_ == row.rateStart_ &&
                                on->Spec().rateEnd_ == row.rateEnd_ && fix->fixingDate_ == row.fixingTime_.Date(),
                            "XCCY script observation differs from the prepared RFR schedule");
                    ObservationRequest_ request{fix->index_, {row.fixingIndex_, row.fixingTime_}, {}, {}, {}, false};
                    if (leg.history_[i]) {
                        request.historical_ = true;
                        request.historyValueId_ = known_.size();
                        known_.push_back(*leg.history_[i]);
                    } else
                        request.modelSlot_ = ModelObservation_{sample, i - payment.first_};
                    fix->observationId_ = requests_.size();
                    requests_.push_back(std::move(request));
                }
                for (const auto& child : node->arguments_)
                    Bind(child.get(), leg, payment, sample, cursor);
            }
        };
    } // namespace

    struct PreparedXccyRfrScript_::Data_ {
        std::shared_ptr<const XccyRfrInternal::Plan_> plan_;
        size_t first_ = 0;
        std::unique_ptr<const ScriptProduct_> product_;
        std::unique_ptr<const ObservationPlan_> observations_;
        Vector_<RfrStatement_> statements_;

        explicit Data_(std::shared_ptr<const XccyRfrInternal::Plan_> plan) : plan_(std::move(plan)) {
            const auto& trade = plan_->trade_;
            Vector_<Cell_> dates{Cell_("ND"), Cell_("NF"), Cell_("K")};
            Vector_<String_> events{"0", "0", "0"};
            for (const auto& p : plan_->payments_) {
                if (p.date_ < plan_->valuation_.Date()) {
                    ++first_;
                    continue;
                }
                dates.emplace_back(p.date_);
                events.push_back(Statement(*plan_, p));
            }
            if (first_ == plan_->payments_.size())
                return;
            const std::map<String_, double> bindings{{"ND", trade.domestic_.notional_}, {"NF", trade.foreign_.notional_}, {"K", trade.spread_}};
            auto product = std::make_unique<ScriptProduct_>(dates, events, "PAY", bindings);
            product->IndexVariables();
            Observations_ observations;
            for (size_t event = 0; event < product->Events().size(); ++event) {
                for (const auto& node : product->Events()[event]) {
                    REQUIRE(first_ + statements_.size() < plan_->payments_.size(), "Unexpected RFR script payment");
                    const auto& p = plan_->payments_[first_ + statements_.size()];
                    REQUIRE(dynamic_cast<const NodePays_*>(node.get()) && p.date_ == product->EventDates()[event], "Invalid RFR script payment");
                    size_t cursor = p.first_;
                    observations.Bind(node.get(), plan_->Leg(p.foreign_), p, statements_.size(), &cursor);
                    REQUIRE(cursor == p.last_, "Missing overnight observation in XCCY script");
                    statements_.push_back({node.get(), {}, {}});
                }
            }
            REQUIRE(first_ + statements_.size() == plan_->payments_.size(), "Missing RFR script payment");
            observations_ = std::make_unique<ObservationPlan_>(std::move(observations.requests_), std::move(observations.known_));
            for (auto& statement : statements_) {
                Compiler_ compiler(false, observations_.get());
                statement.node_->Accept(compiler);
                statement.code_ = compiler.TakeNodeStream();
                statement.constants_ = compiler.TakeConstStream();
            }
            product_ = std::move(product);
        }

        template <class T_> AAD::Scenario_<T_> Samples(const Inputs_<T_>& inputs, const T_& spot) const {
            AAD::Scenario_<T_> samples(statements_.size());
            for (size_t i = 0; i < samples.size(); ++i) {
                const auto& p = plan_->payments_[first_ + i];
                auto& sample = samples[i];
                sample.Initialize();
                const T_ df = inputs.Discount(false, p.date_);
                sample.numeraire_ = 1. / df;
                if (p.foreign_)
                    sample.spot_ = spot * inputs.Discount(true, p.date_) / df;
                sample.observations_.Resize(p.last_ - p.first_);
                for (size_t j = p.first_; j < p.last_; ++j)
                    if (!plan_->Leg(p.foreign_).history_[j])
                        sample.observations_[j - p.first_] = inputs.Rate(p.foreign_, j);
            }
            return samples;
        }

        template <class T_> Vector_<T_> Constants(const T_& spread) const {
            Vector_<T_> constants;
            for (size_t i = 0; i < product_->ConstVarNames().size(); ++i)
                constants.push_back(product_->ConstVarNames()[i] == "K" ? spread : T_(product_->ConstVarValues()[i]));
            return constants;
        }

        template <class T_> XccyRfrResult_<T_> Evaluate(const XccyRfrMarket_<T_>& market, bool compiled, const T_& spread) const {
            const XccyRfrInternal::Inputs_<T_> inputs(*plan_, market, spread);
            XccyRfrResult_<T_> result{{}, T_(0.), spread, T_(0.)};
            if (statements_.empty())
                return result;
            const auto samples = Samples(inputs, market.cash_.fxSpot_);
            const Vector_<> seed(product_->VarNames().size(), 0.);
            const auto constants = Constants(spread);
            const auto record = [&](size_t i, const T_& pv) {
                const auto& p = plan_->payments_[first_ + i];
                const auto& sample = samples[i];
                const T_ factor = (p.foreign_ ? sample.spot_ : T_(1.)) / sample.numeraire_;
                inputs.Add(p, pv, factor, &result);
            };
            if (compiled) {
                EvalState_<T_> state(seed, constants, 0, 0.);
                state.observations_ = observations_.get();
                state.scenario_ = &samples;
                for (size_t i = 0; i < statements_.size(); ++i) {
                    const auto& s = statements_[i];
                    state.Init();
                    Detail::EvalCompiledEvents<true>(
                        1, [&](size_t) { return Detail::CompiledEventView_<T_>{s.code_, s.constants_, samples[i]}; }, &state);
                    record(i, state.VarVals()[product_->PayOffIdx()]);
                }
            } else {
                Evaluator_<T_> evaluator(seed, constants);
                evaluator.SetObservations(observations_.get());
                evaluator.SetScenario(&samples);
                for (size_t i = 0; i < statements_.size(); ++i) {
                    evaluator.Init();
                    evaluator.SetCurEvt(i);
                    statements_[i].node_->Accept(evaluator);
                    record(i, evaluator.VarVals()[product_->PayOffIdx()]);
                }
            }
            return result;
        }
    };

    PreparedXccyRfrScript_::PreparedXccyRfrScript_(const PreparedXccyRfr_& prepared) : data_(std::make_shared<const Data_>(prepared.plan_)) {}

    template <class T_> XccyRfrResult_<T_> PreparedXccyRfrScript_::Evaluate(const XccyRfrMarket_<T_>& market, bool compiled, const T_& spread) const {
        return data_->Evaluate(market, compiled, spread);
    }

    template <class T_> XccyRfrResult_<T_> PreparedXccyRfrScript_::Evaluate(const XccyRfrMarket_<T_>& market, bool compiled) const {
        return Evaluate(market, compiled, T_(data_->plan_->trade_.spread_));
    }

    template XccyRfrResult_<double> PreparedXccyRfrScript_::Evaluate(const XccyRfrMarket_<double>&, bool, const double&) const;
    template XccyRfrResult_<AAD::Number_> PreparedXccyRfrScript_::Evaluate(const XccyRfrMarket_<AAD::Number_>&, bool, const AAD::Number_&) const;
    template XccyRfrResult_<double> PreparedXccyRfrScript_::Evaluate(const XccyRfrMarket_<double>&, bool) const;
    template XccyRfrResult_<AAD::Number_> PreparedXccyRfrScript_::Evaluate(const XccyRfrMarket_<AAD::Number_>&, bool) const;
} // namespace Dal::Script
