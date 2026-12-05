// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Statistics & Command/Return String Tables
 * Matches linux-7.3.7/drivers/android/binder/rust_binder_events.c & stats.rs
 */

#include "stats.hpp"

extern "C" {

const char * const minder_command_strings[MINDER_BC_COUNT] = {
	"BC_TRANSACTION",
	"BC_REPLY",
	"BC_ACQUIRE_RESULT",
	"BC_FREE_BUFFER",
	"BC_INCREFS",
	"BC_ACQUIRE",
	"BC_RELEASE",
	"BC_DECREFS",
	"BC_INCREFS_DONE",
	"BC_ACQUIRE_DONE",
	"BC_ATTEMPT_ACQUIRE",
	"BC_REGISTER_LOOPER",
	"BC_ENTER_LOOPER",
	"BC_EXIT_LOOPER",
	"BC_REQUEST_DEATH_NOTIFICATION",
	"BC_CLEAR_DEATH_NOTIFICATION",
	"BC_DEAD_BINDER_DONE",
	"BC_TRANSACTION_SG",
	"BC_REPLY_SG",
	"BC_REQUEST_FREEZE_NOTIFICATION",
	"BC_CLEAR_FREEZE_NOTIFICATION",
	"BC_FREEZE_NOTIFICATION_DONE",
};

const char * const minder_return_strings[MINDER_BR_COUNT] = {
	"BR_ERROR",
	"BR_OK",
	"BR_TRANSACTION",
	"BR_REPLY",
	"BR_ACQUIRE_RESULT",
	"BR_DEAD_REPLY",
	"BR_TRANSACTION_COMPLETE",
	"BR_INCREFS",
	"BR_ACQUIRE",
	"BR_RELEASE",
	"BR_DECREFS",
	"BR_ATTEMPT_ACQUIRE",
	"BR_NOOP",
	"BR_SPAWN_LOOPER",
	"BR_FINISHED",
	"BR_DEAD_BINDER",
	"BR_CLEAR_DEATH_NOTIFICATION_DONE",
	"BR_FAILED_REPLY",
	"BR_FROZEN_REPLY",
	"BR_ONEWAY_SPAM_SUSPECT",
	"BR_TRANSACTION_PENDING_FROZEN",
	"BR_FROZEN_BINDER",
	"BR_CLEAR_FREEZE_NOTIFICATION_DONE",
};

} /* extern "C" */

namespace minder {

BinderStats g_global_stats;

void BinderStats::inc_bc(uint32_t bc) noexcept
{
	uint32_t idx = MINDER_IOC_NR(bc);
	if (idx < MINDER_BC_COUNT)
		bc_[idx].fetch_add(1, __ATOMIC_RELAXED);
}

void BinderStats::inc_br(uint32_t br) noexcept
{
	uint32_t idx = MINDER_IOC_NR(br);
	if (idx < MINDER_BR_COUNT)
		br_[idx].fetch_add(1, __ATOMIC_RELAXED);
}

void BinderStats::reset() noexcept
{
	for (size_t i = 0; i < MINDER_BC_COUNT; ++i)
		bc_[i].store(0, __ATOMIC_RELAXED);
	for (size_t i = 0; i < MINDER_BR_COUNT; ++i)
		br_[i].store(0, __ATOMIC_RELAXED);
}

void BinderStats::debug_print(const char *prefix, void *seq) const noexcept
{
	for (size_t i = 0; i < MINDER_BC_COUNT; ++i) {
		uint32_t cnt = bc_[i].load(__ATOMIC_RELAXED);
		if (cnt > 0) {
			minder_pal_seq_printf(seq, "%s%s: %u\n", prefix,
					      minder_command_strings[i], cnt);
		}
	}
	for (size_t i = 0; i < MINDER_BR_COUNT; ++i) {
		uint32_t cnt = br_[i].load(__ATOMIC_RELAXED);
		if (cnt > 0) {
			minder_pal_seq_printf(seq, "%s%s: %u\n", prefix,
					      minder_return_strings[i], cnt);
		}
	}
}

} /* namespace minder */
