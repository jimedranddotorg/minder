// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - C ABI Entrypoints (include/minder_core.h)
 */

#include "minder_core.h"
#include "context.hpp"
#include "debug.hpp"
#include "process.hpp"
#include "stats.hpp"

using namespace minder;

extern "C" {

int minder_core_init(void)
{
	g_global_stats.reset();
	return contexts_init();
}

void minder_core_exit(void)
{
	contexts_exit();
}

minder_context_t *minder_context_create(const char *name)
{
	RefPtr<Context> ctx = Context::create(name);
	return reinterpret_cast<minder_context_t *>(ctx.detach());
}

void minder_context_destroy(minder_context_t *ctx)
{
	if (!ctx)
		return;
	RefPtr<Context> c = RefPtr<Context>::adopt(
		reinterpret_cast<Context *>(ctx));
	c->deregister();
}

int minder_process_open(minder_context_t *ctx,
			void *os_file,
			void *os_inode,
			minder_process_t **out_proc)
{
	if (!ctx || !out_proc)
		return -MINDER_EINVAL;
	RefPtr<Context> c = RefPtr<Context>::retain(
		reinterpret_cast<Context *>(ctx));
	RefPtr<Process> proc;
	int rc = Process::open(move(c), os_file, os_inode, proc);
	if (rc != 0)
		return rc;
	*out_proc = reinterpret_cast<minder_process_t *>(proc.detach());
	return 0;
}

void minder_process_release(minder_process_t *proc)
{
	if (!proc)
		return;
	RefPtr<Process> p = RefPtr<Process>::adopt(
		reinterpret_cast<Process *>(proc));
	p->on_release();
}

int minder_process_flush(minder_process_t *proc)
{
	if (!proc)
		return 0;
	return reinterpret_cast<Process *>(proc)->on_flush();
}

int minder_process_ioctl(minder_process_t *proc,
			 void *os_file,
			 enum minder_ioctl_op op,
			 uint32_t raw_cmd,
			 void *karg,
			 size_t karg_size,
			 uint64_t raw_arg)
{
	if (!proc)
		return -MINDER_EINVAL;
	return reinterpret_cast<Process *>(proc)->on_ioctl(
		os_file, op, raw_cmd, karg, karg_size, raw_arg);
}

int minder_process_mmap(minder_process_t *proc, void *os_vma)
{
	if (!proc)
		return -MINDER_EINVAL;
	return reinterpret_cast<Process *>(proc)->on_mmap(os_vma);
}

uint32_t minder_process_poll(minder_process_t *proc,
			     void *os_file,
			     void *os_poll_table)
{
	if (!proc)
		return MINDER_POLLERR;
	return reinterpret_cast<Process *>(proc)->on_poll(os_file, os_poll_table);
}

int minder_debug_show_stats(void *seq)
{
	minder_pal_seq_printf(seq, "binder stats:\n");
	g_global_stats.debug_print("", seq);

	KVec<RefPtr<Context>> ctxs;
	int rc = get_all_contexts(ctxs);
	if (rc != 0) {
		minder_pal_seq_printf(seq, "failed to generate stats: %d\n", rc);
		return 0;
	}
	for (size_t i = 0; i < ctxs.len(); ++i) {
		KVec<RefPtr<Process>> procs;
		if (ctxs[i]->get_all_procs(procs) != 0)
			continue;
		for (size_t j = 0; j < procs.len(); ++j) {
			(void)procs[j]->debug_print_stats(seq);
			minder_pal_seq_printf(seq, "\n");
		}
	}
	return 0;
}

int minder_debug_show_state(void *seq)
{
	minder_pal_seq_printf(seq, "binder state:\n");
	KVec<RefPtr<Context>> ctxs;
	int rc = get_all_contexts(ctxs);
	if (rc != 0) {
		minder_pal_seq_printf(seq, "failed to generate state: %d\n", rc);
		return 0;
	}
	for (size_t i = 0; i < ctxs.len(); ++i) {
		KVec<RefPtr<Process>> procs;
		if (ctxs[i]->get_all_procs(procs) != 0)
			continue;
		for (size_t j = 0; j < procs.len(); ++j) {
			(void)procs[j]->debug_print(seq, true);
			minder_pal_seq_printf(seq, "\n");
		}
	}
	return 0;
}

int minder_debug_show_transactions(void *seq)
{
	minder_pal_seq_printf(seq, "binder transactions:\n");
	KVec<RefPtr<Context>> ctxs;
	int rc = get_all_contexts(ctxs);
	if (rc != 0) {
		minder_pal_seq_printf(
			seq, "failed to generate transactions: %d\n", rc);
		return 0;
	}
	for (size_t i = 0; i < ctxs.len(); ++i) {
		KVec<RefPtr<Process>> procs;
		if (ctxs[i]->get_all_procs(procs) != 0)
			continue;
		for (size_t j = 0; j < procs.len(); ++j) {
			(void)procs[j]->debug_print(seq, false);
			minder_pal_seq_printf(seq, "\n");
		}
	}
	return 0;
}

int minder_debug_show_proc(void *seq, int32_t pid)
{
	minder_pal_seq_printf(seq, "binder proc state:\n");
	KVec<RefPtr<Context>> ctxs;
	int rc = get_all_contexts(ctxs);
	if (rc != 0) {
		minder_pal_seq_printf(
			seq, "failed to generate proc state: %d\n", rc);
		return 0;
	}
	for (size_t i = 0; i < ctxs.len(); ++i) {
		KVec<RefPtr<Process>> procs;
		if (ctxs[i]->get_procs_with_pid(pid, procs) != 0)
			continue;
		for (size_t j = 0; j < procs.len(); ++j) {
			(void)procs[j]->debug_print(seq, true);
			minder_pal_seq_printf(seq, "\n");
		}
	}
	return 0;
}

uint32_t *minder_get_debug_mask_ptr(void)
{
	return &g_debug_mask;
}

} /* extern "C" */
