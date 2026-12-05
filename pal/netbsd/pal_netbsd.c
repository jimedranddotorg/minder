/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - NetBSD Kernel Platform Abstraction Layer
 */

#include "minder_pal.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/kmem.h>
#include <sys/mutex.h>
#include <sys/condvar.h>
#include <sys/proc.h>
#include <sys/lwp.h>
#include <sys/kauth.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/fcntl.h>
#include <sys/workqueue.h>
#include <sys/time.h>
#include <sys/select.h>
#include <sys/event.h>
#include <sys/poll.h>
#include <sys/atomic.h>

static struct workqueue *g_minder_wq;

struct minder_nb_alloc_hdr {
	size_t total_size;
	uint64_t reserved;
};

struct minder_pal_spinlock {
	kmutex_t mtx;
};

struct minder_pal_mutex {
	kmutex_t mtx;
};

struct minder_pal_condvar {
	kcondvar_t cv;
};

struct minder_pal_poll {
	struct selinfo sel;
	struct klist kn_list;
	kmutex_t lock;
};

struct minder_pal_work {
	struct work wk;
	minder_pal_work_fn_t fn;
	void *ctx;
	unsigned int queued;
};

struct minder_pal_task {
	struct proc *proc;
	pid_t pid;
	pid_t tid;
};

struct minder_pal_cred {
	kauth_cred_t cred;
};

static inline file_t *to_nb_file(minder_pal_file_t *f)
{
	return (file_t *)f;
}

static inline minder_pal_file_t *from_nb_file(file_t *f)
{
	return (minder_pal_file_t *)f;
}

static void minder_nb_work_thunk(struct work *wk, void *arg)
{
	struct minder_pal_work *w = (struct minder_pal_work *)wk;
	(void)arg;
	if (!w)
		return;
	atomic_swap_uint(&w->queued, 0);
	if (w->fn)
		w->fn(w->ctx);
}

int minder_netbsd_pal_init(void)
{
	int rc = workqueue_create(&g_minder_wq, "minderwq",
				  minder_nb_work_thunk, NULL,
				  PRI_NONE, IPL_NONE, WQ_MPSAFE);
	return rc ? -rc : 0;
}

void minder_netbsd_pal_fini(void)
{
	if (g_minder_wq) {
		workqueue_destroy(g_minder_wq);
		g_minder_wq = NULL;
	}
}

/* -------------------------------------------------------------------------
 * Memory allocation (kmem with stored allocation size header)
 * ------------------------------------------------------------------------- */
void *minder_pal_alloc(size_t size, uint32_t flags)
{
	km_flag_t kmf = (flags & MINDER_ALLOC_ATOMIC) ? KM_NOSLEEP : KM_SLEEP;
	size_t payload = size ? size : 1;
	size_t total = sizeof(struct minder_nb_alloc_hdr) + payload;
	struct minder_nb_alloc_hdr *hdr;

	if (total < payload)
		return NULL;

	hdr = (flags & MINDER_ALLOC_ZERO)
		      ? kmem_zalloc(total, kmf)
		      : kmem_alloc(total, kmf);
	if (!hdr)
		return NULL;

	hdr->total_size = total;
	hdr->reserved = 0;
	return (void *)(hdr + 1);
}

void minder_pal_free(void *ptr)
{
	struct minder_nb_alloc_hdr *hdr;

	if (!ptr)
		return;
	hdr = ((struct minder_nb_alloc_hdr *)ptr) - 1;
	kmem_free(hdr, hdr->total_size);
}

/* -------------------------------------------------------------------------
 * Synchronization primitives
 * ------------------------------------------------------------------------- */
minder_pal_spinlock_t *minder_pal_spinlock_create(void)
{
	struct minder_pal_spinlock *s =
		kmem_zalloc(sizeof(*s), KM_SLEEP);
	if (s)
		mutex_init(&s->mtx, MUTEX_DEFAULT, IPL_NONE);
	return s;
}

void minder_pal_spinlock_destroy(minder_pal_spinlock_t *lock)
{
	if (lock) {
		mutex_destroy(&lock->mtx);
		kmem_free(lock, sizeof(*lock));
	}
}

void minder_pal_spinlock_lock(minder_pal_spinlock_t *lock)
{
	mutex_enter(&lock->mtx);
}

void minder_pal_spinlock_unlock(minder_pal_spinlock_t *lock)
{
	mutex_exit(&lock->mtx);
}

minder_pal_mutex_t *minder_pal_mutex_create(void)
{
	struct minder_pal_mutex *m =
		kmem_zalloc(sizeof(*m), KM_SLEEP);
	if (m)
		mutex_init(&m->mtx, MUTEX_DEFAULT, IPL_NONE);
	return m;
}

void minder_pal_mutex_destroy(minder_pal_mutex_t *lock)
{
	if (lock) {
		mutex_destroy(&lock->mtx);
		kmem_free(lock, sizeof(*lock));
	}
}

void minder_pal_mutex_lock(minder_pal_mutex_t *lock)
{
	mutex_enter(&lock->mtx);
}

void minder_pal_mutex_unlock(minder_pal_mutex_t *lock)
{
	mutex_exit(&lock->mtx);
}

minder_pal_condvar_t *minder_pal_condvar_create(void)
{
	struct minder_pal_condvar *cv =
		kmem_zalloc(sizeof(*cv), KM_SLEEP);
	if (cv)
		cv_init(&cv->cv, "minder_cv");
	return cv;
}

void minder_pal_condvar_destroy(minder_pal_condvar_t *cv)
{
	if (cv) {
		cv_destroy(&cv->cv);
		kmem_free(cv, sizeof(*cv));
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
	struct timespec start, now, diff;
	int ticks;
	int rc;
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

	ticks = (int)(((uint64_t)timeout_ms * hz + 999U) / 1000U);
	if (ticks <= 0 && timeout_ms > 0)
		ticks = 1;

	getnanouptime(&start);
	if (interruptible)
		rc = cv_timedwait_sig(&cv->cv, &spinlock->mtx, ticks);
	else
		rc = cv_timedwait(&cv->cv, &spinlock->mtx, ticks);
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
	struct minder_pal_poll *p = kmem_zalloc(sizeof(*p), KM_SLEEP);
	if (p) {
		selinit(&p->sel);
		klist_init(&p->kn_list);
		mutex_init(&p->lock, MUTEX_DEFAULT, IPL_NONE);
	}
	return p;
}

void minder_pal_poll_destroy(minder_pal_poll_t *poll)
{
	if (poll) {
		seldestroy(&poll->sel);
		klist_fini(&poll->kn_list);
		mutex_destroy(&poll->lock);
		kmem_free(poll, sizeof(*poll));
	}
}

void minder_pal_poll_register(minder_pal_poll_t *poll, void *os_file,
			      void *os_poll_table)
{
	struct minder_nb_file_priv *priv =
		(struct minder_nb_file_priv *)os_file;

	if (!poll)
		return;
	if (priv)
		priv->poll = poll;
	/* Non-NULL sentinel means caller is only binding kqfilter klist. */
	if (!os_poll_table)
		selrecord(curlwp, &poll->sel);
}

void minder_pal_poll_notify(minder_pal_poll_t *poll, bool sync)
{
	(void)sync;
	if (poll) {
		selnotify(&poll->sel, POLLIN | POLLRDNORM, 0);
		mutex_enter(&poll->lock);
		KNOTE(&poll->kn_list, 0);
		mutex_exit(&poll->lock);
	}
}

struct selinfo *minder_netbsd_poll_selinfo(struct minder_pal_poll *poll)
{
	return poll ? &poll->sel : NULL;
}

struct klist *minder_netbsd_poll_klist(struct minder_pal_poll *poll)
{
	return poll ? &poll->kn_list : NULL;
}

minder_pal_work_t *minder_pal_work_create(minder_pal_work_fn_t fn, void *ctx)
{
	struct minder_pal_work *w = kmem_zalloc(sizeof(*w), KM_SLEEP);
	if (w) {
		w->fn = fn;
		w->ctx = ctx;
		w->queued = 0;
	}
	return w;
}

void minder_pal_work_destroy(minder_pal_work_t *work)
{
	if (work) {
		if (g_minder_wq)
			workqueue_wait(g_minder_wq, &work->wk);
		kmem_free(work, sizeof(*work));
	}
}

bool minder_pal_work_schedule(minder_pal_work_t *work)
{
	if (!work || !g_minder_wq)
		return false;
	if (atomic_cas_uint(&work->queued, 0, 1) != 0)
		return true;
	workqueue_enqueue(g_minder_wq, &work->wk, NULL);
	return true;
}

/* -------------------------------------------------------------------------
 * Tasks, Credentials & Security Hooks
 * ------------------------------------------------------------------------- */
minder_pal_task_t *minder_pal_task_get_current_group_leader(void)
{
	struct minder_pal_task *t = kmem_zalloc(sizeof(*t), KM_SLEEP);
	if (!t)
		return NULL;
	t->proc = curproc;
	t->pid = curproc->p_pid;
	t->tid = curproc->p_pid;
	return t;
}

minder_pal_task_t *minder_pal_task_get_current(void)
{
	struct minder_pal_task *t = kmem_zalloc(sizeof(*t), KM_SLEEP);
	if (!t)
		return NULL;
	t->proc = curproc;
	t->pid = (pid_t)curlwp->l_lid;
	t->tid = curproc->p_pid;
	return t;
}

minder_pal_task_t *minder_pal_task_ref(minder_pal_task_t *task)
{
	struct minder_pal_task *t;
	if (!task)
		return NULL;
	t = kmem_zalloc(sizeof(*t), KM_SLEEP);
	if (t)
		*t = *task;
	return t;
}

void minder_pal_task_unref(minder_pal_task_t *task)
{
	if (task)
		kmem_free(task, sizeof(*task));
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
	return (int32_t)curlwp->l_lid;
}

int32_t minder_pal_current_tgid(void)
{
	return (int32_t)curproc->p_pid;
}

uint32_t minder_pal_current_euid(void)
{
	return (uint32_t)kauth_cred_geteuid(curlwp->l_cred);
}

uint32_t minder_pal_uid_in_current_ns(uint32_t raw_uid)
{
	return raw_uid;
}

minder_pal_cred_t *minder_pal_cred_from_file(void *os_file)
{
	struct minder_pal_cred *c = kmem_zalloc(sizeof(*c), KM_SLEEP);
	(void)os_file;
	if (c) {
		c->cred = curlwp->l_cred;
		kauth_cred_hold(c->cred);
	}
	return c;
}

minder_pal_cred_t *minder_pal_cred_ref(minder_pal_cred_t *cred)
{
	struct minder_pal_cred *c;
	if (!cred)
		return NULL;
	c = kmem_zalloc(sizeof(*c), KM_SLEEP);
	if (c) {
		c->cred = cred->cred;
		kauth_cred_hold(c->cred);
	}
	return c;
}

void minder_pal_cred_unref(minder_pal_cred_t *cred)
{
	if (cred) {
		kauth_cred_free(cred->cred);
		kmem_free(cred, sizeof(*cred));
	}
}

/* NetBSD kauth default allow for binder IPC hooks. */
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
	file_t *fp = fd_getfile((int)fd);
	if (!fp)
		return NULL;
	mutex_enter(&fp->f_lock);
	fp->f_count++;
	mutex_exit(&fp->f_lock);
	fd_putfile((int)fd);
	return from_nb_file(fp);
}

void minder_pal_fput(minder_pal_file_t *file)
{
	if (file)
		closef(to_nb_file(file));
}

int minder_pal_fd_reserve(uint32_t *out_fd)
{
	int fd = -1;
	int rc = fd_alloc(curproc, 0, &fd);
	if (rc != 0)
		return -rc;
	*out_fd = (uint32_t)fd;
	return 0;
}

void minder_pal_fd_cancel(uint32_t fd)
{
	fd_abort(curproc, NULL, (int)fd);
}

void minder_pal_fd_install(uint32_t fd, minder_pal_file_t *file)
{
	file_t *fp = to_nb_file(file);
	fd_set_exclose(curlwp, (int)fd, true);
	fd_affix(curproc, fp, (int)fd);
}

int minder_pal_deferred_close_fd(uint32_t fd)
{
	int rc = fd_close((unsigned int)fd);
	return rc ? -rc : 0;
}

bool minder_pal_file_is_nonblock(void *os_file)
{
	struct minder_nb_file_priv *priv =
		(struct minder_nb_file_priv *)os_file;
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
	struct minder_nb_seqbuf {
		char *buf;
		size_t cap;
		size_t len;
	};
	struct minder_nb_seqbuf *sb = (struct minder_nb_seqbuf *)seq;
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
