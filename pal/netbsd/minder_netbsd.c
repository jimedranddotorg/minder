/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - NetBSD cdevsw, fd_clone fileops & Sysctl Driver
 */

#include "minder_pal.h"
#include "minder_core.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/module.h>
#include <sys/conf.h>
#include <sys/kmem.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/fcntl.h>
#include <sys/ioccom.h>
#include <sys/poll.h>
#include <sys/event.h>
#include <sys/select.h>
#include <sys/sysctl.h>

#define MINDER_NB_NUM_DEVS	3
#define MINDER_NB_MINOR_CTL	3

struct minder_nb_dev {
	minder_context_t *ctx;
	const char *name;
};

struct minder_nb_seqbuf {
	char *buf;
	size_t cap;
	size_t len;
};

static struct minder_nb_dev g_devs[MINDER_NB_NUM_DEVS];
static struct sysctllog *g_sysctl_log;

static int translate_netbsd_cmd(u_long cmd, enum minder_ioctl_op *out_op,
				size_t *out_sz, bool *out_in, bool *out_out)
{
	*out_in = false;
	*out_out = false;
	*out_sz = 0;

	/* Native NetBSD ioctls OR COMPAT_LINUX ioctls */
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

static int minder_nb_fo_close(file_t *fp)
{
	struct minder_nb_file_priv *priv =
		(struct minder_nb_file_priv *)fp->f_data;

	if (priv) {
		if (priv->proc)
			minder_process_release(priv->proc);
		kmem_free(priv, sizeof(*priv));
		fp->f_data = NULL;
	}
	return 0;
}

static int minder_nb_fo_ioctl(file_t *fp, u_long cmd, void *data)
{
	struct minder_nb_file_priv *priv =
		(struct minder_nb_file_priv *)fp->f_data;
	enum minder_ioctl_op op;
	size_t ksz = 0;
	bool need_in = false, need_out = false;
	uint8_t kbuf[128];
	void *karg = NULL;
	int rc;

	if (!priv || !priv->proc)
		return EBADF;
	priv->fflags = (uint32_t)fp->f_flag;

	if (translate_netbsd_cmd(cmd, &op, &ksz, &need_in, &need_out) != 0)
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

static int minder_nb_fo_mmap(file_t *fp, off_t *offp, size_t len, int prot,
			     int *flagsp, int *advicep,
			     struct uvm_object **uobjp, int *maxprotp)
{
	struct minder_nb_file_priv *priv =
		(struct minder_nb_file_priv *)fp->f_data;
	struct minder_nb_vm_ctx vctx;
	int rc;

	(void)offp;
	(void)flagsp;
	if (!priv || !priv->proc)
		return EBADF;
	if ((prot & PROT_WRITE) != 0)
		return EACCES;

	memset(&vctx, 0, sizeof(vctx));
	vctx.req_size = len;
	rc = minder_process_mmap(priv->proc, &vctx);
	if (rc != 0)
		return -rc;

	*uobjp = vctx.uobj;
	*maxprotp = VM_PROT_READ;
	*advicep = UVM_ADV_RANDOM;
	return 0;
}

static int minder_nb_fo_poll(file_t *fp, int events)
{
	struct minder_nb_file_priv *priv =
		(struct minder_nb_file_priv *)fp->f_data;
	uint32_t mask;

	if (!priv || !priv->proc)
		return POLLERR;
	mask = minder_process_poll(priv->proc, priv, NULL);
	return ((events & (POLLIN | POLLRDNORM)) && (mask & MINDER_POLLIN))
		       ? (events & (POLLIN | POLLRDNORM))
		       : 0;
}

static void minder_nb_filt_detach(struct knote *kn)
{
	struct minder_nb_file_priv *priv =
		(struct minder_nb_file_priv *)kn->kn_hook;
	struct klist *kl = priv ? minder_netbsd_poll_klist(priv->poll) : NULL;
	if (kl)
		klist_remove(kl, kn);
}

static int minder_nb_filt_read(struct knote *kn, long hint)
{
	struct minder_nb_file_priv *priv =
		(struct minder_nb_file_priv *)kn->kn_hook;
	uint32_t mask;
	(void)hint;

	if (!priv || !priv->proc)
		return 0;
	mask = minder_process_poll(priv->proc, priv, NULL);
	kn->kn_data = (mask & MINDER_POLLIN) ? 1 : 0;
	return (mask & MINDER_POLLIN) ? 1 : 0;
}

static const struct filterops minder_nb_read_filtops = {
	.f_flags = FILTEROP_ISFD,
	.f_attach = NULL,
	.f_detach = minder_nb_filt_detach,
	.f_event = minder_nb_filt_read,
};

static int minder_nb_fo_kqfilter(file_t *fp, struct knote *kn)
{
	struct minder_nb_file_priv *priv =
		(struct minder_nb_file_priv *)fp->f_data;
	struct klist *kl;

	if (!priv || !priv->proc || kn->kn_filter != EVFILT_READ)
		return EINVAL;

	/* Bind priv->poll via non-NULL sentinel without calling selrecord(). */
	minder_process_poll(priv->proc, priv, (void *)(uintptr_t)1);
	kl = minder_netbsd_poll_klist(priv->poll);
	if (!kl)
		return ENXIO;

	kn->kn_fop = &minder_nb_read_filtops;
	kn->kn_hook = priv;
	klist_insert(kl, kn);
	return 0;
}

static const struct fileops minder_fileops = {
	.fo_name = "minder",
	.fo_read = fbadop_read,
	.fo_write = fbadop_write,
	.fo_ioctl = minder_nb_fo_ioctl,
	.fo_fcntl = fnullop_fcntl,
	.fo_poll = minder_nb_fo_poll,
	.fo_stat = fbadop_stat,
	.fo_close = minder_nb_fo_close,
	.fo_kqfilter = minder_nb_fo_kqfilter,
	.fo_restart = fnullop_restart,
	.fo_mmap = minder_nb_fo_mmap,
};

static int minder_nb_open(dev_t dev, int flag, int mode, struct lwp *l)
{
	unsigned int unit = (unsigned int)minor(dev);
	struct minder_nb_file_priv *priv;
	file_t *fp;
	int fd, rc;

	(void)mode;
	if (unit == MINDER_NB_MINOR_CTL)
		return 0;
	if (unit >= MINDER_NB_NUM_DEVS || !g_devs[unit].ctx)
		return ENXIO;

	rc = fd_allocfile(&fp, &fd);
	if (rc != 0)
		return rc;

	priv = kmem_zalloc(sizeof(*priv), KM_SLEEP);
	priv->fflags = (uint32_t)flag;

	rc = minder_process_open(g_devs[unit].ctx, priv, NULL, &priv->proc);
	if (rc != 0) {
		kmem_free(priv, sizeof(*priv));
		fd_abort(l->l_proc, fp, fd);
		return -rc;
	}

	return fd_clone(fp, fd, flag, &minder_fileops, priv);
}

static int minder_nb_ctl_ioctl(dev_t dev, u_long cmd, void *data,
			       int flag, struct lwp *l)
{
	(void)dev;
	(void)cmd;
	(void)data;
	(void)flag;
	(void)l;
	return EINVAL;
}

const struct cdevsw minder_cdevsw = {
	.d_open = minder_nb_open,
	.d_close = nullclose,
	.d_read = noread,
	.d_write = nowrite,
	.d_ioctl = minder_nb_ctl_ioctl,
	.d_stop = nostop,
	.d_tty = notty,
	.d_poll = nopoll,
	.d_mmap = nommap,
	.d_kqfilter = nokqfilter,
	.d_discard = nodiscard,
	.d_flag = D_OTHER | D_MPSAFE,
};

static int sysctl_minder_show(SYSCTLFN_ARGS, int (*fn)(void *seq))
{
	struct sysctlnode node = *rnode;
	struct minder_nb_seqbuf sb;
	int rc;

	sb.cap = 8192;
	sb.len = 0;
	sb.buf = kmem_zalloc(sb.cap, KM_SLEEP);
	if (!sb.buf)
		return ENOMEM;

	fn(&sb);
	node.sysctl_data = sb.buf;
	node.sysctl_size = sb.len + 1;
	rc = sysctl_lookup(SYSCTLFN_CALL(&node));
	kmem_free(sb.buf, sb.cap);
	return rc;
}

static int sysctl_minder_stats(SYSCTLFN_ARGS)
{
	return sysctl_minder_show(SYSCTLFN_CALL(rnode),
				  minder_debug_show_stats);
}

static int sysctl_minder_state(SYSCTLFN_ARGS)
{
	return sysctl_minder_show(SYSCTLFN_CALL(rnode),
				  minder_debug_show_state);
}

static int sysctl_minder_txns(SYSCTLFN_ARGS)
{
	return sysctl_minder_show(SYSCTLFN_CALL(rnode),
				  minder_debug_show_transactions);
}

static void minder_nb_setup_sysctl(void)
{
	const struct sysctlnode *node = NULL;

	sysctl_createv(&g_sysctl_log, 0, NULL, &node,
		       CTLFLAG_PERMANENT, CTLTYPE_NODE, "minder",
		       SYSCTL_DESCR("Minder Binder IPC"),
		       NULL, 0, NULL, 0, CTL_KERN, CTL_CREATE, CTL_EOL);
	if (!node)
		return;

	sysctl_createv(&g_sysctl_log, 0, &node, NULL,
		       CTLFLAG_READWRITE, CTLTYPE_INT, "debug_mask",
		       SYSCTL_DESCR("Debug logging mask"),
		       NULL, 0, minder_get_debug_mask_ptr(), 0,
		       CTL_CREATE, CTL_EOL);
	sysctl_createv(&g_sysctl_log, 0, &node, NULL,
		       CTLFLAG_READONLY, CTLTYPE_STRING, "stats",
		       SYSCTL_DESCR("Binder statistics"),
		       sysctl_minder_stats, 0, NULL, 0, CTL_CREATE, CTL_EOL);
	sysctl_createv(&g_sysctl_log, 0, &node, NULL,
		       CTLFLAG_READONLY, CTLTYPE_STRING, "state",
		       SYSCTL_DESCR("Binder state"),
		       sysctl_minder_state, 0, NULL, 0, CTL_CREATE, CTL_EOL);
	sysctl_createv(&g_sysctl_log, 0, &node, NULL,
		       CTLFLAG_READONLY, CTLTYPE_STRING, "transactions",
		       SYSCTL_DESCR("Active binder transactions"),
		       sysctl_minder_txns, 0, NULL, 0, CTL_CREATE, CTL_EOL);
}

MODULE(MODULE_CLASS_DRIVER, minder, NULL);

static int minder_modcmd(modcmd_t cmd, void *arg)
{
	static const char * const dev_names[MINDER_NB_NUM_DEVS] = {
		"binder", "hwbinder", "vndbinder"
	};
	devmajor_t bmajor = NODEVMAJOR;
	devmajor_t cmajor = NODEVMAJOR;
	size_t i;
	int rc;

	(void)arg;
	switch (cmd) {
	case MODULE_CMD_INIT:
		rc = minder_netbsd_pal_init();
		if (rc != 0)
			return -rc;

		rc = minder_core_init();
		if (rc != 0) {
			minder_netbsd_pal_fini();
			return -rc;
		}

		for (i = 0; i < MINDER_NB_NUM_DEVS; ++i) {
			g_devs[i].name = dev_names[i];
			g_devs[i].ctx = minder_context_create(dev_names[i]);
			if (!g_devs[i].ctx)
				goto fail;
		}

		rc = devsw_attach("minder", NULL, &bmajor,
				  &minder_cdevsw, &cmajor);
		if (rc != 0)
			goto fail;

		minder_nb_setup_sysctl();
		printf("minder: C++17 Binder IPC driver loaded (cmajor=%d)\n",
		       (int)cmajor);
		return 0;

	case MODULE_CMD_FINI:
		sysctl_teardown(&g_sysctl_log);
		devsw_detach(NULL, &minder_cdevsw);
		for (i = 0; i < MINDER_NB_NUM_DEVS; ++i) {
			if (g_devs[i].ctx) {
				minder_context_destroy(g_devs[i].ctx);
				g_devs[i].ctx = NULL;
			}
		}
		minder_core_exit();
		minder_netbsd_pal_fini();
		printf("minder: C++17 Binder IPC driver unloaded\n");
		return 0;

	default:
		return ENOTTY;
	}

fail:
	for (i = 0; i < MINDER_NB_NUM_DEVS; ++i) {
		if (g_devs[i].ctx) {
			minder_context_destroy(g_devs[i].ctx);
			g_devs[i].ctx = NULL;
		}
	}
	minder_core_exit();
	minder_netbsd_pal_fini();
	return ENOMEM;
}
