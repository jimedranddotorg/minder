/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - BinderError (reverse-engineered from error.rs)
 */

#ifndef _MINDER_CORE_ERROR_HPP_
#define _MINDER_CORE_ERROR_HPP_

#include "types.hpp"

namespace minder {

struct BinderError {
	uint32_t reply = MINDER_BR_FAILED_REPLY;
	bool has_source = false;
	int32_t source_errno = 0;

	static constexpr BinderError dead() noexcept
	{
		return BinderError{MINDER_BR_DEAD_REPLY, false, 0};
	}

	static constexpr BinderError frozen() noexcept
	{
		return BinderError{MINDER_BR_FROZEN_REPLY, false, 0};
	}

	static constexpr BinderError frozen_oneway() noexcept
	{
		return BinderError{MINDER_BR_TRANSACTION_PENDING_FROZEN, false, 0};
	}

	static constexpr BinderError from_errno(int32_t neg_or_pos_err) noexcept
	{
		int32_t e = neg_or_pos_err < 0 ? neg_or_pos_err : -neg_or_pos_err;
		return BinderError{MINDER_BR_FAILED_REPLY, true, e};
	}

	bool is_dead() const noexcept { return reply == MINDER_BR_DEAD_REPLY; }

	const char *debug_name() const noexcept
	{
		switch (reply) {
		case MINDER_BR_DEAD_REPLY:
			return "BR_DEAD_REPLY";
		case MINDER_BR_FROZEN_REPLY:
			return "BR_FROZEN_REPLY";
		case MINDER_BR_TRANSACTION_PENDING_FROZEN:
			return "BR_TRANSACTION_PENDING_FROZEN";
		case MINDER_BR_TRANSACTION_COMPLETE:
			return "BR_TRANSACTION_COMPLETE";
		case MINDER_BR_FAILED_REPLY:
		default:
			return "BR_FAILED_REPLY";
		}
	}
};

} /* namespace minder */

#endif /* _MINDER_CORE_ERROR_HPP_ */
