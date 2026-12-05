/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - FreeBSD Kernel Platform Abstraction Layer
 */

#include "minder_pal.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/condvar.h>
#include <sys/proc.h>
#include <sys/ucred.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/fcntl.h>
#include <sys/capsicum.h>
#include <sys/syscallsubr.h>
#include <sys/taskqueue.h>
#include <sys/time.h>
#include <sys/sbuf.h>
#include <sys/selinfo.h>
#include <sys/event.h>
#include <sys/limits.h>

MALLOC_DEFINE(M_MINDER, "minder", "Minder Binder IPC kernel allocations");

struct minder_pal_spinlock {
	struct mtx mtx;
};

struct minder_pal_mutex {
	struct mtx mtx;
};

struct minder_pal_condvar {
	struct cv cv;
};

struct minder_pal_poll {
	struct selinfo sel;
	struct mtx kn_mtx;
	struct knlist kn;
};

struct minder_pal_work {
	struct task task;
	minder_pal_work_fn_t fn;
	void *ctx;
};

struct minder_pal_task {
	struct proc *proc;
	pid_t pid;
	pid_t tid;
};

struct minder_pal_cred {
	struct ucred *cred;
};

/*
 * Wrap FreeBSD `struct file *` directly as `minder_pal_file_t *`.
 */
static inline struct file *to_bsd_file(minder_pal_file_t *f)
{
	return (struct file *)f;
}

static inline minder_pal_file_t *from_bsd_file(struct file *f)
{
	return (minder_pal_file_t *)f;
}

/* -------------------------------------------------------------------------
 * Memory allocation
 * ------------------------------------------------------------------------- */
void *minder_pal_alloc(size_t size, uint32_t flags)
{
	int mflags = (flags & MINDER_ALLOC_ATOMIC) ? M_NOWAIT : M_WAITOK;
	size_t sz = size ? size : 1;

	if (flags & MINDER_ALLOC_ZERO)
		mflags |= M_ZERO;

	return malloc(sz, M_MINDER, mflags);
}

void minder_pal_free(void *ptr)
{
	if (ptr)
		free(ptr, M_MINDER);
}

/* -------------------------------------------------------------------------
 * Synchronization primitives
 * ------------------------------------------------------------------------- */
minder_pal_spinlock_t *minder_pal_spinlock_create(void)
{
	struct minder_pal_spinlock *s =
		malloc(sizeof(*s), M_MINDER, M_WAITOK | M_ZERO);
	if (s)
		mtx_init(&s->mtx, "minder_spin", NULL, MTX_DEF);
	return s;
}

void minder_pal_spinlock_destroy(minder_pal_spinlock_t *lock)
{
	if (lock) {
		mtx_destroy(&lock->mtx);
		free(lock, M_MINDER);
	}
}

void minder_pal_spinlock_lock(minder_pal_spinlock_t *lock)
{
	mtx_lock(&lock->mtx);
}

void minder_pal_spinlock_unlock(minder_pal_spinlock_t *lock)
{
	mtx_unlock(&lock->mtx);
}

minder_pal_mutex_t *minder_pal_mutex_create(void)
{
	struct minder_pal_mutex *m =
		malloc(sizeof(*m), M_MINDER, M_WAITOK | M_ZERO);
	if (m)
		mtx_init(&m->mtx, "minder_mtx", NULL, MTX_DEF);
	return m;
}

void minder_pal_mutex_destroy(minder_pal_mutex_t *lock)
{
	if (lock) {
		mtx_destroy(&lock->mtx);
		free(lock, M_MINDER);
	}
}

void minder_pal_mutex_lock(minder_pal_mutex_t *lock)
{
	mtx_lock(&lock->mtx);
}

void minder_pal_mutex_unlock(minder_pal_mutex_t *lock)
{
	mtx_unlock(&lock->mtx);
}

minder_pal_condvar_t *minder_pal_condvar_create(void)
{
	struct minder_pal_condvar *cv =
		malloc(sizeof(*cv), M_MINDER, M_WAITOK | M_ZERO);
	if (cv)
		cv_init(&cv->cv, "minder_cv");
	return cv;
}

void minder_pal_condvar_destroy(minder_pal_condvar_t *cv)
{
	if (cv) {
		cv_destroy(&cv->cv);
		free(cv, M_MINDER);
	}
}

enum minder_wait_result minder_pal_condvar_wait_spin(
	minder_pal_condvar_t *cv,
	minder_pal_spinlock_t *spinlock,
	bool has_timeout,
	uint32_t timeout_ms,
	bool interruptible,
	bool freezable,
	uint32_t *remaining_ms)
{
	int rc;
	sbintime_t start, now;
	(void)freezable;

	if (!has_timeout) {
		if (interruptible)
			rc = cv_wait_sig(&cv->cv, &spinlock->mtx);
		else {
			cv_wait(&cv->cv, &spinlock->mtx);
			rc = 0;
		}
		if (rc == EINTR || rc == ERESTART)
			return MINDER_WAIT_SIGNAL;
		return MINDER_WAIT_WOKEN;
	}

	int ticks = (int)(((uint64_t)timeout_ms * hz + 999U) / 1000U);
	if (ticks <= 0 && timeout_ms > 0)
		ticks = 1;

	start = getsbinuptime();
	if (interruptible)
		rc = cv_timedwait_sig(&cv->cv, &spinlock->mtx, ticks);
	else
		rc = cv_timedwait(&cv->cv, &spinlock->mtx, ticks);
	now = getsbinuptime();

	if (remaining_ms) {
		uint64_t elapsed_ms = (uint64_t)((now - start) / SBT_1MS);
		*remaining_ms = (elapsed_ms >= timeout_ms)
					? 0U
					: (uint32_t)(timeout_ms - elapsed_ms);
	}

	if (rc == EINTR || rc == ERESTART)
		return MINDER_WAIT_SIGNAL;
	if (rc == EWOULDBLOCK)
		return MINDER_WAIT_TIMEOUT;
	return MINDER_WAIT_WOKEN;
}

void minder_pal_condvar_notify_one(minder_pal_condvar_t *cv)
{
	cv_signal(&cv->cv);
}

void minder_pal_condvar_notify_sync(minder_pal_condvar_t *cv)
{
	cv_signal(&cv->cv);
}

void minder_pal_condvar_notify_all(minder_pal_condvar_t *cv)
{
	cv_broadcast(&cv->cv);
}

/* -------------------------------------------------------------------------
 * Poll waitqueue & Deferred workqueue
 * ------------------------------------------------------------------------- */
minder_pal_poll_t *minder_pal_poll_create(void)
{
	struct minder_pal_poll *p =
		malloc(sizeof(*p), M_MINDER, M_WAITOK | M_ZERO);
	if (p) {
		mtx_init(&p->kn_mtx, "minder_kn", NULL, MTX_DEF);
		knlist_init_mtx(&p->kn, &p->kn_mtx);
	}
	return p;
}

void minder_pal_poll_destroy(minder_pal_poll_t *poll)
{
	if (poll) {
		knlist_destroy(&poll->kn);
		seldrain(&poll->sel);
		mtx_destroy(&poll->kn_mtx);
		free(poll, M_MINDER);
	}
}

void minder_pal_poll_register(minder_pal_poll_t *poll, void *os_file,
			      void *os_poll_table)
{
	struct thread *td = curthread;
	struct minder_bsd_file_priv *priv =
		(struct minder_bsd_file_priv *)os_file;

	if (!poll)
		return;
	if (priv)
		priv->poll = poll;
	if (!os_poll_table)
		selrecord(td, &poll->sel);
}

void minder_pal_poll_notify(minder_pal_poll_t *poll, bool sync)
{
	(void)sync;
	if (poll) {
		selwakeup(&poll->sel);
		KNOTE_UNLOCKED(&poll->kn, 0);
	}
}

struct selinfo *minder_freebsd_poll_selinfo(struct minder_pal_poll *poll)
{
	return poll ? &poll->sel : NULL;
}

struct knlist *minder_freebsd_poll_knlist(struct minder_pal_poll *poll)
{
	return poll ? &poll->kn : NULL;
}

static void minder_freebsd_work_thunk(void *context, int pending)
{
	struct minder_pal_work *w = (struct minder_pal_work *)context;
	(void)pending;
	if (w && w->fn)
		w->fn(w->ctx);
}

minder_pal_work_t *minder_pal_work_create(minder_pal_work_fn_t fn, void *ctx)
{
	struct minder_pal_work *w =
		malloc(sizeof(*w), M_MINDER, M_WAITOK | M_ZERO);
	if (w) {
		w->fn = fn;
		w->ctx = ctx;
		TASK_INIT(&w->task, 0, minder_freebsd_work_thunk, w);
	}
	return w;
}

void minder_pal_work_destroy(minder_pal_work_t *work)
{
	if (work) {
		taskqueue_drain(taskqueue_thread, &work->task);
		free(work, M_MINDER);
	}
}

bool minder_pal_work_schedule(minder_pal_work_t *work)
{
	if (!work)
		return false;
	return taskqueue_enqueue(taskqueue_thread, &work->task) == 0;
}

/* -------------------------------------------------------------------------
 * Tasks, Credentials & Security Hooks
 * ------------------------------------------------------------------------- */
minder_pal_task_t *minder_pal_task_get_current_group_leader(void)
{
	struct minder_pal_task *t =
		malloc(sizeof(*t), M_MINDER, M_WAITOK | M_ZERO);
	if (!t)
		return NULL;
	t->proc = curproc;
	t->pid = curproc->p_pid;
	t->tid = curproc->p_pid;
	return t;
}

minder_pal_task_t *minder_pal_task_get_current(void)
{
	struct minder_pal_task *t =
		malloc(sizeof(*t), M_MINDER, M_WAITOK | M_ZERO);
	if (!t)
		return NULL;
	t->proc = curproc;
	t->pid = (pid_t)curthread->td_tid;
	t->tid = curproc->p_pid;
	return t;
}

minder_pal_task_t *minder_pal_task_ref(minder_pal_task_t *task)
{
	struct minder_pal_task *t;
	if (!task)
		return NULL;
	t = malloc(sizeof(*t), M_MINDER, M_WAITOK | M_ZERO);
	if (t)
		*t = *task;
	return t;
}

void minder_pal_task_unref(minder_pal_task_t *task)
{
	if (task)
		free(task, M_MINDER);
}

bool minder_pal_task_eq(const minder_pal_task_t *a, const minder_pal_task_t *b)
{
	return a && b && a->pid == b->pid && a->tid == b->tid;
}

bool minder_pal_task_is_current_group_leader(const minder_pal_task_t *task)
{
	return task && task->tid == curproc->p_pid;
}

int32_t minder_pal_task_pid(const minder_pal_task_t *task)
{
	return task ? (int32_t)task->pid : 0;
}

int32_t minder_pal_task_tgid_in_current_ns(const minder_pal_task_t *task)
{
	return task ? (int32_t)task->tid : 0;
}

int32_t minder_pal_current_pid(void)
{
	return (int32_t)curthread->td_tid;
}

int32_t minder_pal_current_tgid(void)
{
	return (int32_t)curproc->p_pid;
}

uint32_t minder_pal_current_euid(void)
{
	return (uint32_t)curthread->td_ucred->cr_uid;
}

uint32_t minder_pal_uid_in_current_ns(uint32_t raw_uid)
{
	return raw_uid;
}

minder_pal_cred_t *minder_pal_cred_from_file(void *os_file)
{
	struct minder_pal_cred *c =
		malloc(sizeof(*c), M_MINDER, M_WAITOK | M_ZERO);
	(void)os_file;
	if (c)
		c->cred = crhold(curthread->td_ucred);
	return c;
}

minder_pal_cred_t *minder_pal_cred_ref(minder_pal_cred_t *cred)
{
	struct minder_pal_cred *c;
	if (!cred)
		return NULL;
	c = malloc(sizeof(*c), M_MINDER, M_WAITOK | M_ZERO);
	if (c)
		c->cred = crhold(cred->cred);
	return c;
}

void minder_pal_cred_unref(minder_pal_cred_t *cred)
{
	if (cred) {
		crfree(cred->cred);
		free(cred, M_MINDER);
	}
}

/* FreeBSD MAC hooks optional; default allow. */
int minder_pal_sec_set_context_mgr(const minder_pal_cred_t *mgr_cred)
{
	(void)mgr_cred;
	return 0;
}

int minder_pal_sec_transaction(const minder_pal_cred_t *from_cred,
			       const minder_pal_cred_t *to_cred)
{
	(void)from_cred;
	(void)to_cred;
	return 0;
}

int minder_pal_sec_transfer_binder(const minder_pal_cred_t *from_cred,
				   const minder_pal_cred_t *to_cred)
{
	(void)from_cred;
	(void)to_cred;
	return 0;
}

int minder_pal_sec_transfer_file(const minder_pal_cred_t *from_cred,
				 const minder_pal_cred_t *to_cred,
				 minder_pal_file_t *file)
{
	(void)from_cred;
	(void)to_cred;
	(void)file;
	return 0;
}

int minder_pal_sec_get_secctx(const minder_pal_cred_t *cred,
			      const char **out_ctx,
			      size_t *out_len,
			      void **out_handle)
{
	(void)cred;
	*out_ctx = NULL;
	*out_len = 0;
	*out_handle = NULL;
	return -EOPNOTSUPP;
}

void minder_pal_sec_release_secctx(void *handle)
{
	(void)handle;
}

/* -------------------------------------------------------------------------
 * Userspace memory access & File descriptors
 * ------------------------------------------------------------------------- */
int minder_pal_copy_from_user(void *dst, uint64_t user_addr, size_t len)
{
	int rc;
	if (len == 0)
		return 0;
	rc = copyin((const void *)(uintptr_t)user_addr, dst, len);
	return rc ? -rc : 0;
}

int minder_pal_copy_to_user(uint64_t user_addr, const void *src, size_t len)
{
	int rc;
	if (len == 0)
		return 0;
	rc = copyout(src, (void *)(uintptr_t)user_addr, len);
	return rc ? -rc : 0;
}

minder_pal_file_t *minder_pal_fget(uint32_t fd)
{
	struct file *fp = NULL;
	if (fget(curthread, (int)fd, &cap_no_rights, &fp) != 0)
		return NULL;
	return from_bsd_file(fp);
}

void minder_pal_fput(minder_pal_file_t *file)
{
	if (file)
		fdrop(to_bsd_file(file), curthread);
}

int minder_pal_fd_reserve(uint32_t *out_fd)
{
	struct file *fp = NULL;
	int fd = -1;
	int rc = falloc_noinstall(curthread, &fp);
	if (rc != 0)
		return -rc;
	rc = finstall(curthread, fp, &fd, O_CLOEXEC, NULL);
	if (rc != 0) {
		fdrop(fp, curthread);
		return -rc;
	}
	/* Keep a sentinel placeholder until minder_pal_fd_install swaps the real file. */
	fdrop(fp, curthread);
	*out_fd = (uint32_t)fd;
	return 0;
}

void minder_pal_fd_cancel(uint32_t fd)
{
	kern_close(curthread, (int)fd);
}

void minder_pal_fd_install(uint32_t fd, minder_pal_file_t *file)
{
	struct file *real_fp = to_bsd_file(file);
	struct filedesc *fdp = curthread->td_proc->p_fd;
	struct fdescenttbl *ftbl;

	FILEDESC_XLOCK(fdp);
	ftbl = fdp->fd_files;
	if ((int)fd >= 0 && (int)fd < ftbl->fdt_nfiles) {
		struct file *old = ftbl->fdt_ofiles[fd].fde_file;
		ftbl->fdt_ofiles[fd].fde_file = real_fp;
		FILEDESC_XUNLOCK(fdp);
		if (old)
			fdrop(old, curthread);
		return;
	}
	FILEDESC_XUNLOCK(fdp);
	fdrop(real_fp, curthread);
}

int minder_pal_deferred_close_fd(uint32_t fd)
{
	int rc = kern_close(curthread, (int)fd);
	return rc ? -rc : 0;
}

bool minder_pal_file_is_nonblock(void *os_file)
{
	struct minder_bsd_file_priv *priv =
		(struct minder_bsd_file_priv *)os_file;
	return priv && ((priv->fflags & FNONBLOCK) != 0);
}

/* -------------------------------------------------------------------------
 * Time, Logging, Diagnostics, Netlink, Tracepoints
 * ------------------------------------------------------------------------- */
uint64_t minder_pal_monotonic_ms(void)
{
	struct bintime bt;
	getbinuptime(&bt);
	return (uint64_t)bt.sec * 1000ULL +
	       (((uint64_t)bt.frac * 1000ULL) >> 32);
}

void minder_pal_log(int level, const char *fmt, ...)
{
	va_list ap;
	(void)level;
	printf("minder: ");
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
}

void minder_pal_seq_printf(void *seq, const char *fmt, ...)
{
	va_list ap;
	if (!seq)
		return;
	va_start(ap, fmt);
	sbuf_vprintf((struct sbuf *)seq, fmt, ap);
	va_end(ap);
}

void *minder_pal_proc_log_create(void *os_inode, int32_t pid)
{
	(void)os_inode;
	(void)pid;
	return NULL;
}

void minder_pal_proc_log_destroy(void *handle)
{
	(void)handle;
}

bool minder_pal_netlink_has_listeners(void)
{
	return false;
}

int minder_pal_netlink_report(const struct minder_nl_report *report)
{
	(void)report;
	return 0;
}

void minder_pal_trace_ioctl(uint32_t cmd, uint64_t arg) { (void)cmd; (void)arg; }
void minder_pal_trace_ioctl_done(int32_t ret) { (void)ret; }
void minder_pal_trace_read_done(int32_t ret) { (void)ret; }
void minder_pal_trace_write_done(int32_t ret) { (void)ret; }
void minder_pal_trace_wait_for_work(bool a, bool b, bool c) { (void)a; (void)b; (void)c; }
void minder_pal_trace_transaction(bool r, int32_t d, int32_t n, int32_t p,
				  int32_t t, uint32_t c, uint32_t f)
{
	(void)r; (void)d; (void)n; (void)p; (void)t; (void)c; (void)f;
}
void minder_pal_trace_transaction_received(int32_t d) { (void)d; }
void minder_pal_trace_transaction_fd_send(int32_t d, int32_t f, size_t o)
{
	(void)d; (void)f; (void)o;
}
void minder_pal_trace_transaction_fd_recv(int32_t d, int32_t f, size_t o)
{
	(void)d; (void)f; (void)o;
}
void minder_pal_trace_command(uint32_t cmd) { (void)cmd; }
void minder_pal_trace_return(uint32_t ret) { (void)ret; }
