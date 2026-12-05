/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Range Allocator (reverse-engineered from range_alloc/)
 */

#ifndef _MINDER_CORE_RANGE_ALLOC_HPP_
#define _MINDER_CORE_RANGE_ALLOC_HPP_

#include "containers.hpp"

namespace minder {

constexpr size_t RANGE_TREE_THRESHOLD = 8;

struct FreedRange {
	size_t start_page_idx = 0;
	size_t end_page_idx = 0;

	static FreedRange interior_pages(size_t offset, size_t size,
					  size_t page_size) noexcept
	{
		return FreedRange{
			div_ceil(offset, page_size),
			(offset + size) / page_size,
		};
	}
};

struct ReservationMeta {
	size_t debug_id = 0;
	bool is_oneway = false;
	int32_t pid = 0;
};

template <typename T>
struct DescriptorState {
	bool is_allocated = false;
	ReservationMeta reservation;
	Optional<T> data;

	static DescriptorState make_reserved(bool is_oneway, size_t debug_id,
					     int32_t pid) noexcept
	{
		DescriptorState s;
		s.is_allocated = false;
		s.reservation = ReservationMeta{debug_id, is_oneway, pid};
		return s;
	}

	int32_t pid() const noexcept { return reservation.pid; }
	bool is_oneway() const noexcept { return reservation.is_oneway; }
	size_t debug_id() const noexcept { return reservation.debug_id; }

	void commit(Optional<T> &in_data) noexcept
	{
		is_allocated = true;
		if (in_data.has_value())
			data.emplace(in_data.take());
		else
			data.reset();
	}

	Optional<T> uncommit_to_reserved() noexcept
	{
		is_allocated = false;
		Optional<T> out;
		if (data.has_value())
			out.emplace(data.take());
		return out;
	}
};

template <typename T>
struct ArrayRange {
	size_t offset = 0;
	size_t size = 0;
	DescriptorState<T> state;

	size_t endpoint() const noexcept { return offset + size; }
};

template <typename T>
struct EmptyArrayAlloc {
	KVec<ArrayRange<T>> ranges;

	static bool create(size_t cap, EmptyArrayAlloc &out) noexcept
	{
		return KVec<ArrayRange<T>>::with_capacity(cap, out.ranges);
	}
};

/* Tree types for TreeRangeAllocator */
struct FreeKey {
	size_t size = 0;
	size_t offset = 0;

	bool operator<(const FreeKey &o) const noexcept
	{
		if (size != o.size)
			return size < o.size;
		return offset < o.offset;
	}
};

struct EmptyVal {};

using FreeNodeRes = RBNodeReservation<FreeKey, EmptyVal>;

template <typename T>
struct TreeDescriptor {
	size_t size = 0;
	size_t offset = 0;
	bool has_state = false;
	DescriptorState<T> state;
	FreeNodeRes free_res;

	TreeDescriptor() noexcept = default;
	TreeDescriptor(size_t off, size_t sz) noexcept
		: size(sz), offset(off), has_state(false) {}

	size_t endpoint() const noexcept { return offset + size; }
};

template <typename T>
struct ReserveNewTreeAlloc {
	RBNodeReservation<size_t, TreeDescriptor<T>> tree_node_res;
	FreeNodeRes free_tree_node_res;
	FreeNodeRes desc_node_res;

	static bool create(ReserveNewTreeAlloc &out) noexcept
	{
		ReserveNewTreeAlloc tmp;
		if (!RBNodeReservation<size_t, TreeDescriptor<T>>::create(tmp.tree_node_res))
			return false;
		if (!FreeNodeRes::create(tmp.free_tree_node_res))
			return false;
		if (!FreeNodeRes::create(tmp.desc_node_res))
			return false;
		out = move(tmp);
		return true;
	}
};

template <typename T>
struct FromArrayAllocs {
	KVec<RBNodeReservation<size_t, TreeDescriptor<T>>> tree;
	KVec<FreeNodeRes> free_tree;

	static bool create(size_t len, FromArrayAllocs &out) noexcept
	{
		size_t num_desc = 2 * len + 1;
		FromArrayAllocs tmp;
		if (!tmp.tree.reserve_exact(num_desc) ||
		    !tmp.free_tree.reserve_exact(num_desc))
			return false;
		for (size_t i = 0; i < num_desc; ++i) {
			RBNodeReservation<size_t, TreeDescriptor<T>> tr;
			if (!RBNodeReservation<size_t, TreeDescriptor<T>>::create(tr))
				return false;
			if (!tmp.tree.push_within_capacity(move(tr)))
				return false;

			FreeNodeRes fr;
			if (!FreeNodeRes::create(fr))
				return false;
			if (!tmp.free_tree.push_within_capacity(move(fr)))
				return false;
		}
		out = move(tmp);
		return true;
	}
};

template <typename T>
class ArrayRangeAllocator {
public:
	ArrayRangeAllocator() noexcept = default;
	ArrayRangeAllocator(size_t total_size, EmptyArrayAlloc<T> &&alloc) noexcept
		: ranges_(move(alloc.ranges)),
		  size_(total_size),
		  free_oneway_space_(total_size / 2) {}

	size_t free_oneway_space() const noexcept { return free_oneway_space_; }
	size_t count_buffers() const noexcept { return ranges_.len(); }
	size_t total_size() const noexcept { return size_; }
	bool is_full() const noexcept { return ranges_.len() == ranges_.capacity(); }
	KVec<ArrayRange<T>> &ranges() noexcept { return ranges_; }

	void debug_print(void *seq) const noexcept
	{
		for (size_t i = 0; i < ranges_.len(); ++i) {
			const auto &r = ranges_[i];
			minder_pal_seq_printf(
				seq,
				"  buffer %d: %zu size %zu pid %d oneway %d %s\n",
				0, r.offset, r.size, r.state.pid(),
				r.state.is_oneway() ? 1 : 0,
				r.state.is_allocated ? "allocated" : "reserved");
		}
	}

	int reserve_new(size_t debug_id, size_t size, bool is_oneway, int32_t pid,
			size_t *out_offset, bool *out_spam) noexcept
	{
		size_t new_oneway = free_oneway_space_;
		if (is_oneway) {
			if (free_oneway_space_ < size)
				return -MINDER_ENOSPC;
			new_oneway = free_oneway_space_ - size;
		}

		size_t ins_idx = 0;
		size_t ins_off = 0;
		if (!find_empty_range(size, &ins_idx, &ins_off))
			return -MINDER_ENOSPC;

		free_oneway_space_ = new_oneway;

		ArrayRange<T> nr;
		nr.offset = ins_off;
		nr.size = size;
		nr.state = DescriptorState<T>::make_reserved(is_oneway, debug_id, pid);
		ranges_.insert_within_capacity(ins_idx, move(nr));

		*out_offset = ins_off;
		*out_spam = is_oneway && (new_oneway < size_ / 10) &&
			    low_oneway_space(pid);
		return 0;
	}

	int reservation_abort(size_t offset, size_t page_size,
			      FreedRange *out_freed) noexcept
	{
		size_t idx = ranges_.len();
		for (size_t i = 0; i < ranges_.len(); ++i) {
			if (ranges_[i].offset == offset) {
				idx = i;
				break;
			}
		}
		if (idx == ranges_.len())
			return -MINDER_EINVAL;

		auto &r = ranges_[idx];
		if (r.state.is_allocated)
			return -MINDER_EPERM;

		size_t size = r.size;
		size_t end = r.endpoint();
		if (r.state.is_oneway())
			free_oneway_space_ += size;

		FreedRange freed = FreedRange::interior_pages(offset, size, page_size);
		size_t page_mask = ~(page_size - 1);
		if (offset % page_size != 0) {
			if (idx == 0 || ranges_[idx - 1].endpoint() <= (offset & page_mask))
				freed.start_page_idx -= 1;
		}
		if (end % page_size != 0) {
			size_t page_after = (end & page_mask) + page_size;
			if (idx + 1 == ranges_.len() || page_after <= ranges_[idx + 1].offset)
				freed.end_page_idx += 1;
		}

		ranges_.remove(idx);
		*out_freed = freed;
		return 0;
	}

	int reservation_commit(size_t offset, Optional<T> &data) noexcept
	{
		for (size_t i = 0; i < ranges_.len(); ++i) {
			if (ranges_[i].offset == offset) {
				if (ranges_[i].state.is_allocated)
					return -MINDER_ENOENT;
				ranges_[i].state.commit(data);
				return 0;
			}
		}
		return -MINDER_ENOENT;
	}

	int reserve_existing(size_t offset, size_t *out_size,
			     size_t *out_debug_id, Optional<T> &out_data) noexcept
	{
		for (size_t i = 0; i < ranges_.len(); ++i) {
			if (ranges_[i].offset == offset) {
				if (!ranges_[i].state.is_allocated)
					return -MINDER_ENOENT;
				*out_size = ranges_[i].size;
				*out_debug_id = ranges_[i].state.debug_id();
				out_data = ranges_[i].state.uncommit_to_reserved();
				return 0;
			}
		}
		return -MINDER_ENOENT;
	}

	template <typename Cb>
	void take_for_each(Cb &&cb) noexcept
	{
		for (size_t i = 0; i < ranges_.len(); ++i) {
			if (ranges_[i].state.is_allocated) {
				Optional<T> d;
				if (ranges_[i].state.data.has_value())
					d.emplace(ranges_[i].state.data.take());
				cb(ranges_[i].offset, ranges_[i].size,
				   ranges_[i].state.debug_id(), move(d));
			}
		}
	}

private:
	bool find_empty_range(size_t size, size_t *out_idx,
			      size_t *out_off) const noexcept
	{
		size_t after_last =
			ranges_.empty() ? 0 : ranges_[ranges_.len() - 1].endpoint();
		if (size <= size_ - after_last) {
			*out_idx = ranges_.len();
			*out_off = after_last;
			return true;
		}
		size_t end_of_prev = 0;
		for (size_t i = 0; i < ranges_.len(); ++i) {
			if (size <= ranges_[i].offset - end_of_prev) {
				*out_idx = i;
				*out_off = end_of_prev;
				return true;
			}
			end_of_prev = ranges_[i].endpoint();
		}
		return false;
	}

	bool low_oneway_space(int32_t calling_pid) const noexcept
	{
		size_t total_alloc_size = 0;
		size_t num_buffers = 0;
		for (size_t i = 0; i < ranges_.len(); ++i) {
			const auto &r = ranges_[i];
			if (r.state.is_oneway() && r.state.pid() == calling_pid) {
				total_alloc_size += r.size;
				++num_buffers;
			}
		}
		return num_buffers > 50 || total_alloc_size > size_ / 4;
	}

	KVec<ArrayRange<T>> ranges_;
	size_t size_ = 0;
	size_t free_oneway_space_ = 0;
};

template <typename T>
class TreeRangeAllocator {
public:
	TreeRangeAllocator() noexcept = default;

	static TreeRangeAllocator from_array(size_t total_size,
					       KVec<ArrayRange<T>> &ranges,
					       FromArrayAllocs<T> &alloc) noexcept
	{
		TreeRangeAllocator tr;
		tr.size_ = total_size;
		tr.free_oneway_space_ = total_size / 2;

		size_t free_offset = 0;
		for (size_t i = 0; i < ranges.len(); ++i) {
			auto &range = ranges[i];
			size_t free_size = range.offset - free_offset;
			if (free_size > 0) {
				auto fn = alloc.free_tree.pop();
				tr.free_tree_.insert_with(
					fn, FreeKey{free_size, free_offset}, EmptyVal{});
				auto tn = alloc.tree.pop();
				tr.tree_.insert_with(
					tn, free_offset,
					TreeDescriptor<T>(free_offset, free_size));
			}
			free_offset = range.endpoint();

			if (range.state.is_oneway()) {
				tr.free_oneway_space_ =
					(tr.free_oneway_space_ >= range.size)
						? (tr.free_oneway_space_ - range.size)
						: 0;
			}

			auto fr = alloc.free_tree.pop();
			auto tn = alloc.tree.pop();
			TreeDescriptor<T> desc(range.offset, range.size);
			desc.has_state = true;
			desc.state = move(range.state);
			desc.free_res = move(fr);
			tr.tree_.insert_with(tn, range.offset, move(desc));
		}
		ranges.clear();

		if (free_offset < total_size) {
			size_t free_size = total_size - free_offset;
			auto fn = alloc.free_tree.pop();
			tr.free_tree_.insert_with(
				fn, FreeKey{free_size, free_offset}, EmptyVal{});
			auto tn = alloc.tree.pop();
			tr.tree_.insert_with(
				tn, free_offset,
				TreeDescriptor<T>(free_offset, free_size));
		}

		return tr;
	}

	bool is_empty() const noexcept
	{
		auto *first = tree_.front_node();
		if (!first)
			return true;
		if (RBTree<size_t, TreeDescriptor<T>>::next_node(first) != nullptr)
			return false;
		return !first->val().has_state;
	}

	size_t total_size() const noexcept { return size_; }
	size_t free_oneway_space() const noexcept { return free_oneway_space_; }

	size_t count_buffers() const noexcept
	{
		size_t count = 0;
		for (auto *n = tree_.front_node(); n; n = decltype(tree_)::next_node(n)) {
			if (n->val().has_state)
				++count;
		}
		return count;
	}

	void debug_print(void *seq) const noexcept
	{
		for (auto *n = tree_.front_node(); n; n = decltype(tree_)::next_node(n)) {
			const auto &desc = n->val();
			if (!desc.has_state)
				continue;
			minder_pal_seq_printf(
				seq, "  buffer: %zu size %zu pid %d",
				desc.offset, desc.size, desc.state.pid());
			if (desc.state.is_oneway())
				minder_pal_seq_printf(seq, " oneway");
			minder_pal_seq_printf(
				seq, "%s\n",
				desc.state.is_allocated ? " allocated" : " reserved");
		}
	}

	int reserve_new(size_t debug_id, size_t size, bool is_oneway, int32_t pid,
			ReserveNewTreeAlloc<T> &&alloc,
			size_t *out_offset, bool *out_spam) noexcept
	{
		size_t new_oneway = free_oneway_space_;
		if (is_oneway) {
			if (free_oneway_space_ < size)
				return -MINDER_ENOSPC;
			new_oneway = free_oneway_space_ - size;
		}

		auto *free_node = free_tree_.lower_bound_node(FreeKey{size, 0});
		if (!free_node)
			return -MINDER_ENOSPC;

		size_t found_off = free_node->key().offset;
		auto *desc_node = tree_.find_node(found_off);
		if (!desc_node)
			return -MINDER_EINVAL;

		auto &desc = desc_node->val();
		size_t found_size = desc.size;

		desc.has_state = true;
		desc.state = DescriptorState<T>::make_reserved(is_oneway, debug_id, pid);
		desc.free_res = move(alloc.desc_node_res);
		desc.size = size;

		free_oneway_space_ = new_oneway;
		free_tree_.remove(FreeKey{found_size, found_off});

		if (found_size != size) {
			size_t rem_off = found_off + size;
			size_t rem_size = found_size - size;
			tree_.insert_with(alloc.tree_node_res, rem_off,
					  TreeDescriptor<T>(rem_off, rem_size));
			free_tree_.insert_with(alloc.free_tree_node_res,
					       FreeKey{rem_size, rem_off}, EmptyVal{});
		}

		*out_offset = found_off;
		*out_spam = is_oneway && (new_oneway < size_ / 10) &&
			    low_oneway_space(pid);
		return 0;
	}

	int reservation_abort(size_t offset, size_t page_size,
			      FreedRange *out_freed) noexcept
	{
		auto *node = tree_.find_node(offset);
		if (!node)
			return -MINDER_EINVAL;

		auto &desc = node->val();
		if (!desc.has_state)
			return -MINDER_EINVAL;
		if (desc.state.is_allocated)
			return -MINDER_EPERM;

		bool is_oneway = desc.state.is_oneway();
		size_t size = desc.size;
		size_t off = desc.offset;
		FreeNodeRes free_node_res = move(desc.free_res);

		desc.has_state = false;
		desc.state.data.reset();

		if (is_oneway)
			free_oneway_space_ += size;

		FreedRange freed = FreedRange::interior_pages(off, size, page_size);
		size_t end = off + size;
		size_t add_next_needed =
			(end % page_size == 0) ? static_cast<size_t>(-1)
					       : (page_size - (end % page_size));
		size_t add_prev_needed =
			(off % page_size == 0) ? static_cast<size_t>(-1)
					       : (off % page_size);

		auto *next = decltype(tree_)::next_node(node);
		if (next && !next->val().has_state) {
			if (next->val().size >= add_next_needed)
				freed.end_page_idx += 1;
			free_tree_.remove(FreeKey{next->val().size, next->val().offset});
			size += next->val().size;
			desc.size = size;
			tree_.remove_node(next);
		}

		auto *prev = decltype(tree_)::prev_node(node);
		if (prev && !prev->val().has_state) {
			if (prev->val().size >= add_prev_needed)
				freed.start_page_idx -= 1;
			free_tree_.remove(FreeKey{prev->val().size, prev->val().offset});
			off = prev->val().offset;
			size += prev->val().size;
			prev->val().size = size;
			tree_.remove_node(node);
		}

		free_tree_.insert_with(free_node_res, FreeKey{size, off}, EmptyVal{});
		*out_freed = freed;
		return 0;
	}

	int reservation_commit(size_t offset, Optional<T> &data) noexcept
	{
		auto *node = tree_.find_node(offset);
		if (!node)
			return -MINDER_ENOENT;
		auto &desc = node->val();
		if (!desc.has_state || desc.state.is_allocated)
			return -MINDER_ENOENT;
		desc.state.commit(data);
		return 0;
	}

	int reserve_existing(size_t offset, size_t *out_size,
			     size_t *out_debug_id, Optional<T> &out_data) noexcept
	{
		auto *node = tree_.find_node(offset);
		if (!node)
			return -MINDER_ENOENT;
		auto &desc = node->val();
		if (!desc.has_state || !desc.state.is_allocated)
			return -MINDER_ENOENT;
		*out_size = desc.size;
		*out_debug_id = desc.state.debug_id();
		out_data = desc.state.uncommit_to_reserved();
		return 0;
	}

	template <typename Cb>
	void take_for_each(Cb &&cb) noexcept
	{
		for (auto *n = tree_.front_node(); n; n = decltype(tree_)::next_node(n)) {
			auto &desc = n->val();
			if (desc.has_state && desc.state.is_allocated) {
				Optional<T> d;
				if (desc.state.data.has_value())
					d.emplace(desc.state.data.take());
				cb(desc.offset, desc.size, desc.state.debug_id(), move(d));
			}
		}
	}

private:
	bool low_oneway_space(int32_t calling_pid) const noexcept
	{
		size_t total_alloc_size = 0;
		size_t num_buffers = 0;
		for (auto *n = tree_.front_node(); n; n = decltype(tree_)::next_node(n)) {
			const auto &desc = n->val();
			if (desc.has_state && desc.state.is_oneway() &&
			    desc.state.pid() == calling_pid) {
				total_alloc_size += desc.size;
				++num_buffers;
			}
		}
		return num_buffers > 50 || total_alloc_size > size_ / 4;
	}

	RBTree<size_t, TreeDescriptor<T>> tree_;
	RBTree<FreeKey, EmptyVal> free_tree_;
	size_t size_ = 0;
	size_t free_oneway_space_ = 0;
};

template <typename T>
struct ReserveNewArgs {
	size_t size = 0;
	bool is_oneway = false;
	size_t debug_id = 0;
	int32_t pid = 0;
	Optional<EmptyArrayAlloc<T>> empty_array_alloc;
	Optional<FromArrayAllocs<T>> new_tree_alloc;
	Optional<ReserveNewTreeAlloc<T>> tree_alloc;
};

template <typename T>
struct ReserveNewOutcome {
	enum Kind { Success, NeedAlloc, Error } kind = Error;
	int err = 0;
	size_t offset = 0;
	bool oneway_spam_detected = false;
	bool need_empty_array_alloc = false;
	bool need_new_tree_alloc = false;
	bool need_tree_alloc = false;

	bool make_alloc(ReserveNewArgs<T> &args) const noexcept
	{
		if (need_empty_array_alloc && !args.empty_array_alloc.has_value()) {
			EmptyArrayAlloc<T> ea;
			if (!EmptyArrayAlloc<T>::create(RANGE_TREE_THRESHOLD, ea))
				return false;
			args.empty_array_alloc.emplace(move(ea));
		}
		if (need_new_tree_alloc && !args.new_tree_alloc.has_value()) {
			FromArrayAllocs<T> fa;
			if (!FromArrayAllocs<T>::create(RANGE_TREE_THRESHOLD, fa))
				return false;
			args.new_tree_alloc.emplace(move(fa));
		}
		if (need_tree_alloc && !args.tree_alloc.has_value()) {
			ReserveNewTreeAlloc<T> ta;
			if (!ReserveNewTreeAlloc<T>::create(ta))
				return false;
			args.tree_alloc.emplace(move(ta));
		}
		return true;
	}
};

template <typename T>
class RangeAllocator {
public:
	enum Mode { Empty, Array, Tree };

	explicit RangeAllocator(size_t size) noexcept
		: mode_(Empty), empty_size_(size) {}

	size_t free_oneway_space() const noexcept
	{
		switch (mode_) {
		case Empty:
			return empty_size_ / 2;
		case Array:
			return array_.free_oneway_space();
		case Tree:
			return tree_.free_oneway_space();
		}
		return 0;
	}

	size_t count_buffers() const noexcept
	{
		switch (mode_) {
		case Empty:
			return 0;
		case Array:
			return array_.count_buffers();
		case Tree:
			return tree_.count_buffers();
		}
		return 0;
	}

	void debug_print(void *seq) const noexcept
	{
		switch (mode_) {
		case Empty:
			break;
		case Array:
			array_.debug_print(seq);
			break;
		case Tree:
			tree_.debug_print(seq);
			break;
		}
	}

	ReserveNewOutcome<T> reserve_new(ReserveNewArgs<T> &args) noexcept
	{
		ReserveNewOutcome<T> res;
		if (mode_ == Empty) {
			if (!args.empty_array_alloc.has_value()) {
				res.kind = ReserveNewOutcome<T>::NeedAlloc;
				res.need_empty_array_alloc = true;
				return res;
			}
			array_ = ArrayRangeAllocator<T>(
				empty_size_, args.empty_array_alloc.take());
			mode_ = Array;
			return reserve_new(args);
		}
		if (mode_ == Array) {
			if (array_.is_full()) {
				if (!args.new_tree_alloc.has_value()) {
					res.kind = ReserveNewOutcome<T>::NeedAlloc;
					res.need_new_tree_alloc = true;
					res.need_tree_alloc = true;
					return res;
				}
				FromArrayAllocs<T> &fa = args.new_tree_alloc.value();
				tree_ = TreeRangeAllocator<T>::from_array(
					array_.total_size(), array_.ranges(), fa);
				array_ = ArrayRangeAllocator<T>();
				mode_ = Tree;
				return reserve_new(args);
			}
			int rc = array_.reserve_new(
				args.debug_id, args.size, args.is_oneway, args.pid,
				&res.offset, &res.oneway_spam_detected);
			if (rc != 0) {
				res.kind = ReserveNewOutcome<T>::Error;
				res.err = rc;
			} else {
				res.kind = ReserveNewOutcome<T>::Success;
			}
			return res;
		}

		/* Tree mode */
		if (!args.tree_alloc.has_value()) {
			res.kind = ReserveNewOutcome<T>::NeedAlloc;
			res.need_tree_alloc = true;
			return res;
		}
		int rc = tree_.reserve_new(
			args.debug_id, args.size, args.is_oneway, args.pid,
			args.tree_alloc.take(), &res.offset, &res.oneway_spam_detected);
		if (rc != 0) {
			res.kind = ReserveNewOutcome<T>::Error;
			res.err = rc;
		} else {
			res.kind = ReserveNewOutcome<T>::Success;
		}
		return res;
	}

	int reservation_abort(size_t offset, size_t page_size,
			      FreedRange *out_freed) noexcept
	{
		switch (mode_) {
		case Empty:
			return -MINDER_EINVAL;
		case Array:
			return array_.reservation_abort(offset, page_size, out_freed);
		case Tree: {
			int rc = tree_.reservation_abort(offset, page_size, out_freed);
			if (rc == 0 && tree_.is_empty()) {
				size_t tot = tree_.total_size();
				tree_ = TreeRangeAllocator<T>();
				empty_size_ = tot;
				mode_ = Empty;
			}
			return rc;
		}
		}
		return -MINDER_EINVAL;
	}

	int reservation_commit(size_t offset, Optional<T> &data) noexcept
	{
		switch (mode_) {
		case Empty:
			return -MINDER_EINVAL;
		case Array:
			return array_.reservation_commit(offset, data);
		case Tree:
			return tree_.reservation_commit(offset, data);
		}
		return -MINDER_EINVAL;
	}

	int reserve_existing(size_t offset, size_t *out_size,
			     size_t *out_debug_id, Optional<T> &out_data) noexcept
	{
		switch (mode_) {
		case Empty:
			return -MINDER_EINVAL;
		case Array:
			return array_.reserve_existing(offset, out_size, out_debug_id, out_data);
		case Tree:
			return tree_.reserve_existing(offset, out_size, out_debug_id, out_data);
		}
		return -MINDER_EINVAL;
	}

	template <typename Cb>
	void take_for_each(Cb &&cb) noexcept
	{
		switch (mode_) {
		case Empty:
			break;
		case Array:
			array_.take_for_each(forward<Cb>(cb));
			break;
		case Tree:
			tree_.take_for_each(forward<Cb>(cb));
			break;
		}
	}

private:
	Mode mode_;
	size_t empty_size_ = 0;
	ArrayRangeAllocator<T> array_;
	TreeRangeAllocator<T> tree_;
};

} /* namespace minder */

#endif /* _MINDER_CORE_RANGE_ALLOC_HPP_ */
