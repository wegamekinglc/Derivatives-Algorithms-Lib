#pragma once

#include <functional>
#include <string_view>

#include <dal/model/blackscholes.hpp>
#include <dal/script/event.hpp>

#include "../workload.hpp"

namespace Dal::JitStudy::Mc {
    constexpr std::array<std::string_view, 10> PRODUCTS{"call",    "digital", "asian",    "lookback", "forward",
                                                        "cliquet", "upout",   "corridor", "snowball", "phoenix"};
    constexpr double WIDTH = 0.1;

    struct Contract_ {
        Script::ScriptProduct_ product_;
        int depth_;
        Script::ScriptCompiled_ program_;
        size_t steps_;

        explicit Contract_(std::string_view name);
    };

    struct Engine_ {
        std::function<Result_(size_t, size_t, size_t)> evaluate_;
        Memory_ jitMemory_{};
        double emitNs_ = 0.0;
    };

    inline Handle_<ModelData_> Model(const Inputs_& x) { return Handle_<ModelData_>(new BSModelData_("bs", x[0], x[1], x[2], x[3])); }

    Engine_ MakeAadet(const Contract_& contract, const Inputs_& x, size_t workers);
    Engine_ MakeAdept(const Contract_& contract, const Inputs_& x, size_t workers);
    Engine_ MakeJit(const Contract_& contract, const Inputs_& x, size_t workers);
    Result_ Request(const Engine_& engine, size_t paths);
} // namespace Dal::JitStudy::Mc
