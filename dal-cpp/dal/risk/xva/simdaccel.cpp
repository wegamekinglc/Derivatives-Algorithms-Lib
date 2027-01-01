#include <dal/platform/platform.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <optional>
#include <vector>

#include <dal/risk/xva/simdaccel.hpp>

namespace Dal::Xva {
    namespace {
        std::optional<AAD::Jit::Kernel_> BuildUnaryExpKernel(bool negate) {
            if (!AAD::Jit::Available())
                return std::nullopt;
            try {
                AAD::Jit::Graph_ g;
                g.active_ = 0;
                g.normals_ = 1;
                const auto x = g.Input(0);
                const auto out = AAD::Jit::Exp(negate ? -x : x);
                g.AddOutput(out.slot_);
                return AAD::Jit::CompileWide(g, AAD::Jit::EntryProfile_::FORWARD_BATCH);
            } catch (...) {
                return std::nullopt;
            }
        }

        const std::optional<AAD::Jit::Kernel_>& CachedExpKernel() {
            static const std::optional<AAD::Jit::Kernel_> kernel = BuildUnaryExpKernel(false);
            return kernel;
        }

        const std::optional<AAD::Jit::Kernel_>& CachedNegExpKernel() {
            static const std::optional<AAD::Jit::Kernel_> kernel = BuildUnaryExpKernel(true);
            return kernel;
        }

        template <class PackT_>
        void RunBatchUnaryTiled(const AAD::Jit::Kernel_& kernel, PackT_* space, const double* src, double* dst, size_t fullPacks) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            constexpr size_t TILE_PACKS = 256;
            thread_local std::vector<PackT_> inBuf(TILE_PACKS);
            thread_local std::vector<PackT_> outBuf(TILE_PACKS);
            for (size_t done = 0; done < fullPacks; done += TILE_PACKS) {
                const size_t packs = std::min(TILE_PACKS, fullPacks - done);
                std::memcpy(inBuf.data(), src + done * LANES, packs * sizeof(PackT_));
                kernel.ForwardBatch(space, inBuf.data(), packs, outBuf.data());
                std::memcpy(dst + done * LANES, outBuf.data(), packs * sizeof(PackT_));
            }
        }

        template <class PackT_>
        void RunBatchUnaryTyped(const AAD::Jit::Kernel_& kernel, const double* src, double* dst, size_t count, bool negate) {
            constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
            const size_t fullPacks = count / LANES;
            if (fullPacks > 0) {
                thread_local std::vector<PackT_> space;
                if (space.size() < kernel.workspacePacks_)
                    space.resize(kernel.workspacePacks_);
                const bool aligned = (reinterpret_cast<std::uintptr_t>(src) % alignof(PackT_) == 0) &&
                                     (reinterpret_cast<std::uintptr_t>(dst) % alignof(PackT_) == 0) && (src != dst);
                if (aligned)
                    kernel.ForwardBatch(space.data(), reinterpret_cast<const PackT_*>(src), fullPacks, reinterpret_cast<PackT_*>(dst));
                else
                    RunBatchUnaryTiled(kernel, space.data(), src, dst, fullPacks);
            }
            for (size_t i = fullPacks * LANES; i < count; ++i)
                dst[i] = std::exp(negate ? -src[i] : src[i]);
        }

        void DispatchBatchUnary(const std::optional<AAD::Jit::Kernel_>& kernelOpt, const double* src, double* dst, size_t count, bool negate) {
            if (count == 0)
                return;
            if (kernelOpt.has_value() && count >= kernelOpt->lanes_) {
                if (kernelOpt->lanes_ == 8)
                    RunBatchUnaryTyped<AAD::Jit::Pack512_>(*kernelOpt, src, dst, count, negate);
                else
                    RunBatchUnaryTyped<AAD::Jit::Pack_>(*kernelOpt, src, dst, count, negate);
                return;
            }
            for (size_t i = 0; i < count; ++i)
                dst[i] = std::exp(negate ? -src[i] : src[i]);
        }
    } // namespace

    void BatchExp(const double* src, double* dst, size_t count) { DispatchBatchUnary(CachedExpKernel(), src, dst, count, false); }

    void BatchNegExp(const double* src, double* dst, size_t count) { DispatchBatchUnary(CachedNegExpKernel(), src, dst, count, true); }

    bool ForwardSimdExpAvailable() { return CachedExpKernel().has_value(); }
} // namespace Dal::Xva
