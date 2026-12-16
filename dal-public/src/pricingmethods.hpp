#pragma once

#include <map>
#include <variant>

#include <dal-public/src/earlyexercisepde.hpp>
#include <dal-public/src/script.hpp>
#include <dal/model/base.hpp>

namespace Dal {
    struct EquityVanilla_ {
        OptionType_ type_;
        double strike_ = 0.0;
        Vector_<Date_> exerciseDates_;
    };

    struct PricingRequest_ {
        std::variant<EquityVanilla_, Handle_<Script::ScriptProductData_>> contract_;
        Handle_<ModelData_> model_;
        Date_ evaluationDate_;
        String_ method_;
        int riskOrder_ = 0;
        int paths_ = 65536;
        EarlyExercisePdeSettings_ pde_;
    };

    struct PricingMethod_ {
        String_ method_, engine_;
        int maxRiskOrder_ = 0;
        String_ reason_;
    };

    struct MethodValue_ {
        String_ method_, engine_;
        int riskOrder_;
        double price_;
        std::map<String_, double> risks_;
    };

    [[nodiscard]] Vector_<PricingMethod_> InspectPricingMethods(const PricingRequest_& request);
    [[nodiscard]] MethodValue_ ValueByPricingMethod(const PricingRequest_& request);
} // namespace Dal
