#include <dal/platform/platform.hpp>

#include <dal/calibration/validation_internal.hpp>
#include <dal/curve/curveinstrumentcontext_internal.hpp>
#include <dal/curve/termcurves_internal.hpp>

namespace Dal {
    using namespace CalibrationInternal;
    namespace {
        String_ ProjectionKey(const String_& discount, const Ccy_& currency, const TermIndex_& index) {
            REQUIRE(currency == index.currency_, "Expected the index and agreement currencies to match");
            return discount + "." + index.FixingKey();
        }

        TermCurveBindings_::Entry_
        Entry(const PeriodLength_& tenor, const Handle_<DiscountCurve_>& curve, const Handle_<DiscountCurve_>& base, const DiscountCurve_* target) {
            if (curve.get() == target)
                return {tenor, {}, base};
            if (base.get() == target)
                return {tenor, {}, curve};
            return {tenor, curve, base};
        }
    } // namespace

    TermCurveBook_::Curve_::Curve_(const Handle_<DiscountCurve_>& curve, const Ccy_& ccy) : handle_(curve) {
        REQUIRE(curve && curve->ccy_ == ccy, "Expected a non-null curve in the agreement currency");
        const auto* native = dynamic_cast<const CurveWithBase_<DiscountCurve_>*>(curve.get());
        REQUIRE(native && !native->Base(), "Register standalone term curves and express dependencies with AddSpreadProjection");
        domain_ = CurveInstrumentInternal::CurveDomain(*curve, Date::Minimum());
    }

    double TermCurveBook_::Curve_::Factor(const Date_& from, const Date_& to) const {
        REQUIRE(handle_, "Missing term discount curve");
        REQUIRE(domain_.first <= from && from <= to && to <= domain_.second, "Term curve does not cover the requested interval");
        const double df = (*handle_)(from, to);
        REQUIRE(std::isfinite(df) && df > 0., "Expected a positive finite term discount factor");
        return df;
    }

    String_ TermCollateral_::DiscountRoute() const {
        REQUIRE(currency_.String() && IsTermIdentifier(agreement_), "Expected a currency and uppercase term agreement identifier");
        REQUIRE(type_ == CollateralType_::Value_::OIS || type_ == CollateralType_::Value_::GC, "Expected OIS or GC collateral");
        return "TERM." + String_(currency_.String()) + "." + type_.String() + "." + agreement_;
    }

    String_ TermCollateral_::ProjectionRoute(const TermIndex_& index) const {
        return ProjectionKey(DiscountRoute(), currency_, index);
    }

    const TermCurveBook_::Market_& TermCurveBook_::Market(const String_& route) const {
        const auto found = markets_.find(Bytes(route));
        REQUIRE(found != markets_.end(), "Missing term agreement " + route);
        return found->second;
    }

    const TermCurveBook_::Projection_& TermCurveBook_::Find(const TermCollateral_& csa, const TermIndex_& index) const {
        const auto discount = csa.DiscountRoute();
        const auto& market = Market(discount);
        const auto route = ProjectionKey(discount, csa.currency_, index);
        const auto found = market.projections_.find(Bytes(route));
        REQUIRE(found != market.projections_.end(), "Missing term projection " + route);
        return found->second;
    }

    void TermCurveBook_::AddDiscount(const TermCollateral_& csa, const Handle_<DiscountCurve_>& curve) {
        const Curve_ entry(curve, csa.currency_);
        auto& discount = markets_[Bytes(csa.DiscountRoute())].discount_;
        REQUIRE(!discount.handle_, "Duplicate term discount route");
        discount = entry;
    }

    void TermCurveBook_::Insert(const TermCollateral_& csa, const Projection_& projection) {
        const auto discount = csa.DiscountRoute();
        const auto route = ProjectionKey(discount, csa.currency_, projection.index_);
        auto& projections = markets_[Bytes(discount)].projections_;
        const auto inserted = projections.emplace(Bytes(route), projection);
        REQUIRE(inserted.second, "Duplicate term projection " + route);
    }

    void TermCurveBook_::AddProjection(const TermCollateral_& csa, const TermIndex_& index, const Handle_<DiscountCurve_>& curve) {
        Insert(csa, {index, {curve, csa.currency_}, {}});
    }

    void TermCurveBook_::AddSpreadProjection(const TermCollateral_& csa,
                                             const TermIndex_& index,
                                             const TermIndex_& base,
                                             const Handle_<DiscountCurve_>& spread) {
        const auto& parent = Find(csa, base);
        REQUIRE(!parent.base_.handle_ && spread.get() != parent.curve_.handle_.get(), "Expected one independent spread over a direct projection");
        Insert(csa, {index, {spread, csa.currency_}, parent.curve_});
    }

    double TermCurveBook_::Discount(const TermCollateral_& csa, const Date_& from, const Date_& to) const {
        return Market(csa.DiscountRoute()).discount_.Factor(from, to);
    }

    double TermCurveBook_::ProjectionFactor(const TermCollateral_& csa, const TermIndex_& index, const Date_& from, const Date_& to) const {
        return Find(csa, index).Factor(from, to);
    }

    double TermCurveBook_::Forward(const TermCollateral_& csa, const Index::TermRate_& rate) const {
        const double df = Find(csa, rate.index_).Factor(rate.start_, rate.end_);
        const double forward = (1. / df - 1.) / rate.basis_(rate.start_, rate.end_, nullptr);
        REQUIRE(std::isfinite(forward), "Expected a finite term forward");
        return forward;
    }

    CurveInstrumentCalibrationSpec_
    TermCurveBook_::Bind(const TermCollateral_& csa, const std::optional<TermIndex_>& target, CurveInstrumentGeometry_ geometry) const {
        const auto route = csa.DiscountRoute();
        const auto& market = Market(route);
        const auto& discount = market.discount_.handle_;
        REQUIRE(discount, "Missing term discount " + route);
        const auto* active = target ? Find(csa, *target).curve_.handle_.get() : discount.get();
        REQUIRE(geometry.ccy_.empty() || Ccy_(geometry.ccy_) == csa.currency_, "Expected matching term geometry currency");
        REQUIRE(geometry.targetOvernightRoute_.empty() && !geometry.baseCurve_, "Term binding requires a standalone curve geometry");
        geometry.ccy_ = csa.currency_.String();
        geometry.targetCollateral_ = csa.type_;
        geometry.calibrateDiscountCurve_ = !target;
        geometry.targetTenor_ = target ? target->tenor_ : PeriodLength_();
        CurveInstrumentCalibrationSpec_ spec;
        spec.geometry_ = std::move(geometry);
        spec.valuation_.evaluationDate_ = spec.geometry_.today_;
        spec.valuation_.fixings_.reset(new MarketFixingSnapshot_());
        auto bindings = std::make_shared<TermCurveBindings_>();
        bindings->collateral_ = csa;
        bindings->targetRoute_ = target ? ProjectionKey(route, csa.currency_, *target) : route;
        bindings->entries_.emplace(Bytes(route), Entry({}, discount, {}, active));
        spec.market_.routes_.push_back({route, false, csa.type_, {}});
        for (const auto& [key, p] : market.projections_) {
            bindings->entries_.emplace(key, Entry(p.index_.tenor_, p.curve_.handle_, p.base_.handle_, active));
            spec.market_.routes_.push_back({String_(key), true, csa.type_, p.index_.tenor_});
        }
        bindings->Freeze();
        spec.market_.term_ = Handle_<TermCurveBindings_>(bindings);
        return spec;
    }

    void TermCurveBindings_::Validate(const CurveInstrumentCalibrationSpec_& spec) const {
        constexpr auto ERROR = "CalibrationContextMismatch";
        const auto& market = spec.market_;
        const auto& g = spec.geometry_;
        Check(!CurveInstrumentInternal::HasOvernightContext(spec) && market.discountCurves_.empty() && market.forwardCurves_.empty(), ERROR,
              "/market", "only bound term routes");
        Check(!g.baseCurve_ && g.ccy_ == collateral_.currency_.String() && g.targetCollateral_ == collateral_.type_, ERROR, "/geometry",
              "matching term collateral and currency");
        const auto& target = entries_.at(Bytes(targetRoute_));
        Check(g.calibrateDiscountCurve_ == !target.tenor_.String() && g.targetTenor_ == target.tenor_, ERROR, "/geometry",
              "matching term calibration target");
        ValidateRoutes(market.routes_);
    }

    void TermCurveBindings_::ValidateRoutes(const Vector_<CurveScriptRoute_>& routes) const {
        constexpr auto ERROR = "CalibrationContextMismatch";
        Check(routes.size() == entries_.size(), ERROR, "/routes", "complete term routes");
        for (const auto& route : routes) {
            const auto it = entries_.find(Bytes(route.id_));
            Check(it != entries_.end() && it->second.tenor_ == route.tenor_ && route.projection_ == bool(route.tenor_.String()) &&
                      route.collateral_ == collateral_.type_,
                  ERROR, "/routes", "matching term route", route.id_);
        }
    }
} // namespace Dal
