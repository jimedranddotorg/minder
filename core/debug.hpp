/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Debug Logging & Global Debug IDs (from debug.rs)
 */

#ifndef _MINDER_CORE_DEBUG_HPP_
#define _MINDER_CORE_DEBUG_HPP_

#include "types.hpp"

namespace minder {

enum DebugMask : uint32_t {
	DBG_USER_ERROR = (1U << 0),
	DBG_FAILED_TRANSACTION = (1U << 1),
	DBG_DEAD_TRANSACTION = (1U << 2),
	DBG_OPEN_CLOSE = (1U << 3),
	DBG_DEAD_BINDER = (1U << 4),
	DBG_DEATH_NOTIFICATION = (1U << 5),
	DBG_READ_WRITE = (1U << 6),
	DBG_USER_REFS = (1U << 7),
	DBG_THREADS = (1U << 8),
	DBG_TRANSACTION = (1U << 9),
	DBG_TRANSACTION_COMPLETE = (1U << 10),
	DBG_FREE_BUFFER = (1U << 11),
	DBG_INTERNAL_REFS = (1U << 12),
	DBG_PRIORITY_CAP = (1U << 13),
	DBG_SPINLOCKS = (1U << 14),
};

extern uint32_t g_debug_mask;

inline bool debug_mask_enabled(DebugMask mask) noexcept
{
	uint32_t cur = __atomic_load_n(&g_debug_mask, __ATOMIC_RELAXED);
	return (cur & static_cast<uint32_t>(mask)) != 0;
}

size_t next_debug_id() noexcept;
uint32_t next_ee_id() noexcept;

} /* namespace minder */

#define MINDER_DEBUG(mask, fmt, ...)                                            \
	do {                                                                    \
		if (::minder::debug_mask_enabled(mask)) {                       \
			minder_pal_log(MINDER_LOG_INFO, "%d:%d " fmt "\n",      \
				       minder_pal_current_tgid(),               \
				       minder_pal_current_pid(), ##__VA_ARGS__); \
		}                                                               \
	} while (0)

#define MINDER_DEBUG_PID(pid_val, mask, fmt, ...)                               \
	do {                                                                    \
		if (::minder::debug_mask_enabled(mask)) {                       \
			minder_pal_log(MINDER_LOG_INFO, "%d: " fmt "\n",        \
				       static_cast<int>(pid_val), ##__VA_ARGS__); \
		}                                                               \
	} while (0)

#endif /* _MINDER_CORE_DEBUG_HPP_ */
