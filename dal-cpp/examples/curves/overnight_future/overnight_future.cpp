#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>
#include <string>
#include <vector>

#include <dal/curve/curveparameterization.hpp>
#include <dal/curve/overnightfuture.hpp>
#include <dal/math/aad/engine.hpp>
#include <dal/platform/initall.hpp>
#include <dal/storage/json.hpp>

#include "../../exampletable.hpp"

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

    void Show(const OvernightFutureSpec_& s, Examples::Table_* table, std::vector<Examples::PerfRow_>* perf) {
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
        const auto [delta, deltaMs] = Examples::TimedMedian([&] { return ScriptRisk(script, definition); }, 1, 5);
        const auto bump = [&](double f) { return future.Evaluate(*BuildDiscountCurveT<double>(definition, {f})).margin_; };
        REQUIRE(std::abs(delta - 5. * (bump(.04001) - bump(.03999))) < 1.e-6, "AAD margin sensitivity mismatch");
        const PreparedOvernightFuture_ settled(s, LAST_RELEASE, history);
        const auto finalValue = settled.Evaluate(*curve);
        REQUIRE(std::abs(PreparedOvernightFutureScript_(settled, *restored).Evaluate(*curve, true).margin_ - finalValue.margin_) < 1.e-6,
                "Settlement mismatch");
        table->AddRow({s.method_.String(), Examples::FmtFixed(value.price_, 6), Examples::FmtFixed(100. * recovered, 6),
                       Examples::FmtFixed(delta, 6), Examples::FmtFixed(finalValue.price_, 6), Examples::FmtFixed(finalValue.margin_, 6)});
        perf->push_back({std::string(s.method_.String()) + " script AAD delta", AAD::CurrentEngine().c_str(), "1 node", deltaMs, "median of 5"});
    }
} // namespace

int main() {
    RegisterAll_::Init();
    Examples::Table_ table("Overnight future projection, AAD delta, and settlement",
                           {Examples::LeftCol("Method", 10), Examples::RightCol("Projected", 10), Examples::RightCol("Fwd (%)", 10),
                            Examples::RightCol("Delta (USD/bp)", 14), Examples::RightCol("Settlement", 10), Examples::RightCol("Margin (USD)", 12)});
    std::vector<Examples::PerfRow_> perf;
    Show(Contract(OvernightFutureMethod_("Arithmetic")), &table, &perf);
    Show(Contract(OvernightFutureMethod_("Compound")), &table, &perf);
    table.Print();
    Examples::PrintPerformanceTable(perf);
}
