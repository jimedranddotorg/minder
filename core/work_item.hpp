/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - WorkItem Base & Static Dispatch (no vtables)
 *
 * Replaces Rust's `dyn DeliverToRead` / `DTRWrap<T>` with a tagged base class
 * and static switch dispatch, keeping zero RTTI/vtable/IBT overhead.
 */

#ifndef _MINDER_CORE_WORK_ITEM_HPP_
#define _MINDER_CORE_WORK_ITEM_HPP_

#include "containers.hpp"
#include "defs.hpp"
#include "debug.hpp"
#include "stats.hpp"
#include "trace.hpp"

namespace minder {

class Thread;
class BinderReturnWriter;

enum class WorkKind : uint8_t {
	Transaction = 0,
	Node,
	NodeWrapper,
	NodeDeath,
	FreezeMessage,
	DeliverCode,
	ThreadError,
};

struct WorkItem : public RefCounted {
	IntrusiveLink work_links;
	WorkKind kind;
	Atomic<bool> in_work_list{false};

	explicit WorkItem(WorkKind k) noexcept : kind(k) {}
	WorkItem(const WorkItem &) = delete;
	WorkItem &operator=(const WorkItem &) = delete;
};

void work_destroy(WorkItem *item) noexcept;

template <>
inline void kdelete<WorkItem>(WorkItem *ptr) noexcept
{
	if (ptr)
		work_destroy(ptr);
}

/*
 * WorkPtr — RAII handle equivalent to Rust `ListArc<DTRWrap<dyn DeliverToRead>>`.
 * Guarantees a WorkItem can appear in at most one work queue at a time.
 */
class WorkPtr {
public:
	constexpr WorkPtr() noexcept = default;
	WorkPtr(const WorkPtr &) = delete;
	WorkPtr &operator=(const WorkPtr &) = delete;

	WorkPtr(WorkPtr &&other) noexcept : ref_(move(other.ref_)) {}

	WorkPtr &operator=(WorkPtr &&other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		ref_ = move(other.ref_);
		return *this;
	}

	~WorkPtr() noexcept { reset(); }

	static Optional<WorkPtr> try_from(RefPtr<WorkItem> ref) noexcept
	{
		if (!ref)
			return Optional<WorkPtr>();
		bool expected = false;
		if (!ref->in_work_list.compare_exchange_strong(
			    expected, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
			return Optional<WorkPtr>();
		}
		WorkPtr wp;
		wp.ref_ = move(ref);
		return Optional<WorkPtr>(move(wp));
	}

	template <typename T>
	static Optional<WorkPtr> try_from_derived(RefPtr<T> ref) noexcept
	{
		RefPtr<WorkItem> base(move(ref));
		return try_from(move(base));
	}

	void reset() noexcept
	{
		if (ref_) {
			ref_->in_work_list.store(false, __ATOMIC_RELEASE);
			ref_.reset();
		}
	}

	RefPtr<WorkItem> into_ref() noexcept
	{
		RefPtr<WorkItem> out(move(ref_));
		if (out)
			out->in_work_list.store(false, __ATOMIC_RELEASE);
		return out;
	}

	WorkItem *detach_into_list() noexcept { return ref_.detach(); }

	static WorkPtr adopt_from_list(WorkItem *raw) noexcept
	{
		WorkPtr wp;
		wp.ref_ = RefPtr<WorkItem>::adopt(raw);
		return wp;
	}

	WorkItem *get() const noexcept { return ref_.get(); }
	WorkItem *operator->() const noexcept { return ref_.get(); }
	explicit operator bool() const noexcept { return static_cast<bool>(ref_); }

private:
	RefPtr<WorkItem> ref_;
};

/*
 * WorkList — Intrusive queue owning WorkPtr items cleanly.
 */
class WorkList {
public:
	WorkList() noexcept = default;
	WorkList(const WorkList &) = delete;
	WorkList &operator=(const WorkList &) = delete;
	WorkList(WorkList &&other) noexcept : list_(move(other.list_)) {}
	WorkList &operator=(WorkList &&other) noexcept
	{
		if (this != &other) {
			clear();
			list_ = move(other.list_);
		}
		return *this;
	}
	~WorkList() noexcept { clear(); }

	bool empty() const noexcept { return list_.empty(); }

	void push_back(WorkPtr item) noexcept
	{
		if (item)
			list_.push_back(item.detach_into_list());
	}

	void push_front(WorkPtr item) noexcept
	{
		if (item)
			list_.push_front(item.detach_into_list());
	}

	Optional<WorkPtr> pop_front() noexcept
	{
		WorkItem *raw = list_.pop_front();
		if (!raw)
			return Optional<WorkPtr>();
		return Optional<WorkPtr>(WorkPtr::adopt_from_list(raw));
	}

	bool remove(WorkItem *item, Optional<WorkPtr> *out = nullptr) noexcept
	{
		if (!list_.remove(item))
			return false;
		WorkPtr wp = WorkPtr::adopt_from_list(item);
		if (out)
			out->emplace(move(wp));
		return true;
	}

	WorkItem *front() const noexcept { return list_.front(); }
	WorkItem *next_of(WorkItem *cur) const noexcept { return list_.next_of(cur); }

	void clear() noexcept
	{
		while (!empty())
			pop_front();
	}

private:
	IntrusiveList<WorkItem, &WorkItem::work_links> list_;
};

int work_do_work(RefPtr<WorkItem> item, Thread &thread,
		 BinderReturnWriter &writer, bool *out_continue) noexcept;
void work_cancel(RefPtr<WorkItem> item) noexcept;
bool work_should_sync_wakeup(const WorkItem &item) noexcept;
void work_debug_print(const WorkItem &item, void *seq,
		      const char *prefix, const char *tprefix) noexcept;

class BinderReturnWriter {
public:
	BinderReturnWriter(UserSliceWriter writer, Thread *thread) noexcept
		: writer_(writer), thread_(thread) {}

	int write_code(uint32_t code) noexcept;

	template <typename T>
	int write_payload(const T &payload) noexcept
	{
		return writer_.write(payload);
	}

	size_t len() const noexcept { return writer_.len(); }

private:
	UserSliceWriter writer_;
	Thread *thread_;
};

class DeliverCode final : public WorkItem {
public:
	DeliverCode(uint32_t code, int32_t pid) noexcept
		: WorkItem(WorkKind::DeliverCode), code_(code), pid_(pid) {}

	void skip() noexcept { skip_.store(true, __ATOMIC_RELAXED); }

	int do_work(Thread &, BinderReturnWriter &writer, bool *out_continue) noexcept
	{
		if (!skip_.load(__ATOMIC_RELAXED)) {
			int rc = writer.write_code(code_);
			if (rc != 0)
				return rc;
		}
		*out_continue = true;
		return 0;
	}

	void cancel() noexcept
	{
		if (!skip_.load(__ATOMIC_RELAXED)) {
			MINDER_DEBUG_PID(pid_, DBG_DEAD_TRANSACTION,
					 "undelivered TRANSACTION_COMPLETE");
		}
	}

	bool should_sync_wakeup() const noexcept { return false; }

	void debug_print(void *seq, const char *prefix, const char *) const noexcept
	{
		minder_pal_seq_printf(seq, "%s", prefix);
		if (skip_.load(__ATOMIC_RELAXED))
			minder_pal_seq_printf(seq, "(skipped) ");
		if (code_ == MINDER_BR_TRANSACTION_COMPLETE)
			minder_pal_seq_printf(seq, "transaction complete\n");
		else
			minder_pal_seq_printf(seq, "transaction error: %u\n", code_);
	}

private:
	uint32_t code_;
	Atomic<bool> skip_{false};
	int32_t pid_;
};

} /* namespace minder */

#endif /* _MINDER_CORE_WORK_ITEM_HPP_ */
