#include "contract.hpp"

#include <dal/math/aad/engine.hpp>
#include <dal/script/simulation.hpp>

namespace Dal::JitStudy::Mc {
    Engine_ MakeAadet(const Contract_& contract, const Inputs_& x, size_t) {
        return {[&contract, model = Model(x)](size_t first, size_t count, size_t) {
            const AAD::EngineScope_ selected("AADET");
            const String_ method = "sobol";
            const Script::Detail::AADBatchSettings_ settings{method, false, contract.depth_, WIDTH, count, 4, 0, contract.product_.PayOffIdx()};
            Script::Detail::AADBatchValues_ values(4);
            Script::Detail::EvaluateAADBatch(contract.product_, model, settings, &contract.program_, {first, count}, &values);
            Result_ result{values.aggregated_ / count};
            std::copy(values.risks_.begin(), values.risks_.end(), result.begin() + 1);
            return result;
        }};
    }
} // namespace Dal::JitStudy::Mc
