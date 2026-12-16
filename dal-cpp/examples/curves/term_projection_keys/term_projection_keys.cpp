#include <dal/platform/platform.hpp>

#include <cmath>
#include <iostream>

#include <dal/curve/curvescriptevaluation.hpp>
#include <dal/curve/scriptcurvequoterisk.hpp>
#include <dal/curve/termcurves.hpp>
#include <dal/platform/initall.hpp>

#include "../../floatformat.hpp"

using namespace Dal;

namespace {
    const Date_ START(2027, 1, 4), END(2027, 4, 4);
    const Ccy_ USD("USD");
    const TermIndex_ A{USD, "A", PeriodLength_("3M")}, B{USD, "B", PeriodLength_("3M")};
    const TermCollateral_ OIS{USD, CollateralType_("OIS"), "CSA1"}, GC{USD, CollateralType_("GC"), "CSA2"};

    CurveInstrumentGeometry_ Geometry() {
        CurveInstrumentGeometry_ g;
        g.today_ = START;
        g.knotDates_ = {END};
        g.parameterization_ = CurveParameterization_::Value_::PIECEWISE_CONSTANT_FWD;
        return g;
    }
    Handle_<DiscountCurve_> Flat(double rate) {
        const auto g = Geometry();
        const auto def = MakeCurveDefinition("flat", "USD", g.parameterization_, g.logDfScheme_, g.knotDates_, START, DayBasis::Act365F());
        return Handle_<DiscountCurve_>(BuildDiscountCurveT<double>(def, {rate}));
    }
    TermCurveBook_ Market() {
        TermCurveBook_ book;
        book.AddDiscount(OIS, Flat(.02));
        book.AddProjection(OIS, A, Flat(.04));
        book.AddProjection(OIS, B, Flat(.05));
        book.AddDiscount(GC, Flat(.03));
        book.AddProjection(GC, A, Flat(.041));
        book.AddProjection(GC, B, Flat(.051));
        return book;
    }
    TermCoupon_ Coupon(const TermCollateral_& csa, const TermIndex_& index) {
        return {csa, index, {}, START, START, END, END, DayBasis_("ACT_360"), 1.e6, .035};
    }
    double Delta(const Handle_<CalibrationInstrument_>& contract, const CurveInstrumentCalibrationSpec_& spec, double rate, double pv) {
        CurveScriptEvaluationRequest_ request;
        request.geometry_ = spec.geometry_;
        request.market_ = spec.market_;
        request.valuation_ = spec.valuation_;
        request.parameters_ = {rate};
        request.measureIds_ = {"Price"};
        request.derivativeMethod_ = CalibrationDerivative_::Value_::AAD;
        const auto result = EvaluateCurveScriptInstrument(contract, request);
        REQUIRE(std::abs(result.values_[0] - pv) < 1.e-6, "Script PV mismatch");
        return 1.e-4 * result.nativePartials_(0, 0);
    }
    void Show(const TermCurveBook_& book, const TermCollateral_& csa, const TermIndex_& index, double forecast, double discount) {
        const auto coupon = Coupon(csa, index);
        const auto spec = book.Bind(csa, index, Geometry());
        const auto contract = LoadCalibrationInstrumentJson(DumpCalibrationInstrumentJson(NewTermCouponScriptInstrument("coupon", coupon)));
        const double pv = book.Price(coupon, spec.valuation_);
        const PreparedTermScript_ script(contract, spec);
        for (const bool compiled : {false, true})
            REQUIRE(std::abs(script.Price<double>({forecast}, compiled) - pv) < 1.e-6, "Original payment script disagrees");
        const double df = Delta(contract, spec, forecast, pv);
        const double dd = Delta(contract, book.Bind(csa, {}, Geometry()), discount, pv);
        std::cout << csa.type_.String() << " " << index.family_.c_str() << "   " << ExampleFloat(pv, 6) << "    " << ExampleFloat(df, 6) << "    "
                  << ExampleFloat(dd, 6) << '\n';
    }
    void ShowBasisRisk(const TermCurveBook_& book) {
        auto coupon = Coupon(OIS, A);
        coupon.pay_ = B;
        coupon.strike_ = 0.;
        const auto basis = NewTermCouponScriptInstrument("basis", coupon);
        for (const auto& index : {A, B}) {
            auto spec = book.Bind(OIS, index, Geometry());
            const double forward = book.Forward(OIS, Index::TermRate_(index, START, END, coupon.basis_));
            const auto quote = NewCalibrationMarketQuote(index.family_, forward, CalibrationValueUnit_::Parse("Rate"));
            const auto calibration = NewTermCouponScriptInstrument("calibration", Coupon(OIS, index));
            spec.observations_ = {NewCalibrationObservation("rate", calibration, "ParRate", quote, 1.e-10)};
            CurveInstrumentCalibrationOptions_ options;
            options.jacobianMode_ = CalibrationDerivative_::Value_::AAD;
            const auto fit = CalibrateCurveInstruments(spec, options);
            const auto snapshot = NewScriptCurveQuoteRiskSnapshot(fit, {{1.e-12}, 1.e-10, 1.e-12});
            const auto risk = ValueCalibrationInstrumentWithQuoteRisk(basis, snapshot, spec);
            REQUIRE(risk.Available() && std::abs(risk.PV() - book.Price(coupon, spec.valuation_)) < 1.e-6, "Basis PV mismatch");
            std::cout << "OIS A-B   " << ExampleFloat(risk.PV(), 6) << " USD    " << index.family_.c_str() << " quote "
                      << ExampleFloat(risk.DV01()[0], 6) << " USD/bp\n";
        }
        TermCurveBook_ derived;
        derived.AddDiscount(OIS, Flat(.02));
        derived.AddProjection(OIS, A, Flat(.04));
        derived.AddSpreadProjection(OIS, B, A, Flat(.01));
        const double pv = derived.Price(coupon, derived.Bind(OIS, A, Geometry()).valuation_);
        std::cout << "B over A   base " << ExampleFloat(Delta(basis, derived.Bind(OIS, A, Geometry()), .04, pv), 6) << "    spread "
                  << ExampleFloat(Delta(basis, derived.Bind(OIS, B, Geometry()), .01, pv), 6) << " USD/bp\n";
    }
} // namespace

int main() {
    RegisterAll_::Init();
    const auto book = Market();
    std::cout << "CSA  3M  PV (USD)      forecast and discount (USD/bp)\n";
    Show(book, OIS, A, .04, .02);
    Show(book, OIS, B, .05, .02);
    Show(book, GC, A, .041, .03);
    Show(book, GC, B, .051, .03);
    ShowBasisRisk(book);
}
