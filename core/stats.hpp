/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Global & Per-Process Command Statistics (from stats.rs)
 */

#ifndef _MINDER_CORE_STATS_HPP_
#define _MINDER_CORE_STATS_HPP_

#include "types.hpp"

namespace minder {

class BinderStats {
public:
	constexpr BinderStats() noexcept = default;
	BinderStats(const BinderStats &) = delete;
	BinderStats &operator=(const BinderStats &) = delete;

	void inc_bc(uint32_t bc) noexcept;
	void inc_br(uint32_t br) noexcept;
	void reset() noexcept;
	void debug_print(const char *prefix, void *seq) const noexcept;

private:
	Atomic<uint32_t> bc_[MINDER_BC_COUNT]{};
	Atomic<uint32_t> br_[MINDER_BR_COUNT]{};
};

extern BinderStats g_global_stats;

} /* namespace minder */

#endif /* _MINDER_CORE_STATS_HPP_ */
