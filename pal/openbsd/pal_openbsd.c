/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - OpenBSD Kernel Platform Abstraction Layer
 */

#include "minder_pal.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/rwlock.h>
#include <sys/proc.h>
#include <sys/ucred.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/fcntl.h>
#include <sys/task.h>
#include <sys/time.h>
#include <sys/event.h>
#include <sys/atomic.h>

struct minder_pal_spinlock {
	struct rwlock rwl;
};

struct minder_pal_mutex {
	struct rwlock rwl;
};

struct minder_pal_condvar {
	int ident;
};

struct minder_pal_poll {
	struct rwlock kl_lock;
	struct klist kn_list;
};

struct minder_pal_work {
	struct task task;
	minder_pal_work_fn_t fn;
	void *ctx;
	unsigned int queued;
};

struct minder_pal_task {
	struct process *pr;
	pid_t pid;
	pid_t tid;
};

struct minder_pal_cred {
	struct ucred *cred;
};

static inline struct file *to_ob_file(minder_pal_file_t *f)
{
	return (struct file *)f;
}

static inline minder_pal_file_t *from_ob_file(struct file *f)
{
	return (minder_pal_file_t *)f;
}

static void minder_ob_work_thunk(void *arg)
{
	struct minder_pal_work *w = (struct minder_pal_work *)arg;
	if (!w)
		return;
	atomic_swap_uint(&w->queued, 0);
	if (w->fn)
		w->fn(w->ctx);
}

int minder_openbsd_pal_init(void)
{
	return 0;
}

void minder_openbsd_pal_fini(void)
{
	taskq_barrier(systq);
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

	return malloc(sz, M_DEVBUF, mflags);
}

void minder_pal_free(void *ptr)
{
	if (ptr)
		free(ptr, M_DEVBUF, 0);
}

/* -------------------------------------------------------------------------
 * Synchronization primitives
 * ------------------------------------------------------------------------- */
minder_pal_spinlock_t *minder_pal_spinlock_create(void)
{
	struct minder_pal_spinlock *s =
		malloc(sizeof(*s), M_DEVBUF, M_WAITOK | M_ZERO);
	if (s)
		rw_init(&s->rwl, "mindersp");
	return s;
}

void minder_pal_spinlock_destroy(minder_pal_spinlock_t *lock)
{
	if (lock)
		free(lock, M_DEVBUF, sizeof(*lock));
}

void minder_pal_spinlock_lock(minder_pal_spinlock_t *lock)
{
	rw_enter_write(&lock->rwl);
}

void minder_pal_spinlock_unlock(minder_pal_spinlock_t *lock)
{
	rw_exit_write(&lock->rwl);
}

minder_pal_mutex_t *minder_pal_mutex_create(void)
{
	struct minder_pal_mutex *m =
		malloc(sizeof(*m), M_DEVBUF, M_WAITOK | M_ZERO);
	if (m)
		rw_init(&m->rwl, "mindermx");
	return m;
}

void minder_pal_mutex_destroy(minder_pal_mutex_t *lock)
{
	if (lock)
		free(lock, M_DEVBUF, sizeof(*lock));
}

void minder_pal_mutex_lock(minder_pal_mutex_t *lock)
{
	rw_enter_write(&lock->rwl);
}

void minder_pal_mutex_unlock(minder_pal_mutex_t *lock)
{
	rw_exit_write(&lock->rwl);
}

minder_pal_condvar_t *minder_pal_condvar_create(void)
{
	return malloc(sizeof(struct minder_pal_condvar),
		      M_DEVBUF, M_WAITOK | M_ZERO);
}

void minder_pal_condvar_destroy(minder_pal_condvar_t *cv)
{
	if (cv)
		free(cv, M_DEVBUF, sizeof(*cv));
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
	struct timespec start, now, diff;
	uint64_t nsecs;
	int prio = PWAIT | (interruptible ? PCATCH : 0);
	int rc;
	(void)freezable;

	if (!has_timeout) {
		rc = rwsleep_nsec(&cv->ident, &spinlock->rwl, prio,
				  "mindercv", INFSLP);
		if (rc == EINTR || rc == ERESTART)
			return MINDER_WAIT_SIGNAL;
		return MINDER_WAIT_WOKEN;
	}

	nsecs = (uint64_t)timeout_ms * 1000000ULL;
	if (nsecs == 0)
		nsecs = 1;

	getnanouptime(&start);
	rc = rwsleep_nsec(&cv->ident, &spinlock->rwl, prio,
			  "mindercv", nsecs);
	getnanouptime(&now);

	if (remaining_ms) {
		uint64_t elapsed_ms;
		timespecsub(&now, &start, &diff);
		elapsed_ms = (uint64_t)diff.tv_sec * 1000ULL +
			     (uint64_t)diff.tv_nsec / 1000000ULL;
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
	if (cv)
		wakeup_one(&cv->ident);
}

void minder_pal_condvar_notify_sync(minder_pal_condvar_t *cv)
{
	if (cv)
		wakeup_one(&cv->ident);
}

void minder_pal_condvar_notify_all(minder_pal_condvar_t *cv)
{
	if (cv)
		wakeup(&cv->ident);
}

/* -------------------------------------------------------------------------
 * Poll waitqueue & Deferred workqueue
 * ------------------------------------------------------------------------- */
minder_pal_poll_t *minder_pal_poll_create(void)
{
	struct minder_pal_poll *p =
		malloc(sizeof(*p), M_DEVBUF, M_WAITOK | M_ZERO);
	if (p) {
		rw_init(&p->kl_lock, "minderkl");
		klist_init_rwlock(&p->kn_list, &p->kl_lock);
	}
	return p;
}

void minder_pal_poll_destroy(minder_pal_poll_t *poll)
{
	if (poll) {
		klist_free(&poll->kn_list);
		free(poll, M_DEVBUF, sizeof(*poll));
	}
}

void minder_pal_poll_register(minder_pal_poll_t *poll, void *os_file,
			      void *os_poll_table)
{
	struct minder_ob_file_priv *priv =
		(struct minder_ob_file_priv *)os_file;

	(void)os_poll_table;
	if (priv && poll)
		priv->poll = poll;
}

void minder_pal_poll_notify(minder_pal_poll_t *poll, bool sync)
{
	(void)sync;
	if (poll)
		knote(&poll->kn_list, 0);
}

struct klist *minder_openbsd_poll_klist(struct minder_pal_poll *poll)
{
	return poll ? &poll->kn_list : NULL;
}

minder_pal_work_t *minder_pal_work_create(minder_pal_work_fn_t fn, void *ctx)
{
	struct minder_pal_work *w =
		malloc(sizeof(*w), M_DEVBUF, M_WAITOK | M_ZERO);
	if (w) {
		w->fn = fn;
		w->ctx = ctx;
		w->queued = 0;
		task_set(&w->task, minder_ob_work_thunk, w);
	}
	return w;
}

void minder_pal_work_destroy(minder_pal_work_t *work)
{
	if (work) {
		task_del(systq, &work->task);
		taskq_barrier(systq);
		free(work, M_DEVBUF, sizeof(*work));
	}
}

bool minder_pal_work_schedule(minder_pal_work_t *work)
{
	if (!work)
		return false;
	if (atomic_cas_uint(&work->queued, 0, 1) != 0)
		return true;
	return task_add(systq, &work->task) != 0;
}

/* -------------------------------------------------------------------------
 * Tasks, Credentials & Security Hooks
 * ------------------------------------------------------------------------- */
minder_pal_task_t *minder_pal_task_get_current_group_leader(void)
{
	struct minder_pal_task *t =
		malloc(sizeof(*t), M_DEVBUF, M_WAITOK | M_ZERO);
	if (!t)
		return NULL;
	t->pr = curproc->p_p;
	t->pid = t->pr->ps_pid;
	t->tid = t->pr->ps_pid;
	return t;
}

minder_pal_task_t *minder_pal_task_get_current(void)
{
	struct minder_pal_task *t =
		malloc(sizeof(*t), M_DEVBUF, M_WAITOK | M_ZERO);
	if (!t)
		return NULL;
	t->pr = curproc->p_p;
	t->pid = curproc->p_tid;
	t->tid = t->pr->ps_pid;
	return t;
}

minder_pal_task_t *minder_pal_task_ref(minder_pal_task_t *task)
{
	struct minder_pal_task *t;
	if (!task)
		return NULL;
	t = malloc(sizeof(*t), M_DEVBUF, M_WAITOK | M_ZERO);
	if (t)
		*t = *task;
	return t;
}

void minder_pal_task_unref(minder_pal_task_t *task)
{
	if (task)
		free(task, M_DEVBUF, sizeof(*task));
}

bool minder_pal_task_eq(const minder_pal_task_t *a, const minder_pal_task_t *b)
{
	return a && b && a->pid == b->pid && a->tid == b->tid;
}

bool minder_pal_task_is_current_group_leader(const minder_pal_task_t *task)
{
	return task && task->tid == curproc->p_p->ps_pid;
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
	return (int32_t)curproc->p_tid;
}

int32_t minder_pal_current_tgid(void)
{
	return (int32_t)curproc->p_p->ps_pid;
}

uint32_t minder_pal_current_euid(void)
{
	return (uint32_t)curproc->p_ucred->cr_uid;
}

uint32_t minder_pal_uid_in_current_ns(uint32_t raw_uid)
{
	return raw_uid;
}

minder_pal_cred_t *minder_pal_cred_from_file(void *os_file)
{
	struct minder_pal_cred *c =
		malloc(sizeof(*c), M_DEVBUF, M_WAITOK | M_ZERO);
	(void)os_file;
	if (c)
		c->cred = crhold(curproc->p_ucred);
	return c;
}

minder_pal_cred_t *minder_pal_cred_ref(minder_pal_cred_t *cred)
{
	struct minder_pal_cred *c;
	if (!cred)
		return NULL;
	c = malloc(sizeof(*c), M_DEVBUF, M_WAITOK | M_ZERO);
	if (c)
		c->cred = crhold(cred->cred);
	return c;
}

void minder_pal_cred_unref(minder_pal_cred_t *cred)
{
	if (cred) {
		crfree(cred->cred);
		free(cred, M_DEVBUF, sizeof(*cred));
	}
}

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
	struct file *fp = fd_getfile(curproc->p_fd, (int)fd);
	if (!fp)
		return NULL;
	return from_ob_file(fp);
}

void minder_pal_fput(minder_pal_file_t *file)
{
	if (file)
		FRELE(to_ob_file(file), curproc);
}

int minder_pal_fd_reserve(uint32_t *out_fd)
{
	struct filedesc *fdp = curproc->p_fd;
	int fd = -1;
	int rc;

	fdplock(fdp);
	rc = fdalloc(curproc, 0, &fd);
	fdpunlock(fdp);
	if (rc != 0)
		return -rc;
	*out_fd = (uint32_t)fd;
	return 0;
}

void minder_pal_fd_cancel(uint32_t fd)
{
	struct filedesc *fdp = curproc->p_fd;

	fdplock(fdp);
	fdremove(fdp, (int)fd);
	fdpunlock(fdp);
}

void minder_pal_fd_install(uint32_t fd, minder_pal_file_t *file)
{
	struct filedesc *fdp = curproc->p_fd;
	struct file *fp = to_ob_file(file);

	fdplock(fdp);
	FREF(fp);
	fdinsert(fdp, (int)fd, UF_EXCLOSE, fp);
	fdpunlock(fdp);
	FRELE(fp, curproc);
}

int minder_pal_deferred_close_fd(uint32_t fd)
{
	struct filedesc *fdp = curproc->p_fd;
	int rc;

	fdplock(fdp);
	rc = fdrelease(curproc, (int)fd);
	/* fdrelease() unlocks fdp internally */
	return rc ? -rc : 0;
}

bool minder_pal_file_is_nonblock(void *os_file)
{
	struct minder_ob_file_priv *priv =
		(struct minder_ob_file_priv *)os_file;
	return priv && ((priv->fflags & FNONBLOCK) != 0);
}

/* -------------------------------------------------------------------------
 * Time, Logging, Diagnostics, Netlink, Tracepoints
 * ------------------------------------------------------------------------- */
uint64_t minder_pal_monotonic_ms(void)
{
	struct timespec ts;
	getnanouptime(&ts);
	return (uint64_t)ts.tv_sec * 1000ULL +
	       (uint64_t)ts.tv_nsec / 1000000ULL;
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
	struct minder_ob_seqbuf {
		char *buf;
		size_t cap;
		size_t len;
	};
	struct minder_ob_seqbuf *sb = (struct minder_ob_seqbuf *)seq;
	va_list ap;
	int n;

	if (!sb || !sb->buf || sb->len >= sb->cap)
		return;
	va_start(ap, fmt);
	n = vsnprintf(sb->buf + sb->len, sb->cap - sb->len, fmt, ap);
	va_end(ap);
	if (n > 0) {
		size_t avail = sb->cap - sb->len - 1;
		sb->len += ((size_t)n < avail) ? (size_t)n : avail;
	}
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
