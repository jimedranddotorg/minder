// SPDX-License-Identifier: GPL-2.0-only
/*
 * Minder IPC - minderfs Filesystem (with binderfs compatibility symlinks & alias)
 */

#define pr_fmt(fmt) "minder: " fmt

#include "minder_pal.h"
#include "compat.h"
#include "kdeps.h"
#include "linux_priv.h"

#include <linux/dcache.h>
#include <linux/fs.h>
#include <linux/fs_context.h>
#include <linux/fs_parser.h>
#include <linux/fsnotify.h>
#include <linux/idr.h>
#include <linux/ipc_namespace.h>
#include <linux/kdev_t.h>
#include <linux/list.h>
#include <linux/module.h>
#include <linux/mount.h>
#include <linux/namei.h>
#include <linux/nsproxy.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>

#define MINDER_BINDERFS_MAX_MINOR 4096
#define MINDER_BINDERFS_MAX_MINOR_CAPPED 1024
#define MINDER_FIRST_INODE 1
#define MINDER_SECOND_INODE 2
#define MINDER_INODE_OFFSET 3

enum minder_stats_mode {
	MINDER_STATS_UNSET = 0,
	MINDER_STATS_GLOBAL = 1,
};

struct minder_mount_opts {
	u32 max;
	enum minder_stats_mode stats_mode;
};

struct minder_binderfs_info {
	struct ipc_namespace *ipc_ns;
	kuid_t root_uid;
	kgid_t root_gid;
	struct minder_mount_opts mount_opts;
	u32 device_count;
	struct dentry *control_dentry;
	struct dentry *compat_control_dentry;
	struct dentry *proc_log_dir;
};

static dev_t g_binderfs_dev;
static bool g_chrdev_allocated;
static bool g_fs_registered;
static bool g_compat_fs_registered;
static DEFINE_IDA(g_binderfs_minors);
struct minder_proc_log_entry {
	struct list_head node;
	struct dentry *dentry;
	struct super_block *sb;
	bool alive;
};

static DEFINE_MUTEX(g_binderfs_minors_mutex);
static DEFINE_MUTEX(g_proc_log_mutex);
static LIST_HEAD(g_proc_log_entries);
static struct dentry *g_active_proc_log_dir;
static const char *g_devices_param = "minder,hwminder,vndminder";
static char g_fs_name_buf[64] = "minder";

static inline struct minder_binderfs_info *MINDER_SB(const struct super_block *sb)
{
	return (struct minder_binderfs_info *)sb->s_fs_info;
}

bool minder_is_binderfs_inode(const struct inode *inode)
{
	return inode && inode->i_sb &&
	       inode->i_sb->s_magic == MINDER_BINDERFS_SUPER_MAGIC;
}

minder_context_t *minder_binderfs_inode_ctx(const struct inode *inode)
{
	struct minder_binderfs_dev_info *dev =
		(struct minder_binderfs_dev_info *)inode->i_private;
	return dev ? dev->ctx : NULL;
}

static struct inode *minder_make_inode(struct super_block *sb, umode_t mode)
{
	struct inode *inode = new_inode(sb);
	if (inode) {
		inode->i_ino = iunique(sb, MINDER_BINDERFS_MAX_MINOR + MINDER_INODE_OFFSET);
		inode->i_mode = mode;
		minder_inode_init_ts(inode);
	}
	return inode;
}

static int minder_attach_dentry_locked(struct dentry *parent,
				       const char *name,
				       struct inode *new_inode,
				       bool is_dir,
				       struct dentry **out_dentry)
{
	struct inode *parent_inode = d_inode(parent);
	struct dentry *dentry;

#if defined(MINDER_BINDERFS_API_70)
	dentry = simple_start_creating(parent, name);
	if (IS_ERR(dentry))
		return PTR_ERR(dentry);
	if (!new_inode) {
		simple_done_creating(dentry);
		return -ENOMEM;
	}
	d_make_persistent(dentry, new_inode);
	if (is_dir) {
		inc_nlink(parent_inode);
		fsnotify_mkdir(parent_inode, dentry);
	} else {
		fsnotify_create(parent_inode, dentry);
	}
	simple_done_creating(dentry);
	if (out_dentry)
		*out_dentry = dentry;
	return 0;
#else
	inode_lock(parent_inode);
#if defined(MINDER_BINDERFS_API_NOPERM)
	{
		struct qstr qname = QSTR_INIT(name, strlen(name));
		dentry = lookup_noperm(&qname, parent);
	}
#else
	dentry = lookup_one_len(name, parent, (int)strlen(name));
#endif
	if (IS_ERR(dentry)) {
		inode_unlock(parent_inode);
		return PTR_ERR(dentry);
	}
	if (d_really_is_positive(dentry)) {
		dput(dentry);
		inode_unlock(parent_inode);
		return -EEXIST;
	}
	if (!new_inode) {
		dput(dentry);
		inode_unlock(parent_inode);
		return -ENOMEM;
	}
	d_instantiate(dentry, new_inode);
	if (is_dir) {
		inc_nlink(parent_inode);
		fsnotify_mkdir(parent_inode, dentry);
	} else {
		fsnotify_create(parent_inode, dentry);
	}
	inode_unlock(parent_inode);
	if (out_dentry)
		*out_dentry = dentry;
	return 0;
#endif
}

static struct dentry *minder_create_file(struct dentry *parent,
					 const char *name,
					 const struct file_operations *fops,
					 void *data)
{
	struct inode *inode = minder_make_inode(d_inode(parent)->i_sb, S_IFREG | 0444);
	struct dentry *d = NULL;
	int rc;

	if (!inode)
		return ERR_PTR(-ENOMEM);
	inode->i_fop = fops;
	inode->i_private = data;

	rc = minder_attach_dentry_locked(parent, name, inode, false, &d);
	if (rc != 0) {
		iput(inode);
		return ERR_PTR(rc);
	}
	return d;
}

static struct dentry *minder_create_dir(struct dentry *parent, const char *name)
{
	struct inode *inode = minder_make_inode(d_inode(parent)->i_sb, S_IFDIR | 0755);
	struct dentry *d = NULL;
	int rc;

	if (!inode)
		return ERR_PTR(-ENOMEM);
	inode->i_fop = &simple_dir_operations;
	inode->i_op = &simple_dir_inode_operations;
	set_nlink(inode, 2);

	rc = minder_attach_dentry_locked(parent, name, inode, true, &d);
	if (rc != 0) {
		iput(inode);
		return ERR_PTR(rc);
	}
	return d;
}

static struct dentry *minder_create_symlink(struct dentry *parent,
					    const char *link_name,
					    const char *target)
{
	struct inode *inode;
	struct dentry *d = NULL;
	char *dup;
	int rc;

	dup = kstrdup(target, GFP_KERNEL);
	if (!dup)
		return ERR_PTR(-ENOMEM);

	inode = minder_make_inode(d_inode(parent)->i_sb, S_IFLNK | 0777);
	if (!inode) {
		kfree(dup);
		return ERR_PTR(-ENOMEM);
	}
	inode->i_op = &simple_symlink_inode_operations;
	inode->i_link = dup;
	inode->i_size = strlen(dup);

	rc = minder_attach_dentry_locked(parent, link_name, inode, false, &d);
	if (rc != 0) {
		/* iput() runs minder_evict_inode(), which frees inode->i_link */
		iput(inode);
		return ERR_PTR(rc);
	}
	return d;
}

static const char *minder_compat_symlink_for(const char *dev_name)
{
	if (strcmp(dev_name, "minder") == 0)
		return "binder";
	if (strcmp(dev_name, "hwminder") == 0)
		return "hwbinder";
	if (strcmp(dev_name, "vndminder") == 0)
		return "vndbinder";
	return NULL;
}

static int minder_binderfs_device_create(struct inode *ref_inode,
					 struct minder_binderfs_device __user *userp,
					 struct minder_binderfs_device *req)
{
	struct super_block *sb = ref_inode->i_sb;
	struct minder_binderfs_info *info = MINDER_SB(sb);
	struct minder_binderfs_dev_info *dev = NULL;
	struct inode *inode = NULL;
	struct dentry *d = NULL;
	bool use_reserve = true;
	int minor, rc;

	if (minder_kdep_has_ipc_ns())
		use_reserve = (info->ipc_ns == minder_kdep_init_ipc_ns());

	mutex_lock(&g_binderfs_minors_mutex);
	if (info->device_count < info->mount_opts.max) {
		minor = ida_alloc_max(
			&g_binderfs_minors,
			use_reserve ? (MINDER_BINDERFS_MAX_MINOR - 1)
				    : (MINDER_BINDERFS_MAX_MINOR_CAPPED - 1),
			GFP_KERNEL);
		if (minor >= 0)
			info->device_count++;
	} else {
		minor = -ENOSPC;
	}
	mutex_unlock(&g_binderfs_minors_mutex);
	if (minor < 0)
		return minor;

	dev = kzalloc(sizeof(*dev), GFP_KERNEL);
	if (!dev) {
		rc = -ENOMEM;
		goto err_minor;
	}

	req->name[MINDER_BINDERFS_MAX_NAME] = '\0';
	dev->name = kstrdup(req->name, GFP_KERNEL);
	if (!dev->name) {
		rc = -ENOMEM;
		goto err_dev;
	}

	dev->ctx = minder_context_create(dev->name);
	if (!dev->ctx) {
		rc = -ENOMEM;
		goto err_name;
	}

	inode = new_inode(sb);
	if (!inode) {
		rc = -ENOMEM;
		goto err_ctx;
	}

	inode->i_ino = minor + MINDER_INODE_OFFSET;
	minder_inode_init_ts(inode);
	init_special_inode(inode, S_IFCHR | 0600,
			   MKDEV(MAJOR(g_binderfs_dev), minor));
	inode->i_fop = &minder_fops;
	inode->i_uid = info->root_uid;
	inode->i_gid = info->root_gid;

	refcount_set(&dev->ref, 1);
	dev->minor = minor;
	dev->binderfs_inode = inode;
	inode->i_private = dev;

	req->major = MAJOR(g_binderfs_dev);
	req->minor = (uint32_t)minor;
	if (userp && copy_to_user(userp, req, sizeof(*req))) {
		rc = -EFAULT;
		goto err_inode;
	}

	rc = minder_attach_dentry_locked(sb->s_root, dev->name, inode, false, &d);
	if (rc != 0)
		goto err_inode;

	/* Expose legacy /dev/binderfs/{binder,hwbinder,vndbinder} as symlinks */
	{
		const char *compat = minder_compat_symlink_for(dev->name);
		if (compat)
			(void)minder_create_symlink(sb->s_root, compat, dev->name);
	}

	return 0;

err_inode:
	inode->i_private = NULL;
	iput(inode);
err_ctx:
	minder_context_destroy(dev->ctx);
err_name:
	kfree(dev->name);
err_dev:
	kfree(dev);
err_minor:
	mutex_lock(&g_binderfs_minors_mutex);
	if (info->device_count > 0)
		info->device_count--;
	ida_free(&g_binderfs_minors, minor);
	mutex_unlock(&g_binderfs_minors_mutex);
	return rc;
}

static long minder_ctl_ioctl(struct file *file, unsigned int cmd,
			     unsigned long arg)
{
	struct inode *inode = file_inode(file);
	struct minder_binderfs_device __user *uptr =
		(struct minder_binderfs_device __user *)arg;
	struct minder_binderfs_device req;

	if (cmd != MINDER_LINUX_IOCTL_CTL_ADD)
		return -EINVAL;
	if (copy_from_user(&req, uptr, sizeof(req)))
		return -EFAULT;
	return minder_binderfs_device_create(inode, uptr, &req);
}

static const struct file_operations minder_ctl_fops = {
	.owner = THIS_MODULE,
	.open = nonseekable_open,
	.unlocked_ioctl = minder_ctl_ioctl,
	.compat_ioctl = compat_ptr_ioctl,
	.llseek = noop_llseek,
};

static inline bool is_control_dentry(const struct dentry *dentry)
{
	struct minder_binderfs_info *info = MINDER_SB(dentry->d_sb);
	return info && (info->control_dentry == dentry ||
			info->compat_control_dentry == dentry);
}

static int minder_binderfs_rename(minder_idmap_t *idmap,
				  struct inode *old_dir,
				  struct dentry *old_dentry,
				  struct inode *new_dir,
				  struct dentry *new_dentry,
				  unsigned int flags)
{
	if (is_control_dentry(old_dentry) || is_control_dentry(new_dentry))
		return -EPERM;
	return simple_rename(idmap, old_dir, old_dentry, new_dir,
			     new_dentry, flags);
}

static int minder_binderfs_unlink(struct inode *dir, struct dentry *dentry)
{
	if (is_control_dentry(dentry))
		return -EPERM;
	return simple_unlink(dir, dentry);
}

static const struct inode_operations minder_dir_inode_ops = {
	.lookup = simple_lookup,
	.rename = minder_binderfs_rename,
	.unlink = minder_binderfs_unlink,
};

static void minder_evict_inode(struct inode *inode)
{
	struct minder_binderfs_dev_info *dev =
		(struct minder_binderfs_dev_info *)inode->i_private;
	struct minder_binderfs_info *info = MINDER_SB(inode->i_sb);

	clear_inode(inode);

	if (S_ISLNK(inode->i_mode)) {
		kfree(inode->i_link);
		inode->i_link = NULL;
		return;
	}

	if (!S_ISCHR(inode->i_mode) || !dev)
		return;

	mutex_lock(&g_binderfs_minors_mutex);
	if (info && info->device_count > 0)
		info->device_count--;
	ida_free(&g_binderfs_minors, dev->minor);
	mutex_unlock(&g_binderfs_minors_mutex);

	if (refcount_dec_and_test(&dev->ref)) {
		if (dev->ctx)
			minder_context_destroy(dev->ctx);
		kfree(dev->name);
		kfree(dev);
	}
}

/* Feature files under features/ */
static int minder_feature_show(struct seq_file *m, void *unused)
{
	(void)unused;
	seq_puts(m, "1\n");
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(minder_feature);

/* Debug logs under binder_logs/ */
static int minder_log_stats_show(struct seq_file *m, void *unused)
{
	(void)unused;
	return minder_debug_show_stats(m);
}
DEFINE_SHOW_ATTRIBUTE(minder_log_stats);

static int minder_log_state_show(struct seq_file *m, void *unused)
{
	(void)unused;
	return minder_debug_show_state(m);
}
DEFINE_SHOW_ATTRIBUTE(minder_log_state);

static int minder_log_txns_show(struct seq_file *m, void *unused)
{
	(void)unused;
	return minder_debug_show_transactions(m);
}
DEFINE_SHOW_ATTRIBUTE(minder_log_txns);

static int minder_log_proc_show(struct seq_file *m, void *unused)
{
	int32_t pid = (int32_t)(long)m->private;
	(void)unused;
	return minder_debug_show_proc(m, pid);
}
DEFINE_SHOW_ATTRIBUTE(minder_log_proc);

void *minder_pal_proc_log_create(void *os_inode, int32_t pid)
{
	char name[16];
	struct minder_proc_log_entry *entry;
	struct dentry *dir, *d;
	(void)os_inode;

	entry = kzalloc(sizeof(*entry), GFP_KERNEL);
	if (!entry)
		return NULL;
	INIT_LIST_HEAD(&entry->node);

	snprintf(name, sizeof(name), "%d", pid);
	mutex_lock(&g_proc_log_mutex);
	dir = g_active_proc_log_dir;
	if (!dir || d_unlinked(dir)) {
		mutex_unlock(&g_proc_log_mutex);
		kfree(entry);
		return NULL;
	}
	d = minder_create_file(dir, name, &minder_log_proc_fops,
			       (void *)(long)pid);
	if (IS_ERR(d)) {
		mutex_unlock(&g_proc_log_mutex);
		kfree(entry);
		return NULL;
	}
	entry->dentry = d;
	entry->sb = dir->d_sb;
	entry->alive = true;
	list_add_tail(&entry->node, &g_proc_log_entries);
	mutex_unlock(&g_proc_log_mutex);
	return entry;
}

void minder_pal_proc_log_destroy(void *handle)
{
	struct minder_proc_log_entry *entry =
		(struct minder_proc_log_entry *)handle;
	struct dentry *d = NULL;

	if (!entry)
		return;

	mutex_lock(&g_proc_log_mutex);
	if (entry->alive) {
		d = entry->dentry;
		entry->dentry = NULL;
		entry->alive = false;
	}
	list_del_init(&entry->node);
	mutex_unlock(&g_proc_log_mutex);

	if (d) {
#if defined(MINDER_BINDERFS_API_70)
		simple_recursive_removal(d, NULL);
#else
		struct dentry *parent = dget_parent(d);
		struct inode *p_inode = d_inode(parent);
		if (p_inode) {
			inode_lock(p_inode);
			simple_unlink(p_inode, d);
			inode_unlock(p_inode);
		} else {
			dput(d);
		}
		dput(parent);
#endif
	}
	kfree(entry);
}

static int minder_init_features(struct super_block *sb)
{
	static const char * const names[] = {
		"oneway_spam_detection",
		"extended_error",
		"freeze_notification",
		"transaction_report",
		"transaction_update",
	};
	struct dentry *dir, *d;
	size_t i;

	dir = minder_create_dir(sb->s_root, "features");
	if (IS_ERR(dir))
		return PTR_ERR(dir);

	for (i = 0; i < ARRAY_SIZE(names); ++i) {
		d = minder_create_file(dir, names[i], &minder_feature_fops, NULL);
		if (IS_ERR(d))
			return PTR_ERR(d);
	}
	return 0;
}

static int minder_init_logs(struct super_block *sb)
{
	struct minder_binderfs_info *info = MINDER_SB(sb);
	struct dentry *root, *d, *proc_dir;

	root = minder_create_dir(sb->s_root, "minder_logs");
	if (IS_ERR(root))
		return PTR_ERR(root);
	(void)minder_create_symlink(sb->s_root, "binder_logs", "minder_logs");

	d = minder_create_file(root, "stats", &minder_log_stats_fops, NULL);
	if (IS_ERR(d))
		return PTR_ERR(d);

	d = minder_create_file(root, "state", &minder_log_state_fops, NULL);
	if (IS_ERR(d))
		return PTR_ERR(d);

	d = minder_create_file(root, "transactions", &minder_log_txns_fops, NULL);
	if (IS_ERR(d))
		return PTR_ERR(d);

	proc_dir = minder_create_dir(root, "proc");
	if (IS_ERR(proc_dir))
		return PTR_ERR(proc_dir);

	info->proc_log_dir = proc_dir;
	mutex_lock(&g_proc_log_mutex);
	g_active_proc_log_dir = proc_dir;
	mutex_unlock(&g_proc_log_mutex);
	return 0;
}

static int minder_ctl_create(struct super_block *sb)
{
	struct minder_binderfs_info *info = MINDER_SB(sb);
	struct minder_binderfs_dev_info *dev;
	struct inode *inode;
	struct dentry *dentry;
	bool use_reserve = true;
	int minor, rc;

	if (minder_kdep_has_ipc_ns())
		use_reserve = (info->ipc_ns == minder_kdep_init_ipc_ns());

	dev = kzalloc(sizeof(*dev), GFP_KERNEL);
	if (!dev)
		return -ENOMEM;

	mutex_lock(&g_binderfs_minors_mutex);
	minor = ida_alloc_max(
		&g_binderfs_minors,
		use_reserve ? (MINDER_BINDERFS_MAX_MINOR - 1)
			    : (MINDER_BINDERFS_MAX_MINOR_CAPPED - 1),
		GFP_KERNEL);
	mutex_unlock(&g_binderfs_minors_mutex);
	if (minor < 0) {
		kfree(dev);
		return minor;
	}

	inode = new_inode(sb);
	if (!inode) {
		rc = -ENOMEM;
		goto err_minor;
	}

	inode->i_ino = MINDER_SECOND_INODE;
	minder_inode_init_ts(inode);
	init_special_inode(inode, S_IFCHR | 0600,
			   MKDEV(MAJOR(g_binderfs_dev), minor));
	inode->i_fop = &minder_ctl_fops;
	inode->i_uid = info->root_uid;
	inode->i_gid = info->root_gid;

	refcount_set(&dev->ref, 1);
	dev->minor = minor;
	dev->binderfs_inode = inode;
	inode->i_private = dev;

	dentry = d_alloc_name(sb->s_root, "minder-control");
	if (!dentry) {
		rc = -ENOMEM;
		goto err_inode;
	}

	info->control_dentry = dentry;
#if defined(MINDER_BINDERFS_API_70)
	d_make_persistent(dentry, inode);
#else
	d_add(dentry, inode);
#endif
	dput(dentry);

	{
		struct dentry *compat_ctl =
			minder_create_symlink(sb->s_root, "binder-control",
					      "minder-control");
		if (!IS_ERR(compat_ctl))
			info->compat_control_dentry = compat_ctl;
	}
	return 0;

err_inode:
	inode->i_private = NULL;
	iput(inode);
err_minor:
	mutex_lock(&g_binderfs_minors_mutex);
	ida_free(&g_binderfs_minors, minor);
	mutex_unlock(&g_binderfs_minors_mutex);
	kfree(dev);
	return rc;
}

enum {
	Opt_max,
	Opt_stats_mode,
};

static const struct constant_table minder_stats_param_tbl[] = {
	{ "global", MINDER_STATS_GLOBAL },
	{}
};

static const struct fs_parameter_spec minder_fs_parameters[] = {
	fsparam_u32("max", Opt_max),
	fsparam_enum("stats", Opt_stats_mode, minder_stats_param_tbl),
	{}
};

static int minder_parse_param(struct fs_context *fc, struct fs_parameter *param)
{
	struct minder_mount_opts *opts = fc->fs_private;
	struct fs_parse_result res;
	int opt = fs_parse(fc, minder_fs_parameters, param, &res);

	if (opt < 0)
		return opt;

	switch (opt) {
	case Opt_max:
		if (res.uint_32 > MINDER_BINDERFS_MAX_MINOR)
			return invalfc(fc, "Bad value for '%s'", param->key);
		opts->max = res.uint_32;
		break;
	case Opt_stats_mode:
		if (!capable(CAP_SYS_ADMIN))
			return -EPERM;
		opts->stats_mode = res.uint_32;
		break;
	default:
		return -EINVAL;
	}
	return 0;
}

static int minder_reconfigure(struct fs_context *fc)
{
	struct minder_mount_opts *opts = fc->fs_private;
	struct minder_binderfs_info *info = MINDER_SB(fc->root->d_sb);

	if (info->mount_opts.stats_mode != opts->stats_mode)
		return invalfc(fc, "stats mode cannot be changed on remount");
	info->mount_opts.max = opts->max;
	return 0;
}

static int minder_show_options(struct seq_file *seq, struct dentry *root)
{
	struct minder_binderfs_info *info = MINDER_SB(root->d_sb);

	if (info->mount_opts.max <= MINDER_BINDERFS_MAX_MINOR)
		seq_printf(seq, ",max=%u", info->mount_opts.max);
	if (info->mount_opts.stats_mode == MINDER_STATS_GLOBAL)
		seq_puts(seq, ",stats=global");
	return 0;
}

static const struct super_operations minder_super_ops = {
	.evict_inode = minder_evict_inode,
	.show_options = minder_show_options,
	.statfs = simple_statfs,
};

static int minder_fill_super(struct super_block *sb, struct fs_context *fc)
{
	struct minder_mount_opts *opts = fc->fs_private;
	struct minder_binderfs_info *info;
	struct inode *inode;
	struct minder_binderfs_device dev_req;
	const char *p;
	size_t len;
	int rc;

	sb->s_blocksize = PAGE_SIZE;
	sb->s_blocksize_bits = PAGE_SHIFT;
	sb->s_iflags &= ~SB_I_NODEV;
	sb->s_iflags |= SB_I_NOEXEC;
	sb->s_magic = MINDER_BINDERFS_SUPER_MAGIC;
	sb->s_op = &minder_super_ops;
	sb->s_time_gran = 1;

	info = kzalloc(sizeof(*info), GFP_KERNEL);
	if (!info)
		return -ENOMEM;
	sb->s_fs_info = info;

#ifdef CONFIG_IPC_NS
	if (minder_kdep_has_ipc_ns() && current->nsproxy &&
	    current->nsproxy->ipc_ns)
		info->ipc_ns = get_ipc_ns(current->nsproxy->ipc_ns);
#endif
	info->root_gid = make_kgid(sb->s_user_ns, 0);
	if (!gid_valid(info->root_gid))
		info->root_gid = GLOBAL_ROOT_GID;
	info->root_uid = make_kuid(sb->s_user_ns, 0);
	if (!uid_valid(info->root_uid))
		info->root_uid = GLOBAL_ROOT_UID;
	info->mount_opts = *opts;

	inode = new_inode(sb);
	if (!inode)
		return -ENOMEM;

	inode->i_ino = MINDER_FIRST_INODE;
	inode->i_fop = &simple_dir_operations;
	inode->i_mode = S_IFDIR | 0755;
	minder_inode_init_ts(inode);
	inode->i_op = &minder_dir_inode_ops;
	set_nlink(inode, 2);

	sb->s_root = d_make_root(inode);
	if (!sb->s_root)
		return -ENOMEM;

	rc = minder_ctl_create(sb);
	if (rc != 0)
		return rc;

	p = g_devices_param;
	for (len = strcspn(p, ","); len > 0; len = strcspn(p, ",")) {
		memset(&dev_req, 0, sizeof(dev_req));
		if (len > MINDER_BINDERFS_MAX_NAME)
			len = MINDER_BINDERFS_MAX_NAME;
		memcpy(dev_req.name, p, len);
		dev_req.name[len] = '\0';
		rc = minder_binderfs_device_create(inode, NULL, &dev_req);
		if (rc != 0)
			return rc;
		p += len;
		if (*p == ',')
			p++;
	}

	rc = minder_init_features(sb);
	if (rc != 0)
		return rc;

	if (info->mount_opts.stats_mode == MINDER_STATS_GLOBAL)
		return minder_init_logs(sb);

	return 0;
}

static int minder_get_tree(struct fs_context *fc)
{
	return get_tree_nodev(fc, minder_fill_super);
}

static void minder_fc_free(struct fs_context *fc)
{
	kfree(fc->fs_private);
}

static const struct fs_context_operations minder_fc_ops = {
	.free = minder_fc_free,
	.get_tree = minder_get_tree,
	.parse_param = minder_parse_param,
	.reconfigure = minder_reconfigure,
};

static int minder_init_fs_context(struct fs_context *fc)
{
	struct minder_mount_opts *opts = kzalloc(sizeof(*opts), GFP_KERNEL);
	if (!opts)
		return -ENOMEM;

	opts->max = MINDER_BINDERFS_MAX_MINOR;
	opts->stats_mode = MINDER_STATS_UNSET;
	fc->fs_private = opts;
	fc->ops = &minder_fc_ops;
	return 0;
}

static void minder_kill_sb(struct super_block *sb)
{
	struct minder_binderfs_info *info = MINDER_SB(sb);
	struct minder_proc_log_entry *entry, *tmp;

	mutex_lock(&g_proc_log_mutex);
	if (info && info->proc_log_dir == g_active_proc_log_dir)
		g_active_proc_log_dir = NULL;
	list_for_each_entry_safe(entry, tmp, &g_proc_log_entries, node) {
		if (entry->sb == sb) {
			entry->alive = false;
			entry->dentry = NULL;
			list_del_init(&entry->node);
		}
	}
	mutex_unlock(&g_proc_log_mutex);

	kill_anon_super(sb);

	if (info && info->ipc_ns && minder_kdep_has_ipc_ns())
		minder_kdep_put_ipc_ns(info->ipc_ns);

	kfree(info);
}

static struct file_system_type minder_fs_type = {
	.owner = THIS_MODULE,
	.name = g_fs_name_buf,
	.init_fs_context = minder_init_fs_context,
	.parameters = minder_fs_parameters,
	.kill_sb = minder_kill_sb,
	.fs_flags = FS_USERNS_MOUNT,
};

/* Compatibility filesystem alias so `mount -t binder ... /dev/binderfs` keeps working */
static struct file_system_type minder_compat_fs_type = {
	.owner = THIS_MODULE,
	.name = "binder",
	.init_fs_context = minder_init_fs_context,
	.parameters = minder_fs_parameters,
	.kill_sb = minder_kill_sb,
	.fs_flags = FS_USERNS_MOUNT,
};

int minder_binderfs_init(const char *fs_name, const char *devices_param)
{
	int rc;

	if (devices_param && *devices_param)
		g_devices_param = devices_param;
	if (fs_name && *fs_name)
		strscpy(g_fs_name_buf, fs_name, sizeof(g_fs_name_buf));

	rc = alloc_chrdev_region(&g_binderfs_dev, 0, MINDER_BINDERFS_MAX_MINOR,
				 g_fs_name_buf);
	if (rc != 0) {
		pr_warn("alloc_chrdev_region failed (%d); minderfs disabled\n", rc);
		return 0;
	}
	g_chrdev_allocated = true;

	rc = register_filesystem(&minder_fs_type);
	if (rc == -EBUSY) {
		pr_info("filesystem '%s' already registered; skipping primary minderfs\n",
			g_fs_name_buf);
		unregister_chrdev_region(g_binderfs_dev, MINDER_BINDERFS_MAX_MINOR);
		g_chrdev_allocated = false;
		return 0;
	}
	if (rc != 0) {
		pr_warn("register_filesystem('%s') failed (%d)\n",
			g_fs_name_buf, rc);
		unregister_chrdev_region(g_binderfs_dev, MINDER_BINDERFS_MAX_MINOR);
		g_chrdev_allocated = false;
		return 0;
	}
	g_fs_registered = true;

	if (strcmp(g_fs_name_buf, "binder") != 0) {
		rc = register_filesystem(&minder_compat_fs_type);
		if (rc == 0) {
			g_compat_fs_registered = true;
		} else if (rc == -EBUSY) {
			pr_info("compat filesystem 'binder' already owned by kernel; primary '%s' active\n",
				g_fs_name_buf);
		}
	}
	return 0;
}

void minder_binderfs_exit(void)
{
	if (g_compat_fs_registered) {
		unregister_filesystem(&minder_compat_fs_type);
		g_compat_fs_registered = false;
	}
	if (g_fs_registered) {
		unregister_filesystem(&minder_fs_type);
		g_fs_registered = false;
	}
	if (g_chrdev_allocated) {
		unregister_chrdev_region(g_binderfs_dev, MINDER_BINDERFS_MAX_MINOR);
		g_chrdev_allocated = false;
	}
}
