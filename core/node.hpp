/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Binder Node, NodeRef, Wrapper & Death Notification
 * (reverse-engineered from node.rs and node/wrapper.rs)
 */

#ifndef _MINDER_CORE_NODE_HPP_
#define _MINDER_CORE_NODE_HPP_

#include "work_item.hpp"

namespace minder {

class Process;
struct ProcessInner;
class NodeRefInfo;
class Transaction;
class NodeDeath;
class Node;

struct DeliveryState {
	bool has_pushed_node = false;
	bool has_pushed_wrapper = false;
	bool has_weak_zero2one = false;
	bool has_strong_zero2one = false;

	bool should_normal_push() const noexcept
	{
		return !has_pushed_node && !has_pushed_wrapper;
	}

	void did_normal_push() noexcept { has_pushed_node = true; }

	bool should_push_weak_zero2one() const noexcept
	{
		return !has_weak_zero2one && !has_strong_zero2one;
	}

	bool can_push_weak_zero2one_normally() const noexcept
	{
		return !has_pushed_node;
	}

	void did_push_weak_zero2one() noexcept
	{
		has_pushed_node = true;
		has_weak_zero2one = true;
	}

	bool should_push_strong_zero2one() const noexcept
	{
		return !has_strong_zero2one;
	}

	bool can_push_strong_zero2one_normally() const noexcept
	{
		return !has_pushed_node;
	}

	void did_push_strong_zero2one() noexcept
	{
		has_pushed_node = true;
		has_strong_zero2one = true;
	}

	void did_push_strong_zero2one_wrapper() noexcept
	{
		has_pushed_wrapper = true;
		has_strong_zero2one = true;
	}
};

struct CountState {
	size_t count = 0;
	bool has_count = false;
};

/*
 * NodeWrapper — pre-allocated wrapper for critical strong zero-to-one
 * increments when the Node itself is already queued for a weak or normal push.
 */
class NodeWrapper final : public WorkItem {
public:
	NodeWrapper() noexcept : WorkItem(WorkKind::NodeWrapper) {}
	~NodeWrapper() noexcept;

	void set_node(RefPtr<Node> node) noexcept;

	int do_work(Thread &thread, BinderReturnWriter &writer,
		    bool *out_continue) noexcept;
	void cancel() noexcept;
	bool should_sync_wakeup() const noexcept { return false; }
	void debug_print(void *seq, const char *prefix,
			 const char *tprefix) const noexcept;

private:
	RefPtr<Node> node_;
};

class CritIncrWrapper {
public:
	CritIncrWrapper() noexcept = default;
	CritIncrWrapper(const CritIncrWrapper &) = delete;
	CritIncrWrapper &operator=(const CritIncrWrapper &) = delete;
	CritIncrWrapper(CritIncrWrapper &&other) noexcept
		: wrapper_(move(other.wrapper_)) {}
	CritIncrWrapper &operator=(CritIncrWrapper &&other) noexcept
	{
		if (this != &other)
			wrapper_ = move(other.wrapper_);
		return *this;
	}
	~CritIncrWrapper() noexcept = default;

	static bool create(CritIncrWrapper &out) noexcept
	{
		RefPtr<NodeWrapper> w = RefPtr<NodeWrapper>::make();
		if (!w)
			return false;
		out.wrapper_ = move(w);
		return true;
	}

	Optional<WorkPtr> init(RefPtr<Node> node) noexcept;

private:
	RefPtr<NodeWrapper> wrapper_;
};

/*
 * NodeDeath — death notification registration and delivery work item.
 */
class NodeDeath final : public WorkItem {
public:
	RefPtr<Node> node;
	RefPtr<Process> process;
	uint64_t cookie = 0;

	IntrusiveLink death_links;
	IntrusiveLink delivered_links;
	Atomic<bool> in_delivered_list{false};

	struct Inner {
		bool dead = false;
		bool cleared = false;
		bool notification_done = false;
		bool aborted = false;
	};

	static RefPtr<NodeDeath> create(RefPtr<Node> node,
					RefPtr<Process> proc,
					uint64_t cookie) noexcept;

	~NodeDeath() noexcept;

	bool set_cleared(bool abort) noexcept;
	void set_notification_done(Thread &thread) noexcept;
	void set_dead() noexcept;

	bool try_acquire_delivered_slot() noexcept
	{
		bool expected = false;
		return in_delivered_list.compare_exchange_strong(
			expected, true, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
	}

	void release_delivered_slot() noexcept
	{
		in_delivered_list.store(false, __ATOMIC_RELEASE);
	}

	int do_work(Thread &thread, BinderReturnWriter &writer,
		    bool *out_continue) noexcept;
	void cancel() noexcept;
	bool should_sync_wakeup() const noexcept { return false; }
	void debug_print(void *seq, const char *prefix,
			 const char *tprefix) const noexcept;

private:
	template <typename U, typename... Args>
	friend U *knew_flags(uint32_t, Args &&...) noexcept;
	NodeDeath(RefPtr<Node> n, RefPtr<Process> p, uint64_t c) noexcept;
	SpinLock lock_;
	Inner inner_;
};

class Node final : public WorkItem {
public:
	size_t debug_id = 0;
	uint64_t ptr = 0;
	uint64_t cookie = 0;
	uint32_t flags = 0;
	RefPtr<Process> owner;

	/* Protected by owner->inner */
	CountState strong_state;
	CountState weak_state;
	DeliveryState delivery_state;
	WorkList oneway_todo;
	bool has_oneway_transaction = false;
	IntrusiveList<NodeDeath, &NodeDeath::death_links> death_list;
	KVec<RefPtr<Process>> freeze_list;
	uint8_t active_inc_refs = 0;
	/* Intrusive circular list of NodeRefInfo::node_links (sentinel) */
	IntrusiveLink refs_head;

	static RefPtr<Node> create(uint64_t ptr, uint64_t cookie,
				   uint32_t flags, RefPtr<Process> owner) noexcept;
	~Node() noexcept;

	uint64_t global_id() const noexcept
	{
		return static_cast<uint64_t>(reinterpret_cast<uintptr_t>(this));
	}

	void get_id(uint64_t *out_ptr, uint64_t *out_cookie) const noexcept
	{
		*out_ptr = ptr;
		*out_cookie = cookie;
	}

	bool has_oneway_txn_locked() const noexcept { return has_oneway_transaction; }
	void full_debug_print(void *seq) const noexcept;

	void insert_node_info(NodeRefInfo *info) noexcept;
	void remove_node_info(NodeRefInfo *info) noexcept;

	void add_death_locked(RefPtr<NodeDeath> death) noexcept;
	void remove_death_locked(NodeDeath *death, RefPtr<NodeDeath> *out_ref) noexcept;

	Optional<WorkPtr> inc_ref_done_locked(bool strong,
					      ProcessInner &owner_inner) noexcept;
	Optional<WorkPtr> update_refcount_locked(bool inc, bool strong,
						 size_t count,
						 ProcessInner &owner_inner) noexcept;

	/* Returns 0 (ok), or -MINDER_EAGAIN if CritIncrWrapper is needed */
	int incr_refcount_allow_zero2one(bool strong,
					 ProcessInner &owner_inner,
					 Optional<WorkPtr> *out_work) noexcept;

	Optional<WorkPtr> incr_refcount_allow_zero2one_with_wrapper(
		bool strong,
		CritIncrWrapper &wrapper,
		ProcessInner &owner_inner) noexcept;

	void update_refcount(bool inc, size_t count, bool strong) noexcept;

	void populate_counts(struct minder_node_info_for_ref *out) const noexcept;
	void populate_debug_info(struct minder_node_debug_info *out) const noexcept;
	void force_has_count() noexcept;

	int submit_oneway(WorkPtr txn_work, ProcessInner &owner_inner,
			  Optional<WorkPtr> *out_rejected_work) noexcept;
	void release() noexcept;
	void pending_oneway_finished() noexcept;
	Optional<WorkPtr> take_outdated_transaction(const Transaction &new_txn) noexcept;

	int do_work_locked(BinderReturnWriter &writer,
			   SpinLockGuard &owner_guard,
			   bool *out_continue) noexcept;

	int do_work(Thread &thread, BinderReturnWriter &writer,
		    bool *out_continue) noexcept;
	void cancel() noexcept;
	bool should_sync_wakeup() const noexcept { return false; }
	void debug_print(void *seq, const char *prefix,
			 const char *tprefix) const noexcept;

	/* Freeze listener tracking (protected by owner->inner) */
	bool add_freeze_listener(RefPtr<Process> proc,
				 KVec<RefPtr<Process>> &vec_alloc,
				 size_t *out_resize_target) noexcept;
	KVec<RefPtr<Process>> remove_freeze_listener(const Process *p) noexcept;
	const KVec<RefPtr<Process>> &freeze_listeners_locked() const noexcept
	{
		return freeze_list;
	}

private:
	template <typename U, typename... Args>
	friend U *knew_flags(uint32_t, Args &&...) noexcept;
	Node(uint64_t p, uint64_t c, uint32_t f, RefPtr<Process> own) noexcept;
	int write_node_cmd(BinderReturnWriter &writer, uint32_t code) const noexcept;
};

/*
 * NodeRef — holds strong/weak refcounts to a Node owned by another process.
 */
class NodeRef {
public:
	NodeRef(RefPtr<Node> n, size_t strong, size_t weak) noexcept;
	NodeRef(const NodeRef &) = delete;
	NodeRef &operator=(const NodeRef &) = delete;
	NodeRef(NodeRef &&other) noexcept;
	NodeRef &operator=(NodeRef &&other) noexcept;
	~NodeRef() noexcept;

	Node *node_ptr() const noexcept { return node.get(); }
	const RefPtr<Node> &node_ref() const noexcept { return node; }

	void absorb(NodeRef &&other) noexcept;
	void get_count(size_t *out_strong, size_t *out_weak) const noexcept;
	int clone(bool strong, Optional<NodeRef> &out) const noexcept;
	bool update(bool inc, bool strong) noexcept;

	RefPtr<Node> node;

private:
	size_t strong_node_count_ = 0;
	size_t weak_node_count_ = 0;
	size_t strong_count_ = 0;
	size_t weak_count_ = 0;
};

} /* namespace minder */

#endif /* _MINDER_CORE_NODE_HPP_ */
