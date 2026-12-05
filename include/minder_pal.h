/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Platform Abstraction Layer (PAL) Contract
 *
 * Pure C interface implemented by each OS backend:
 *   - pal/linux/     (Linux 6.1 LTS - 7.3+ kernel module)
 *   - pal/freebsd/   (FreeBSD kmod)
 *   - pal/netbsd/    (NetBSD kmodule)
 *   - pal/openbsd/   (OpenBSD in-tree driver)
 *   - pal/dragonfly/ (DragonFly BSD kmod)
 *   - pal/userspace/ (Host C++ test harness)
 *
 * core/ includes ONLY this header and minder_uapi.h / minder_core.h,
 * keeping the freestanding C++17 core completely free of OS headers.
 */

#ifndef _MINDER_PAL_H_
#define _MINDER_PAL_H_

#include "minder_uapi.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Memory allocation flags */
#define MINDER_ALLOC_SLEEP	0x00U
#define MINDER_ALLOC_ATOMIC	0x01U
#define MINDER_ALLOC_ZERO	0x02U
#define MINDER_ALLOC_VMALLOC	0x04U

/* Log levels */
#define MINDER_LOG_ERR		0
#define MINDER_LOG_WARN		1
#define MINDER_LOG_INFO		2
#define MINDER_LOG_DEBUG	3

/* Condvar wait outcomes */
enum minder_wait_result {
	MINDER_WAIT_WOKEN = 0,
	MINDER_WAIT_SIGNAL = 1,
	MINDER_WAIT_TIMEOUT = 2,
};

/* Opaque OS-backed handle types */
typedef struct minder_pal_spinlock minder_pal_spinlock_t;
typedef struct minder_pal_mutex minder_pal_mutex_t;
typedef struct minder_pal_condvar minder_pal_condvar_t;
typedef struct minder_pal_poll minder_pal_poll_t;
typedef struct minder_pal_work minder_pal_work_t;
typedef struct minder_pal_task minder_pal_task_t;
typedef struct minder_pal_cred minder_pal_cred_t;
typedef struct minder_pal_file minder_pal_file_t;
typedef struct minder_pal_page_range minder_pal_page_range_t;

typedef void (*minder_pal_work_fn_t)(void *ctx);

/* Netlink report payload passed from core to PAL */
struct minder_nl_report {
	uint32_t error;
	const char *context;
	uint32_t from_pid;
	uint32_t from_tid;
	bool has_to_pid;
	uint32_t to_pid;
	bool has_to_tid;
	uint32_t to_tid;
	bool is_reply;
	uint32_t flags;
	uint32_t code;
	uint32_t data_size;
};

/* -------------------------------------------------------------------------
 * Memory allocation
 * ------------------------------------------------------------------------- */
void *minder_pal_alloc(size_t size, uint32_t flags);
void minder_pal_free(void *ptr);

/* -------------------------------------------------------------------------
 * Synchronization primitives
 * ------------------------------------------------------------------------- */
minder_pal_spinlock_t *minder_pal_spinlock_create(void);
void minder_pal_spinlock_destroy(minder_pal_spinlock_t *lock);
void minder_pal_spinlock_lock(minder_pal_spinlock_t *lock);
void minder_pal_spinlock_unlock(minder_pal_spinlock_t *lock);

minder_pal_mutex_t *minder_pal_mutex_create(void);
void minder_pal_mutex_destroy(minder_pal_mutex_t *lock);
void minder_pal_mutex_lock(minder_pal_mutex_t *lock);
void minder_pal_mutex_unlock(minder_pal_mutex_t *lock);

minder_pal_condvar_t *minder_pal_condvar_create(void);
void minder_pal_condvar_destroy(minder_pal_condvar_t *cv);

/*
 * Atomically releases `spinlock`, waits until woken (or signaled/timed out),
 * and reacquires `spinlock` before returning.
 * If `has_timeout` is false, waits indefinitely.
 * If `has_timeout` is true, `remaining_ms` (if non-NULL) receives remaining ms.
 */
enum minder_wait_result minder_pal_condvar_wait_spin(
	minder_pal_condvar_t *cv,
	minder_pal_spinlock_t *spinlock,
	bool has_timeout,
	uint32_t timeout_ms,
	bool interruptible,
	bool freezable,
	uint32_t *remaining_ms);

void minder_pal_condvar_notify_one(minder_pal_condvar_t *cv);
void minder_pal_condvar_notify_sync(minder_pal_condvar_t *cv);
void minder_pal_condvar_notify_all(minder_pal_condvar_t *cv);

/* -------------------------------------------------------------------------
 * Poll waitqueue & Deferred workqueue
 * ------------------------------------------------------------------------- */
minder_pal_poll_t *minder_pal_poll_create(void);
void minder_pal_poll_destroy(minder_pal_poll_t *poll);
void minder_pal_poll_register(minder_pal_poll_t *poll, void *os_file, void *os_poll_table);
void minder_pal_poll_notify(minder_pal_poll_t *poll, bool sync);

minder_pal_work_t *minder_pal_work_create(minder_pal_work_fn_t fn, void *ctx);
void minder_pal_work_destroy(minder_pal_work_t *work);
bool minder_pal_work_schedule(minder_pal_work_t *work);

/* -------------------------------------------------------------------------
 * Tasks, Credentials & LSM Security Hooks
 * ------------------------------------------------------------------------- */
minder_pal_task_t *minder_pal_task_get_current_group_leader(void);
minder_pal_task_t *minder_pal_task_get_current(void);
minder_pal_task_t *minder_pal_task_ref(minder_pal_task_t *task);
void minder_pal_task_unref(minder_pal_task_t *task);
bool minder_pal_task_eq(const minder_pal_task_t *a, const minder_pal_task_t *b);
bool minder_pal_task_is_current_group_leader(const minder_pal_task_t *task);
int32_t minder_pal_task_pid(const minder_pal_task_t *task);
int32_t minder_pal_task_tgid_in_current_ns(const minder_pal_task_t *task);

int32_t minder_pal_current_pid(void);
int32_t minder_pal_current_tgid(void);
uint32_t minder_pal_current_euid(void);
uint32_t minder_pal_uid_in_current_ns(uint32_t raw_uid);

minder_pal_cred_t *minder_pal_cred_from_file(void *os_file);
minder_pal_cred_t *minder_pal_cred_ref(minder_pal_cred_t *cred);
void minder_pal_cred_unref(minder_pal_cred_t *cred);

int minder_pal_sec_set_context_mgr(const minder_pal_cred_t *mgr_cred);
int minder_pal_sec_transaction(const minder_pal_cred_t *from_cred,
			       const minder_pal_cred_t *to_cred);
int minder_pal_sec_transfer_binder(const minder_pal_cred_t *from_cred,
				   const minder_pal_cred_t *to_cred);
int minder_pal_sec_transfer_file(const minder_pal_cred_t *from_cred,
				 const minder_pal_cred_t *to_cred,
				 minder_pal_file_t *file);
int minder_pal_sec_get_secctx(const minder_pal_cred_t *cred,
			      const char **out_ctx,
			      size_t *out_len,
			      void **out_handle);
void minder_pal_sec_release_secctx(void *handle);

/* -------------------------------------------------------------------------
 * Userspace memory access & File descriptors
 * ------------------------------------------------------------------------- */
int minder_pal_copy_from_user(void *dst, uint64_t user_addr, size_t len);
int minder_pal_copy_to_user(uint64_t user_addr, const void *src, size_t len);

minder_pal_file_t *minder_pal_fget(uint32_t fd);
void minder_pal_fput(minder_pal_file_t *file);
int minder_pal_fd_reserve(uint32_t *out_fd);
void minder_pal_fd_cancel(uint32_t fd);
void minder_pal_fd_install(uint32_t fd, minder_pal_file_t *file);
int minder_pal_deferred_close_fd(uint32_t fd);
bool minder_pal_file_is_nonblock(void *os_file);

/* -------------------------------------------------------------------------
 * Page Range & VMA Mapping
 * ------------------------------------------------------------------------- */
size_t minder_pal_page_size(void);
minder_pal_page_range_t *minder_pal_page_range_create(void);
void minder_pal_page_range_destroy(minder_pal_page_range_t *pr);
int minder_pal_page_range_register_vma(minder_pal_page_range_t *pr,
				       void *os_vma,
				       uint64_t *out_addr,
				       size_t *out_size);
int minder_pal_page_range_use(minder_pal_page_range_t *pr,
			      size_t start_page,
			      size_t end_page);
void minder_pal_page_range_stop_using(minder_pal_page_range_t *pr,
				      size_t start_page,
				      size_t end_page);
int minder_pal_page_range_copy_from_user(minder_pal_page_range_t *pr,
					 size_t offset,
					 uint64_t user_addr,
					 size_t len);
int minder_pal_page_range_read(minder_pal_page_range_t *pr,
			       size_t offset,
			       void *dst,
			       size_t len);
int minder_pal_page_range_write(minder_pal_page_range_t *pr,
				size_t offset,
				const void *src,
				size_t len);
int minder_pal_page_range_zero(minder_pal_page_range_t *pr,
			       size_t offset,
			       size_t len);

/* -------------------------------------------------------------------------
 * Time, Logging, Diagnostics, Netlink, Tracepoints
 * ------------------------------------------------------------------------- */
uint64_t minder_pal_monotonic_ms(void);
void minder_pal_log(int level, const char *fmt, ...);
void minder_pal_seq_printf(void *seq, const char *fmt, ...);

void *minder_pal_proc_log_create(void *os_inode, int32_t pid);
void minder_pal_proc_log_destroy(void *handle);

bool minder_pal_netlink_has_listeners(void);
int minder_pal_netlink_report(const struct minder_nl_report *report);

void minder_pal_trace_ioctl(uint32_t cmd, uint64_t arg);
void minder_pal_trace_ioctl_done(int32_t ret);
void minder_pal_trace_read_done(int32_t ret);
void minder_pal_trace_write_done(int32_t ret);
void minder_pal_trace_wait_for_work(bool proc_work,
				    bool transaction_stack,
				    bool thread_todo);
void minder_pal_trace_transaction(bool reply,
				  int32_t debug_id,
				  int32_t target_node_id,
				  int32_t to_proc_pid,
				  int32_t to_thread_pid,
				  uint32_t code,
				  uint32_t flags);
void minder_pal_trace_transaction_received(int32_t debug_id);
void minder_pal_trace_transaction_fd_send(int32_t debug_id,
					  int32_t fd,
					  size_t offset);
void minder_pal_trace_transaction_fd_recv(int32_t debug_id,
					  int32_t fd,
					  size_t offset);
void minder_pal_trace_command(uint32_t cmd);
void minder_pal_trace_return(uint32_t ret);

#ifdef __cplusplus
}
#endif

#endif /* _MINDER_PAL_H_ */
