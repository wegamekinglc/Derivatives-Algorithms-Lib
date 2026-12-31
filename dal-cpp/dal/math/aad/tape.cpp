//
// Created by wegam on 2023/2/18.
//

#include <functional>
#include <string>
#include <thread>
#include <vector>

#include <dal/math/aad/detail/scalarsweep.hpp>
#include <dal/math/aad/detail/tapejit.hpp>
#include <dal/math/aad/expr.hpp>
#include <dal/math/aad/reverseevent.hpp>
#include <dal/math/aad/tape.hpp>

namespace Dal::AAD {
#if defined(DAL_AAD_SHARED_TLS)
    thread_local bool NativeThread::eventValidationRequired = false;
    thread_local Tape_* NativeThread::retainedTape = nullptr;

    Tape_* Tape_::DefaultForThread() {
        thread_local Tape_ tape(ThreadDefault_{});
        return &tape;
    }
#endif

    TapNode_* Number_::CreatePassiveConstantNode(Tape_* tape) {
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        tape->CheckNodeAllocation();
#endif
        if (tape->constantSink_ == nullptr)
            tape->constantSink_ = tape->RecordNode<0>();
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        binding_ = tape->CaptureBinding(tape->constantSink_);
#endif
        return tape->constantSink_;
    }

    bool& NativeThread::EventValidationRequired() noexcept { return eventValidationRequired; }
    void NativeThread::RequireEventState() { Tape()->RequireReverseEventState("Number.Adjoint"); }

    struct Tape_::ReverseEvents_ {
        struct Entry_ {
            Iterator_ end_;
            size_t ordinal_;
            ReverseEventHandle_ event_;
        };
        std::vector<Entry_, ReverseEventAllocator_<Entry_>> entries_;
        size_t marked_ = 0;
        std::thread::id owner_ = std::this_thread::get_id();
        bool multi_;
        size_t width_;
        bool reversing_ = false;

        explicit ReverseEvents_(Tape_* tape) : entries_(ReverseEventAllocator_<Entry_>(tape)), multi_(tape->multi_), width_(tape->numAdj_) {}
    };

    Tape_::~Tape_() noexcept {
        reverseEvents_.reset();
        if (threadDefault_) {
            NativeThread::eventValidationRequired = false;
            NativeThread::retainedTape = nullptr;
        }
    }

    void Tape_::ReverseEventsDeleter_::operator()(ReverseEvents_* events) const noexcept {
        delete events;
        NativeRecordedOperation_::ReleaseStorage(tape_, sizeof(ReverseEvents_));
    }

    size_t Tape_::ReverseEventCount() const { return reverseEvents_ == nullptr ? 0 : reverseEvents_->entries_.size(); }

    void Tape_::RequireReverseEventState(const char* operation) const {
        REQUIRE(!reverseFailed_, String_(operation) + ": failed structured recording requires reset");
        if (reverseEvents_ != nullptr) {
            REQUIRE(reverseEvents_->owner_ == std::this_thread::get_id(), String_(operation) + ": requires the event owner's thread");
            REQUIRE(reverseEvents_->multi_ == multi_ && reverseEvents_->width_ == numAdj_, String_(operation) + ": event mode or width changed");
        }
    }

    void Tape_::RequireReverseEventMutation(const char* operation) const {
        if (reverseEvents_ != nullptr) {
            REQUIRE(reverseEvents_->owner_ == std::this_thread::get_id(), String_(operation) + ": requires the event owner's thread");
            REQUIRE(!reverseEvents_->reversing_, String_(operation) + ": cannot mutate a graph during event reverse");
        }
    }

    void Tape_::PrepareReverseEvent() {
        REQUIRE(!passiveConstants_, "Tape.RecordEvent: passive constant recording does not support reverse events");
        RequireReverseEventState("Tape.RecordEvent");
        RequireReverseEventMutation("Tape.RecordEvent");
        if (reverseEvents_ == nullptr) {
            EventStorageTicket_ storage(this, sizeof(ReverseEvents_));
            reverseEvents_.reset(new ReverseEvents_(this));
            storage.Commit();
            UpdateThreadEventValidation();
        }
        const auto& entries = reverseEvents_->entries_;
        if (entries.size() == entries.capacity())
            reverseEvents_->entries_.reserve(entries.empty() ? 1 : 2 * entries.size());
    }

    void Tape_::AppendReverseEvent(ReverseEventHandle_ event) {
        REQUIRE(event != nullptr, "Tape.RecordEvent: event must not be null");
        PrepareReverseEvent();
        const auto boundary = nodes_.GetPosition();
        reverseEvents_->entries_.push_back({boundary, nodes_.OccupiedSlots(), std::move(event)});
    }

    void Tape_::PropagateEventWindow(Iterator_ end, Iterator_ begin, bool fromMark, bool toMark, void (*propagate)(Tape_&, Iterator_, Iterator_)) {
        RequireReverseEventState("Tape.ReverseEvents");
        auto& events = *reverseEvents_;
        REQUIRE(!events.reversing_, "Tape.ReverseEvents: recursive reverse is unsupported");
        const auto first = toMark ? events.marked_ : 0;
        const auto last = fromMark ? events.marked_ : events.entries_.size();
        const auto nodeCount = nodes_.OccupiedSlots();
        events.reversing_ = true;
        try {
            auto cursor = end;
            for (size_t index = last; index > first; --index) {
                auto& entry = events.entries_[index - 1];
                REQUIRE(entry.ordinal_ <= nodeCount, "Tape.ReverseEvents: output boundary is no longer live");
                propagate(*this, cursor, entry.end_);
                entry.event_->Reverse(multi_, numAdj_);
                RequireReverseEventState("Tape.ReverseEvents");
                REQUIRE(nodes_.OccupiedSlots() == nodeCount, "Tape.ReverseEvents: callback changed node storage");
                cursor = entry.end_;
            }
            propagate(*this, cursor, begin);
            events.reversing_ = false;
        } catch (...) {
            events.reversing_ = false;
            reverseFailed_ = true;
            UpdateThreadEventValidation();
            throw;
        }
    }

#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
    std::uint64_t Tape_::ClaimLifetimeIdentity(std::atomic<std::uint64_t>* nextIdentity) {
        auto identity = nextIdentity->load(std::memory_order_relaxed);
        while (identity != 0) {
            const auto next = identity == std::numeric_limits<std::uint64_t>::max() ? 0 : identity + 1;
            if (nextIdentity->compare_exchange_weak(identity, next, std::memory_order_relaxed))
                return identity;
        }
        THROW("Tape.LifetimeIdentity: identities exhausted");
    }

    std::uint64_t Tape_::NewLifetimeIdentity() {
        static std::atomic<std::uint64_t> nextIdentity{1};
        return ClaimLifetimeIdentity(&nextIdentity);
    }

    void Tape_::RejectLifetime(const char* operation, const char* constraint, const NodeBinding_* binding) const {
        std::string message =
            std::string(operation) + ": " + constraint + " [owner=" + std::to_string(lifetimeIdentity_) + ", epoch=" + std::to_string(lifetimeEpoch_);
        if (binding != nullptr)
            message += ", boundOwner=" + std::to_string(binding->owner_) + ", boundEpoch=" + std::to_string(binding->epoch_) +
                       ", slot=" + std::to_string(binding->ordinal_) + ", generation=" + std::to_string(binding->generation_);
        THROW(message + "]");
    }

    void Tape_::RequireLiveGraph(const char* operation) const {
        if (lifetimeFailed_)
            RejectLifetime(operation, "requires reset after incomplete allocation or reset");
        if (liveNodes_ != 0 && (graphMulti_ != multi_ || graphWidth_ != numAdj_))
            RejectLifetime(operation, "recorded mode or width does not match tape storage mode");
    }

    void Tape_::CheckNodeAllocation() const {
        RequireLiveGraph("Tape.RecordNode");
        if (liveNodes_ == std::numeric_limits<std::uint64_t>::max())
            RejectLifetime("Tape.RecordNode", "node count exhausted");
        if (lifetimeGeneration_ == std::numeric_limits<std::uint64_t>::max())
            RejectLifetime("Tape.RecordNode", "allocation generation exhausted");
    }

    void Tape_::BeginLifetimeReset() {
        if (lifetimeEpoch_ == std::numeric_limits<std::uint64_t>::max())
            RejectLifetime("Tape.Reset", "recording epoch exhausted");
        ++lifetimeEpoch_;
        liveNodes_ = 0;
        markedNodes_ = 0;
        lifetimeFailed_ = true;
    }

    void Tape_::ValidateBinding(const NodeBinding_& binding, const TapNode_* node, const char* operation) const {
        if (node == nullptr)
            RejectLifetime(operation, "number has no tape node", &binding);
        if (binding.owner_ != lifetimeIdentity_)
            RejectLifetime(operation, "number belongs to another tape lifetime", &binding);
        if (binding.epoch_ != lifetimeEpoch_)
            RejectLifetime(operation, "number belongs to a discarded recording epoch", &binding);
        RequireLiveGraph(operation);
        ValidateLiveSlot(binding, node, operation);
    }

    void Tape_::ValidateLiveSlot(const NodeBinding_& binding, const TapNode_* node, const char* operation) const {
        if (binding.ordinal_ >= liveNodes_)
            RejectLifetime(operation, "number slot was discarded by suffix restore", &binding);
        if (binding.multi_ != multi_ || binding.width_ != numAdj_)
            RejectLifetime(operation, "number mode or width does not match tape storage mode", &binding);
        if (node->lifetimeOrdinal_ != binding.ordinal_ || node->lifetimeGeneration_ != binding.generation_)
            RejectLifetime(operation, "number allocation generation was replaced", &binding);
    }
#endif

    void TapNode_::PropagateNonFiniteResults(double* destination, const double* source, double derivative, size_t numAdj) {
        PropagateResults<true>(destination, source, derivative, numAdj);
    }

    namespace {
        auto Begin(Tape_& tape) -> Tape_::Iterator_ { return tape.nodes_.Begin(); }

        auto End(Tape_& tape) -> Tape_::Iterator_ { return tape.nodes_.End(); }

        auto MarkIt(Tape_& tape) -> Tape_::Iterator_ { return tape.nodes_.Mark(); }

        // Pass just the block and cursor across the out-of-line sweep boundary.
        using Position_ = BlockList_<TapNode_, BLOCK_SIZE>::BlockPosition_;

        Tape_::Iterator_ IteratorAt(Position_ pos) {
            return {pos.currBlock_, pos.nextSpace_, pos.currBlock_->begin(), pos.currBlock_->end()};
        }

        template <bool M_, size_t R_ = 0>
#if defined(__GNUC__) || defined(__clang__)
        __attribute__((noinline))
#elif defined(_MSC_VER)
        __declspec(noinline)
#endif
        void PropagateAdjoints(Tape_& tape, Position_ end, Position_ begin) {
            if constexpr (M_)
                tape.nodes_.ForEachReverse(IteratorAt(begin), IteratorAt(end),
                                           [numAdj = tape.numAdj_](TapNode_& node) { node.PropagateAll<R_>(numAdj); });
            else
                tape.nodes_.ForEachReverse(IteratorAt(begin), IteratorAt(end), [](TapNode_& node) { node.PropagateOne(); });
        }

        template <size_t R_, size_t... S_> void PropagateMulti(Tape_& tape, Position_ end, Position_ begin) {
            if (tape.numAdj_ == R_)
                PropagateAdjoints<true, R_>(tape, end, begin);
            else if constexpr (sizeof...(S_) != 0)
                PropagateMulti<S_...>(tape, end, begin);
            else
                PropagateAdjoints<true>(tape, end, begin);
        }

        // ForEachReverse handles empty windows, including equivalent positions across a block boundary.
        FORCE_INLINE void PropagateWindow(Tape_& tape, Tape_::Iterator_ propagateEnd, Tape_::Iterator_ propagateTo) {
            if (propagateEnd == propagateTo)
                return;
            const auto sweep = Jit::ResolveSweep(tape.multi_, tape.numAdj_);
            Jit::CountSweep(sweep != nullptr);
            if (sweep) {
                auto block = propagateEnd.currBlock_;
                auto last = propagateEnd.currSpace_;
                for (;;) {
                    const bool final = block == propagateTo.currBlock_;
                    const auto first = final ? propagateTo.currSpace_ : block->begin();
                    if (first != last) {
                        TapNode_* const nodes = std::addressof(*first);
                        sweep(nodes, nodes + (last - first), tape.numAdj_);
                    }
                    if (final)
                        return;
                    last = (--block)->end();
                }
            }
            const Position_ end(propagateEnd.currBlock_, propagateEnd.currSpace_);
            const Position_ begin(propagateTo.currBlock_, propagateTo.currSpace_);
            if (tape.multi_)
                PropagateMulti<1, 2, 4, 8, 10, 16, 32>(tape, end, begin);
            else
                PropagateAdjoints<false>(tape, end, begin);
        }

        template <class F_> void ForEachBlock(Tape_& tape, F_&& fn) {
            if (tape.multi_)
                fn(tape.adjointsMulti_);
            fn(tape.edges_);
            fn(tape.nodes_);
        }

        // adjointsMulti_ is cleared unconditionally so a tape toggled from multi
        // to non-multi (SetNumResultsForAAD) does not retain stale adjoints.
        template <class F_> void ForEachBlockAll(Tape_& tape, F_&& fn) {
            fn(tape.adjointsMulti_);
            fn(tape.edges_);
            fn(tape.nodes_);
        }
    } // namespace

    void PropagateMarkToStart(Tape_& tape) {
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        tape.RequireLiveGraph("Tape.PropagateMarkToStart");
#endif
        if (tape.HasReverseEventState())
            tape.PropagateEventWindow(MarkIt(tape), Begin(tape), true, false, &PropagateWindow);
        else
            PropagateWindow(tape, MarkIt(tape), Begin(tape));
    }

    void PropagateToStart(Tape_& tape) {
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        tape.RequireLiveGraph("Tape.PropagateToStart");
#endif
        if (tape.HasReverseEventState())
            tape.PropagateEventWindow(End(tape), Begin(tape), false, false, &PropagateWindow);
        else
            PropagateWindow(tape, End(tape), Begin(tape));
    }

    void TapeDetail::PropagateSingleSeed(Tape_& tape, const TapNode_* root) {
        if (root->NumArguments() == 0)
            return;
        const auto begin = Begin(tape);
        auto end = End(tape);
        // A reverse edge can only reach earlier nodes. Avoid searching across blocks.
        if (begin.currBlock_ == end.currBlock_) {
            const auto* first = begin.currBlock_->data();
            const auto* last = first + (end.currSpace_ - begin.currSpace_);
            const std::less<const TapNode_*> less;
            if (!less(root, first) && less(root, last))
                end.currSpace_ = begin.currSpace_ + (root - first) + 1;
        }
        PropagateWindow(tape, end, begin);
    }

    void PropagateToMark(Tape_& tape) {
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        tape.RequireLiveGraph("Tape.PropagateToMark");
#endif
        if (tape.HasReverseEventState())
            tape.PropagateEventWindow(End(tape), MarkIt(tape), false, true, &PropagateWindow);
        else
            PropagateWindow(tape, End(tape), MarkIt(tape));
    }

    void Clear(Tape_& tape) {
        tape.RequireReverseEventMutation("Tape.Clear");
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        tape.BeginLifetimeReset();
#endif
        if (tape.HasReverseEventState())
            tape.reverseFailed_ = true;
        tape.reverseEvents_.reset();
        tape.eventScratchPeakBytes_ = 0;
        tape.constantSink_ = nullptr;
        tape.markedConstantSink_ = nullptr;
        tape.adjointsMulti_.Clear();
        tape.edges_.Clear();
        if (TapeCapacityActive())
            tape.nodes_.Clear();
        else
            tape.nodes_.ClearForOverwrite();
        tape.reverseFailed_ = false;
        tape.UpdateThreadEventValidation();
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        tape.lifetimeFailed_ = false;
#endif
    }

    void Mark(Tape_& tape) {
        tape.RequireReverseEventMutation("Tape.Mark");
        if (tape.HasReverseEventState())
            tape.RequireReverseEventState("Tape.Mark");
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        tape.RequireLiveGraph("Tape.Mark");
#endif
        ForEachBlock(tape, [](auto& block) { block.SetMark(); });
        tape.markedConstantSink_ = tape.constantSink_;
        if (tape.reverseEvents_ != nullptr)
            tape.reverseEvents_->marked_ = tape.reverseEvents_->entries_.size();
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        tape.markedNodes_ = tape.liveNodes_;
#endif
    }

    void Rewind(Tape_& tape) {
        tape.RequireReverseEventMutation("Tape.Rewind");
        if (tape.HasReverseEventState())
            tape.reverseFailed_ = true;
        tape.reverseEvents_.reset();
        tape.eventScratchPeakBytes_ = 0;
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        tape.BeginLifetimeReset();
        tape.constantSink_ = nullptr;
        tape.markedConstantSink_ = nullptr;
        ForEachBlockAll(tape, [](auto& block) {
            block.Rewind();
            block.SetMark();
        });
        tape.lifetimeFailed_ = false;
#else
        tape.constantSink_ = nullptr;
        tape.markedConstantSink_ = nullptr;
        ForEachBlock(tape, [](auto& block) { block.Rewind(); });
#endif
        tape.reverseFailed_ = false;
        tape.UpdateThreadEventValidation();
    }

    void RewindToMark(Tape_& tape) {
        tape.RequireReverseEventMutation("Tape.RewindToMark");
        if (tape.HasReverseEventState())
            tape.RequireReverseEventState("Tape.RewindToMark");
        if (tape.reverseEvents_ != nullptr)
            tape.reverseEvents_->entries_.resize(tape.reverseEvents_->marked_);
#if defined(DAL_ENABLE_AAD_LIFETIME_DIAGNOSTICS)
        tape.RequireLiveGraph("Tape.RewindToMark");
        tape.liveNodes_ = tape.markedNodes_;
#endif
        ForEachBlock(tape, [](auto& block) { block.RewindToMark(); });
        tape.constantSink_ = tape.markedConstantSink_;
        if (tape.constantSink_ != nullptr) {
            tape.constantSink_->Adjoint() = 0.0;
            if (tape.multi_)
                std::fill_n(&tape.constantSink_->Adjoint(0), tape.numAdj_, 0.0);
        }
    }

    void NewRecording(Tape_&) {}
    void Activate(Tape_&) {}
    void Deactivate(Tape_&) {}
} // namespace Dal::AAD
