#pragma once

namespace Dal::AAD {
    class Tape_;
    class TapNode_;

    namespace TapeDetail {
        // Requires an event-free scalar recording after a full sweep, with only root newly seeded.
        void PropagateSingleSeed(Tape_& tape, const TapNode_* root);
    } // namespace TapeDetail
} // namespace Dal::AAD
