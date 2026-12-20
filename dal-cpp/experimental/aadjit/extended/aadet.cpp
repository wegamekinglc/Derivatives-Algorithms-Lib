#include <dal/math/aad/engine.hpp>
#include <dal/math/aad/recording.hpp>

#include "path.hpp"

namespace Dal::JitStudy::Extended {
    Mc::Engine_ MakeAadet(const Contract_& c, const Inputs_& x, size_t) {
        return {[&c, x](size_t first, size_t count, size_t) {
            const AAD::EngineScope_ selected("AADET");
            auto rng = Draws(c, first);
            Vector_<> draws(c.steps_);
            AAD::RecordingScope_ scope;
            std::array<AAD::Number_, 4> inputs;
            for (size_t i = 0; i < x.size(); ++i)
                scope.RegisterInput(inputs[i], x[i]);
            scope.StartRecording();
            const Path_<AAD::Number_> path(c, inputs);
            const auto checkpoint = scope.MakeCheckpoint();
            scope.FinishRecording();
            Result_ sum{};
            for (size_t i = 0; i < count; ++i) {
                rng->FillNormal(&draws);
                scope.Restore(checkpoint);
                auto value = path(&draws[0]);
                scope.FinishRecording();
                AAD::Adjoint(value) = 1.0;
                scope.ReverseSuffix(checkpoint);
                sum[0] += AAD::Value(value);
            }
            scope.ReversePrefix(checkpoint);
            for (size_t i = 0; i < x.size(); ++i)
                sum[1 + i] = AAD::Adjoint(inputs[i]);
            return Mean(sum, count);
        }};
    }
} // namespace Dal::JitStudy::Extended
