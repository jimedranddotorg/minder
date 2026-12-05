/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minder Binder IPC - Internal Linux PAL Coordination Header
 */

#ifndef _MINDER_LINUX_PRIV_H_
#define _MINDER_LINUX_PRIV_H_

#include "minder_core.h"

#include <linux/fs.h>
#include <linux/miscdevice.h>

struct minder_dev_entry {
	struct miscdevice misc;
	minder_context_t *ctx;
	char *name;
	bool registered;
};

struct minder_binderfs_dev_info {
	minder_context_t *ctx;
	refcount_t ref;
	int minor;
	struct inode *binderfs_inode;
	char *name;
};

extern const struct file_operations minder_fops;

struct workqueue_struct *minder_get_wq(void);

int minder_page_range_subsystem_init(void);
void minder_page_range_subsystem_exit(void);

int minder_netlink_init(void);
void minder_netlink_exit(void);

int minder_binderfs_init(const char *fs_name, const char *devices_param);
void minder_binderfs_exit(void);

bool minder_is_binderfs_inode(const struct inode *inode);
minder_context_t *minder_binderfs_inode_ctx(const struct inode *inode);
minder_context_t *minder_misc_file_ctx(struct file *filp);

#endif /* _MINDER_LINUX_PRIV_H_ */
