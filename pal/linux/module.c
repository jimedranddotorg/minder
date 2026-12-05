// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minder Binder IPC - Linux Kernel Module Entrypoint & Char Device Operations
 */

#define pr_fmt(fmt) "minder: " fmt

#include "minder_pal.h"
#include "minder_core.h"
#include "compat.h"
#include "kdeps.h"
#include "linux_priv.h"

#include <linux/fs.h>
#include <linux/init.h>
#include <linux/miscdevice.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/poll.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

#define MINDER_MAX_STATIC_DEVICES 8

static char *devices_param = "binder,hwbinder,vndbinder";
module_param_named(devices, devices_param, charp, 0444);
MODULE_PARM_DESC(devices, "Comma-separated list of static binder devices");

static bool static_devices = true;
module_param(static_devices, bool, 0444);
MODULE_PARM_DESC(static_devices, "Register static misc devices in /dev");

static char *fs_name_param = "binder";
module_param_named(fs_name, fs_name_param, charp, 0444);
MODULE_PARM_DESC(fs_name, "Filesystem name for binderfs (default: binder)");

static uint32_t debug_mask_param;
static int minder_debug_mask_set(const char *val, const struct kernel_param *kp)
{
	int rc = param_set_uint(val, kp);
	if (rc == 0)
		*minder_get_debug_mask_ptr() = debug_mask_param;
	return rc;
}

static int minder_debug_mask_get(char *buffer, const struct kernel_param *kp)
{
	debug_mask_param = *minder_get_debug_mask_ptr();
	return param_get_uint(buffer, kp);
}

static const struct kernel_param_ops minder_debug_mask_ops = {
	.set = minder_debug_mask_set,
	.get = minder_debug_mask_get,
};
module_param_cb(debug_mask, &minder_debug_mask_ops, &debug_mask_param, 0644);
MODULE_PARM_DESC(debug_mask, "Minder binder debug logging bitmask");

static struct minder_dev_entry g_static_devs[MINDER_MAX_STATIC_DEVICES];
static size_t g_num_static_devs;
static struct workqueue_struct *g_minder_wq;

struct workqueue_struct *minder_get_wq(void)
{
	return g_minder_wq;
}

minder_context_t *minder_misc_file_ctx(struct file *filp)
{
	struct miscdevice *misc = (struct miscdevice *)filp->private_data;
	struct minder_dev_entry *entry;
	if (!misc)
		return NULL;
	entry = container_of(misc, struct minder_dev_entry, misc);
	return entry->ctx;
}

static int minder_linux_open(struct inode *inode, struct file *filp)
{
	minder_context_t *ctx;
	minder_process_t *proc = NULL;
	int rc;

	if (minder_is_binderfs_inode(inode))
		ctx = minder_binderfs_inode_ctx(inode);
	else
		ctx = minder_misc_file_ctx(filp);

	if (!ctx)
		return -ENODEV;

	rc = minder_process_open(ctx, filp, inode, &proc);
	if (rc != 0)
		return rc;

	filp->private_data = proc;
	return 0;
}

static int minder_linux_release(struct inode *inode, struct file *filp)
{
	minder_process_t *proc = (minder_process_t *)filp->private_data;
	(void)inode;
	if (proc) {
		filp->private_data = NULL;
		minder_process_release(proc);
	}
	return 0;
}

static int minder_linux_flush(struct file *filp, fl_owner_t id)
{
	minder_process_t *proc = (minder_process_t *)filp->private_data;
	(void)id;
	return proc ? minder_process_flush(proc) : 0;
}

static int minder_linux_mmap(struct file *filp, struct vm_area_struct *vma)
{
	minder_process_t *proc = (minder_process_t *)filp->private_data;
	if (!proc)
		return -EINVAL;
	return minder_process_mmap(proc, vma);
}

static __poll_t minder_linux_poll(struct file *filp,
				   struct poll_table_struct *wait)
{
	minder_process_t *proc = (minder_process_t *)filp->private_data;
	uint32_t m;

	if (!proc)
		return EPOLLERR;
	m = minder_process_poll(proc, filp, wait);
	return (m & MINDER_POLLIN) ? EPOLLIN : 0;
}

static long minder_linux_ioctl(struct file *filp,
			       unsigned int cmd,
			       unsigned long arg)
{
	minder_process_t *proc = (minder_process_t *)filp->private_data;
	void __user *ubuf = (void __user *)arg;
	union {
		struct minder_write_read wr;
		struct minder_version ver;
		struct minder_node_debug_info dbg;
		struct minder_node_info_for_ref ref_info;
		struct minder_flat_binder_object fbo;
		struct minder_freeze_info freeze;
		struct minder_frozen_status_info fstat;
		struct minder_extended_error ee;
		uint32_t u32;
		int64_t i64;
		int32_t i32;
	} kbuf;
	void *karg = NULL;
	size_t ksz = 0;
	enum minder_ioctl_op op;
	int rc;

	if (!proc)
		return -EINVAL;

	memset(&kbuf, 0, sizeof(kbuf));

	switch (cmd) {
	case MINDER_LINUX_IOCTL_WRITE_READ:
		op = MINDER_OP_WRITE_READ;
		ksz = sizeof(kbuf.wr);
		if (copy_from_user(&kbuf.wr, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.wr;
		break;
	case MINDER_LINUX_IOCTL_SET_IDLE_TIMEOUT:
		op = MINDER_OP_SET_IDLE_TIMEOUT;
		ksz = sizeof(kbuf.i64);
		if (copy_from_user(&kbuf.i64, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.i64;
		break;
	case MINDER_LINUX_IOCTL_SET_MAX_THREADS:
		op = MINDER_OP_SET_MAX_THREADS;
		ksz = sizeof(kbuf.u32);
		if (copy_from_user(&kbuf.u32, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.u32;
		break;
	case MINDER_LINUX_IOCTL_SET_IDLE_PRIORITY:
		op = MINDER_OP_SET_IDLE_PRIORITY;
		ksz = sizeof(kbuf.i32);
		if (copy_from_user(&kbuf.i32, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.i32;
		break;
	case MINDER_LINUX_IOCTL_SET_CONTEXT_MGR:
		/* Legacy ioctl commonly called with arg == 0; never dereference arg. */
		op = MINDER_OP_SET_CONTEXT_MGR;
		karg = NULL;
		ksz = 0;
		break;
	case MINDER_LINUX_IOCTL_THREAD_EXIT:
		/* Commonly called with arg == 0; never dereference arg. */
		op = MINDER_OP_THREAD_EXIT;
		karg = NULL;
		ksz = 0;
		break;
	case MINDER_LINUX_IOCTL_VERSION:
		op = MINDER_OP_VERSION;
		ksz = sizeof(kbuf.ver);
		if (copy_from_user(&kbuf.ver, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.ver;
		break;
	case MINDER_LINUX_IOCTL_GET_NODE_DEBUG_INFO:
		op = MINDER_OP_GET_NODE_DEBUG_INFO;
		ksz = sizeof(kbuf.dbg);
		if (copy_from_user(&kbuf.dbg, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.dbg;
		break;
	case MINDER_LINUX_IOCTL_GET_NODE_INFO_FOR_REF:
		op = MINDER_OP_GET_NODE_INFO_FOR_REF;
		ksz = sizeof(kbuf.ref_info);
		if (copy_from_user(&kbuf.ref_info, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.ref_info;
		break;
	case MINDER_LINUX_IOCTL_SET_CONTEXT_MGR_EXT:
		op = MINDER_OP_SET_CONTEXT_MGR_EXT;
		ksz = sizeof(kbuf.fbo);
		if (copy_from_user(&kbuf.fbo, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.fbo;
		break;
	case MINDER_LINUX_IOCTL_FREEZE:
		op = MINDER_OP_FREEZE;
		ksz = sizeof(kbuf.freeze);
		if (copy_from_user(&kbuf.freeze, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.freeze;
		break;
	case MINDER_LINUX_IOCTL_GET_FROZEN_INFO:
		op = MINDER_OP_GET_FROZEN_INFO;
		ksz = sizeof(kbuf.fstat);
		if (copy_from_user(&kbuf.fstat, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.fstat;
		break;
	case MINDER_LINUX_IOCTL_ENABLE_ONEWAY_SPAM_DETECTION:
		op = MINDER_OP_ENABLE_ONEWAY_SPAM_DETECTION;
		ksz = sizeof(kbuf.u32);
		if (copy_from_user(&kbuf.u32, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.u32;
		break;
	case MINDER_LINUX_IOCTL_GET_EXTENDED_ERROR:
		op = MINDER_OP_GET_EXTENDED_ERROR;
		ksz = sizeof(kbuf.ee);
		if (copy_from_user(&kbuf.ee, ubuf, ksz))
			return -EFAULT;
		karg = &kbuf.ee;
		break;
	default:
		return -EINVAL;
	}

	rc = minder_process_ioctl(proc, filp, op, (uint32_t)cmd,
				  karg, ksz, (uint64_t)arg);

	if (op == MINDER_OP_WRITE_READ) {
		/* Always write back consumed offsets unless -EFAULT occurred. */
		if (rc != -EFAULT && copy_to_user(ubuf, &kbuf.wr, ksz))
			return -EFAULT;
	} else if (rc == 0 && (cmd == MINDER_LINUX_IOCTL_VERSION ||
			       cmd == MINDER_LINUX_IOCTL_GET_NODE_DEBUG_INFO ||
			       cmd == MINDER_LINUX_IOCTL_GET_NODE_INFO_FOR_REF ||
			       cmd == MINDER_LINUX_IOCTL_GET_FROZEN_INFO ||
			       cmd == MINDER_LINUX_IOCTL_GET_EXTENDED_ERROR)) {
		if (copy_to_user(ubuf, karg, ksz))
			return -EFAULT;
	}

	return rc;
}

const struct file_operations minder_fops = {
	.owner = THIS_MODULE,
	.open = minder_linux_open,
	.release = minder_linux_release,
	.flush = minder_linux_flush,
	.mmap = minder_linux_mmap,
	.poll = minder_linux_poll,
	.unlocked_ioctl = minder_linux_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.llseek = noop_llseek,
};

static void minder_register_static_devices(void)
{
	const char *p = devices_param;
	size_t len;

	if (!static_devices || !p || !*p)
		return;

	for (len = strcspn(p, ","); len > 0; len = strcspn(p, ",")) {
		struct minder_dev_entry *e;
		int rc;

		if (g_num_static_devs >= MINDER_MAX_STATIC_DEVICES)
			break;
		e = &g_static_devs[g_num_static_devs];
		e->name = kstrndup(p, len, GFP_KERNEL);
		if (!e->name)
			break;
		e->ctx = minder_context_create(e->name);
		if (!e->ctx) {
			kfree(e->name);
			e->name = NULL;
			break;
		}
		e->misc.minor = MISC_DYNAMIC_MINOR;
		e->misc.name = e->name;
		e->misc.fops = &minder_fops;
		e->misc.mode = 0666;

		rc = misc_register(&e->misc);
		if (rc == 0) {
			e->registered = true;
			g_num_static_devs++;
		} else {
			pr_info("misc_register('%s') skipped (%d)\n",
				e->name, rc);
			minder_context_destroy(e->ctx);
			e->ctx = NULL;
			kfree(e->name);
			e->name = NULL;
		}

		p += len;
		if (*p == ',')
			p++;
	}
}

static void minder_unregister_static_devices(void)
{
	size_t i;

	for (i = 0; i < g_num_static_devs; ++i) {
		if (g_static_devs[i].registered) {
			misc_deregister(&g_static_devs[i].misc);
			g_static_devs[i].registered = false;
		}
		if (g_static_devs[i].ctx) {
			minder_context_destroy(g_static_devs[i].ctx);
			g_static_devs[i].ctx = NULL;
		}
		kfree(g_static_devs[i].name);
		g_static_devs[i].name = NULL;
	}
	g_num_static_devs = 0;
}

static int __init minder_init(void)
{
	int rc;

	rc = minder_kdeps_init();
	if (rc != 0)
		return rc;

	g_minder_wq = alloc_workqueue("minder-binder", WQ_UNBOUND, 0);
	if (!g_minder_wq)
		return -ENOMEM;

	rc = minder_page_range_subsystem_init();
	if (rc != 0)
		goto err_wq;

	rc = minder_core_init();
	if (rc != 0)
		goto err_pr;

	debug_mask_param = *minder_get_debug_mask_ptr();

	rc = minder_netlink_init();
	if (rc != 0)
		goto err_core;

	minder_register_static_devices();

	rc = minder_binderfs_init(fs_name_param, devices_param);
	if (rc != 0)
		goto err_devs;

	pr_info("Minder C++17 Binder IPC driver loaded\n");
	return 0;

err_devs:
	minder_unregister_static_devices();
	minder_netlink_exit();
err_core:
	minder_core_exit();
err_pr:
	minder_page_range_subsystem_exit();
err_wq:
	destroy_workqueue(g_minder_wq);
	g_minder_wq = NULL;
	return rc;
}

static void __exit minder_exit(void)
{
	minder_binderfs_exit();
	minder_unregister_static_devices();
	if (g_minder_wq)
		flush_workqueue(g_minder_wq);
	minder_netlink_exit();
	minder_core_exit();
	minder_page_range_subsystem_exit();
	if (g_minder_wq) {
		destroy_workqueue(g_minder_wq);
		g_minder_wq = NULL;
	}
	pr_info("Minder C++17 Binder IPC driver unloaded\n");
}

module_init(minder_init);
module_exit(minder_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("James \"Jim\" Ed Randson <jimedrand@disroot.org>");
MODULE_DESCRIPTION("Minder C++17 Binder IPC Driver (Linux & BSD Portable Core)");
MODULE_VERSION("2.0.0");
MODULE_ALIAS("binder_linux");
