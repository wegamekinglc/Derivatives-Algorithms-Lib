#pragma once

#include <cstddef>
#include <vector>

#include <dal/concurrency/threadpool.hpp>
#include <dal/math/aad/detail/jit.hpp>
#include <dal/math/aad/profiling.hpp>
#include <dal/math/random/base.hpp>
#include <dal/math/random/sobolbatch_internal.hpp>
#include <dal/math/vectors.hpp>

namespace Dal::Xva {
    // Evaluates dst[i] = exp(src[i]) for i in [0, count), using compiled AVX2/AVX-512 ForwardBatch JIT when available.
    // Safe when dst == src or when pointers are unaligned.
    void BatchExp(const double* src, double* dst, size_t count);

    // Evaluates dst[i] = exp(-src[i]) for i in [0, count), using compiled AVX2/AVX-512 ForwardBatch JIT when available.
    void BatchNegExp(const double* src, double* dst, size_t count);

    // Returns true when the compiled ForwardBatch JIT math kernel is active on this host.
    [[nodiscard]] bool ForwardSimdExpAvailable();

    // Returns true when multi-threaded xVA execution via DAL's global ThreadPool_ should be enabled.
    // Note: ThreadPool_::ParallelFor lazily starts worker threads on first use, so check NumThreads() > 1.
    [[nodiscard]] inline bool ShouldUseXvaParallel(size_t taskCount) noexcept {
        const auto* pool = ThreadPool_::GetInstance();
        return taskCount > 1 && pool->NumThreads() > 1 && !AAD::ProfilingActive();
    }

    template <class PackT_>
    void FillSimdNormalsScalar(Random_* gen, size_t dim, size_t packs, Vector_<>* scratch, std::vector<PackT_>* tile) {
        constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
        if (scratch->size() != dim)
            scratch->Resize(dim);
        for (size_t p = 0; p < packs; ++p) {
            for (size_t l = 0; l < LANES; ++l) {
                gen->FillNormal(scratch);
                for (size_t d = 0; d < dim; ++d)
                    (*tile)[p * dim + d][l] = (*scratch)[d];
            }
        }
    }

    // Fills `packs` SIMD normal tiles into `tile` (layout: tile[pack * dim + d][lane]) using native pack-fill RNG paths
    // when available, falling back to scalar FillNormal with identical draw order.
    template <class PackT_>
    void FillSimdNormalsTile(Random_* gen, size_t dim, size_t packs, Vector_<>* scratch, std::vector<PackT_>* tile) {
        constexpr size_t LANES = sizeof(PackT_) / sizeof(double);
        if (packs == 0 || dim == 0)
            return;
        double* raw = reinterpret_cast<double*>(tile->data());
        const bool filled = (LANES == 8) ? ::Dal::Detail::TryFillNormalPacks8(gen, raw, packs) : ::Dal::Detail::TryFillNormalPacks(gen, raw, packs);
        if (!filled)
            FillSimdNormalsScalar(gen, dim, packs, scratch, tile);
    }
} // namespace Dal::Xva
