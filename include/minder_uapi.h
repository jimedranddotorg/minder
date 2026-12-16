/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Portable UAPI Definitions
 *
 * Matches Linux 7.3.7 <uapi/linux/android/binder.h>, <uapi/linux/android/binderfs.h>,
 * and <uapi/linux/android/binder_netlink.h> bit-for-bit across Linux, all BSDs,
 * and freestanding C++ core / userspace tests.
 */

#ifndef _MINDER_UAPI_H_
#define _MINDER_UAPI_H_

#if defined(MINDER_KERNEL) && defined(MINDER_OS_LINUX) && !defined(__cplusplus)
#include <linux/types.h>
#include <linux/stddef.h>
#include <linux/stdarg.h>
#elif defined(_KERNEL) && (defined(__FreeBSD__) || defined(__NetBSD__) || \
        defined(__OpenBSD__) || defined(__DragonFly__)) && !defined(__cplusplus)
#include <sys/types.h>
#include <sys/stdint.h>
#include <sys/stddef.h>
#include <sys/stdarg.h>
#else
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Portable positive errno magnitudes (negated when returned as errors). */
#define MINDER_EPERM		1
#define MINDER_ENOENT		2
#define MINDER_ESRCH		3
#define MINDER_EINTR		4
#define MINDER_EIO		5
#define MINDER_EBADF		9
#define MINDER_EAGAIN		11
#define MINDER_ENOMEM		12
#define MINDER_EFAULT		14
#define MINDER_EBUSY		16
#define MINDER_EEXIST		17
#define MINDER_EINVAL		22
#define MINDER_ENOSPC		28
#define MINDER_EOPNOTSUPP	95
#define MINDER_ERESTARTSYS	512

/* Poll bitmask flags (matching Linux POLLIN / POLLERR). */
#define MINDER_POLLIN		0x0001U
#define MINDER_POLLERR		0x0008U

/*
 * Linux ioctl bit encoding macros.
 * Wire protocol commands inside BINDER_WRITE_READ buffers ALWAYS use this
 * encoding regardless of host OS (Linux, FreeBSD, NetBSD, OpenBSD, DragonFly).
 */
#define MINDER_IOC_NRBITS	8U
#define MINDER_IOC_TYPEBITS	8U
#define MINDER_IOC_SIZEBITS	14U
#define MINDER_IOC_DIRBITS	2U

#define MINDER_IOC_NRMASK	((1U << MINDER_IOC_NRBITS) - 1U)
#define MINDER_IOC_TYPEMASK	((1U << MINDER_IOC_TYPEBITS) - 1U)
#define MINDER_IOC_SIZEMASK	((1U << MINDER_IOC_SIZEBITS) - 1U)
#define MINDER_IOC_DIRMASK	((1U << MINDER_IOC_DIRBITS) - 1U)

#define MINDER_IOC_NRSHIFT	0U
#define MINDER_IOC_TYPESHIFT	(MINDER_IOC_NRSHIFT + MINDER_IOC_NRBITS)
#define MINDER_IOC_SIZESHIFT	(MINDER_IOC_TYPESHIFT + MINDER_IOC_TYPEBITS)
#define MINDER_IOC_DIRSHIFT	(MINDER_IOC_SIZESHIFT + MINDER_IOC_SIZEBITS)

#define MINDER_IOC_NONE		0U
#define MINDER_IOC_WRITE	1U
#define MINDER_IOC_READ		2U

#define MINDER_IOC(dir, type, nr, size) \
	((((uint32_t)(dir))  << MINDER_IOC_DIRSHIFT)  | \
	 (((uint32_t)(type)) << MINDER_IOC_TYPESHIFT) | \
	 (((uint32_t)(nr))   << MINDER_IOC_NRSHIFT)   | \
	 (((uint32_t)(size)) << MINDER_IOC_SIZESHIFT))

#define MINDER_IO(type, nr) \
	MINDER_IOC(MINDER_IOC_NONE, (type), (nr), 0U)
#define MINDER_IOR(type, nr, dtype) \
	MINDER_IOC(MINDER_IOC_READ, (type), (nr), sizeof(dtype))
#define MINDER_IOW(type, nr, dtype) \
	MINDER_IOC(MINDER_IOC_WRITE, (type), (nr), sizeof(dtype))
#define MINDER_IOWR(type, nr, dtype) \
	MINDER_IOC(MINDER_IOC_READ | MINDER_IOC_WRITE, (type), (nr), sizeof(dtype))

#define MINDER_IOC_DIR(nr)	(((uint32_t)(nr) >> MINDER_IOC_DIRSHIFT) & MINDER_IOC_DIRMASK)
#define MINDER_IOC_TYPE(nr)	(((uint32_t)(nr) >> MINDER_IOC_TYPESHIFT) & MINDER_IOC_TYPEMASK)
#define MINDER_IOC_NR(nr)	(((uint32_t)(nr) >> MINDER_IOC_NRSHIFT) & MINDER_IOC_NRMASK)
#define MINDER_IOC_SIZE(nr)	(((uint32_t)(nr) >> MINDER_IOC_SIZESHIFT) & MINDER_IOC_SIZEMASK)

#define MINDER_B_PACK_CHARS(c1, c2, c3, c4) \
	((((uint32_t)(c1)) << 24) | \
	 (((uint32_t)(c2)) << 16) | \
	 (((uint32_t)(c3)) << 8)  | \
	 ((uint32_t)(c4)))
#define MINDER_B_TYPE_LARGE 0x85U

enum minder_binder_object_type {
	MINDER_TYPE_BINDER	= MINDER_B_PACK_CHARS('s', 'b', '*', MINDER_B_TYPE_LARGE),
	MINDER_TYPE_WEAK_BINDER	= MINDER_B_PACK_CHARS('w', 'b', '*', MINDER_B_TYPE_LARGE),
	MINDER_TYPE_HANDLE	= MINDER_B_PACK_CHARS('s', 'h', '*', MINDER_B_TYPE_LARGE),
	MINDER_TYPE_WEAK_HANDLE	= MINDER_B_PACK_CHARS('w', 'h', '*', MINDER_B_TYPE_LARGE),
	MINDER_TYPE_FD		= MINDER_B_PACK_CHARS('f', 'd', '*', MINDER_B_TYPE_LARGE),
	MINDER_TYPE_FDA		= MINDER_B_PACK_CHARS('f', 'd', 'a', MINDER_B_TYPE_LARGE),
	MINDER_TYPE_PTR		= MINDER_B_PACK_CHARS('p', 't', '*', MINDER_B_TYPE_LARGE),
};

enum minder_flat_binder_object_flags {
	MINDER_FLAT_BINDER_FLAG_PRIORITY_MASK	= 0xffU,
	MINDER_FLAT_BINDER_FLAG_ACCEPTS_FDS	= 0x100U,
	MINDER_FLAT_BINDER_FLAG_SCHED_POLICY_MASK = 0x600U,
	MINDER_FLAT_BINDER_FLAG_INHERIT_RT	= 0x800U,
	MINDER_FLAT_BINDER_FLAG_TXN_SECURITY_CTX = 0x1000U,
};

/* Standard Android 10-17 IBinder / AIDL transaction codes */
enum minder_aidl_transaction_code {
	MINDER_FIRST_CALL_TRANSACTION		= 0x00000001U,
	MINDER_LAST_CALL_TRANSACTION		= 0x00ffffffU,
	MINDER_PING_TRANSACTION			= MINDER_B_PACK_CHARS('_', 'P', 'N', 'G'),
	MINDER_DUMP_TRANSACTION			= MINDER_B_PACK_CHARS('_', 'D', 'M', 'P'),
	MINDER_SHELL_COMMAND_TRANSACTION	= MINDER_B_PACK_CHARS('_', 'C', 'M', 'D'),
	MINDER_INTERFACE_TRANSACTION		= MINDER_B_PACK_CHARS('_', 'N', 'T', 'F'),
	MINDER_SYSPROPS_TRANSACTION		= MINDER_B_PACK_CHARS('_', 'S', 'P', 'R'),
	MINDER_EXTENSION_TRANSACTION		= MINDER_B_PACK_CHARS('_', 'E', 'X', 'T'),
	MINDER_DEBUG_PID_TRANSACTION		= MINDER_B_PACK_CHARS('_', 'P', 'I', 'D'),
};

#ifdef BINDER_IPC_32BIT
typedef uint32_t minder_size_t;
typedef uint32_t minder_uintptr_t;
#define MINDER_CURRENT_PROTOCOL_VERSION 7
#else
typedef uint64_t minder_size_t;
typedef uint64_t minder_uintptr_t;
#define MINDER_CURRENT_PROTOCOL_VERSION 8
#endif

struct minder_object_header {
	uint32_t type;
};

struct minder_flat_binder_object {
	struct minder_object_header hdr;
	uint32_t flags;
	union {
		minder_uintptr_t binder;
		uint32_t handle;
	};
	minder_uintptr_t cookie;
};

struct minder_fd_object {
	struct minder_object_header hdr;
	uint32_t pad_flags;
	union {
		minder_uintptr_t pad_binder;
		uint32_t fd;
	};
	minder_uintptr_t cookie;
};

struct minder_buffer_object {
	struct minder_object_header hdr;
	uint32_t flags;
	minder_uintptr_t buffer;
	minder_size_t length;
	minder_size_t parent;
	minder_size_t parent_offset;
};

enum {
	MINDER_BUFFER_FLAG_HAS_PARENT = 0x01U,
};

struct minder_fd_array_object {
	struct minder_object_header hdr;
	uint32_t pad;
	minder_size_t num_fds;
	minder_size_t parent;
	minder_size_t parent_offset;
};

struct minder_write_read {
	minder_size_t write_size;
	minder_size_t write_consumed;
	minder_uintptr_t write_buffer;
	minder_size_t read_size;
	minder_size_t read_consumed;
	minder_uintptr_t read_buffer;
};

struct minder_version {
	int32_t protocol_version;
};

struct minder_node_debug_info {
	minder_uintptr_t ptr;
	minder_uintptr_t cookie;
	uint32_t has_strong_ref;
	uint32_t has_weak_ref;
};

struct minder_node_info_for_ref {
	uint32_t handle;
	uint32_t strong_count;
	uint32_t weak_count;
	uint32_t reserved1;
	uint32_t reserved2;
	uint32_t reserved3;
};

struct minder_freeze_info {
	uint32_t pid;
	uint32_t enable;
	uint32_t timeout_ms;
};

struct minder_frozen_status_info {
	uint32_t pid;
	uint32_t sync_recv;
	uint32_t async_recv;
};

struct minder_frozen_state_info {
	minder_uintptr_t cookie;
	uint32_t is_frozen;
	uint32_t reserved;
};

struct minder_extended_error {
	uint32_t id;
	uint32_t command;
	int32_t param;
};

enum minder_transaction_flags {
	MINDER_TF_ONE_WAY	= 0x01U,
	MINDER_TF_ROOT_OBJECT	= 0x04U,
	MINDER_TF_STATUS_CODE	= 0x08U,
	MINDER_TF_ACCEPT_FDS	= 0x10U,
	MINDER_TF_CLEAR_BUF	= 0x20U,
	MINDER_TF_UPDATE_TXN	= 0x40U,
};

struct minder_transaction_data {
	union {
		uint32_t handle;
		minder_uintptr_t ptr;
	} target;
	minder_uintptr_t cookie;
	uint32_t code;
	uint32_t flags;
	int32_t sender_pid;
	uint32_t sender_euid;
	minder_size_t data_size;
	minder_size_t offsets_size;
	union {
		struct {
			minder_uintptr_t buffer;
			minder_uintptr_t offsets;
		} ptr;
		uint8_t buf[8];
	} data;
};

struct minder_transaction_data_secctx {
	struct minder_transaction_data transaction_data;
	minder_uintptr_t secctx;
};

struct minder_transaction_data_sg {
	struct minder_transaction_data transaction_data;
	minder_size_t buffers_size;
};

struct minder_ptr_cookie {
	minder_uintptr_t ptr;
	minder_uintptr_t cookie;
};

struct __attribute__((packed)) minder_handle_cookie {
	uint32_t handle;
	minder_uintptr_t cookie;
};

struct minder_pri_desc {
	int32_t priority;
	uint32_t desc;
};

struct minder_pri_ptr_cookie {
	int32_t priority;
	minder_uintptr_t ptr;
	minder_uintptr_t cookie;
};

/* Binderfs definitions */
#define MINDER_BINDERFS_MAX_NAME 255
#define MINDER_BINDERFS_SUPER_MAGIC 0x6c6f6f71U

struct minder_binderfs_device {
	char name[MINDER_BINDERFS_MAX_NAME + 1];
	uint32_t major;
	uint32_t minor;
};

/* Generic Netlink definitions */
#define MINDER_NL_FAMILY_NAME		"binder"
#define MINDER_NL_FAMILY_VERSION	1
#define MINDER_NL_MCGRP_REPORT		"report"

enum {
	MINDER_NL_A_REPORT_ERROR = 1,
	MINDER_NL_A_REPORT_CONTEXT,
	MINDER_NL_A_REPORT_FROM_PID,
	MINDER_NL_A_REPORT_FROM_TID,
	MINDER_NL_A_REPORT_TO_PID,
	MINDER_NL_A_REPORT_TO_TID,
	MINDER_NL_A_REPORT_IS_REPLY,
	MINDER_NL_A_REPORT_FLAGS,
	MINDER_NL_A_REPORT_CODE,
	MINDER_NL_A_REPORT_DATA_SIZE,
	__MINDER_NL_A_REPORT_MAX,
	MINDER_NL_A_REPORT_MAX = (__MINDER_NL_A_REPORT_MAX - 1)
};

enum {
	MINDER_NL_CMD_REPORT = 1,
	__MINDER_NL_CMD_MAX,
	MINDER_NL_CMD_MAX = (__MINDER_NL_CMD_MAX - 1)
};

/* Normalized OS-independent top-level ioctl operation codes. */
enum minder_ioctl_op {
	MINDER_OP_WRITE_READ = 1,
	MINDER_OP_SET_IDLE_TIMEOUT = 3,
	MINDER_OP_SET_MAX_THREADS = 5,
	MINDER_OP_SET_IDLE_PRIORITY = 6,
	MINDER_OP_SET_CONTEXT_MGR = 7,
	MINDER_OP_THREAD_EXIT = 8,
	MINDER_OP_VERSION = 9,
	MINDER_OP_GET_NODE_DEBUG_INFO = 11,
	MINDER_OP_GET_NODE_INFO_FOR_REF = 12,
	MINDER_OP_SET_CONTEXT_MGR_EXT = 13,
	MINDER_OP_FREEZE = 14,
	MINDER_OP_GET_FROZEN_INFO = 15,
	MINDER_OP_ENABLE_ONEWAY_SPAM_DETECTION = 16,
	MINDER_OP_GET_EXTENDED_ERROR = 17,
};

/* Top-level Linux ioctl numbers (also used by FreeBSD/NetBSD Linuxulator). */
#define MINDER_LINUX_IOCTL_WRITE_READ \
	MINDER_IOWR('b', 1, struct minder_write_read)
#define MINDER_LINUX_IOCTL_SET_IDLE_TIMEOUT \
	MINDER_IOW('b', 3, int64_t)
#define MINDER_LINUX_IOCTL_SET_MAX_THREADS \
	MINDER_IOW('b', 5, uint32_t)
#define MINDER_LINUX_IOCTL_SET_IDLE_PRIORITY \
	MINDER_IOW('b', 6, int32_t)
#define MINDER_LINUX_IOCTL_SET_CONTEXT_MGR \
	MINDER_IOW('b', 7, int32_t)
#define MINDER_LINUX_IOCTL_THREAD_EXIT \
	MINDER_IOW('b', 8, int32_t)
#define MINDER_LINUX_IOCTL_VERSION \
	MINDER_IOWR('b', 9, struct minder_version)
#define MINDER_LINUX_IOCTL_GET_NODE_DEBUG_INFO \
	MINDER_IOWR('b', 11, struct minder_node_debug_info)
#define MINDER_LINUX_IOCTL_GET_NODE_INFO_FOR_REF \
	MINDER_IOWR('b', 12, struct minder_node_info_for_ref)
#define MINDER_LINUX_IOCTL_SET_CONTEXT_MGR_EXT \
	MINDER_IOW('b', 13, struct minder_flat_binder_object)
#define MINDER_LINUX_IOCTL_FREEZE \
	MINDER_IOW('b', 14, struct minder_freeze_info)
#define MINDER_LINUX_IOCTL_GET_FROZEN_INFO \
	MINDER_IOWR('b', 15, struct minder_frozen_status_info)
#define MINDER_LINUX_IOCTL_ENABLE_ONEWAY_SPAM_DETECTION \
	MINDER_IOW('b', 16, uint32_t)
#define MINDER_LINUX_IOCTL_GET_EXTENDED_ERROR \
	MINDER_IOWR('b', 17, struct minder_extended_error)
#define MINDER_LINUX_IOCTL_CTL_ADD \
	MINDER_IOWR('b', 1, struct minder_binderfs_device)

/* Native BSD ioctl numbers when <sys/ioccom.h> is included. */
#if defined(_IOWR) && !defined(MINDER_OS_LINUX)
#define MINDER_BSD_IOCTL_WRITE_READ		_IOWR('b', 1, struct minder_write_read)
#define MINDER_BSD_IOCTL_SET_IDLE_TIMEOUT	_IOW('b', 3, int64_t)
#define MINDER_BSD_IOCTL_SET_MAX_THREADS	_IOW('b', 5, uint32_t)
#define MINDER_BSD_IOCTL_SET_IDLE_PRIORITY	_IOW('b', 6, int32_t)
#define MINDER_BSD_IOCTL_SET_CONTEXT_MGR	_IOW('b', 7, int32_t)
#define MINDER_BSD_IOCTL_THREAD_EXIT		_IOW('b', 8, int32_t)
#define MINDER_BSD_IOCTL_VERSION		_IOWR('b', 9, struct minder_version)
#define MINDER_BSD_IOCTL_GET_NODE_DEBUG_INFO	_IOWR('b', 11, struct minder_node_debug_info)
#define MINDER_BSD_IOCTL_GET_NODE_INFO_FOR_REF	_IOWR('b', 12, struct minder_node_info_for_ref)
#define MINDER_BSD_IOCTL_SET_CONTEXT_MGR_EXT	_IOW('b', 13, struct minder_flat_binder_object)
#define MINDER_BSD_IOCTL_FREEZE			_IOW('b', 14, struct minder_freeze_info)
#define MINDER_BSD_IOCTL_GET_FROZEN_INFO	_IOWR('b', 15, struct minder_frozen_status_info)
#define MINDER_BSD_IOCTL_ENABLE_ONEWAY_SPAM_DETECTION _IOW('b', 16, uint32_t)
#define MINDER_BSD_IOCTL_GET_EXTENDED_ERROR	_IOWR('b', 17, struct minder_extended_error)
#define MINDER_BSD_IOCTL_CTL_ADD		_IOWR('b', 1, struct minder_binderfs_device)
#endif

/* Driver Return Protocol (BR_*) — ALWAYS uses Linux bit encoding. */
enum minder_driver_return_protocol {
	MINDER_BR_ERROR				= MINDER_IOR('r', 0, int32_t),
	MINDER_BR_OK				= MINDER_IO('r', 1),
	MINDER_BR_TRANSACTION_SEC_CTX		= MINDER_IOR('r', 2, struct minder_transaction_data_secctx),
	MINDER_BR_TRANSACTION			= MINDER_IOR('r', 2, struct minder_transaction_data),
	MINDER_BR_REPLY				= MINDER_IOR('r', 3, struct minder_transaction_data),
	MINDER_BR_ACQUIRE_RESULT		= MINDER_IOR('r', 4, int32_t),
	MINDER_BR_DEAD_REPLY			= MINDER_IO('r', 5),
	MINDER_BR_TRANSACTION_COMPLETE		= MINDER_IO('r', 6),
	MINDER_BR_INCREFS			= MINDER_IOR('r', 7, struct minder_ptr_cookie),
	MINDER_BR_ACQUIRE			= MINDER_IOR('r', 8, struct minder_ptr_cookie),
	MINDER_BR_RELEASE			= MINDER_IOR('r', 9, struct minder_ptr_cookie),
	MINDER_BR_DECREFS			= MINDER_IOR('r', 10, struct minder_ptr_cookie),
	MINDER_BR_ATTEMPT_ACQUIRE		= MINDER_IOR('r', 11, struct minder_pri_ptr_cookie),
	MINDER_BR_NOOP				= MINDER_IO('r', 12),
	MINDER_BR_SPAWN_LOOPER			= MINDER_IO('r', 13),
	MINDER_BR_FINISHED			= MINDER_IO('r', 14),
	MINDER_BR_DEAD_BINDER			= MINDER_IOR('r', 15, minder_uintptr_t),
	MINDER_BR_CLEAR_DEATH_NOTIFICATION_DONE	= MINDER_IOR('r', 16, minder_uintptr_t),
	MINDER_BR_FAILED_REPLY			= MINDER_IO('r', 17),
	MINDER_BR_FROZEN_REPLY			= MINDER_IO('r', 18),
	MINDER_BR_ONEWAY_SPAM_SUSPECT		= MINDER_IO('r', 19),
	MINDER_BR_TRANSACTION_PENDING_FROZEN	= MINDER_IO('r', 20),
	MINDER_BR_FROZEN_BINDER			= MINDER_IOR('r', 21, struct minder_frozen_state_info),
	MINDER_BR_CLEAR_FREEZE_NOTIFICATION_DONE = MINDER_IOR('r', 22, minder_uintptr_t),
};

/* Driver Command Protocol (BC_*) — ALWAYS uses Linux bit encoding. */
enum minder_driver_command_protocol {
	MINDER_BC_TRANSACTION			= MINDER_IOW('c', 0, struct minder_transaction_data),
	MINDER_BC_REPLY				= MINDER_IOW('c', 1, struct minder_transaction_data),
	MINDER_BC_ACQUIRE_RESULT		= MINDER_IOW('c', 2, int32_t),
	MINDER_BC_FREE_BUFFER			= MINDER_IOW('c', 3, minder_uintptr_t),
	MINDER_BC_INCREFS			= MINDER_IOW('c', 4, uint32_t),
	MINDER_BC_ACQUIRE			= MINDER_IOW('c', 5, uint32_t),
	MINDER_BC_RELEASE			= MINDER_IOW('c', 6, uint32_t),
	MINDER_BC_DECREFS			= MINDER_IOW('c', 7, uint32_t),
	MINDER_BC_INCREFS_DONE			= MINDER_IOW('c', 8, struct minder_ptr_cookie),
	MINDER_BC_ACQUIRE_DONE			= MINDER_IOW('c', 9, struct minder_ptr_cookie),
	MINDER_BC_ATTEMPT_ACQUIRE		= MINDER_IOW('c', 10, struct minder_pri_desc),
	MINDER_BC_REGISTER_LOOPER		= MINDER_IO('c', 11),
	MINDER_BC_ENTER_LOOPER			= MINDER_IO('c', 12),
	MINDER_BC_EXIT_LOOPER			= MINDER_IO('c', 13),
	MINDER_BC_REQUEST_DEATH_NOTIFICATION	= MINDER_IOW('c', 14, struct minder_handle_cookie),
	MINDER_BC_CLEAR_DEATH_NOTIFICATION	= MINDER_IOW('c', 15, struct minder_handle_cookie),
	MINDER_BC_DEAD_BINDER_DONE		= MINDER_IOW('c', 16, minder_uintptr_t),
	MINDER_BC_TRANSACTION_SG		= MINDER_IOW('c', 17, struct minder_transaction_data_sg),
	MINDER_BC_REPLY_SG			= MINDER_IOW('c', 18, struct minder_transaction_data_sg),
	MINDER_BC_REQUEST_FREEZE_NOTIFICATION	= MINDER_IOW('c', 19, struct minder_handle_cookie),
	MINDER_BC_CLEAR_FREEZE_NOTIFICATION	= MINDER_IOW('c', 20, struct minder_handle_cookie),
	MINDER_BC_FREEZE_NOTIFICATION_DONE	= MINDER_IOW('c', 21, minder_uintptr_t),
};

#define MINDER_BC_COUNT 22U
#define MINDER_BR_COUNT 23U

#define MINDER_SZ_4M (4U * 1024U * 1024U)

#ifdef __cplusplus
}
#endif

#endif /* _MINDER_UAPI_H_ */
