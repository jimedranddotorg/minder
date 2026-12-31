/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Minder Binder IPC - Linux Kernel Version Compatibility (6.1 LTS - 7.3+ & RHEL)
 */

#ifndef _MINDER_LINUX_COMPAT_H_
#define _MINDER_LINUX_COMPAT_H_

#include <linux/version.h>
#include <linux/mm.h>
#include <linux/fs.h>
#include <linux/dcache.h>
#include <linux/namei.h>
#include <linux/list_lru.h>
#include <linux/shrinker.h>
#include <linux/security.h>
#include <linux/cred.h>

#if defined(RHEL_RELEASE_CODE) && defined(RHEL_RELEASE_VERSION)
#if RHEL_RELEASE_CODE >= RHEL_RELEASE_VERSION(10, 1)
#define MINDER_RHEL_10_1_BACKPORTS 1
#endif
#endif

/* vm_flags_set / vm_flags_clear: >= 6.3 */
static inline void minder_vm_flags_set(struct vm_area_struct *vma,
				       vm_flags_t flags)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
	vm_flags_set(vma, flags);
#else
	vma->vm_flags |= flags;
#endif
}

static inline void minder_vm_flags_clear(struct vm_area_struct *vma,
					 vm_flags_t flags)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
	vm_flags_clear(vma, flags);
#else
	vma->vm_flags &= ~flags;
#endif
}

/* Inode timestamp init: 6.1..6.5, 6.6, >= 6.7 */
static inline void minder_inode_init_ts(struct inode *inode)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 7, 0)
	simple_inode_init_ts(inode);
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(6, 6, 0)
	struct timespec64 ts = inode_set_ctime_current(inode);
	inode_set_atime_to_ts(inode, ts);
	inode_set_mtime_to_ts(inode, ts);
#else
	struct timespec64 now = current_time(inode);
	inode->i_atime = now;
	inode->i_mtime = now;
	inode->i_ctime = now;
#endif
}

/* list_lru_add_obj / list_lru_del_obj: >= 6.10 */
static inline bool minder_list_lru_add(struct list_lru *lru,
				       struct list_head *item)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 10, 0)
	return list_lru_add_obj(lru, item);
#else
	return list_lru_add(lru, item);
#endif
}

static inline bool minder_list_lru_del(struct list_lru *lru,
				       struct list_head *item)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 10, 0)
	return list_lru_del_obj(lru, item);
#else
	return list_lru_del(lru, item);
#endif
}

/* list_lru_walk callback signature: 3-arg in >= 6.13 (or RHEL 10.1), 4-arg in < 6.13 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0) || defined(MINDER_RHEL_10_1_BACKPORTS)
#define MINDER_LRU_ISOLATE_3ARG 1
#else
#define MINDER_LRU_ISOLATE_3ARG 0
#endif

/* shrinker_alloc/shrinker_register/shrinker_free: >= 6.7 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 7, 0)
#define MINDER_HAS_SHRINKER_ALLOC 1
#else
#define MINDER_HAS_SHRINKER_ALLOC 0
#endif

/* LSM security context APIs: struct lsm_context >= 6.13, cred args >= 6.14 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 13, 0)
#define MINDER_HAS_LSM_CONTEXT 1
#else
#define MINDER_HAS_LSM_CONTEXT 0
#endif

#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 14, 0)
#define MINDER_SEC_BINDER_USES_CRED 1
#else
#define MINDER_SEC_BINDER_USES_CRED 0
#endif

/* file_close_fd (>= 6.8) vs close_fd_get_file (< 6.8) */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 8, 0)
#define MINDER_HAS_FILE_CLOSE_FD 1
#else
#define MINDER_HAS_FILE_CLOSE_FD 0
#endif

/* zap_page_range_single (>= 6.3) vs zap_page_range (< 6.3) */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
#define MINDER_HAS_ZAP_PAGE_RANGE_SINGLE 1
#else
#define MINDER_HAS_ZAP_PAGE_RANGE_SINGLE 0
#endif

/*
 * binderfs rename first arg: const mnt_idmap >= 7.4, mnt_idmap >= 6.3,
 * user_namespace < 6.3
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 4, 0)
typedef const struct mnt_idmap minder_idmap_t;
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(6, 3, 0)
typedef struct mnt_idmap minder_idmap_t;
#else
typedef struct user_namespace minder_idmap_t;
#endif

/*
 * binderfs dentry creation/removal API:
 *   >= 7.0: simple_start_creating / d_make_persistent / simple_done_creating / simple_recursive_removal
 *   6.16..6.19: lookup_noperm(&QSTR(name), parent) + d_instantiate (+ simple_recursive_removal if present)
 *   6.1..6.15: lookup_one_len + d_instantiate
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(7, 0, 0)
#define MINDER_BINDERFS_API_70 1
#elif LINUX_VERSION_CODE >= KERNEL_VERSION(6, 16, 0)
#define MINDER_BINDERFS_API_NOPERM 1
#else
#define MINDER_BINDERFS_API_LEGACY 1
#endif

#endif /* _MINDER_LINUX_COMPAT_H_ */
