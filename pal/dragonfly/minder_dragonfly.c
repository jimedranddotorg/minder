/* SPDX-License-Identifier: BSD-3-Clause */
/*
 * Minder Binder IPC - DragonFly BSD dev_ops, cdevpriv, kqueue & Sysctl Driver
 */

#include "minder_pal.h"
#include "minder_core.h"
#include "bsd_priv.h"

#include <sys/types.h>
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/module.h>
#include <sys/device.h>
#include <sys/devfs.h>
#include <sys/malloc.h>
#include <sys/proc.h>
#include <sys/ioccom.h>
#include <sys/mman.h>
#include <sys/sbuf.h>
#include <sys/event.h>
#include <sys/sysctl.h>

#define MINDER_DF_NUM_DEVS	3

MALLOC_DECLARE(M_MINDER);

struct minder_df_dev {
	cdev_t dev;
	minder_context_t *ctx;
	const char *name;
};

static struct minder_df_dev g_devs[MINDER_DF_NUM_DEVS];
static cdev_t g_ctl_dev;
static struct sysctl_ctx_list g_sysctl_ctx;

static int translate_dragonfly_cmd(u_long cmd, enum minder_ioctl_op *out_op,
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

static void minder_df_cdevpriv_dtor(void *data)
{
	struct minder_df_file_priv *priv = (struct minder_df_file_priv *)data;
	if (priv) {
		if (priv->proc)
			minder_process_release(priv->proc);
		kfree(priv, M_MINDER);
	}
}

static int minder_df_open(struct dev_open_args *ap)
{
	struct minder_df_dev *bdev =
		(struct minder_df_dev *)ap->a_head.a_dev->si_drv1;
	struct minder_df_file_priv *priv;
	int rc;

	if (!bdev || !bdev->ctx)
		return ENODEV;

	priv = kmalloc(sizeof(*priv), M_MINDER, M_WAITOK | M_ZERO);
	priv->fflags = (uint32_t)ap->a_oflags;

	rc = minder_process_open(bdev->ctx, priv, NULL, &priv->proc);
	if (rc != 0) {
		kfree(priv, M_MINDER);
		return -rc;
	}

	rc = devfs_set_cdevpriv(ap->a_fdesc, priv, minder_df_cdevpriv_dtor);
	if (rc != 0) {
		minder_df_cdevpriv_dtor(priv);
		return rc;
	}
	return 0;
}

static int minder_df_close(struct dev_close_args *ap)
{
	(void)ap;
	return 0;
}

static int minder_df_ioctl(struct dev_ioctl_args *ap)
{
	struct minder_df_file_priv *priv = NULL;
	enum minder_ioctl_op op;
	size_t ksz = 0;
	bool need_in = false, need_out = false;
	uint8_t kbuf[128];
	void *karg = NULL;
	int rc;

	rc = devfs_get_cdevpriv(ap->a_fdesc, (void **)&priv);
	if (rc != 0 || !priv || !priv->proc)
		return EBADF;
	priv->fflags = (uint32_t)ap->a_fflag;

	if (translate_dragonfly_cmd(ap->a_cmd, &op, &ksz,
				    &need_in, &need_out) != 0)
		return ENOTTY;

	if (ksz > 0 && ksz <= sizeof(kbuf)) {
		if ((ap->a_cmd & IOC_INOUT) != 0)
			memcpy(kbuf, ap->a_data, ksz);
		else
			memset(kbuf, 0, ksz);
		karg = kbuf;
	} else {
		karg = NULL;
	}

	rc = minder_process_ioctl(priv->proc, priv, op, (uint32_t)ap->a_cmd,
				  karg, ksz, 0);
	if (op == MINDER_OP_WRITE_READ && rc != -MINDER_EFAULT)
		memcpy(ap->a_data, kbuf, ksz);
	else if (rc == 0 && need_out && karg)
		memcpy(ap->a_data, kbuf, ksz);

	return (rc < 0) ? -rc : rc;
}

static int minder_df_mmap_single(struct dev_mmap_single_args *ap)
{
	struct minder_df_file_priv *priv = NULL;
	struct minder_df_vm_ctx vctx;
	int rc;

	if (!ap->a_fp)
		return EBADF;
	rc = devfs_get_cdevpriv(ap->a_fp, (void **)&priv);
	if (rc != 0 || !priv || !priv->proc)
		return EBADF;
	if ((ap->a_nprot & PROT_WRITE) != 0)
		return EACCES;

	memset(&vctx, 0, sizeof(vctx));
	vctx.req_size = (size_t)ap->a_size;
	rc = minder_process_mmap(priv->proc, &vctx);
	if (rc != 0)
		return -rc;

	*ap->a_object = vctx.obj;
	return 0;
}

static void minder_df_filt_detach(struct knote *kn)
{
	struct minder_df_file_priv *priv =
		(struct minder_df_file_priv *)kn->kn_hook;
	struct kqinfo *kq = priv ? minder_dragonfly_poll_kqinfo(priv->poll)
				 : NULL;
	if (kq)
		knote_remove(&kq->ki_note, kn);
}

static int minder_df_filt_read(struct knote *kn, long hint)
{
	struct minder_df_file_priv *priv =
		(struct minder_df_file_priv *)kn->kn_hook;
	uint32_t mask;
	(void)hint;

	if (!priv || !priv->proc)
		return 0;
	mask = minder_process_poll(priv->proc, priv, NULL);
	kn->kn_data = (mask & MINDER_POLLIN) ? 1 : 0;
	return (mask & MINDER_POLLIN) ? 1 : 0;
}

static struct filterops minder_df_read_filtops = {
	.f_flags = FILTEROP_ISFD | FILTEROP_MPSAFE,
	.f_attach = NULL,
	.f_detach = minder_df_filt_detach,
	.f_event = minder_df_filt_read,
};

static int minder_df_kqfilter(struct dev_kqfilter_args *ap)
{
	struct minder_df_file_priv *priv = NULL;
	struct knote *kn = ap->a_kn;
	struct kqinfo *kq;

	if (kn->kn_filter != EVFILT_READ) {
		ap->a_result = EOPNOTSUPP;
		return 0;
	}
	if (devfs_get_cdevpriv(ap->a_fdesc, (void **)&priv) != 0 ||
	    !priv || !priv->proc) {
		ap->a_result = EBADF;
		return 0;
	}

	minder_process_poll(priv->proc, priv, (void *)(uintptr_t)1);
	kq = minder_dragonfly_poll_kqinfo(priv->poll);
	if (!kq) {
		ap->a_result = ENXIO;
		return 0;
	}

	kn->kn_fop = &minder_df_read_filtops;
	kn->kn_hook = priv;
	knote_insert(&kq->ki_note, kn);
	ap->a_result = 0;
	return 0;
}

static struct dev_ops minder_ops = {
	{ "minder", 0, D_MPSAFE },
	.d_open = minder_df_open,
	.d_close = minder_df_close,
	.d_ioctl = minder_df_ioctl,
	.d_mmap_single = minder_df_mmap_single,
	.d_kqfilter = minder_df_kqfilter,
};

static int minder_df_ctl_ioctl(struct dev_ioctl_args *ap)
{
	(void)ap;
	return EINVAL;
}

static struct dev_ops minder_ctl_ops = {
	{ "binder-control", 0, D_MPSAFE },
	.d_ioctl = minder_df_ctl_ioctl,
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
	static const char * const dev_names[MINDER_DF_NUM_DEVS] = {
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

		for (i = 0; i < MINDER_DF_NUM_DEVS; ++i) {
			g_devs[i].name = dev_names[i];
			g_devs[i].ctx = minder_context_create(dev_names[i]);
			if (!g_devs[i].ctx)
				goto fail;
			g_devs[i].dev = make_dev(&minder_ops, (int)i,
						 UID_ROOT, GID_WHEEL, 0666,
						 "%s", dev_names[i]);
			if (!g_devs[i].dev)
				goto fail;
			g_devs[i].dev->si_drv1 = &g_devs[i];
		}

		g_ctl_dev = make_dev(&minder_ctl_ops, MINDER_DF_NUM_DEVS,
				     UID_ROOT, GID_WHEEL, 0600,
				     "binder-control");

		sysctl_ctx_init(&g_sysctl_ctx);
		root = SYSCTL_ADD_NODE(&g_sysctl_ctx,
				       SYSCTL_STATIC_CHILDREN(_debug),
				       OID_AUTO, "minder", CTLFLAG_RW, 0,
				       "Minder Binder IPC");
		SYSCTL_ADD_UINT(&g_sysctl_ctx, SYSCTL_CHILDREN(root), OID_AUTO,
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

		kprintf("minder: C++17 Binder IPC driver loaded\n");
		return 0;

	case MOD_UNLOAD:
		sysctl_ctx_free(&g_sysctl_ctx);
		dev_ops_remove_all(&minder_ctl_ops);
		dev_ops_remove_all(&minder_ops);
		for (i = 0; i < MINDER_DF_NUM_DEVS; ++i) {
			g_devs[i].dev = NULL;
			if (g_devs[i].ctx) {
				minder_context_destroy(g_devs[i].ctx);
				g_devs[i].ctx = NULL;
			}
		}
		g_ctl_dev = NULL;
		minder_core_exit();
		kprintf("minder: C++17 Binder IPC driver unloaded\n");
		return 0;

	default:
		return EOPNOTSUPP;
	}

fail:
	dev_ops_remove_all(&minder_ops);
	for (i = 0; i < MINDER_DF_NUM_DEVS; ++i) {
		g_devs[i].dev = NULL;
		if (g_devs[i].ctx) {
			minder_context_destroy(g_devs[i].ctx);
			g_devs[i].ctx = NULL;
		}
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
