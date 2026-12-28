#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>

#include <dal/curve/xccycash.hpp>
#include <dal/curve/xccyswitch.hpp>
#include <dal/math/aad/aad.hpp>
#include <dal/math/aad/jitrecord.hpp>
#include <dal/time/dateutils.hpp>

namespace Dal {
    XccyCashCollateral_ XccyCashSchedule_::Route(const Vector_<XccyCashPeriod_>& periods) {
        REQUIRE(!periods.empty(), "An XCCY cash schedule requires at least one period");
        auto result = periods.front().collateral_;
        result.agreement_ = "SWITCH/1";
        Date_ start = periods.front().start_;
        for (const auto& period : periods) {
            REQUIRE(period.start_.IsValid() && period.start_ < period.end_, "Expected increasing XCCY cash period dates");
            REQUIRE(period.start_ == start, "XCCY cash periods must be contiguous and ordered");
            REQUIRE(!period.collateral_.IsScheduled(), "An XCCY cash period requires a single agreement");
            result.agreement_ += "/" + Date::ToString(start) + "/" + period.collateral_.Currency().String() + "/" + period.collateral_.Agreement();
            start = period.end_;
        }
        result.agreement_ += "/" + Date::ToString(start);
        return result;
    }

    XccyCashSchedule_::XccyCashSchedule_(Vector_<XccyCashPeriod_> periods) : periods_(std::move(periods)), collateral_(Route(periods_)) {}

    XccyCashSchedule_ XccyCashSchedule_::FromRoute(const String_& route) {
        const auto fields = String::Split(route, '/', true);
        REQUIRE(fields.size() >= 6 && fields.size() % 3 == 0 && fields[0] == "SWITCH" && fields[1] == "1",
                "Expected an XCCY cash schedule route");
        const auto date = [](const String_& text) {
            REQUIRE(text.size() == 10 && text[4] == '-' && text[7] == '-', "Expected YYYY-MM-DD in XCCY cash schedule");
            return Date::FromString(text);
        };
        Vector_<XccyCashPeriod_> periods;
        Date_ start = date(fields[2]);
        for (size_t i = 3; i < fields.size(); i += 3) {
            const Date_ end = date(fields[i + 2]);
            periods.push_back({start, end, {Ccy_(fields[i]), fields[i + 1]}});
            start = end;
        }
        XccyCashSchedule_ result(std::move(periods));
        const auto& key = result.Collateral().Agreement();
        REQUIRE(std::equal(key.begin(), key.end(), route.begin(), route.end()), "Expected canonical XCCY cash schedule");
        return result;
    }

    XccyCashCollateral_ XccyCashCollateral_::FromRoute(const Ccy_& currency, const String_& route) {
        if (route.find('/') == String_::npos)
            return {currency, route};
        const auto schedule = XccyCashSchedule_::FromRoute(route);
        REQUIRE(currency == schedule.Collateral().Currency(), "XCCY cash schedule requires the initial collateral currency");
        return schedule.Collateral();
    }

    namespace {
        template <class T_> class ScheduledDiscount_ final : public Tape::DiscountCurve_<T_> {
        public:
            struct Segment_ {
                Date_ end_;
                Handle_<Tape::DiscountCurve_<T_>> curve_;
                T_ prefix_ = T_(1.);
            };

        private:
            Date_ valuation_;
            Vector_<Segment_> segments_;

            static T_ Checked(const T_& value) {
                REQUIRE(AAD::Value(value) > 0. && std::isfinite(AAD::Value(value)), "Invalid XCCY scheduled discount factor");
                return value;
            }

            T_ Factor(const Date_& date) const {
                if (date == valuation_)
                    return T_(1.);
                // A payment on a boundary stops before any interest accrues under the next agreement.
                const auto it = std::lower_bound(segments_.begin(), segments_.end(), date,
                                                 [](const Segment_& segment, const Date_& t) { return segment.end_ < t; });
                const auto start = it == segments_.begin() ? valuation_ : (it - 1)->end_;
                return Checked(it->prefix_ * (*it->curve_)(start, date));
            }

        public:
            ScheduledDiscount_(const String_& name, const Ccy_& currency, const Date_& valuation, Vector_<Segment_> segments)
                : Tape::DiscountCurve_<T_>(name, currency.String()), valuation_(valuation), segments_(std::move(segments)) {
                Date_ start = valuation;
                T_ prefix(1.);
                for (size_t i = 0; i < segments_.size(); ++i) {
                    auto& segment = segments_[i];
                    REQUIRE(segment.curve_ && segment.curve_->ccy_ == currency, "Expected XCCY scheduled curve in the payment currency");
                    segment.prefix_ = prefix;
                    if (i + 1 < segments_.size())
                        prefix = Checked(prefix * (*segment.curve_)(start, segment.end_));
                    start = segment.end_;
                }
            }

            T_ operator()(const Date_& from, const Date_& to) const override {
                REQUIRE(std::min(from, to) >= valuation_ && std::max(from, to) <= segments_.back().end_,
                        "XCCY discount dates outside the remaining cash schedule");
                if (from == to)
                    return T_(1.);
                const T_ end = Factor(to);
                if (from == valuation_)
                    return end;
                return Checked(end / Factor(from));
            }

            void Poll(Vector_<const YCComponent_*>* all) const override {
                all->push_back(this);
                for (const auto& segment : segments_)
                    segment.curve_->Poll(all);
            }

            void Poll(YCComponent_::substitutions_t* all) const override {
                for (const auto& segment : segments_) {
                    (*all)[segment.curve_.get()] = handle_cast<YCComponent_>(segment.curve_);
                    segment.curve_->Poll(all);
                }
            }

            std::unique_ptr<YCComponent_> Clone(const String_& name, const YCComponent_::substitutions_t& changes) const override {
                auto segments = segments_;
                for (auto& segment : segments) {
                    const auto it = changes.find(segment.curve_.get());
                    if (it != changes.end())
                        segment.curve_ = handle_cast<Tape::DiscountCurve_<T_>>(it->second);
                }
                return std::make_unique<ScheduledDiscount_>(name, this->ccy_, valuation_, std::move(segments));
            }

            void Write(Archive::Store_&) const override { THROW("Archive the XCCY script and rebind the scheduled market"); }
        };
    } // namespace

    template <class T_>
    XccyCashCurveBook_<T_>
    XccyCashCurveBook_<T_>::Scheduled(const XccyCashSchedule_& schedule, const CurrencyPair_& pair, const Date_& valuation) const {
        const auto& periods = schedule.Periods();
        REQUIRE(!periods.empty(), "An XCCY cash schedule requires at least one period");
        REQUIRE(valuation >= periods.front().start_ && valuation <= periods.back().end_, "Valuation date outside the XCCY cash schedule");
        const auto& route = schedule.Collateral();
        XccyCashCurveBook_ result;
        for (const auto& currency : {pair.domestic_, pair.foreign_}) {
            Vector_<typename ScheduledDiscount_<T_>::Segment_> segments;
            for (const auto& period : periods) {
                if (period.end_ <= valuation && period.end_ != periods.back().end_)
                    continue;
                const auto& routes = Find(period.collateral_);
                const auto& curve = routes.Block(currency).Discount(CollateralType_::Value_::OIS);
                const auto it = std::find_if(routes.curves_.begin(), routes.curves_.end(), [&](const Curve_& c) { return c.get() == &curve; });
                REQUIRE(it != routes.curves_.end(), "Missing XCCY cash discount handle");
                segments.push_back({period.end_, *it});
            }
            result.InsertDiscount(route, Curve_(new ScheduledDiscount_<T_>("scheduled", currency, valuation, std::move(segments))));
        }
        result.routes_.at({route.Currency(), route.Agreement()}).scheduleDate_ = valuation;
        return result;
    }

    template XccyCashCurveBook_<> XccyCashCurveBook_<>::Scheduled(const XccyCashSchedule_&, const CurrencyPair_&, const Date_&) const;
    template XccyCashCurveBook_<AAD::Number_>
    XccyCashCurveBook_<AAD::Number_>::Scheduled(const XccyCashSchedule_&, const CurrencyPair_&, const Date_&) const;
    template XccyCashCurveBook_<AAD::Jit::RecordNumber_>
    XccyCashCurveBook_<AAD::Jit::RecordNumber_>::Scheduled(const XccyCashSchedule_&, const CurrencyPair_&, const Date_&) const;
} // namespace Dal
