/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - OpenBSD Pseudo-Device Driver (cdevsw + kqueue)
 */

#include "minder_pal.h"
#include "minder_core.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/malloc.h>
#include <sys/rwlock.h>
#include <sys/proc.h>
#include <sys/fcntl.h>
#include <sys/ioccom.h>
#include <sys/event.h>
#include <sys/mman.h>

#define MINDER_OB_NUM_DEVS	3
#define MINDER_OB_MINOR_CTL	3
#define MINDER_OB_MAX_PROCS	256

struct minder_ob_dev {
	minder_context_t *ctx;
	const char *name;
};

static struct minder_ob_dev g_devs[MINDER_OB_NUM_DEVS];
static struct rwlock g_table_lock = RWLOCK_INITIALIZER("minderob");
static struct minder_ob_file_priv *g_procs[MINDER_OB_MAX_PROCS];

cdev_decl(minder);

static int translate_openbsd_cmd(u_long cmd, enum minder_ioctl_op *out_op,
				 size_t *out_sz, bool *out_in, bool *out_out)
{
	*out_in = false;
	*out_out = false;
	*out_sz = 0;

	if (cmd == MINDER_BSD_IOCTL_WRITE_READ ||
	    cmd == MINDER_LINUX_IOCTL_WRITE_READ) {
		*out_op = MINDER_OP_WRITE_READ;
		*out_sz = sizeof(struct minder_write_read);
		*out_in = true;
		*out_out = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_SET_IDLE_TIMEOUT ||
	    cmd == MINDER_LINUX_IOCTL_SET_IDLE_TIMEOUT) {
		*out_op = MINDER_OP_SET_IDLE_TIMEOUT;
		*out_sz = sizeof(int64_t);
		*out_in = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_SET_MAX_THREADS ||
	    cmd == MINDER_LINUX_IOCTL_SET_MAX_THREADS) {
		*out_op = MINDER_OP_SET_MAX_THREADS;
		*out_sz = sizeof(uint32_t);
		*out_in = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_SET_IDLE_PRIORITY ||
	    cmd == MINDER_LINUX_IOCTL_SET_IDLE_PRIORITY) {
		*out_op = MINDER_OP_SET_IDLE_PRIORITY;
		*out_sz = sizeof(int32_t);
		*out_in = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_SET_CONTEXT_MGR ||
	    cmd == MINDER_LINUX_IOCTL_SET_CONTEXT_MGR) {
		*out_op = MINDER_OP_SET_CONTEXT_MGR;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_THREAD_EXIT ||
	    cmd == MINDER_LINUX_IOCTL_THREAD_EXIT) {
		*out_op = MINDER_OP_THREAD_EXIT;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_VERSION ||
	    cmd == MINDER_LINUX_IOCTL_VERSION) {
		*out_op = MINDER_OP_VERSION;
		*out_sz = sizeof(struct minder_version);
		*out_in = true;
		*out_out = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_GET_NODE_DEBUG_INFO ||
	    cmd == MINDER_LINUX_IOCTL_GET_NODE_DEBUG_INFO) {
		*out_op = MINDER_OP_GET_NODE_DEBUG_INFO;
		*out_sz = sizeof(struct minder_node_debug_info);
		*out_in = true;
		*out_out = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_GET_NODE_INFO_FOR_REF ||
	    cmd == MINDER_LINUX_IOCTL_GET_NODE_INFO_FOR_REF) {
		*out_op = MINDER_OP_GET_NODE_INFO_FOR_REF;
		*out_sz = sizeof(struct minder_node_info_for_ref);
		*out_in = true;
		*out_out = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_SET_CONTEXT_MGR_EXT ||
	    cmd == MINDER_LINUX_IOCTL_SET_CONTEXT_MGR_EXT) {
		*out_op = MINDER_OP_SET_CONTEXT_MGR_EXT;
		*out_sz = sizeof(struct minder_flat_binder_object);
		*out_in = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_FREEZE ||
	    cmd == MINDER_LINUX_IOCTL_FREEZE) {
		*out_op = MINDER_OP_FREEZE;
		*out_sz = sizeof(struct minder_freeze_info);
		*out_in = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_GET_FROZEN_INFO ||
	    cmd == MINDER_LINUX_IOCTL_GET_FROZEN_INFO) {
		*out_op = MINDER_OP_GET_FROZEN_INFO;
		*out_sz = sizeof(struct minder_frozen_status_info);
		*out_in = true;
		*out_out = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_ENABLE_ONEWAY_SPAM_DETECTION ||
	    cmd == MINDER_LINUX_IOCTL_ENABLE_ONEWAY_SPAM_DETECTION) {
		*out_op = MINDER_OP_ENABLE_ONEWAY_SPAM_DETECTION;
		*out_sz = sizeof(uint32_t);
		*out_in = true;
		return 0;
	}
	if (cmd == MINDER_BSD_IOCTL_GET_EXTENDED_ERROR ||
	    cmd == MINDER_LINUX_IOCTL_GET_EXTENDED_ERROR) {
		*out_op = MINDER_OP_GET_EXTENDED_ERROR;
		*out_sz = sizeof(struct minder_extended_error);
		*out_in = true;
		*out_out = true;
		return 0;
	}
	return EINVAL;
}

static struct minder_ob_file_priv *find_priv_locked(unsigned int unit, pid_t pid)
{
	size_t i;

	for (i = 0; i < MINDER_OB_MAX_PROCS; ++i) {
		if (g_procs[i] && g_procs[i]->unit == unit &&
		    g_procs[i]->pid == pid)
			return g_procs[i];
	}
	return NULL;
}

void minderattach(int num)
{
	static const char * const dev_names[MINDER_OB_NUM_DEVS] = {
		"binder", "hwbinder", "vndbinder"
	};
	size_t i;

	(void)num;
	if (minder_openbsd_pal_init() != 0)
		return;
	if (minder_core_init() != 0) {
		minder_openbsd_pal_fini();
		return;
	}
	for (i = 0; i < MINDER_OB_NUM_DEVS; ++i) {
		g_devs[i].name = dev_names[i];
		g_devs[i].ctx = minder_context_create(dev_names[i]);
	}
	printf("minder: C++17 Binder IPC pseudo-device attached\n");
}

int minderopen(dev_t dev, int flag, int mode, struct proc *p)
{
	unsigned int unit = (unsigned int)minor(dev);
	pid_t pid = p->p_p->ps_pid;
	struct minder_ob_file_priv *priv;
	size_t i;
	int rc;

	(void)mode;
	if (unit == MINDER_OB_MINOR_CTL)
		return 0;
	if (unit >= MINDER_OB_NUM_DEVS || !g_devs[unit].ctx)
		return ENXIO;

	rw_enter_write(&g_table_lock);
	if (find_priv_locked(unit, pid) != NULL) {
		rw_exit_write(&g_table_lock);
		return EBUSY;
	}
	for (i = 0; i < MINDER_OB_MAX_PROCS; ++i) {
		if (!g_procs[i])
			break;
	}
	if (i == MINDER_OB_MAX_PROCS) {
		rw_exit_write(&g_table_lock);
		return ENOMEM;
	}

	priv = malloc(sizeof(*priv), M_DEVBUF, M_WAITOK | M_ZERO);
	priv->pid = pid;
	priv->unit = unit;
	priv->fflags = (uint32_t)flag;

	rc = minder_process_open(g_devs[unit].ctx, priv, NULL, &priv->proc);
	if (rc != 0) {
		rw_exit_write(&g_table_lock);
		free(priv, M_DEVBUF, sizeof(*priv));
		return -rc;
	}

	g_procs[i] = priv;
	rw_exit_write(&g_table_lock);
	return 0;
}

int minderclose(dev_t dev, int flag, int mode, struct proc *p)
{
	unsigned int unit = (unsigned int)minor(dev);
	pid_t pid = p->p_p->ps_pid;
	struct minder_ob_file_priv *priv = NULL;
	size_t i;

	(void)flag;
	(void)mode;
	if (unit == MINDER_OB_MINOR_CTL)
		return 0;

	rw_enter_write(&g_table_lock);
	for (i = 0; i < MINDER_OB_MAX_PROCS; ++i) {
		if (g_procs[i] && g_procs[i]->unit == unit &&
		    g_procs[i]->pid == pid) {
			priv = g_procs[i];
			g_procs[i] = NULL;
			break;
		}
	}
	rw_exit_write(&g_table_lock);

	if (priv) {
		if (priv->proc)
			minder_process_release(priv->proc);
		free(priv, M_DEVBUF, sizeof(*priv));
	}
	return 0;
}

int minderioctl(dev_t dev, u_long cmd, caddr_t data, int flag, struct proc *p)
{
	unsigned int unit = (unsigned int)minor(dev);
	pid_t pid = p->p_p->ps_pid;
	struct minder_ob_file_priv *priv;
	enum minder_ioctl_op op;
	size_t ksz = 0;
	bool need_in = false, need_out = false;
	uint8_t kbuf[128];
	void *karg = NULL;
	int rc;

	if (unit == MINDER_OB_MINOR_CTL)
		return EINVAL;

	rw_enter_write(&g_table_lock);
	priv = find_priv_locked(unit, pid);
	rw_exit_write(&g_table_lock);
	if (!priv || !priv->proc)
		return EBADF;
	priv->fflags = (uint32_t)flag;

	if (translate_openbsd_cmd(cmd, &op, &ksz, &need_in, &need_out) != 0)
		return ENOTTY;

	if (ksz > 0 && ksz <= sizeof(kbuf)) {
		if ((cmd & IOC_INOUT) != 0)
			memcpy(kbuf, data, ksz);
		else
			memset(kbuf, 0, ksz);
		karg = kbuf;
	} else {
		karg = NULL;
	}

	rc = minder_process_ioctl(priv->proc, priv, op, (uint32_t)cmd,
				  karg, ksz, 0);
	if (op == MINDER_OP_WRITE_READ && rc != -MINDER_EFAULT)
		memcpy(data, kbuf, ksz);
	else if (rc == 0 && need_out && karg)
		memcpy(data, kbuf, ksz);

	return (rc < 0) ? -rc : rc;
}

paddr_t mindermmap(dev_t dev, off_t off, int prot)
{
	unsigned int unit = (unsigned int)minor(dev);
	pid_t pid = curproc->p_p->ps_pid;
	struct minder_ob_file_priv *priv;
	struct minder_ob_vm_ctx vctx;
	int rc;

	if (unit >= MINDER_OB_NUM_DEVS || (prot & PROT_WRITE) != 0)
		return -1;

	rw_enter_write(&g_table_lock);
	priv = find_priv_locked(unit, pid);
	rw_exit_write(&g_table_lock);
	if (!priv || !priv->proc)
		return -1;

	if (!priv->pr) {
		memset(&vctx, 0, sizeof(vctx));
		vctx.req_size = MINDER_SZ_4M;
		vctx.priv = priv;
		rc = minder_process_mmap(priv->proc, &vctx);
		if (rc != 0 || !priv->pr)
			return -1;
	}

	return minder_openbsd_page_range_mmap_pa(priv->pr, off);
}

static void minder_ob_filt_detach(struct knote *kn)
{
	struct minder_ob_file_priv *priv =
		(struct minder_ob_file_priv *)kn->kn_hook;
	struct klist *kl = priv ? minder_openbsd_poll_klist(priv->poll) : NULL;
	if (kl)
		klist_remove(kl, kn);
}

static int minder_ob_filt_read(struct knote *kn, long hint)
{
	struct minder_ob_file_priv *priv =
		(struct minder_ob_file_priv *)kn->kn_hook;
	uint32_t mask;
	(void)hint;

	if (!priv || !priv->proc)
		return 0;
	mask = minder_process_poll(priv->proc, priv, NULL);
	kn->kn_data = (mask & MINDER_POLLIN) ? 1 : 0;
	return (mask & MINDER_POLLIN) ? 1 : 0;
}

static const struct filterops minder_ob_read_filtops = {
	.f_flags = FILTEROP_ISFD,
	.f_attach = NULL,
	.f_detach = minder_ob_filt_detach,
	.f_event = minder_ob_filt_read,
};

int minderkqfilter(dev_t dev, struct knote *kn)
{
	unsigned int unit = (unsigned int)minor(dev);
	pid_t pid = curproc->p_p->ps_pid;
	struct minder_ob_file_priv *priv;
	struct klist *kl;

	if (unit >= MINDER_OB_NUM_DEVS || kn->kn_filter != EVFILT_READ)
		return EINVAL;

	rw_enter_write(&g_table_lock);
	priv = find_priv_locked(unit, pid);
	rw_exit_write(&g_table_lock);
	if (!priv || !priv->proc)
		return EBADF;

	minder_process_poll(priv->proc, priv, (void *)(uintptr_t)1);
	kl = minder_openbsd_poll_klist(priv->poll);
	if (!kl)
		return ENXIO;

	kn->kn_fop = &minder_ob_read_filtops;
	kn->kn_hook = priv;
	klist_insert(kl, kn);
	return 0;
}
