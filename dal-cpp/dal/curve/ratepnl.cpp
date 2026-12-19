#include <dal/platform/platform.hpp>

#include <cmath>
#include <set>

#include <dal/curve/ratepnl.hpp>

namespace Dal {
    Date_ EventRateSnapshot_::Date() const {
        const auto today = discount_.KnotDates().front();
        REQUIRE(spread_.KnotDates().front() == today, "Expected both event curves to start on the valuation date");
        return today;
    }

    namespace {
        void ValidatePosition(const TermPnlPosition_& p, const Date_& start, const Date_& end) {
            REQUIRE(std::isfinite(p.quantity_), "Invalid quantity for " + p.id_);
            REQUIRE(std::isfinite(p.entryCost_.value_or(0.)), "Invalid entry cost for " + p.id_);
            REQUIRE(std::isfinite(p.openingMark_.value_or(0.)) && std::isfinite(p.closingMark_.value_or(0.)), "Invalid mark for " + p.id_);
            REQUIRE(!p.entryCost_ || !p.openingMark_, "New trade has an opening mark for " + p.id_);
            REQUIRE(!p.closingMark_ || p.coupon_.payment_ != end, "Use settlement cash on the payment date for " + p.id_);
            REQUIRE(p.coupon_.fixing_ <= start || p.coupon_.fixing_ >= end, "Split the attribution at the intervening fixing for " + p.id_);
        }

        void ValidatePortfolio(const TermPnlRoutes_& routes, const Vector_<TermPnlPosition_>& positions, const Date_& start, const Date_& end) {
            const auto agreement = routes.collateral_.DiscountRoute();
            const auto base = routes.base_.FixingKey(), term = routes.term_.FixingKey();
            const auto supported = [&](const TermIndex_& index) {
                const auto key = index.FixingKey();
                REQUIRE(key == base || key == term, "Unknown term P&L index " + key);
            };
            std::set<String_> ids;
            for (const auto& p : positions) {
                REQUIRE(p.id_.find_first_not_of(" \n\t\r\v\f") != String_::npos, "Expected a nonblank term P&L position identifier");
                REQUIRE(ids.insert(p.id_).second, "Duplicate term P&L position " + p.id_);
                REQUIRE(p.coupon_.collateral_.DiscountRoute() == agreement, "Wrong term P&L agreement for " + p.id_);
                supported(p.coupon_.receive_);
                if (p.coupon_.pay_)
                    supported(*p.coupon_.pay_);
                ValidatePosition(p, start, end);
            }
        }

        TermCurveBook_ Market(const TermPnlRoutes_& routes, const EventRateSnapshot_& snapshot, const EventCurveRates_<>& fit) {
            const auto& csa = routes.collateral_;
            const String_ ccy(csa.currency_.String());
            const auto discount = snapshot.discount_.Build("Discount", ccy, fit.discount_);
            TermCurveBook_ book;
            book.AddDiscount(csa, discount);
            book.AddProjection(csa, routes.base_, discount);
            book.AddSpreadProjection(csa, routes.term_, routes.base_, snapshot.spread_.Build("Spread", ccy, fit.spread_));
            return book;
        }

        Vector_<> SyntheticQuotes(const TermCurveBook_& book, const TermPnlRoutes_& routes, const Vector_<EventRatePeriod_>& periods) {
            Vector_<> quotes;
            quotes.reserve(periods.size());
            for (const auto& period : periods) {
                const double df = period.projectTerm_ ? book.ProjectionFactor(routes.collateral_, routes.term_, period.start_, period.end_)
                                                      : book.Discount(routes.collateral_, period.start_, period.end_);
                quotes.push_back((1. / df - 1.) * 360. / (period.end_ - period.start_));
            }
            return quotes;
        }

        CurveInstrumentGeometry_ Geometry(const PreparedEventCurve_& curve) {
            CurveInstrumentGeometry_ g;
            g.today_ = curve.KnotDates().front();
            g.knotDates_ = curve.KnotDates();
            g.parameterization_ = CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD;
            return g;
        }

        struct RiskBinding_ {
            double quantity_;
            PreparedTermScript_ script_;
            bool spread_;
        };

        struct SyntheticMarket_ {
            TermCurveBook_ book_;
            CurveInstrumentCalibrationSpec_ discount_, spread_;
            Vector_<RiskBinding_> positions_;

            SyntheticMarket_(const TermPnlRoutes_& routes,
                             const EventRateSnapshot_& snapshot,
                             const EventCurveRates_<>& fit,
                             const Script::ScriptValuationSettings_& settings)
                : book_(Market(routes, snapshot, fit)), discount_(book_.Bind(routes.collateral_, {}, Geometry(snapshot.discount_))),
                  spread_(book_.Bind(routes.collateral_, routes.term_, Geometry(snapshot.spread_))) {
                discount_.valuation_ = spread_.valuation_ = settings;
            }

            void AddRisk(const TermPnlPosition_& position) {
                const auto instrument = NewTermCouponScriptInstrument(position.id_, position.coupon_);
                positions_.push_back({position.quantity_, {instrument, discount_}, false});
                if (position.coupon_.fixing_ > spread_.geometry_.today_)
                    positions_.push_back({position.quantity_, {instrument, spread_}, true});
            }
        };

        Vector_<> QuoteRisk(const EventRateSnapshot_& closing,
                            const PreparedEventCalibration_& plan,
                            const Vector_<>& synthetic,
                            const Vector_<RiskBinding_>& positions,
                            bool compiled) {
            Vector_<> result(synthetic.size(), 0.);
            if (positions.empty())
                return result;
            AAD::RecordingScope_ recording;
            Vector_<AAD::Number_> quotes(synthetic.size());
            for (size_t i = 0; i < quotes.size(); ++i)
                recording.RegisterInput(quotes[i], synthetic[i]);
            recording.StartRecording();
            const auto fit = plan.Record(&recording, quotes);
            const auto discount = closing.discount_.Forwards(fit.discount_), spread = closing.spread_.Forwards(fit.spread_);
            Vector_<AAD::Number_> roots;
            roots.reserve(positions.size());
            for (const auto& p : positions)
                roots.push_back(p.script_.Price(p.spread_ ? spread : discount, compiled));
            recording.FinishRecording();
            // Seed each layer's partial derivative of the same position PV.
            for (size_t i = 0; i < roots.size(); ++i)
                AAD::Adjoint(roots[i]) += positions[i].quantity_;
            recording.Reverse();
            for (size_t i = 0; i < quotes.size(); ++i)
                result[i] = 1.e-4 * AAD::Adjoint(quotes[i]);
            return result;
        }

        struct HeldValues_ {
            double opening_ = 0., beforeFixing_ = 0., afterFixing_ = 0., closing_ = 0.;
        };

        void AddClosing(const TermPnlPosition_& position, const Date_& date, double model, TermPnlResult_* result) {
            const double close = position.closingMark_.value_or(model);
            if (position.coupon_.payment_ == date)
                result->settledCash_ += close;
            else
                result->closing_ += close;
            if (position.entryCost_) {
                result->entryCost_ += *position.entryCost_;
                result->newTrades_ += close - *position.entryCost_;
            } else
                result->capture_ += close - model;
        }

        void Attribute(const HeldValues_& held,
                       double discount,
                       const EventRateSnapshot_& closing,
                       const Vector_<>& synthetic,
                       const Vector_<>& risk,
                       TermPnlResult_* result) {
            for (size_t i = 0; i < risk.size(); ++i) {
                const double move = (closing.quotes_[i] - synthetic[i]) * 1.e4;
                REQUIRE(std::isfinite(move) && std::isfinite(risk[i]), "Invalid term P&L bucket for " + closing.periods_[i].id_);
                result->buckets_.push_back({closing.periods_[i].id_, synthetic[i], move, risk[i], risk[i] * move});
                result->delta_ += risk[i] * move;
            }
            const double forward = held.opening_ / discount;
            result->theta_ = forward - held.opening_;
            result->interpolation_ = held.beforeFixing_ - forward;
            result->fixing_ = held.afterFixing_ - held.beforeFixing_;
            result->residual_ = held.closing_ - held.afterFixing_ - result->delta_;
            result->total_ = result->closing_ + result->settledCash_ - result->entryCost_ - result->opening_;
        }
    } // namespace

    TermPnlResult_ ExplainTermPnl(const TermPnlRoutes_& routes,
                                  const EventRateSnapshot_& opening,
                                  const EventRateSnapshot_& closing,
                                  const Vector_<TermPnlPosition_>& positions,
                                  const Handle_<MarketFixingSnapshot_>& fixings,
                                  bool compiled) {
        const auto start = opening.Date(), end = closing.Date();
        REQUIRE(start < end, "Expected increasing term P&L dates");
        REQUIRE(fixings, "Expected an explicit term P&L fixing snapshot");
        ValidatePortfolio(routes, positions, start, end);
        const PreparedEventCalibration_ first(opening.discount_, opening.spread_, opening.periods_),
            last(closing.discount_, closing.spread_, closing.periods_);
        const auto original = Market(routes, opening, first.Fit(opening.quotes_));
        const auto current = Market(routes, closing, last.Fit(closing.quotes_));
        const auto synthetic = SyntheticQuotes(original, routes, closing.periods_);
        const Script::ScriptValuationSettings_ atOpen{TodayFixingPolicy_::Value_::REQUIREHISTORICAL, start, fixings};
        const Script::ScriptValuationSettings_ atClose{TodayFixingPolicy_::Value_::REQUIREHISTORICAL, end, fixings};
        const Script::ScriptValuationSettings_ forecast{TodayFixingPolicy_::Value_::MODEL, end, fixings};
        SyntheticMarket_ market(routes, closing, last.Fit(synthetic), atClose);
        TermPnlResult_ result;
        HeldValues_ held;
        for (const auto& p : positions) {
            const double closingPv = p.quantity_ * current.Price(p.coupon_, atClose);
            REQUIRE(std::isfinite(closingPv), "Invalid closing value for " + p.id_);
            AddClosing(p, end, closingPv, &result);
            if (p.entryCost_)
                continue;
            const double openingPv = p.quantity_ * original.Price(p.coupon_, atOpen);
            const double mark = p.openingMark_.value_or(openingPv);
            result.opening_ += mark;
            result.capture_ += openingPv - mark;
            held.opening_ += openingPv;
            const double fixed = p.quantity_ * market.book_.Price(p.coupon_, atClose);
            held.beforeFixing_ += p.coupon_.fixing_ == end ? p.quantity_ * market.book_.Price(p.coupon_, forecast) : fixed;
            held.afterFixing_ += fixed;
            held.closing_ += closingPv;
            if (p.coupon_.payment_ > end)
                market.AddRisk(p);
        }
        const auto risk = QuoteRisk(closing, last, synthetic, market.positions_, compiled);
        Attribute(held, original.Discount(routes.collateral_, start, end), closing, synthetic, risk, &result);
        for (double amount : {result.total_, result.theta_, result.interpolation_, result.fixing_, result.delta_, result.capture_, result.newTrades_,
                              result.residual_})
            REQUIRE(std::isfinite(amount), "Invalid term P&L amount");
        return result;
    }
} // namespace Dal
