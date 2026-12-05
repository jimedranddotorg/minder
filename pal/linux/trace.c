// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minder Binder IPC - Linux Tracepoint Bridges
 */

#include "minder_pal.h"

#define CREATE_TRACE_POINTS
#include "minder_events.h"

void minder_pal_trace_ioctl(uint32_t cmd, uint64_t arg)
{
	trace_minder_ioctl(cmd, (unsigned long)arg);
}

void minder_pal_trace_ioctl_done(int32_t ret)
{
	trace_minder_ioctl_done(ret);
}

void minder_pal_trace_read_done(int32_t ret)
{
	trace_minder_read_done(ret);
}

void minder_pal_trace_write_done(int32_t ret)
{
	trace_minder_write_done(ret);
}

void minder_pal_trace_wait_for_work(bool proc_work,
				    bool transaction_stack,
				    bool thread_todo)
{
	trace_minder_wait_for_work(proc_work, transaction_stack, thread_todo);
}

void minder_pal_trace_transaction(bool reply,
				  int32_t debug_id,
				  int32_t target_node_id,
				  int32_t to_proc_pid,
				  int32_t to_thread_pid,
				  uint32_t code,
				  uint32_t flags)
{
	trace_minder_transaction(reply, debug_id, target_node_id,
				 to_proc_pid, to_thread_pid, code, flags);
}

void minder_pal_trace_transaction_received(int32_t debug_id)
{
	trace_minder_transaction_received(debug_id);
}

void minder_pal_trace_transaction_fd_send(int32_t debug_id,
					  int32_t fd,
					  size_t offset)
{
	trace_minder_transaction_fd_send(debug_id, fd, offset);
}

void minder_pal_trace_transaction_fd_recv(int32_t debug_id,
					  int32_t fd,
					  size_t offset)
{
	trace_minder_transaction_fd_recv(debug_id, fd, offset);
}

void minder_pal_trace_command(uint32_t cmd)
{
	trace_minder_command(cmd);
}

void minder_pal_trace_return(uint32_t ret)
{
	trace_minder_return(ret);
}
