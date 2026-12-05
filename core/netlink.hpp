/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Generic Netlink Failure Reporting (from netlink.rs)
 */

#ifndef _MINDER_CORE_NETLINK_HPP_
#define _MINDER_CORE_NETLINK_HPP_

#include "types.hpp"

namespace minder {

inline bool netlink_has_listeners() noexcept
{
	return minder_pal_netlink_has_listeners();
}

inline int netlink_send_report(const struct minder_nl_report &rep) noexcept
{
	return minder_pal_netlink_report(&rep);
}

} /* namespace minder */

#endif /* _MINDER_CORE_NETLINK_HPP_ */
