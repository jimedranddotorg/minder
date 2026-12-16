/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - FreeBSD cdevsw, Linuxulator Compat & Sysctl Driver
 */

#include <sys/types.h>
#include <sys/ioccom.h>
#include "minder_pal.h"
#include "minder_core.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/module.h>
#include <sys/conf.h>
#include <sys/malloc.h>
#include <sys/proc.h>
#include <sys/poll.h>
#include <sys/ioccom.h>
#include <sys/mman.h>
#include <sys/sbuf.h>
#include <sys/sysctl.h>

MALLOC_DECLARE(M_MINDER);

struct minder_fbsd_dev {
	struct cdev *cdev;
	minder_context_t *ctx;
	const char *name;
};

static struct minder_fbsd_dev g_devs[3];
static struct cdev *g_ctl_dev;
static struct sysctl_ctx_list g_sysctl_ctx;

static int translate_freebsd_cmd(u_long cmd, enum minder_ioctl_op *out_op,
				 size_t *out_sz, bool *out_in, bool *out_out)
{
	*out_in = false;
	*out_out = false;
	*out_sz = 0;

	/* Native FreeBSD ioctls OR FreeBSD Linuxulator (COMPAT_LINUX) ioctls */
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

static void minder_cdevpriv_dtor(void *data)
{
	struct minder_bsd_file_priv *priv = (struct minder_bsd_file_priv *)data;
	if (priv) {
		if (priv->proc)
			minder_process_release(priv->proc);
		free(priv, M_MINDER);
	}
}

static int minder_fbsd_open(struct cdev *dev, int oflags, int devtype,
			    struct thread *td)
{
	struct minder_fbsd_dev *bdev = (struct minder_fbsd_dev *)dev->si_drv1;
	struct minder_bsd_file_priv *priv;
	int rc;

	(void)devtype;
	(void)td;
	if (!bdev || !bdev->ctx)
		return ENODEV;

	priv = malloc(sizeof(*priv), M_MINDER, M_WAITOK | M_ZERO);
	priv->fflags = (uint32_t)oflags;

	rc = minder_process_open(bdev->ctx, priv, NULL, &priv->proc);
	if (rc != 0) {
		free(priv, M_MINDER);
		return -rc;
	}

	rc = devfs_set_cdevpriv(priv, minder_cdevpriv_dtor);
	if (rc != 0) {
		minder_cdevpriv_dtor(priv);
		return rc;
	}
	return 0;
}

static int minder_fbsd_ioctl(struct cdev *dev, u_long cmd, caddr_t data,
			     int fflag, struct thread *td)
{
	struct minder_bsd_file_priv *priv = NULL;
	enum minder_ioctl_op op;
	size_t ksz = 0;
	bool need_in = false, need_out = false;
	uint8_t kbuf[128];
	void *karg = NULL;
	int rc;

	(void)dev;
	(void)td;
	rc = devfs_get_cdevpriv((void **)&priv);
	if (rc != 0 || !priv || !priv->proc)
		return EBADF;
	priv->fflags = (uint32_t)fflag;

	if (translate_freebsd_cmd(cmd, &op, &ksz, &need_in, &need_out) != 0)
		return ENOTTY;

	/* FreeBSD passes `caddr_t data` as an in-kernel buffer for _IOW/_IOWR */
	if (ksz > 0 && ksz <= sizeof(kbuf)) {
		if ((cmd & IOC_INOUT) != 0)
			memcpy(kbuf, data, ksz);
		else
			memset(kbuf, 0, ksz);
		karg = kbuf;
	} else if (ksz == 0) {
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

static int minder_fbsd_mmap_single(struct cdev *dev, vm_ooffset_t *offset,
				   vm_size_t size, vm_object_t *object,
				   int nprot)
{
	struct minder_bsd_file_priv *priv = NULL;
	struct minder_freebsd_vm_ctx vctx;
	int rc;

	(void)nprot;
	rc = devfs_get_cdevpriv((void **)&priv);
	if (rc != 0 || !priv || !priv->proc)
		return EBADF;

	memset(&vctx, 0, sizeof(vctx));
	vctx.cdev = dev;
	rc = minder_process_mmap(priv->proc, &vctx);
	if (rc != 0)
		return -rc;

	(void)offset;
	(void)size;
	*object = vctx.obj;
	return 0;
}

static int minder_fbsd_poll(struct cdev *dev, int events, struct thread *td)
{
	struct minder_bsd_file_priv *priv = NULL;
	uint32_t mask;

	(void)dev;
	(void)td;
	if (devfs_get_cdevpriv((void **)&priv) != 0 || !priv || !priv->proc)
		return POLLERR;
	mask = minder_process_poll(priv->proc, priv, NULL);
	return (events & (POLLIN | POLLRDNORM)) && (mask & MINDER_POLLIN)
		       ? (events & (POLLIN | POLLRDNORM))
		       : 0;
}

static struct cdevsw minder_cdevsw = {
	.d_version = D_VERSION,
	.d_name = "minder",
	.d_open = minder_fbsd_open,
	.d_ioctl = minder_fbsd_ioctl,
	.d_mmap_single = minder_fbsd_mmap_single,
	.d_poll = minder_fbsd_poll,
};

static int minder_ctl_ioctl(struct cdev *dev, u_long cmd, caddr_t data,
			    int fflag, struct thread *td)
{
	(void)dev;
	(void)cmd;
	(void)data;
	(void)fflag;
	(void)td;
	return EINVAL;
}

static struct cdevsw minder_ctl_cdevsw = {
	.d_version = D_VERSION,
	.d_name = "minder-control",
	.d_ioctl = minder_ctl_ioctl,
};

static int sysctl_minder_show(SYSCTL_HANDLER_ARGS,
			      int (*fn)(void *seq))
{
	struct sbuf sb;
	int rc;

	sbuf_new_for_sysctl(&sb, NULL, 4096, req);
	fn(&sb);
	rc = sbuf_finish(&sb);
	sbuf_delete(&sb);
	return rc;
}

static int sysctl_minder_stats(SYSCTL_HANDLER_ARGS)
{
	return sysctl_minder_show(oidp, arg1, arg2, req,
				  minder_debug_show_stats);
}

static int sysctl_minder_state(SYSCTL_HANDLER_ARGS)
{
	return sysctl_minder_show(oidp, arg1, arg2, req,
				  minder_debug_show_state);
}

static int sysctl_minder_txns(SYSCTL_HANDLER_ARGS)
{
	return sysctl_minder_show(oidp, arg1, arg2, req,
				  minder_debug_show_transactions);
}

static int minder_modevent(module_t mod, int type, void *data)
{
	static const char * const dev_names[3] = {
		"minder", "hwminder", "vndminder"
	};
	static const char * const compat_names[3] = {
		"binder", "hwbinder", "vndbinder"
	};
	struct sysctl_oid *root;
	size_t i;
	int rc;

	(void)mod;
	(void)data;

	switch (type) {
	case MOD_LOAD:
		rc = minder_core_init();
		if (rc != 0)
			return -rc;

		for (i = 0; i < 3; ++i) {
			struct make_dev_args args;
			g_devs[i].name = dev_names[i];
			g_devs[i].ctx = minder_context_create(dev_names[i]);
			if (!g_devs[i].ctx)
				goto fail;
			make_dev_args_init(&args);
			args.mda_devsw = &minder_cdevsw;
			args.mda_uid = UID_ROOT;
			args.mda_gid = GID_WHEEL;
			args.mda_mode = 0666;
			args.mda_si_drv1 = &g_devs[i];
			if (make_dev_s(&args, &g_devs[i].cdev, "%s",
				       dev_names[i]) != 0)
				goto fail;
			(void)make_dev_alias(g_devs[i].cdev, "%s",
					     compat_names[i]);
		}

		g_ctl_dev = make_dev(&minder_ctl_cdevsw, 0, UID_ROOT,
				     GID_WHEEL, 0600, "minder-control");
		if (g_ctl_dev)
			(void)make_dev_alias(g_ctl_dev, "binder-control");

		sysctl_ctx_init(&g_sysctl_ctx);
		root = SYSCTL_ADD_NODE(&g_sysctl_ctx,
				       SYSCTL_STATIC_CHILDREN(_debug),
				       OID_AUTO, "minder", CTLFLAG_RW, 0,
				       "Minder IPC");
		SYSCTL_ADD_U32(&g_sysctl_ctx, SYSCTL_CHILDREN(root), OID_AUTO,
			       "debug_mask", CTLFLAG_RW,
			       minder_get_debug_mask_ptr(), 0,
			       "Debug logging mask");
		SYSCTL_ADD_PROC(&g_sysctl_ctx, SYSCTL_CHILDREN(root), OID_AUTO,
				"stats", CTLTYPE_STRING | CTLFLAG_RD, NULL, 0,
				sysctl_minder_stats, "A", "Binder statistics");
		SYSCTL_ADD_PROC(&g_sysctl_ctx, SYSCTL_CHILDREN(root), OID_AUTO,
				"state", CTLTYPE_STRING | CTLFLAG_RD, NULL, 0,
				sysctl_minder_state, "A", "Binder state");
		SYSCTL_ADD_PROC(&g_sysctl_ctx, SYSCTL_CHILDREN(root), OID_AUTO,
				"transactions", CTLTYPE_STRING | CTLFLAG_RD,
				NULL, 0, sysctl_minder_txns, "A",
				"Active binder transactions");

		printf("minder: C++17 IPC driver loaded\n");
		return 0;

	case MOD_UNLOAD:
		sysctl_ctx_free(&g_sysctl_ctx);
		if (g_ctl_dev)
			destroy_dev(g_ctl_dev);
		for (i = 0; i < 3; ++i) {
			if (g_devs[i].cdev)
				destroy_dev(g_devs[i].cdev);
			if (g_devs[i].ctx)
				minder_context_destroy(g_devs[i].ctx);
		}
		minder_core_exit();
		printf("minder: C++17 IPC driver unloaded\n");
		return 0;

	default:
		return EOPNOTSUPP;
	}

fail:
	for (i = 0; i < 3; ++i) {
		if (g_devs[i].cdev)
			destroy_dev(g_devs[i].cdev);
		if (g_devs[i].ctx)
			minder_context_destroy(g_devs[i].ctx);
	}
	minder_core_exit();
	return ENOMEM;
}

static moduledata_t minder_mod = {
	"minder",
	minder_modevent,
	NULL
};

DECLARE_MODULE(minder, minder_mod, SI_SUB_DRIVERS, SI_ORDER_MIDDLE);
MODULE_VERSION(minder, 1);
