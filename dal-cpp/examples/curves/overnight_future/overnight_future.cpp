#include <dal/platform/platform.hpp>

#include <cmath>
#include <iomanip>
#include <iostream>

#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/overnightfuture.hpp>
#include <dal/platform/initall.hpp>
#include <dal/storage/json.hpp>

using namespace Dal;

namespace {
    const Date_ FIRST(2027, 1, 1), SECOND(2027, 1, 5), END(2027, 1, 6);
    const DateTime_ FIRST_RELEASE(SECOND, 9), LAST_RELEASE(END, 9);

    OvernightFutureSpec_ Contract(const OvernightFutureMethod_& method) {
        OvernightFutureSpec_ s;
        s.index_ = "USD-EXAMPLE-ON";
        s.currency_ = Ccy_("USD");
        s.method_ = method;
        s.basis_ = DayBasis_("ACT_360");
        s.start_ = FIRST;
        s.end_ = s.settlement_ = END;
        s.observations_ = {{FIRST, SECOND, FIRST_RELEASE}, {SECOND, END, LAST_RELEASE}};
        s.contracts_ = 2.;
        s.pointValue_ = 2500.;
        s.referencePrice_ = 96.;
        return s;
    }

    double ScriptRisk(const PreparedOvernightFutureScript_& script, const CurveDefinition_& definition) {
        auto* tape = AAD::Tape();
        AAD::Clear(*tape);
        auto nodes = RegisterCurveParameters({.04});
        AAD::NewRecording(*tape);
        const auto curve = BuildDiscountCurveT<AAD::Number_>(definition, nodes);
        auto result = script.Evaluate(*curve, true);
        AAD::Adjoint(result.margin_) = 1.;
        AAD::PropagateToStart(*tape);
        const double delta = AAD::AdjointValue(nodes[0]) * 1.e-4;
        AAD::Clear(*tape);
        return delta;
    }

    void Show(const OvernightFutureSpec_& s) {
        const auto definition = MakeCurveDefinition("forecast", "USD", CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD,
                                                    LogDfScheme_::Value_::LOG_LINEAR, {END}, SECOND, DayBasis_("ACT_365F"));
        const auto curve = BuildDiscountCurveT<double>(definition, {.04});
        const MarketFixingSnapshot_ history({{s.index_, {{FIRST_RELEASE, .036}, {LAST_RELEASE, .054}}}});
        const PreparedOvernightFuture_ future(s, FIRST_RELEASE, history);
        const auto source = future.Export(*curve);
        const auto restored = handle_cast<Script::ScriptProductData_>(JSON::ReadString(JSON::WriteString(*source), false));
        const PreparedOvernightFutureScript_ script(future, *restored);
        const auto value = future.Evaluate(*curve);
        for (const bool compiled : {false, true})
            REQUIRE(std::abs(script.Evaluate(*curve, compiled).margin_ - value.margin_) < 1.e-6, "Script margin mismatch");

        const bool compound = s.method_ == OvernightFutureMethod_::Value_::Compound;
        const double accrued = (1. - value.price_ / 100.) * 5. / 360.;
        const double last = (accrued - .036 * 4. / 360.) / (compound ? 1. + .036 * 4. / 360. : 1.);
        const double recovered = 365. * std::log1p(last);
        REQUIRE(std::abs(recovered - .04) < 1.e-10, "Failed to recover the forward from price points");
        const double delta = ScriptRisk(script, definition);
        const auto bump = [&](double f) { return future.Evaluate(*BuildDiscountCurveT<double>(definition, {f})).margin_; };
        REQUIRE(std::abs(delta - 5. * (bump(.04001) - bump(.03999))) < 1.e-6, "AADET margin sensitivity mismatch");
        const PreparedOvernightFuture_ settled(s, LAST_RELEASE, history);
        const auto finalValue = settled.Evaluate(*curve);
        REQUIRE(std::abs(PreparedOvernightFutureScript_(settled, *restored).Evaluate(*curve, true).margin_ - finalValue.margin_) < 1.e-6,
                "Settlement mismatch");
        std::cout << s.method_.String() << "   projected " << value.price_ << " points   recovered " << 100. * recovered << "%   delta " << delta
                  << " USD/bp\n"
                  << "  settlement " << finalValue.price_ << " points   margin " << finalValue.margin_ << " USD\n";
    }
} // namespace

int main() {
    RegisterAll_::Init();
    std::cout << std::fixed << std::setprecision(6);
    Show(Contract(OvernightFutureMethod_("Arithmetic")));
    Show(Contract(OvernightFutureMethod_("Compound")));
}
