// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minder Binder IPC - Linux Kernel C11 Platform Abstraction Layer (Core Primitives)
 */

#define pr_fmt(fmt) "minder: " fmt

#include "minder_pal.h"
#include "minder_core.h"
#include "compat.h"
#include "kdeps.h"

#include <linux/cred.h>
#include <linux/fdtable.h>
#include <linux/file.h>
#include <linux/freezer.h>
#include <linux/ktime.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/pid.h>
#include <linux/pid_namespace.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/sched/task.h>
#include <linux/security.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/spinlock.h>
#include <linux/task_work.h>
#include <linux/uaccess.h>
#include <linux/uidgid.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>
#include <linux/workqueue.h>

extern struct workqueue_struct *minder_get_wq(void);

struct minder_pal_spinlock {
	spinlock_t lock;
};

struct minder_pal_mutex {
	struct mutex lock;
};

struct minder_pal_condvar {
	wait_queue_head_t wq;
};

struct minder_pal_poll {
	wait_queue_head_t wq;
};

struct minder_pal_work {
	struct work_struct ws;
	minder_pal_work_fn_t fn;
	void *ctx;
};

struct minder_pal_task {
	struct task_struct *task;
};

struct minder_pal_cred {
	const struct cred *cred;
};

/*
 * Linux casts `struct file *` directly to/from `minder_pal_file_t *` to avoid
 * an extra wrapper allocation on every FD transfer.
 */
static inline struct file *to_linux_file(minder_pal_file_t *f)
{
	return (struct file *)f;
}

static inline minder_pal_file_t *from_linux_file(struct file *f)
{
	return (minder_pal_file_t *)f;
}

/* -------------------------------------------------------------------------
 * Memory allocation
 * ------------------------------------------------------------------------- */
void *minder_pal_alloc(size_t size, uint32_t flags)
{
	gfp_t gfp = (flags & MINDER_ALLOC_ATOMIC) ? GFP_ATOMIC : GFP_KERNEL;
	size_t sz = size ? size : 1;

	if (flags & MINDER_ALLOC_ZERO)
		gfp |= __GFP_ZERO;

	if (flags & MINDER_ALLOC_VMALLOC)
		return kvmalloc(sz, gfp);
	return kmalloc(sz, gfp);
}

void minder_pal_free(void *ptr)
{
	kvfree(ptr);
}

/* -------------------------------------------------------------------------
 * Synchronization primitives
 * ------------------------------------------------------------------------- */
minder_pal_spinlock_t *minder_pal_spinlock_create(void)
{
	struct minder_pal_spinlock *s =
		kmalloc(sizeof(*s), GFP_KERNEL);
	if (s)
		spin_lock_init(&s->lock);
	return s;
}

void minder_pal_spinlock_destroy(minder_pal_spinlock_t *lock)
{
	kfree(lock);
}

void minder_pal_spinlock_lock(minder_pal_spinlock_t *lock)
{
	spin_lock(&lock->lock);
}

void minder_pal_spinlock_unlock(minder_pal_spinlock_t *lock)
{
	spin_unlock(&lock->lock);
}

minder_pal_mutex_t *minder_pal_mutex_create(void)
{
	struct minder_pal_mutex *m = kmalloc(sizeof(*m), GFP_KERNEL);
	if (m)
		mutex_init(&m->lock);
	return m;
}

void minder_pal_mutex_destroy(minder_pal_mutex_t *lock)
{
	if (lock) {
		mutex_destroy(&lock->lock);
		kfree(lock);
	}
}

void minder_pal_mutex_lock(minder_pal_mutex_t *lock)
{
	mutex_lock(&lock->lock);
}

void minder_pal_mutex_unlock(minder_pal_mutex_t *lock)
{
	mutex_unlock(&lock->lock);
}

minder_pal_condvar_t *minder_pal_condvar_create(void)
{
	struct minder_pal_condvar *cv = kmalloc(sizeof(*cv), GFP_KERNEL);
	if (cv)
		init_waitqueue_head(&cv->wq);
	return cv;
}

void minder_pal_condvar_destroy(minder_pal_condvar_t *cv)
{
	kfree(cv);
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
	DEFINE_WAIT(wait);
	enum minder_wait_result res = MINDER_WAIT_WOKEN;
	long state = (interruptible ? TASK_INTERRUPTIBLE : TASK_UNINTERRUPTIBLE) |
		     (freezable ? TASK_FREEZABLE : 0);

	prepare_to_wait_exclusive(&cv->wq, &wait, state);

	if (interruptible && signal_pending(current)) {
		finish_wait(&cv->wq, &wait);
		if (remaining_ms)
			*remaining_ms = timeout_ms;
		return MINDER_WAIT_SIGNAL;
	}

	spin_unlock(&spinlock->lock);

	if (has_timeout) {
		long j = msecs_to_jiffies(timeout_ms);
		long rem = schedule_timeout(j);
		if (interruptible && signal_pending(current))
			res = MINDER_WAIT_SIGNAL;
		else if (rem <= 0)
			res = MINDER_WAIT_TIMEOUT;
		if (remaining_ms)
			*remaining_ms = rem > 0 ? jiffies_to_msecs(rem) : 0;
	} else {
		schedule();
		if (interruptible && signal_pending(current))
			res = MINDER_WAIT_SIGNAL;
	}

	spin_lock(&spinlock->lock);
	finish_wait(&cv->wq, &wait);
	return res;
}

void minder_pal_condvar_notify_one(minder_pal_condvar_t *cv)
{
	wake_up_interruptible(&cv->wq);
}

void minder_pal_condvar_notify_sync(minder_pal_condvar_t *cv)
{
	__wake_up_sync_key(&cv->wq, TASK_INTERRUPTIBLE, poll_to_key(0));
}

void minder_pal_condvar_notify_all(minder_pal_condvar_t *cv)
{
	wake_up_interruptible_all(&cv->wq);
}

/* -------------------------------------------------------------------------
 * Poll waitqueue & Deferred workqueue
 * ------------------------------------------------------------------------- */
minder_pal_poll_t *minder_pal_poll_create(void)
{
	struct minder_pal_poll *p = kmalloc(sizeof(*p), GFP_KERNEL);
	if (p)
		init_waitqueue_head(&p->wq);
	return p;
}

void minder_pal_poll_destroy(minder_pal_poll_t *poll)
{
	kfree(poll);
}

void minder_pal_poll_register(minder_pal_poll_t *poll, void *os_file,
			      void *os_poll_table)
{
	poll_wait((struct file *)os_file, &poll->wq, (poll_table *)os_poll_table);
}

void minder_pal_poll_notify(minder_pal_poll_t *poll, bool sync)
{
	if (!poll)
		return;
	if (sync)
		wake_up_interruptible_sync_poll(&poll->wq, EPOLLIN);
	else
		wake_up_interruptible_poll(&poll->wq, EPOLLIN);
}

static void minder_linux_work_thunk(struct work_struct *ws)
{
	struct minder_pal_work *w =
		container_of(ws, struct minder_pal_work, ws);
	if (w->fn)
		w->fn(w->ctx);
}

minder_pal_work_t *minder_pal_work_create(minder_pal_work_fn_t fn, void *ctx)
{
	struct minder_pal_work *w = kmalloc(sizeof(*w), GFP_KERNEL);
	if (w) {
		INIT_WORK(&w->ws, minder_linux_work_thunk);
		w->fn = fn;
		w->ctx = ctx;
	}
	return w;
}

void minder_pal_work_destroy(minder_pal_work_t *work)
{
	if (work) {
		cancel_work_sync(&work->ws);
		kfree(work);
	}
}

bool minder_pal_work_schedule(minder_pal_work_t *work)
{
	struct workqueue_struct *wq = minder_get_wq();
	if (!work || !wq)
		return false;
	return queue_work(wq, &work->ws);
}

/* -------------------------------------------------------------------------
 * Tasks, Credentials & LSM Security Hooks
 * ------------------------------------------------------------------------- */
minder_pal_task_t *minder_pal_task_get_current_group_leader(void)
{
	struct minder_pal_task *t = kmalloc(sizeof(*t), GFP_KERNEL);
	if (!t)
		return NULL;
	t->task = current->group_leader;
	get_task_struct(t->task);
	return t;
}

minder_pal_task_t *minder_pal_task_get_current(void)
{
	struct minder_pal_task *t = kmalloc(sizeof(*t), GFP_KERNEL);
	if (!t)
		return NULL;
	t->task = current;
	get_task_struct(t->task);
	return t;
}

minder_pal_task_t *minder_pal_task_ref(minder_pal_task_t *task)
{
	struct minder_pal_task *t;
	if (!task)
		return NULL;
	t = kmalloc(sizeof(*t), GFP_KERNEL);
	if (!t)
		return NULL;
	t->task = task->task;
	get_task_struct(t->task);
	return t;
}

void minder_pal_task_unref(minder_pal_task_t *task)
{
	if (task) {
		put_task_struct(task->task);
		kfree(task);
	}
}

bool minder_pal_task_eq(const minder_pal_task_t *a, const minder_pal_task_t *b)
{
	return a && b && a->task == b->task;
}

bool minder_pal_task_is_current_group_leader(const minder_pal_task_t *task)
{
	return task && task->task == current->group_leader;
}

int32_t minder_pal_task_pid(const minder_pal_task_t *task)
{
	return task ? (int32_t)task_pid_nr(task->task) : 0;
}

int32_t minder_pal_task_tgid_in_current_ns(const minder_pal_task_t *task)
{
	if (!task)
		return 0;
	return (int32_t)minder_kdep_task_tgid_nr_ns(
		task->task, task_active_pid_ns(current));
}

int32_t minder_pal_current_pid(void)
{
	return (int32_t)task_pid_nr(current);
}

int32_t minder_pal_current_tgid(void)
{
	return (int32_t)task_tgid_nr(current);
}

uint32_t minder_pal_current_euid(void)
{
	return from_kuid_munged(current_user_ns(), current_euid());
}

uint32_t minder_pal_uid_in_current_ns(uint32_t raw_uid)
{
	kuid_t kuid = make_kuid(&init_user_ns, raw_uid);
	return from_kuid_munged(current_user_ns(), kuid);
}

minder_pal_cred_t *minder_pal_cred_from_file(void *os_file)
{
	struct file *f = (struct file *)os_file;
	struct minder_pal_cred *c = kmalloc(sizeof(*c), GFP_KERNEL);
	if (!c)
		return NULL;
	c->cred = f ? get_cred(f->f_cred) : get_current_cred();
	return c;
}

minder_pal_cred_t *minder_pal_cred_ref(minder_pal_cred_t *cred)
{
	struct minder_pal_cred *c;
	if (!cred)
		return NULL;
	c = kmalloc(sizeof(*c), GFP_KERNEL);
	if (!c)
		return NULL;
	c->cred = get_cred(cred->cred);
	return c;
}

void minder_pal_cred_unref(minder_pal_cred_t *cred)
{
	if (cred) {
		put_cred(cred->cred);
		kfree(cred);
	}
}

int minder_pal_sec_set_context_mgr(const minder_pal_cred_t *mgr_cred)
{
	if (!mgr_cred)
		return -EINVAL;
	return minder_kdep_security_binder_set_context_mgr(mgr_cred->cred);
}

int minder_pal_sec_transaction(const minder_pal_cred_t *from_cred,
			       const minder_pal_cred_t *to_cred)
{
	if (!from_cred || !to_cred)
		return -EINVAL;
	return minder_kdep_security_binder_transaction(
		from_cred->cred, to_cred->cred);
}

int minder_pal_sec_transfer_binder(const minder_pal_cred_t *from_cred,
				   const minder_pal_cred_t *to_cred)
{
	if (!from_cred || !to_cred)
		return -EINVAL;
	return minder_kdep_security_binder_transfer_binder(
		from_cred->cred, to_cred->cred);
}

int minder_pal_sec_transfer_file(const minder_pal_cred_t *from_cred,
				 const minder_pal_cred_t *to_cred,
				 minder_pal_file_t *file)
{
	if (!from_cred || !to_cred || !file)
		return -EINVAL;
	return minder_kdep_security_binder_transfer_file(
		from_cred->cred, to_cred->cred, to_linux_file(file));
}

#if MINDER_HAS_LSM_CONTEXT
struct minder_secctx_holder {
	struct lsm_context lsm;
};
#else
struct minder_secctx_holder {
	char *data;
	u32 len;
};
#endif

int minder_pal_sec_get_secctx(const minder_pal_cred_t *cred,
			      const char **out_ctx,
			      size_t *out_len,
			      void **out_handle)
{
#ifdef CONFIG_SECURITY
	u32 secid = 0;
	struct minder_secctx_holder *h;
	int rc;

	if (!cred)
		return -EINVAL;

	h = kzalloc(sizeof(*h), GFP_KERNEL);
	if (!h)
		return -ENOMEM;

	security_cred_getsecid(cred->cred, &secid);
#if MINDER_HAS_LSM_CONTEXT
	rc = security_secid_to_secctx(secid, &h->lsm);
	if (rc != 0) {
		kfree(h);
		return rc;
	}
	*out_ctx = h->lsm.context;
	*out_len = (size_t)h->lsm.len;
#else
	rc = security_secid_to_secctx(secid, &h->data, &h->len);
	if (rc != 0) {
		kfree(h);
		return rc;
	}
	*out_ctx = h->data;
	*out_len = (size_t)h->len;
#endif
	*out_handle = h;
	return 0;
#else
	(void)cred;
	*out_ctx = NULL;
	*out_len = 0;
	*out_handle = NULL;
	return -EOPNOTSUPP;
#endif
}

void minder_pal_sec_release_secctx(void *handle)
{
	struct minder_secctx_holder *h = handle;
	if (!h)
		return;
#ifdef CONFIG_SECURITY
#if MINDER_HAS_LSM_CONTEXT
	security_release_secctx(&h->lsm);
#else
	security_release_secctx(h->data, h->len);
#endif
#endif
	kfree(h);
}

/* -------------------------------------------------------------------------
 * Userspace memory access & File descriptors
 * ------------------------------------------------------------------------- */
int minder_pal_copy_from_user(void *dst, uint64_t user_addr, size_t len)
{
	if (len == 0)
		return 0;
	if (copy_from_user(dst, (const void __user *)(uintptr_t)user_addr, len))
		return -EFAULT;
	return 0;
}

int minder_pal_copy_to_user(uint64_t user_addr, const void *src, size_t len)
{
	if (len == 0)
		return 0;
	if (copy_to_user((void __user *)(uintptr_t)user_addr, src, len))
		return -EFAULT;
	return 0;
}

minder_pal_file_t *minder_pal_fget(uint32_t fd)
{
	return from_linux_file(fget((unsigned int)fd));
}

void minder_pal_fput(minder_pal_file_t *file)
{
	if (file)
		fput(to_linux_file(file));
}

int minder_pal_fd_reserve(uint32_t *out_fd)
{
	int fd = get_unused_fd_flags(O_CLOEXEC);
	if (fd < 0)
		return fd;
	*out_fd = (uint32_t)fd;
	return 0;
}

void minder_pal_fd_cancel(uint32_t fd)
{
	put_unused_fd((unsigned int)fd);
}

void minder_pal_fd_install(uint32_t fd, minder_pal_file_t *file)
{
	fd_install((unsigned int)fd, to_linux_file(file));
}

struct minder_deferred_close {
	struct callback_head twork;
	struct file *file;
};

static void minder_do_deferred_fput(struct callback_head *head)
{
	struct minder_deferred_close *dc =
		container_of(head, struct minder_deferred_close, twork);
	struct file *f = dc->file;
	kfree(dc);
	if (f)
		filp_close(f, current->files);
}

int minder_pal_deferred_close_fd(uint32_t fd)
{
	struct minder_deferred_close *dc;
	struct file *f = minder_kdep_close_fd_get_file((unsigned int)fd);
	if (!f)
		return -EBADF;

	if (current->flags & PF_KTHREAD) {
		fput(f);
		return 0;
	}

	dc = kmalloc(sizeof(*dc), GFP_KERNEL);
	if (!dc) {
		fput(f);
		return -ENOMEM;
	}
	init_task_work(&dc->twork, minder_do_deferred_fput);
	dc->file = f;
	if (minder_kdep_task_work_add(current, &dc->twork, TWA_RESUME) != 0) {
		kfree(dc);
		fput(f);
		return -ESRCH;
	}
	return 0;
}

bool minder_pal_file_is_nonblock(void *os_file)
{
	struct file *f = (struct file *)os_file;
	return f && ((f->f_flags & O_NONBLOCK) != 0);
}

/* -------------------------------------------------------------------------
 * Time, Logging, Diagnostics
 * ------------------------------------------------------------------------- */
uint64_t minder_pal_monotonic_ms(void)
{
	return (uint64_t)(ktime_get_boottime_ns() / NSEC_PER_MSEC);
}

void minder_pal_log(int level, const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;

	switch (level) {
	case MINDER_LOG_ERR:
		printk(KERN_ERR pr_fmt("%pV"), &vaf);
		break;
	case MINDER_LOG_WARN:
		printk(KERN_WARNING pr_fmt("%pV"), &vaf);
		break;
	case MINDER_LOG_INFO:
		printk(KERN_INFO pr_fmt("%pV"), &vaf);
		break;
	default:
		printk(KERN_DEBUG pr_fmt("%pV"), &vaf);
		break;
	}
	va_end(args);
}

void minder_pal_seq_printf(void *seq, const char *fmt, ...)
{
	va_list args;
	if (!seq)
		return;
	va_start(args, fmt);
	seq_vprintf((struct seq_file *)seq, fmt, args);
	va_end(args);
}
