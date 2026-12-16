#include <dal/platform/platform.hpp>

#include <dal/calibration/validation_internal.hpp>
#include <dal/curve/overnightfuture.hpp>

namespace Dal {
#include <dal/auto/MG_OvernightFutureMethod_enum.inc>
    namespace {
        using CalibrationInternal::NumberText;
        using CalibrationInternal::OrdinalText;
        struct Row_ {
            Date_ start_, end_;
            double weight_, accrual_;
            std::optional<double> historical_;
        };

        void ValidateDates(const OvernightFutureSpec_& s, const DateTime_& valuation) {
            REQUIRE(s.start_.IsValid() && s.end_.IsValid() && s.start_ < s.end_, "Invalid overnight future delivery period");
            REQUIRE(s.settlement_.IsValid() && s.end_ <= s.settlement_, "Invalid overnight future settlement");
            REQUIRE(valuation.IsValid() && valuation.Date() <= s.settlement_, "Expected a live overnight future");
        }

        void Validate(const OvernightFutureSpec_& s, const DateTime_& valuation) {
            REQUIRE(s.currency_.String() && !s.index_.empty() && s.method_.String(), "Expected overnight future identifiers and method");
            REQUIRE(s.basis_ == DayBasis_("ACT_360") || s.basis_ == DayBasis_("ACT_365F"), "Expected an overnight day basis");
            ValidateDates(s, valuation);
            REQUIRE(std::isfinite(s.contracts_) && s.contracts_ != 0. && std::isfinite(s.referencePrice_), "Invalid overnight future position");
            REQUIRE(std::isfinite(s.pointValue_) && s.pointValue_ > 0., "Invalid overnight future point value");
            REQUIRE(!s.observations_.empty(), "Expected overnight future observations");
        }

        Row_ Resolve(const OvernightFutureSpec_& s,
                     const OvernightFutureObservation_& o,
                     const DateTime_& valuation,
                     const MarketFixingSnapshot_& history) {
            REQUIRE(o.rateStart_.IsValid() && o.rateEnd_.IsValid() && o.rateStart_ < o.rateEnd_, "Invalid overnight rate period");
            REQUIRE(o.publication_.IsValid() && o.publication_.Date() >= o.rateStart_ && o.publication_.Date() <= s.settlement_,
                    "Invalid overnight publication time");
            const auto start = std::max(s.start_, o.rateStart_), end = std::min(s.end_, o.rateEnd_);
            REQUIRE(start < end, "Overnight observation outside delivery period");
            Row_ row{o.rateStart_, o.rateEnd_, s.basis_(start, end, nullptr), s.basis_(o.rateStart_, o.rateEnd_, nullptr), {}};
            if (o.publication_ <= valuation)
                row.historical_ = history.Find(s.index_, o.publication_);
            REQUIRE(row.historical_ || o.publication_ >= valuation, "Missing published overnight rate");
            return row;
        }

        template <class T_> T_ Rate(const Row_& row, const Tape::DiscountCurve_<T_>& curve, bool compound) {
            T_ rate;
            if (row.historical_)
                rate = T_(*row.historical_);
            else {
                const auto factor = curve(row.start_, row.end_);
                REQUIRE(std::isfinite(AAD::Value(factor)) && AAD::Value(factor) > 0., "Invalid overnight projection factor");
                rate = (1. / factor - 1.) / row.accrual_;
            }
            REQUIRE(std::isfinite(AAD::Value(rate)), "Nonfinite overnight rate");
            REQUIRE(!compound || 1. + row.weight_ * AAD::Value(rate) > 0., "Invalid overnight compound growth");
            return rate;
        }
        template <class T_> OvernightFutureValue_<T_> Checked(const T_& price, const T_& margin) {
            REQUIRE(std::isfinite(AAD::Value(price)) && std::isfinite(AAD::Value(margin)), "Nonfinite overnight future value");
            return {price, margin};
        }

        String_ Name(size_t i) { return "ONRATE" + OrdinalText(i); }

        String_ Identity(const OvernightFutureSpec_& s) {
            using namespace CalibrationInternal;
            const auto observations = Array(s.observations_, [](const auto& r) {
                return Obj({{"from", Num(Date::ToExcel(r.rateStart_))},
                            {"to", Num(Date::ToExcel(r.rateEnd_))},
                            {"publication", Num(Date::ToExcel(r.publication_.Date()))},
                            {"time", Num(r.publication_.Frac())}});
            });
            return "ONFUTURE." + Fingerprint(Obj({{"index", Str(s.index_)},
                                                  {"ccy", Str(s.currency_.String())},
                                                  {"method", Str(s.method_.String())},
                                                  {"start", Num(Date::ToExcel(s.start_))},
                                                  {"end", Num(Date::ToExcel(s.end_))},
                                                  {"settlement", Num(Date::ToExcel(s.settlement_))},
                                                  {"basis", Str(s.basis_.String())},
                                                  {"observations", observations},
                                                  {"contracts", Num(s.contracts_)},
                                                  {"pointValue", Num(s.pointValue_)},
                                                  {"reference", Num(s.referencePrice_)}}));
        }
    } // namespace

    struct PreparedOvernightFuture_::Data_ {
        Ccy_ currency_;
        Date_ today_, settlement_;
        String_ identity_;
        double delta_, scale_, reference_;
        bool compound_, projected_ = false;
        Vector_<Row_> rows_;

        Data_(const OvernightFutureSpec_& s, const DateTime_& valuation, const MarketFixingSnapshot_& history)
            : currency_(s.currency_), today_(valuation.Date()), settlement_(s.settlement_), delta_(s.basis_(s.start_, s.end_, nullptr)),
              scale_(s.contracts_ * s.pointValue_), reference_(s.referencePrice_), compound_(s.method_ == OvernightFutureMethod_::Value_::Compound) {
            REQUIRE(std::isfinite(scale_), "Invalid overnight future multiplier");
            REQUIRE(s.observations_.front().rateStart_ <= s.start_ && s.end_ <= s.observations_.back().rateEnd_, "Incomplete overnight coverage");
            DateTime_ previous;
            for (const auto& observation : s.observations_) {
                const auto row = Resolve(s, observation, valuation, history);
                if (!rows_.empty()) {
                    REQUIRE(rows_.back().end_ == row.start_, "Noncontiguous overnight delivery periods");
                    REQUIRE(previous < observation.publication_, "Expected increasing overnight publication times");
                }
                previous = observation.publication_;
                rows_.push_back(row);
                if (!row.historical_)
                    projected_ = true;
            }
            identity_ = Identity(s);
        }

        void Check(const Ccy_& currency, double adjustment) const {
            REQUIRE(currency == currency_, "Overnight future forecast currency mismatch");
            REQUIRE(std::isfinite(adjustment) && (projected_ || adjustment == 0.), "Invalid adjustment for overnight future");
        }

        String_ Event() const {
            String_ event = compound_ ? "ACCUM = 1" : "ACCUM = 0";
            for (size_t i = 0; i < rows_.size(); ++i) {
                const auto term = NumberText(rows_[i].weight_) + "*" + Name(i);
                event += "\nACCUM = ACCUM " + (compound_ ? "*(1+" + term + ")" : "+" + term);
            }
            event += "\nQUOTE = 100*(1+ADJUSTMENT-(" + String_(compound_ ? "ACCUM-1" : "ACCUM") + ")/" + NumberText(delta_) + ")";
            return event + "\nMARGIN PAYS (" + NumberText(scale_) + ")*(QUOTE-(" + NumberText(reference_) + "))";
        }
    };

    PreparedOvernightFuture_::PreparedOvernightFuture_(const OvernightFutureSpec_& spec,
                                                       const DateTime_& valuation,
                                                       const MarketFixingSnapshot_& history) {
        Validate(spec, valuation);
        data_ = std::make_shared<const Data_>(spec, valuation, history);
    }

    template <class T_>
    OvernightFutureValue_<T_> PreparedOvernightFuture_::Evaluate(const Tape::DiscountCurve_<T_>& curve, const T_& adjustment) const {
        const auto& d = *data_;
        d.Check(curve.ccy_, AAD::Value(adjustment));
        T_ total(0.);
        for (const auto& row : d.rows_) {
            const T_ term = row.weight_ * Rate(row, curve, d.compound_);
            // Accumulate growth minus one directly to retain small coupon amounts.
            if (d.compound_)
                total += (1. + total) * term;
            else
                total += term;
        }
        const T_ price = 100. * (1. + (d.projected_ ? adjustment : T_(0.)) - total / d.delta_);
        const T_ margin = d.scale_ * (price - d.reference_);
        return Checked(price, margin);
    }

    Handle_<Script::ScriptProductData_> PreparedOvernightFuture_::Export(const DiscountCurve_& curve, double adjustment) const {
        const auto& d = *data_;
        d.Check(curve.ccy_, adjustment);
        Vector_<Cell_> dates{Cell_("ADJUSTMENT")};
        Vector_<String_> texts{NumberText(adjustment)};
        for (size_t i = 0; i < d.rows_.size(); ++i) {
            dates.push_back(Cell_(Name(i)));
            texts.push_back(NumberText(Rate(d.rows_[i], curve, d.compound_)));
        }
        dates.push_back(Cell_(d.settlement_));
        texts.push_back(d.Event());
        return Handle_<Script::ScriptProductData_>(new Script::ScriptProductData_(d.identity_, dates, texts));
    }

    namespace {
        size_t Slot(const Vector_<String_>& names, const String_& name) {
            const auto it = std::find(names.begin(), names.end(), name);
            REQUIRE(it != names.end(), "Missing overnight future script variable");
            return static_cast<size_t>(it - names.begin());
        }
    } // namespace
    struct PreparedOvernightFutureScript_::Data_ {
        std::shared_ptr<const PreparedOvernightFuture_::Data_> future_;
        Script::ScriptProduct_ product_;
        Script::ScriptCompiled_ compiled_;
        Vector_<size_t> rates_;
        size_t adjustment_, quote_;

        Script::ScriptCompiled_ Prepare(const Script::ScriptProductData_& source) {
            const auto& d = *future_;
            const auto& dates = source.Dates();
            REQUIRE(source.Name() == d.identity_, "Overnight future script contract mismatch");
            REQUIRE(dates.size() == d.rows_.size() + 2 && dates.front() == String_("ADJUSTMENT") && dates.back() == Cell_(d.settlement_),
                    "Unexpected overnight future script inputs");
            REQUIRE(source.EventTexts().back() == d.Event(), "Overnight future script payoff mismatch");
            for (size_t i = 0; i < d.rows_.size(); ++i)
                REQUIRE(dates[i + 1] == Name(i), "Overnight future script rate mismatch");
            product_.PartitionEvents(d.today_);
            product_.PreProcess(false, false);
            return product_.Compile();
        }
        Data_(const PreparedOvernightFuture_& future, const Script::ScriptProductData_& source)
            : future_(future.data_), product_(source.Product()), compiled_(Prepare(source)),
              adjustment_(Slot(product_.ConstVarNames(), "ADJUSTMENT")), quote_(Slot(product_.VarNames(), "QUOTE")) {
            for (size_t i = 0; i < future_->rows_.size(); ++i)
                rates_.push_back(Slot(product_.ConstVarNames(), Name(i)));
        }
    };

    PreparedOvernightFutureScript_::PreparedOvernightFutureScript_(const PreparedOvernightFuture_& future, const Script::ScriptProductData_& source)
        : data_(std::make_shared<const Data_>(future, source)) {}

    template <class T_>
    OvernightFutureValue_<T_>
    PreparedOvernightFutureScript_::Evaluate(const Tape::DiscountCurve_<T_>& curve, bool compiled, const T_& adjustment) const {
        const auto& state = *data_;
        const auto& d = *state.future_;
        d.Check(curve.ccy_, AAD::Value(adjustment));
        AAD::Scenario_<T_> path(1);
        path[0].numeraire_ = T_(1.);
        const auto run = [&](auto evaluator, const auto& program) {
            auto& inputs = evaluator.ConstVarVals();
            inputs[state.adjustment_] = d.projected_ ? adjustment : T_(0.);
            for (size_t i = 0; i < d.rows_.size(); ++i)
                inputs[state.rates_[i]] = Rate(d.rows_[i], curve, d.compound_);
            program.Evaluate(path, evaluator);
            const auto& values = evaluator.VarVals();
            return Checked(values[state.quote_], values[state.product_.PayOffIdx()]);
        };
        if (compiled)
            return run(state.product_.BuildEvalState<T_>(), state.compiled_);
        return run(state.product_.BuildEvaluator<T_>(), state.product_);
    }

    template OvernightFutureValue_<double> PreparedOvernightFuture_::Evaluate(const DiscountCurve_&, const double&) const;
    template OvernightFutureValue_<AAD::Number_> PreparedOvernightFuture_::Evaluate(const Tape::DiscountCurve_<AAD::Number_>&,
                                                                                    const AAD::Number_&) const;
    template OvernightFutureValue_<double> PreparedOvernightFutureScript_::Evaluate(const DiscountCurve_&, bool, const double&) const;
    template OvernightFutureValue_<AAD::Number_>
    PreparedOvernightFutureScript_::Evaluate(const Tape::DiscountCurve_<AAD::Number_>&, bool, const AAD::Number_&) const;
} // namespace Dal
