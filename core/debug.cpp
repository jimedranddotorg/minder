// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Debug state & atomic ID generators
 */

#include "debug.hpp"

namespace minder {

uint32_t g_debug_mask =
	DBG_USER_ERROR | DBG_FAILED_TRANSACTION | DBG_DEAD_TRANSACTION;

static Atomic<size_t> g_next_debug_id{0};
static Atomic<uint32_t> g_next_ee_id{0};

size_t next_debug_id() noexcept
{
	return g_next_debug_id.fetch_add(1, __ATOMIC_RELAXED);
}

uint32_t next_ee_id() noexcept
{
	return g_next_ee_id.fetch_add(1, __ATOMIC_RELAXED);
}

} /* namespace minder */
