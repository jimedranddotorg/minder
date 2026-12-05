/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Core UAPI Static Assertions & User Memory Slices
 */

#ifndef _MINDER_CORE_DEFS_HPP_
#define _MINDER_CORE_DEFS_HPP_

#include "types.hpp"

namespace minder {

#ifndef BINDER_IPC_32BIT
static_assert(sizeof(minder_object_header) == 4, "binder_object_header size");
static_assert(sizeof(minder_flat_binder_object) == 24, "flat_binder_object size");
static_assert(sizeof(minder_fd_object) == 24, "binder_fd_object size");
static_assert(sizeof(minder_buffer_object) == 40, "binder_buffer_object size");
static_assert(sizeof(minder_fd_array_object) == 32, "binder_fd_array_object size");
static_assert(sizeof(minder_write_read) == 48, "binder_write_read size");
static_assert(sizeof(minder_version) == 4, "binder_version size");
static_assert(sizeof(minder_node_debug_info) == 24, "binder_node_debug_info size");
static_assert(sizeof(minder_node_info_for_ref) == 24, "binder_node_info_for_ref size");
static_assert(sizeof(minder_freeze_info) == 12, "binder_freeze_info size");
static_assert(sizeof(minder_frozen_status_info) == 12, "binder_frozen_status_info size");
static_assert(sizeof(minder_frozen_state_info) == 16, "binder_frozen_state_info size");
static_assert(sizeof(minder_extended_error) == 12, "binder_extended_error size");
static_assert(sizeof(minder_transaction_data) == 64, "binder_transaction_data size");
static_assert(sizeof(minder_transaction_data_secctx) == 72, "binder_transaction_data_secctx size");
static_assert(sizeof(minder_transaction_data_sg) == 72, "binder_transaction_data_sg size");
static_assert(sizeof(minder_ptr_cookie) == 16, "binder_ptr_cookie size");
static_assert(sizeof(minder_handle_cookie) == 12, "binder_handle_cookie MUST be packed 12 bytes");
static_assert(sizeof(minder_pri_desc) == 8, "binder_pri_desc size");
static_assert(sizeof(minder_pri_ptr_cookie) == 24, "binder_pri_ptr_cookie size");
static_assert(offsetof(minder_fd_object, fd) == 8, "binder_fd_object.fd offset");
#endif

class UserSliceReader {
public:
	constexpr UserSliceReader() noexcept = default;
	constexpr UserSliceReader(uint64_t addr, size_t len) noexcept
		: addr_(addr), rem_(len) {}

	size_t len() const noexcept { return rem_; }
	uint64_t current_addr() const noexcept { return addr_; }

	UserSliceReader clone_reader() const noexcept { return *this; }

	int skip(size_t n) noexcept
	{
		if (n > rem_)
			return -MINDER_EFAULT;
		addr_ += n;
		rem_ -= n;
		return 0;
	}

	int read_raw(void *dst, size_t n) noexcept
	{
		if (n > rem_)
			return -MINDER_EFAULT;
		if (n == 0)
			return 0;
		int rc = minder_pal_copy_from_user(dst, addr_, n);
		if (rc != 0)
			return rc;
		addr_ += n;
		rem_ -= n;
		return 0;
	}

	template <typename T>
	int read(T *out) noexcept
	{
		return read_raw(out, sizeof(T));
	}

private:
	uint64_t addr_ = 0;
	size_t rem_ = 0;
};

class UserSliceWriter {
public:
	constexpr UserSliceWriter() noexcept = default;
	constexpr UserSliceWriter(uint64_t addr, size_t len) noexcept
		: addr_(addr), rem_(len) {}

	size_t len() const noexcept { return rem_; }
	uint64_t current_addr() const noexcept { return addr_; }

	int write_raw(const void *src, size_t n) noexcept
	{
		if (n > rem_)
			return -MINDER_EFAULT;
		if (n == 0)
			return 0;
		int rc = minder_pal_copy_to_user(addr_, src, n);
		if (rc != 0)
			return rc;
		addr_ += n;
		rem_ -= n;
		return 0;
	}

	template <typename T>
	int write(const T &val) noexcept
	{
		return write_raw(&val, sizeof(T));
	}

private:
	uint64_t addr_ = 0;
	size_t rem_ = 0;
};

} /* namespace minder */

#endif /* _MINDER_CORE_DEFS_HPP_ */
