#pragma once

namespace Dal::Date {
    class Increment_;

    struct FixedStep_ {
        int months_ = 0;
        int days_ = 0;
    };

    FixedStep_ FixedScheduleStep(const Increment_& increment);
} // namespace Dal::Date
