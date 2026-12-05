// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Allocation & Object Serialization Implementation
 */

#include "allocation.hpp"
#include "process.hpp"
#include "trace.hpp"

namespace minder {

AllocationInfo::AllocationInfo() noexcept = default;
AllocationInfo::AllocationInfo(AllocationInfo &&) noexcept = default;
AllocationInfo &AllocationInfo::operator=(AllocationInfo &&) noexcept = default;
AllocationInfo::~AllocationInfo() noexcept = default;

Allocation::Allocation() noexcept = default;

Allocation::Allocation(RefPtr<Process> proc, size_t dbg_id, size_t off,
		       size_t sz, size_t user_ptr) noexcept
	: offset(off),
	  size(sz),
	  ptr(user_ptr),
	  process(move(proc)),
	  debug_id(dbg_id),
	  free_on_drop_(true) {}

Allocation::Allocation(Allocation &&other) noexcept
	: offset(other.offset),
	  size(other.size),
	  ptr(other.ptr),
	  process(move(other.process)),
	  debug_id(other.debug_id),
	  allocation_info_(move(other.allocation_info_)),
	  free_on_drop_(other.free_on_drop_)
{
	other.free_on_drop_ = false;
}

Allocation &Allocation::operator=(Allocation &&other) noexcept
{
	if (this == &other)
		return *this;
	if (free_on_drop_) {
		Allocation tmp(move(*this));
		(void)tmp;
	}
	offset = other.offset;
	size = other.size;
	ptr = other.ptr;
	process = move(other.process);
	debug_id = other.debug_id;
	allocation_info_ = move(other.allocation_info_);
	free_on_drop_ = other.free_on_drop_;
	other.free_on_drop_ = false;
	return *this;
}

Allocation::~Allocation() noexcept
{
	if (!free_on_drop_)
		return;
	free_on_drop_ = false;

	if (allocation_info_.has_value()) {
		AllocationInfo info(allocation_info_.take());
		if (info.oneway_node)
			info.oneway_node->pending_oneway_finished();

		info.target_node.reset();

		if (info.has_offsets) {
			AllocationView view(*this, info.offsets_start);
			for (size_t i = info.offsets_start;
			     i < info.offsets_end;
			     i += sizeof(uint64_t)) {
				if (view.cleanup_object(i) != 0) {
					minder_pal_log(MINDER_LOG_WARN,
						       "Error cleaning up object at offset %zu\n",
						       i);
				}
			}
		}

		if (process && process->task.is_current_group_leader()) {
			for (size_t i = 0; i < info.file_list.close_on_free.len(); ++i) {
				(void)minder_pal_deferred_close_fd(
					info.file_list.close_on_free[i]);
			}
		}

		if (info.clear_on_free) {
			int rc = fill_zero();
			if (rc != 0) {
				minder_pal_log(MINDER_LOG_WARN,
					       "Failed to clear data on free: %d\n",
					       rc);
			}
		}
	}

	if (process)
		process->buffer_raw_free(ptr);
}

int Allocation::size_check(size_t off, size_t sz) const noexcept
{
	size_t end = 0;
	if (!checked_add(off, sz, &end) || end > size)
		return -MINDER_EFAULT;
	return 0;
}

int Allocation::copy_into(UserSliceReader &reader, size_t off,
			  size_t sz) const noexcept
{
	int rc = size_check(off, sz);
	if (rc != 0)
		return rc;
	if (sz == 0)
		return 0;
	if (reader.len() < sz)
		return -MINDER_EFAULT;
	rc = minder_pal_page_range_copy_from_user(
		process->pages, offset + off, reader.current_addr(), sz);
	if (rc != 0)
		return rc;
	return reader.skip(sz);
}

int Allocation::read_raw(size_t off, void *dst, size_t sz) const noexcept
{
	int rc = size_check(off, sz);
	if (rc != 0)
		return rc;
	return minder_pal_page_range_read(process->pages, offset + off, dst, sz);
}

int Allocation::write_raw(size_t off, const void *src, size_t sz) const noexcept
{
	int rc = size_check(off, sz);
	if (rc != 0)
		return rc;
	return minder_pal_page_range_write(process->pages, offset + off, src, sz);
}

int Allocation::fill_zero() const noexcept
{
	return minder_pal_page_range_zero(process->pages, offset, size);
}

void Allocation::keep_alive() noexcept
{
	Optional<AllocationInfo> info(move(allocation_info_));
	allocation_info_.reset();
	process->buffer_make_freeable(offset, info);
	free_on_drop_ = false;
}

void Allocation::set_info(AllocationInfo &&info) noexcept
{
	allocation_info_.emplace(move(info));
}

AllocationInfo &Allocation::get_or_init_info() noexcept
{
	if (!allocation_info_.has_value())
		allocation_info_.emplace();
	return allocation_info_.value();
}

void Allocation::set_info_offsets(size_t start, size_t end) noexcept
{
	AllocationInfo &info = get_or_init_info();
	info.has_offsets = true;
	info.offsets_start = start;
	info.offsets_end = end;
}

void Allocation::set_info_oneway_node(RefPtr<Node> oneway) noexcept
{
	get_or_init_info().oneway_node = move(oneway);
}

void Allocation::set_info_clear_on_drop() noexcept
{
	get_or_init_info().clear_on_free = true;
}

void Allocation::set_info_target_node(NodeRef &&target) noexcept
{
	get_or_init_info().target_node.emplace(move(target));
}

RefPtr<Node> Allocation::take_oneway_node() noexcept
{
	if (!allocation_info_.has_value())
		return RefPtr<Node>();
	return move(allocation_info_->oneway_node);
}

int Allocation::info_add_fd_reserve(size_t num_fds) noexcept
{
	if (!get_or_init_info().file_list.files_to_translate.reserve(num_fds))
		return -MINDER_ENOMEM;
	return 0;
}

int Allocation::info_add_fd(minder_pal_file_t *file, size_t buffer_offset,
			    bool close_on_free) noexcept
{
	if (!get_or_init_info().file_list.files_to_translate.push(
		    FileEntry(file, buffer_offset, close_on_free))) {
		minder_pal_fput(file);
		return -MINDER_ENOMEM;
	}
	return 0;
}

void Allocation::set_info_close_on_free(KVec<uint32_t> &&cof) noexcept
{
	get_or_init_info().file_list.close_on_free = move(cof);
}

int Allocation::translate_fds(TranslatedFds &out) noexcept
{
	if (!allocation_info_.has_value())
		return 0;

	KVec<FileEntry> files = move(allocation_info_->file_list.files_to_translate);
	size_t num_cof = 0;
	for (size_t i = 0; i < files.len(); ++i) {
		if (files[i].close_on_free)
			++num_cof;
	}

	if (!out.close_on_free.reserve_exact(num_cof))
		return -MINDER_ENOMEM;
	if (!out.reservations.reserve_exact(files.len()))
		return -MINDER_ENOMEM;

	for (size_t i = 0; i < files.len(); ++i) {
		uint32_t fd = 0;
		int rc = minder_pal_fd_reserve(&fd);
		if (rc != 0)
			return rc;

		rc = write<uint32_t>(files[i].buffer_offset, fd);
		if (rc != 0) {
			minder_pal_fd_cancel(fd);
			return rc;
		}
		trace_transaction_fd_recv(debug_id, fd, files[i].buffer_offset);

		minder_pal_file_t *filp = files[i].file;
		files[i].file = nullptr;
		out.reservations.push_within_capacity(FdReservation(fd, filp));
		if (files[i].close_on_free)
			out.close_on_free.push_within_capacity(fd);
	}

	return 0;
}

bool Allocation::looper_need_return_on_free() const noexcept
{
	if (!allocation_info_.has_value())
		return false;
	return !allocation_info_->file_list.close_on_free.is_empty();
}

int AllocationView::transfer_binder_object(
	size_t off,
	const struct minder_flat_binder_object &obj,
	bool strong,
	NodeRef &&node_ref) const noexcept
{
	struct minder_flat_binder_object newobj{};
	RefPtr<Node> node = node_ref.node;

	if (node->owner.ptr_eq(alloc.process)) {
		uint64_t nptr = 0;
		uint64_t ncookie = 0;
		node->get_id(&nptr, &ncookie);
		newobj.hdr.type = strong ? MINDER_TYPE_BINDER : MINDER_TYPE_WEAK_BINDER;
		newobj.flags = obj.flags;
		newobj.binder = static_cast<minder_uintptr_t>(nptr);
		newobj.cookie = static_cast<minder_uintptr_t>(ncookie);
		int rc = write(off, newobj);
		if (rc != 0)
			return rc;
		node->update_refcount(true, 1, strong);
	} else {
		uint32_t handle = 0;
		int rc = alloc.process->insert_or_update_handle(
			move(node_ref), false, &handle);
		if (rc != 0)
			return rc;
		newobj.hdr.type = strong ? MINDER_TYPE_HANDLE : MINDER_TYPE_WEAK_HANDLE;
		newobj.flags = obj.flags;
		newobj.handle = handle;
		rc = write(off, newobj);
		if (rc != 0) {
			(void)alloc.process->update_ref(handle, false, strong);
			return -MINDER_EINVAL;
		}
	}
	return 0;
}

int AllocationView::cleanup_object(size_t index_offset) const noexcept
{
	uint64_t off64 = 0;
	int rc = alloc.read<uint64_t>(index_offset, &off64);
	if (rc != 0)
		return rc;
	if (off64 > static_cast<uint64_t>(limit))
		return -MINDER_EINVAL;

	size_t off = static_cast<size_t>(off64);
	struct minder_object_header hdr{};
	rc = read<struct minder_object_header>(off, &hdr);
	if (rc != 0)
		return rc;

	switch (hdr.type) {
	case MINDER_TYPE_WEAK_BINDER:
	case MINDER_TYPE_BINDER: {
		struct minder_flat_binder_object obj{};
		rc = read<struct minder_flat_binder_object>(off, &obj);
		if (rc != 0)
			return rc;
		bool strong = (hdr.type == MINDER_TYPE_BINDER);
		alloc.process->update_node(obj.binder, obj.cookie, strong);
		return 0;
	}
	case MINDER_TYPE_WEAK_HANDLE:
	case MINDER_TYPE_HANDLE: {
		struct minder_flat_binder_object obj{};
		rc = read<struct minder_flat_binder_object>(off, &obj);
		if (rc != 0)
			return rc;
		bool strong = (hdr.type == MINDER_TYPE_HANDLE);
		return alloc.process->update_ref(obj.handle, false, strong);
	}
	default:
		return 0;
	}
}

} /* namespace minder */
