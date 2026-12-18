#pragma once

#include <dal/curve/xccyrfr.hpp>

namespace Dal::Script {
    String_ DumpXccyRfrScriptJson(const XccyRfrSwap_& trade);
    XccyRfrSwap_ LoadXccyRfrScriptJson(const String_& json);

    class PreparedXccyRfrScript_ {
        struct Data_;
        std::shared_ptr<const Data_> data_;

    public:
        explicit PreparedXccyRfrScript_(const PreparedXccyRfr_& prepared);
        template <class T_> [[nodiscard]] XccyRfrResult_<T_> Evaluate(const XccyRfrMarket_<T_>& market, bool compiled, const T_& spread) const;
        template <class T_> [[nodiscard]] XccyRfrResult_<T_> Evaluate(const XccyRfrMarket_<T_>& market, bool compiled) const;
    };
} // namespace Dal::Script
