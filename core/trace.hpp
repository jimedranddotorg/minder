/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Tracepoint Dispatch Helpers (from trace.rs)
 */

#ifndef _MINDER_CORE_TRACE_HPP_
#define _MINDER_CORE_TRACE_HPP_

#include "types.hpp"

namespace minder {

inline void trace_ioctl(uint32_t cmd, uint64_t arg) noexcept
{
	minder_pal_trace_ioctl(cmd, arg);
}

inline void trace_ioctl_done(int32_t ret) noexcept
{
	minder_pal_trace_ioctl_done(ret);
}

inline void trace_read_done(int32_t ret) noexcept
{
	minder_pal_trace_read_done(ret);
}

inline void trace_write_done(int32_t ret) noexcept
{
	minder_pal_trace_write_done(ret);
}

inline void trace_wait_for_work(bool proc_work, bool transaction_stack,
				bool thread_todo) noexcept
{
	minder_pal_trace_wait_for_work(proc_work, transaction_stack, thread_todo);
}

inline void trace_transaction(bool reply, int32_t debug_id, int32_t target_node_id,
			      int32_t to_proc_pid, int32_t to_thread_pid,
			      uint32_t code, uint32_t flags) noexcept
{
	minder_pal_trace_transaction(reply, debug_id, target_node_id,
				     to_proc_pid, to_thread_pid, code, flags);
}

inline void trace_transaction_received(int32_t debug_id) noexcept
{
	minder_pal_trace_transaction_received(debug_id);
}

inline void trace_transaction_fd_send(size_t debug_id, uint32_t fd,
				      size_t offset) noexcept
{
	minder_pal_trace_transaction_fd_send(static_cast<int32_t>(debug_id),
					     static_cast<int32_t>(fd), offset);
}

inline void trace_transaction_fd_recv(size_t debug_id, uint32_t fd,
				      size_t offset) noexcept
{
	minder_pal_trace_transaction_fd_recv(static_cast<int32_t>(debug_id),
					     static_cast<int32_t>(fd), offset);
}

inline void trace_command(uint32_t cmd) noexcept
{
	minder_pal_trace_command(cmd);
}

inline void trace_return(uint32_t ret) noexcept
{
	minder_pal_trace_return(ret);
}

} /* namespace minder */

#endif /* _MINDER_CORE_TRACE_HPP_ */
