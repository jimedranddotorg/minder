/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minder Binder IPC - Dynamic Resolution of Unexported Linux Kernel Symbols
 *
 * All functions are prefixed `minder_kdep_` so they never collide with kernel headers.
 */

#ifndef _MINDER_LINUX_KDEPS_H_
#define _MINDER_LINUX_KDEPS_H_

#include <linux/types.h>

struct cred;
struct file;
struct task_struct;
struct callback_head;
struct vm_area_struct;
struct mm_struct;
struct pid_namespace;
struct ipc_namespace;
enum task_work_notify_mode;

int minder_kdeps_init(void);

int minder_kdep_security_binder_set_context_mgr(const struct cred *mgr);
int minder_kdep_security_binder_transaction(const struct cred *from,
					    const struct cred *to);
int minder_kdep_security_binder_transfer_binder(const struct cred *from,
						const struct cred *to);
int minder_kdep_security_binder_transfer_file(const struct cred *from,
					      const struct cred *to,
					      const struct file *file);

struct file *minder_kdep_close_fd_get_file(unsigned int fd);
int minder_kdep_task_work_add(struct task_struct *task,
			      struct callback_head *twork,
			      enum task_work_notify_mode mode);

void minder_kdep_zap_page_range_single(struct vm_area_struct *vma,
				       unsigned long address,
				       unsigned long size);
void minder_kdep_mmput_async(struct mm_struct *mm);

pid_t minder_kdep_task_tgid_nr_ns(struct task_struct *tsk,
				  struct pid_namespace *ns);

bool minder_kdep_has_ipc_ns(void);
struct ipc_namespace *minder_kdep_init_ipc_ns(void);
void minder_kdep_put_ipc_ns(struct ipc_namespace *ns);

#endif /* _MINDER_LINUX_KDEPS_H_ */
