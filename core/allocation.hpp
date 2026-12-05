/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Buffer Allocations & Object Serialization (from allocation.rs)
 */

#ifndef _MINDER_CORE_ALLOCATION_HPP_
#define _MINDER_CORE_ALLOCATION_HPP_

#include "node.hpp"

namespace minder {

class Process;

struct FileEntry {
	minder_pal_file_t *file = nullptr;
	size_t buffer_offset = 0;
	bool close_on_free = false;

	FileEntry() noexcept = default;
	FileEntry(minder_pal_file_t *f, size_t off, bool cof) noexcept
		: file(f), buffer_offset(off), close_on_free(cof) {}
	FileEntry(const FileEntry &) = delete;
	FileEntry &operator=(const FileEntry &) = delete;
	FileEntry(FileEntry &&other) noexcept
		: file(other.file),
		  buffer_offset(other.buffer_offset),
		  close_on_free(other.close_on_free)
	{
		other.file = nullptr;
	}
	FileEntry &operator=(FileEntry &&other) noexcept
	{
		if (this == &other)
			return *this;
		if (file)
			minder_pal_fput(file);
		file = other.file;
		buffer_offset = other.buffer_offset;
		close_on_free = other.close_on_free;
		other.file = nullptr;
		return *this;
	}
	~FileEntry() noexcept
	{
		if (file) {
			minder_pal_fput(file);
			file = nullptr;
		}
	}
};

struct FileList {
	KVec<FileEntry> files_to_translate;
	KVec<uint32_t> close_on_free;
};

struct FdReservation {
	uint32_t fd = 0;
	minder_pal_file_t *file = nullptr;
	bool active = false;

	FdReservation() noexcept = default;
	FdReservation(uint32_t f, minder_pal_file_t *filp) noexcept
		: fd(f), file(filp), active(true) {}
	FdReservation(const FdReservation &) = delete;
	FdReservation &operator=(const FdReservation &) = delete;
	FdReservation(FdReservation &&other) noexcept
		: fd(other.fd), file(other.file), active(other.active)
	{
		other.active = false;
		other.file = nullptr;
	}
	FdReservation &operator=(FdReservation &&other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		fd = other.fd;
		file = other.file;
		active = other.active;
		other.active = false;
		other.file = nullptr;
		return *this;
	}
	~FdReservation() noexcept { reset(); }

	void reset() noexcept
	{
		if (active) {
			minder_pal_fd_cancel(fd);
			active = false;
		}
		if (file) {
			minder_pal_fput(file);
			file = nullptr;
		}
	}

	void install() noexcept
	{
		if (active && file) {
			minder_pal_fd_install(fd, file);
			active = false;
			file = nullptr;
		}
	}
};

struct TranslatedFds {
	KVec<FdReservation> reservations;
	KVec<uint32_t> close_on_free;

	KVec<uint32_t> commit() noexcept
	{
		for (size_t i = 0; i < reservations.len(); ++i)
			reservations[i].install();
		reservations.clear();
		return move(close_on_free);
	}
};

struct AllocationInfo {
	bool has_offsets = false;
	size_t offsets_start = 0;
	size_t offsets_end = 0;
	Optional<NodeRef> target_node;
	RefPtr<Node> oneway_node;
	bool clear_on_free = false;
	FileList file_list;

	AllocationInfo() noexcept;
	AllocationInfo(const AllocationInfo &) = delete;
	AllocationInfo &operator=(const AllocationInfo &) = delete;
	AllocationInfo(AllocationInfo &&) noexcept;
	AllocationInfo &operator=(AllocationInfo &&) noexcept;
	~AllocationInfo() noexcept;
};

class Allocation {
public:
	size_t offset = 0;
	size_t size = 0;
	size_t ptr = 0;
	RefPtr<Process> process;
	size_t debug_id = 0;

	Allocation() noexcept;
	Allocation(RefPtr<Process> proc, size_t dbg_id, size_t off,
		   size_t sz, size_t user_ptr) noexcept;
	Allocation(const Allocation &) = delete;
	Allocation &operator=(const Allocation &) = delete;
	Allocation(Allocation &&other) noexcept;
	Allocation &operator=(Allocation &&other) noexcept;
	~Allocation() noexcept;

	int copy_into(UserSliceReader &reader, size_t off, size_t sz) const noexcept;
	int read_raw(size_t off, void *dst, size_t sz) const noexcept;
	int write_raw(size_t off, const void *src, size_t sz) const noexcept;
	int fill_zero() const noexcept;

	template <typename T>
	int read(size_t off, T *out) const noexcept
	{
		return read_raw(off, out, sizeof(T));
	}

	template <typename T>
	int write(size_t off, const T &val) const noexcept
	{
		return write_raw(off, &val, sizeof(T));
	}

	void keep_alive() noexcept;

	void set_info(AllocationInfo &&info) noexcept;
	AllocationInfo &get_or_init_info() noexcept;
	void set_info_offsets(size_t start, size_t end) noexcept;
	void set_info_oneway_node(RefPtr<Node> oneway) noexcept;
	void set_info_clear_on_drop() noexcept;
	void set_info_target_node(NodeRef &&target) noexcept;
	RefPtr<Node> take_oneway_node() noexcept;

	int info_add_fd_reserve(size_t num_fds) noexcept;
	int info_add_fd(minder_pal_file_t *file, size_t buffer_offset,
			bool close_on_free) noexcept;
	void set_info_close_on_free(KVec<uint32_t> &&cof) noexcept;
	int translate_fds(TranslatedFds &out) noexcept;
	bool looper_need_return_on_free() const noexcept;

private:
	int size_check(size_t off, size_t sz) const noexcept;

	Optional<AllocationInfo> allocation_info_;
	bool free_on_drop_ = false;
};

/*
 * NewAllocation — wraps Allocation while being constructed; if destroyed without
 * calling .success() (or explicitly disarming), cleans up as a failed transaction.
 * Since Allocation itself drops with free_on_drop_=true when armed, NewAllocation
 * simply serves as a semantic wrapper matching allocation.rs.
 */
struct NewAllocation {
	Allocation inner;

	explicit NewAllocation(Allocation &&a) noexcept : inner(move(a)) {}
	Allocation success() noexcept { return move(inner); }
};

class AllocationView {
public:
	Allocation &alloc;
	size_t limit;

	AllocationView(Allocation &a, size_t lim) noexcept : alloc(a), limit(lim) {}

	template <typename T>
	int read(size_t off, T *out) const noexcept
	{
		size_t end = 0;
		if (!checked_add(off, sizeof(T), &end) || end > limit)
			return -MINDER_EINVAL;
		return alloc.read(off, out);
	}

	template <typename T>
	int write(size_t off, const T &val) const noexcept
	{
		size_t end = 0;
		if (!checked_add(off, sizeof(T), &end) || end > limit)
			return -MINDER_EINVAL;
		return alloc.write(off, val);
	}

	int copy_into(UserSliceReader &reader, size_t off, size_t sz) const noexcept
	{
		size_t end = 0;
		if (!checked_add(off, sz, &end) || end > limit)
			return -MINDER_EINVAL;
		return alloc.copy_into(reader, off, sz);
	}

	int transfer_binder_object(size_t off,
				   const struct minder_flat_binder_object &obj,
				   bool strong,
				   NodeRef &&node_ref) const noexcept;

	int cleanup_object(size_t index_offset) const noexcept;
};

struct BinderObject {
	union {
		struct minder_object_header hdr;
		struct minder_flat_binder_object fbo;
		struct minder_fd_object fdo;
		struct minder_buffer_object bbo;
		struct minder_fd_array_object fdao;
	};

	static bool type_to_size(uint32_t type, size_t *out_sz) noexcept
	{
		switch (type) {
		case MINDER_TYPE_WEAK_BINDER:
		case MINDER_TYPE_BINDER:
		case MINDER_TYPE_WEAK_HANDLE:
		case MINDER_TYPE_HANDLE:
			*out_sz = sizeof(struct minder_flat_binder_object);
			return true;
		case MINDER_TYPE_FD:
			*out_sz = sizeof(struct minder_fd_object);
			return true;
		case MINDER_TYPE_PTR:
			*out_sz = sizeof(struct minder_buffer_object);
			return true;
		case MINDER_TYPE_FDA:
			*out_sz = sizeof(struct minder_fd_array_object);
			return true;
		default:
			return false;
		}
	}

	size_t size() const noexcept
	{
		size_t sz = 0;
		(void)type_to_size(hdr.type, &sz);
		return sz;
	}

	static int read_from(UserSliceReader &reader, BinderObject *out) noexcept
	{
		kmemset(out, 0, sizeof(*out));
		UserSliceReader clone = reader.clone_reader();
		size_t read_len = kmin(sizeof(*out), clone.len());
		if (read_len < sizeof(struct minder_object_header))
			return -MINDER_EFAULT;
		int rc = clone.read_raw(out, read_len);
		if (rc != 0)
			return rc;
		size_t obj_sz = 0;
		if (!type_to_size(out->hdr.type, &obj_sz))
			return -MINDER_EINVAL;
		return reader.skip(obj_sz);
	}
};

} /* namespace minder */

#endif /* _MINDER_CORE_ALLOCATION_HPP_ */
