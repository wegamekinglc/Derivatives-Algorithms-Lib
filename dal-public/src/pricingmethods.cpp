#include <cmath>

#include <dal-public/src/earlyexercisepderisk.hpp>
#include <dal-public/src/pricingmethods.hpp>
#include <dal-public/src/value.hpp>
#include <dal/math/distribution/black.hpp>
#include <dal/model/blackscholes.hpp>
#include <dal/script/amc.hpp>

namespace Dal {
    namespace {
        using Product_ = Handle_<Script::ScriptProductData_>;

        void ValidateEquity(const EquityVanilla_& option, const Date_& today) {
            REQUIRE(option.type_ == OptionType_::Value_::CALL || option.type_ == OptionType_::Value_::PUT, "Expected a call or put");
            REQUIRE(std::isfinite(option.strike_) && option.strike_ > 0.0, "Strike must be finite and positive");
            REQUIRE(!option.exerciseDates_.empty(), "Missing exercise dates");
            auto previous = today;
            for (const auto& date : option.exerciseDates_) {
                REQUIRE(date.IsValid() && date > previous, "Exercise dates must be strictly increasing and after valuation");
                previous = date;
            }
        }

        Vector_<PricingMethod_> EquityMethods(const PricingRequest_& request, const EquityVanilla_& option) {
            ValidateEquity(option, request.evaluationDate_);
            const bool european = option.exerciseDates_.size() == 1;
            Vector_<PricingMethod_> methods = {{"Analytic", "Black", 2, european ? "" : "Black requires a single exercise date"},
                                              {"PDE", "EarlyExercisePDE", 2, ""},
                                              {"MonteCarlo", european ? "BlackScholesMC" : "LSMC", 1, ""}};
            const auto* model = dynamic_cast<const BSModelData_*>(request.model_.get());
            if (!model) {
                for (auto& method : methods)
                    method.reason_ = "Equity vanilla requires a single-asset Black-Scholes model";
                return methods;
            }
            AAD::Detail::ValidateBlackScholesParameters(model->spot_, model->vol_, model->rate_, model->div_);
            if (IsZero(model->vol_ * std::sqrt((option.exerciseDates_.back() - request.evaluationDate_) / DAYS_PER_YEAR)))
                methods.front().maxRiskOrder_ = 0;
            return methods;
        }

        Vector_<PricingMethod_> PhysicalMethods(const PricingRequest_& request, const Product_& product) {
            REQUIRE(product, "Missing physical delivery contract");
            const auto source = Script::ParseAmcSource(*product);
            REQUIRE(source && !source->exercises_.empty(), "Expected a physical EXERCISE INTO contract");
            REQUIRE(source->exercises_.front().date_ > request.evaluationDate_, "Past or current exercise requires explicit exercise history");
            String_ reason;
            try {
                Script::ValidateAmcPricingModel(*source, request.model_, request.evaluationDate_);
            } catch (const ScriptError_& error) {
                reason = error.what();
            }
            return {{"Analytic", "Black", 0, "A deliverable stream requires cash-flow valuation"},
                    {"PDE", "EarlyExercisePDE", 0, "The equity PDE cannot deliver a swap"},
                    {"MonteCarlo", "PhysicalAMC", 1, reason}};
        }

        void BlackValue(const PricingRequest_& request, const EquityVanilla_& option, const BSModelData_& model, MethodValue_* result) {
            const double t = (option.exerciseDates_.back() - request.evaluationDate_) / DAYS_PER_YEAR;
            const double carry = std::exp((model.rate_ - model.div_) * t);
            const double discount = std::exp(-model.rate_ * t);
            const double forward = model.spot_ * carry;
            const double vol = model.vol_ * std::sqrt(t);
            result->price_ = discount * Distribution::BlackOpt(forward, vol, option.strike_, option.type_);
            if (result->riskOrder_ == 0)
                return;
            const auto greeks = Distribution::BlackGreeks(forward, vol, option.strike_, option.type_);
            result->risks_["Delta"] = discount * carry * greeks[0];
            if (result->riskOrder_ == 2)
                result->risks_["Gamma"] = discount * greeks[1] / (model.spot_ * model.spot_ * vol);
        }

        void PdeValue(const PricingRequest_& request, const EquityVanilla_& option, const BSModelData_& model, MethodValue_* result) {
            const auto expiry = option.exerciseDates_.back();
            EarlyExercisePdeRequest_ pde;
            pde.contract_ = {request.evaluationDate_, expiry, option.strike_, option.type_, EarlyExerciseStyle_("BERMUDAN"), option.exerciseDates_};
            pde.market_ = {model.spot_, model.vol_, {{expiry, model.rate_, model.div_}}};
            pde.settings_ = request.pde_;
            if (result->riskOrder_ == 0) {
                result->price_ = EvaluateEarlyExercisePde(pde).Price();
                return;
            }
            EarlyExercisePdeRiskSettings_ risk;
            risk.vega_ = false;
            risk.carryRisk_ = false;
            risk.gamma_ = result->riskOrder_ == 2;
            const auto priced = EvaluateEarlyExercisePdeRisk({pde, risk});
            result->price_ = priced.Price();
            for (const auto& point : priced.Risks())
                result->risks_[point.riskId_] = priced.RiskValue(point.riskId_);
        }

        Product_ EquityScript(const EquityVanilla_& option) {
            Vector_<Cell_> dates{Cell_("K")};
            Vector_<String_> statements{String::FromDouble(option.strike_)};
            const String_ payoff = option.type_ == OptionType_::Value_::CALL ? "MAX(SPOT() - K, 0)" : "MAX(K - SPOT(), 0)";
            const String_ action = option.exerciseDates_.size() == 1 ? "pay PAYS " : "EXERCISE ";
            for (const auto& date : option.exerciseDates_) {
                dates.emplace_back(date);
                statements.push_back(action + payoff);
            }
            return Product_(new Script::ScriptProductData_("vanilla", dates, statements));
        }

        void McValue(const PricingRequest_& request, MethodValue_* result) {
            const auto* equity = std::get_if<EquityVanilla_>(&request.contract_);
            const auto product = equity ? EquityScript(*equity) : std::get<Product_>(request.contract_);
            ScriptValuationSettings_ valuation;
            valuation.evaluationDate_ = request.evaluationDate_;
            MonteCarloSettings_ simulation;
            simulation.enableAad_ = result->riskOrder_ == 1;
            auto values = ValueByMonteCarlo(product, request.model_, request.paths_, valuation, simulation);
            result->price_ = values.at("PV");
            if (!simulation.enableAad_)
                return;
            if (equity)
                result->risks_["Delta"] = values.at("d_spot");
            else {
                values.erase("PV");
                result->risks_ = std::move(values);
            }
        }

        PricingMethod_ SelectMethod(const PricingRequest_& request) {
            for (const auto& method : InspectPricingMethods(request)) {
                if (!request.method_.empty() && request.method_ != method.method_)
                    continue;
                if (method.reason_.empty())
                    return method;
                REQUIRE(request.method_.empty(), method.reason_);
            }
            THROW("No compatible pricing method for the requested contract, model and risk order");
        }
    } // namespace

    Vector_<PricingMethod_> InspectPricingMethods(const PricingRequest_& request) {
        REQUIRE(request.evaluationDate_.IsValid() && request.model_, "Pricing requires a valuation date and model");
        REQUIRE(request.riskOrder_ >= 0 && request.riskOrder_ <= 2, "Invalid risk order");
        const auto* equity = std::get_if<EquityVanilla_>(&request.contract_);
        auto methods = equity ? EquityMethods(request, *equity) : PhysicalMethods(request, std::get<Product_>(request.contract_));
        for (auto& method : methods)
            if (method.reason_.empty() && request.riskOrder_ > method.maxRiskOrder_)
                method.reason_ = "This engine supports risk through order " + String::FromInt(method.maxRiskOrder_);
        return methods;
    }

    MethodValue_ ValueByPricingMethod(const PricingRequest_& request) {
        const auto method = SelectMethod(request);
        MethodValue_ result{method.method_, method.engine_, request.riskOrder_, 0.0, {}};
        if (method.method_ == "MonteCarlo")
            McValue(request, &result);
        else {
            const auto& option = std::get<EquityVanilla_>(request.contract_);
            const auto& model = dynamic_cast<const BSModelData_&>(*request.model_);
            if (method.method_ == "Analytic")
                BlackValue(request, option, model, &result);
            else
                PdeValue(request, option, model, &result);
        }
        REQUIRE(std::isfinite(result.price_), "Nonfinite option price");
        for (const auto& risk : result.risks_)
            REQUIRE(std::isfinite(risk.second), "Nonfinite risk " + risk.first);
        return result;
    }
} // namespace Dal
