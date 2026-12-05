/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - C ABI Interface to Freestanding C++17 Core
 */

#ifndef _MINDER_CORE_H_
#define _MINDER_CORE_H_

#include "minder_uapi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct minder_context minder_context_t;
typedef struct minder_process minder_process_t;

int minder_core_init(void);
void minder_core_exit(void);

minder_context_t *minder_context_create(const char *name);
void minder_context_destroy(minder_context_t *ctx);

int minder_process_open(minder_context_t *ctx,
			void *os_file,
			void *os_inode,
			minder_process_t **out_proc);
void minder_process_release(minder_process_t *proc);
int minder_process_flush(minder_process_t *proc);

/*
 * Dispatch a binder ioctl.
 *
 * `op` is the normalized operation selector (`enum minder_ioctl_op`).
 * `raw_cmd` and `raw_arg` are passed to tracepoints (`minder_pal_trace_ioctl`).
 * `karg` points to a kernel-space copy of the ioctl payload (or NULL for ops
 * that do not read/write a top-level argument like BINDER_SET_CONTEXT_MGR and
 * BINDER_THREAD_EXIT); for IOWR ops the core updates `*karg` in place.
 */
int minder_process_ioctl(minder_process_t *proc,
			 void *os_file,
			 enum minder_ioctl_op op,
			 uint32_t raw_cmd,
			 void *karg,
			 size_t karg_size,
			 uint64_t raw_arg);

int minder_process_mmap(minder_process_t *proc, void *os_vma);
uint32_t minder_process_poll(minder_process_t *proc,
			     void *os_file,
			     void *os_poll_table);

int minder_debug_show_stats(void *seq);
int minder_debug_show_state(void *seq);
int minder_debug_show_transactions(void *seq);
int minder_debug_show_proc(void *seq, int32_t pid);

uint32_t *minder_get_debug_mask_ptr(void);

extern const char * const minder_command_strings[MINDER_BC_COUNT];
extern const char * const minder_return_strings[MINDER_BR_COUNT];

#ifdef __cplusplus
}
#endif

#endif /* _MINDER_CORE_H_ */
