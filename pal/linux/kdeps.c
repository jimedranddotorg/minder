// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minder Binder IPC - Unexported Kernel Symbol Resolver
 */

#define pr_fmt(fmt) "minder: " fmt

#include "compat.h"
#include "kdeps.h"

#include <linux/kprobes.h>
#include <linux/sched/mm.h>
#include <linux/sched/task.h>
#include <linux/task_work.h>
#include <linux/fdtable.h>
#include <linux/pid_namespace.h>
#include <linux/ipc_namespace.h>
#include <linux/file.h>

typedef unsigned long (*minder_kallsyms_fn_t)(const char *name);

#if MINDER_SEC_BINDER_USES_CRED
typedef int (*fn_sec_mgr_t)(const struct cred *mgr);
typedef int (*fn_sec_txn_t)(const struct cred *from, const struct cred *to);
typedef int (*fn_sec_txb_t)(const struct cred *from, const struct cred *to);
typedef int (*fn_sec_txf_t)(const struct cred *from, const struct cred *to,
			    const struct file *file);
#else
typedef int (*fn_sec_mgr_t)(struct task_struct *mgr);
typedef int (*fn_sec_txn_t)(struct task_struct *from, struct task_struct *to);
typedef int (*fn_sec_txb_t)(struct task_struct *from, struct task_struct *to);
typedef int (*fn_sec_txf_t)(struct task_struct *from, struct task_struct *to,
			    struct file *file);
#endif

typedef struct file *(*fn_file_close_fd_t)(unsigned int fd);
typedef int (*fn_close_fd_get_file_t)(unsigned int fd, struct file **res);
typedef int (*fn_task_work_add_t)(struct task_struct *task,
				  struct callback_head *twork,
				  enum task_work_notify_mode mode);
#if MINDER_HAS_ZAP_PAGE_RANGE_SINGLE
struct zap_details;
typedef void (*fn_zap_single_t)(struct vm_area_struct *vma,
				unsigned long address,
				unsigned long size,
				struct zap_details *details);
#else
struct mmu_gather;
typedef void (*fn_zap_range_t)(struct vm_area_struct *vma,
			       unsigned long address,
			       unsigned long size);
#endif
typedef void (*fn_mmput_async_t)(struct mm_struct *mm);
typedef pid_t (*fn_task_tgid_nr_ns_t)(struct task_struct *tsk,
				      struct pid_namespace *ns);
typedef void (*fn_put_ipc_ns_t)(struct ipc_namespace *ns);

static minder_kallsyms_fn_t g_kallsyms_lookup;

static fn_sec_mgr_t g_sec_mgr;
static fn_sec_txn_t g_sec_txn;
static fn_sec_txb_t g_sec_txb;
static fn_sec_txf_t g_sec_txf;

static fn_file_close_fd_t g_file_close_fd;
static fn_close_fd_get_file_t g_close_fd_get_file;
static fn_task_work_add_t g_task_work_add;

#if MINDER_HAS_ZAP_PAGE_RANGE_SINGLE
static fn_zap_single_t g_zap_single;
#else
static fn_zap_range_t g_zap_range;
#endif
static fn_mmput_async_t g_mmput_async;
static fn_task_tgid_nr_ns_t g_task_tgid_nr_ns;
static struct ipc_namespace *g_init_ipc_ns;
static fn_put_ipc_ns_t g_put_ipc_ns;

static void *lookup_sym(const char *name)
{
	if (!g_kallsyms_lookup)
		return NULL;
	return (void *)g_kallsyms_lookup(name);
}

int minder_kdeps_init(void)
{
#ifdef CONFIG_KPROBES
	struct kprobe kp;
	int rc;

	memset(&kp, 0, sizeof(kp));
	kp.symbol_name = "kallsyms_lookup_name";
	rc = register_kprobe(&kp);
	if (rc == 0) {
		g_kallsyms_lookup = (minder_kallsyms_fn_t)kp.addr;
		unregister_kprobe(&kp);
	} else {
		pr_warn("kallsyms_lookup_name kprobe failed (%d); optional hooks disabled\n",
			rc);
	}
#endif

	g_sec_mgr = (fn_sec_mgr_t)lookup_sym("security_binder_set_context_mgr");
	g_sec_txn = (fn_sec_txn_t)lookup_sym("security_binder_transaction");
	g_sec_txb = (fn_sec_txb_t)lookup_sym("security_binder_transfer_binder");
	g_sec_txf = (fn_sec_txf_t)lookup_sym("security_binder_transfer_file");

	g_file_close_fd = (fn_file_close_fd_t)lookup_sym("file_close_fd");
	if (!g_file_close_fd)
		g_close_fd_get_file =
			(fn_close_fd_get_file_t)lookup_sym("close_fd_get_file");

	g_task_work_add = (fn_task_work_add_t)lookup_sym("task_work_add");

#if MINDER_HAS_ZAP_PAGE_RANGE_SINGLE
	g_zap_single = (fn_zap_single_t)lookup_sym("zap_page_range_single");
#else
	g_zap_range = (fn_zap_range_t)lookup_sym("zap_page_range");
#endif

	g_mmput_async = (fn_mmput_async_t)lookup_sym("mmput_async");
	g_task_tgid_nr_ns =
		(fn_task_tgid_nr_ns_t)lookup_sym("task_tgid_nr_ns");
	g_init_ipc_ns = (struct ipc_namespace *)lookup_sym("init_ipc_ns");
	g_put_ipc_ns = (fn_put_ipc_ns_t)lookup_sym("put_ipc_ns");

	return 0;
}

#if !MINDER_SEC_BINDER_USES_CRED
static inline struct task_struct *cred_task_fallback(const struct cred *c)
{
	(void)c;
	return current;
}
#endif

int minder_kdep_security_binder_set_context_mgr(const struct cred *mgr)
{
#ifdef CONFIG_SECURITY
	if (!g_sec_mgr)
		return 0;
#if MINDER_SEC_BINDER_USES_CRED
	return g_sec_mgr(mgr);
#else
	return g_sec_mgr(cred_task_fallback(mgr));
#endif
#else
	(void)mgr;
	return 0;
#endif
}

int minder_kdep_security_binder_transaction(const struct cred *from,
					    const struct cred *to)
{
#ifdef CONFIG_SECURITY
	if (!g_sec_txn)
		return 0;
#if MINDER_SEC_BINDER_USES_CRED
	return g_sec_txn(from, to);
#else
	(void)from;
	(void)to;
	return 0;
#endif
#else
	(void)from;
	(void)to;
	return 0;
#endif
}

int minder_kdep_security_binder_transfer_binder(const struct cred *from,
						const struct cred *to)
{
#ifdef CONFIG_SECURITY
	if (!g_sec_txb)
		return 0;
#if MINDER_SEC_BINDER_USES_CRED
	return g_sec_txb(from, to);
#else
	(void)from;
	(void)to;
	return 0;
#endif
#else
	(void)from;
	(void)to;
	return 0;
#endif
}

int minder_kdep_security_binder_transfer_file(const struct cred *from,
					      const struct cred *to,
					      const struct file *file)
{
#ifdef CONFIG_SECURITY
	if (!g_sec_txf)
		return 0;
#if MINDER_SEC_BINDER_USES_CRED
	return g_sec_txf(from, to, file);
#else
	(void)from;
	(void)to;
	(void)file;
	return 0;
#endif
#else
	(void)from;
	(void)to;
	(void)file;
	return 0;
#endif
}

struct file *minder_kdep_close_fd_get_file(unsigned int fd)
{
	if (g_file_close_fd)
		return g_file_close_fd(fd);
	if (g_close_fd_get_file) {
		struct file *f = NULL;
		if (g_close_fd_get_file(fd, &f) == 0)
			return f;
	}
	return NULL;
}

int minder_kdep_task_work_add(struct task_struct *task,
			      struct callback_head *twork,
			      enum task_work_notify_mode mode)
{
	if (!g_task_work_add)
		return -ENOSYS;
	return g_task_work_add(task, twork, mode);
}

void minder_kdep_zap_page_range_single(struct vm_area_struct *vma,
				       unsigned long address,
				       unsigned long size)
{
#if MINDER_HAS_ZAP_PAGE_RANGE_SINGLE
	if (g_zap_single)
		g_zap_single(vma, address, size, NULL);
#else
	if (g_zap_range)
		g_zap_range(vma, address, size);
#endif
}

void minder_kdep_mmput_async(struct mm_struct *mm)
{
	if (!mm)
		return;
	if (g_mmput_async)
		g_mmput_async(mm);
	else
		mmput(mm);
}

pid_t minder_kdep_task_tgid_nr_ns(struct task_struct *tsk,
				  struct pid_namespace *ns)
{
	if (!tsk)
		return 0;
	if (g_task_tgid_nr_ns)
		return g_task_tgid_nr_ns(tsk, ns);
	return task_tgid_nr(tsk);
}

bool minder_kdep_has_ipc_ns(void)
{
	return g_init_ipc_ns != NULL && g_put_ipc_ns != NULL;
}

struct ipc_namespace *minder_kdep_init_ipc_ns(void)
{
	return g_init_ipc_ns;
}

void minder_kdep_put_ipc_ns(struct ipc_namespace *ns)
{
	if (ns && g_put_ipc_ns)
		g_put_ipc_ns(ns);
}
