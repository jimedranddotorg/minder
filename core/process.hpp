/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Process (reverse-engineered from process.rs)
 */

#ifndef _MINDER_CORE_PROCESS_HPP_
#define _MINDER_CORE_PROCESS_HPP_

#include "allocation.hpp"
#include "context.hpp"
#include "error.hpp"
#include "freeze.hpp"
#include "node.hpp"
#include "range_alloc.hpp"
#include "stats.hpp"

namespace minder {

class Thread;

enum class IsFrozen : uint8_t {
	No = 0,
	InProgress = 1,
	Yes = 2,
};

inline bool frozen_rejects_txns(IsFrozen f) noexcept
{
	return f == IsFrozen::Yes || f == IsFrozen::InProgress;
}

inline bool frozen_is_fully_frozen(IsFrozen f) noexcept
{
	return f == IsFrozen::Yes;
}

enum DeferWorkFlag : uint8_t {
	DEFER_NONE = 0,
	DEFER_FLUSH = (1U << 0),
	DEFER_RELEASE = (1U << 1),
};

struct Mapping {
	uint64_t address = 0;
	RangeAllocator<AllocationInfo> alloc;

	Mapping(uint64_t addr, size_t size) noexcept
		: address(addr), alloc(size) {}
};

class NodeRefInfo final : public RefCounted {
public:
	size_t debug_id = 0;
	Optional<NodeRef> node_ref;
	RefPtr<NodeDeath> death;
	Optional<FreezeCookie> freeze;
	IntrusiveLink node_links;
	uint32_t handle = 0;
	RefPtr<Process> process;

	static RefPtr<NodeRefInfo> prealloc(RefPtr<Process> proc) noexcept;
	~NodeRefInfo() noexcept;

private:
	template <typename U, typename... Args>
	friend U *knew_flags(uint32_t, Args &&...) noexcept;
	explicit NodeRefInfo(RefPtr<Process> proc) noexcept;
};

struct ProcessNodeRefs {
	RBTree<uint32_t, RefPtr<NodeRefInfo>> by_handle;
	IdPool handle_is_present;
	RBTree<uint64_t, uint32_t> by_node;
	RBTree<FreezeCookie, FreezeListener> freeze_listeners;

	ProcessNodeRefs() noexcept = default;
	~ProcessNodeRefs() noexcept;
};

enum class PushWorkResultKind : uint8_t {
	Ok = 0,
	OkNotifyPoll,
	FailedDead,
};

struct PushWorkResult {
	PushWorkResultKind kind = PushWorkResultKind::Ok;
	Optional<WorkPtr> rejected;
};

struct ProcessInner {
	bool is_manager = false;
	bool is_dead = false;
	RBTree<int32_t, RefPtr<Thread>> threads;
	IntrusiveLink ready_threads_head;
	RBTree<uint64_t, RefPtr<Node>> nodes;
	Optional<Mapping> mapping;
	WorkList work;
	IntrusiveList<NodeDeath, &NodeDeath::delivered_links> delivered_deaths;

	uint32_t requested_thread_count = 0;
	uint32_t max_threads = 0;
	uint32_t started_thread_count = 0;
	uint8_t defer_work = 0;
	uint32_t outstanding_txns = 0;
	IsFrozen is_frozen = IsFrozen::No;
	bool sync_recv = false;
	bool async_recv = false;
	void *proc_log_handle = nullptr;
	bool oneway_spam_detection_enabled = false;

	ProcessInner() noexcept;
	~ProcessInner() noexcept;

	void push_ready_thread_locked(RefPtr<Thread> thread) noexcept;
	RefPtr<Thread> remove_ready_thread_locked(Thread *thread) noexcept;
	RefPtr<Thread> pop_ready_thread_locked() noexcept;
	bool ready_threads_empty() const noexcept;

	PushWorkResult push_work(Process &proc, WorkPtr work) noexcept;
	void remove_node(uint64_t ptr) noexcept;

	void update_node_refcount(const RefPtr<Node> &node,
				  bool inc, bool strong, size_t count,
				  Thread *othread,
				  Process &fallback_proc) noexcept;

	NodeRef new_node_ref(RefPtr<Node> node, bool strong,
			     Thread *thread, Process &fallback_proc) noexcept;

	int new_node_ref_with_thread(RefPtr<Node> node, bool strong,
				     Thread &thread,
				     Optional<CritIncrWrapper> &wrapper,
				     Optional<NodeRef> &out) noexcept;

	int get_existing_node(uint64_t ptr, uint64_t cookie,
			      RefPtr<Node> &out) const noexcept;

	bool register_thread() noexcept;

	RefPtr<NodeDeath> pull_delivered_death(uint64_t cookie) noexcept;
	void death_delivered(RefPtr<NodeDeath> death) noexcept;
	void add_outstanding_txn() noexcept { ++outstanding_txns; }
	bool txns_pending_locked() const noexcept;
};

class Process final : public RefCounted {
public:
	RefPtr<Context> ctx;
	TaskHandle task;
	CredHandle cred;
	SpinLock inner_lock;
	ProcessInner inner;
	minder_pal_page_range_t *pages = nullptr;
	CondVar freeze_wait;
	SpinLock node_refs_lock;
	ProcessNodeRefs node_refs;
	minder_pal_poll_t *poll_wait = nullptr;
	minder_pal_work_t *defer_work_obj = nullptr;
	BinderStats stats;

	static int open(RefPtr<Context> ctx, void *os_file, void *os_inode,
			RefPtr<Process> &out) noexcept;
	~Process() noexcept;

	int32_t pid_in_current_ns() const noexcept
	{
		return task.tgid_in_current_ns();
	}

	int debug_print_stats(void *seq) noexcept;
	int debug_print(void *seq, bool print_all) noexcept;

	Optional<WorkPtr> get_work() noexcept;
	bool get_work_or_register(const RefPtr<Thread> &thread,
				  Optional<WorkPtr> *out_work) noexcept;
	void unregister_ready_thread(Thread *thread) noexcept;

	int get_current_thread(RefPtr<Thread> &out) noexcept;
	int push_work(WorkPtr work, BinderError *out_err) noexcept;

	int set_as_manager(const struct minder_flat_binder_object *info,
			   Thread &thread) noexcept;
	int get_node(uint64_t ptr, uint64_t cookie, uint32_t flags,
		     bool strong, Thread &thread,
		     Optional<NodeRef> &out) noexcept;
	int insert_or_update_handle(NodeRef &&node_ref, bool is_manager,
				    uint32_t *out_handle) noexcept;
	int get_transaction_node(uint32_t handle, Optional<NodeRef> &out,
				 BinderError *out_err) noexcept;
	int get_node_from_handle(uint32_t handle, bool strong,
				 Optional<NodeRef> &out) noexcept;
	void remove_from_delivered_deaths(NodeDeath *death) noexcept;
	int update_ref(uint32_t handle, bool inc, bool strong) noexcept;
	void update_node(uint64_t ptr, uint64_t cookie, bool strong) noexcept;
	int inc_ref_done(UserSliceReader &reader, bool strong) noexcept;

	int buffer_alloc(size_t debug_id, size_t size,
			 struct TransactionInfo &info,
			 Optional<NewAllocation> &out,
			 BinderError *out_err) noexcept;
	Optional<Allocation> buffer_get(size_t ptr) noexcept;
	void buffer_raw_free(size_t ptr) noexcept;
	void buffer_make_freeable(size_t offset,
				  Optional<AllocationInfo> &data) noexcept;

	bool register_thread() noexcept;
	void remove_thread(const RefPtr<Thread> &thread) noexcept;
	void set_max_threads(uint32_t max) noexcept;
	void set_oneway_spam_detection_enabled(uint32_t enabled) noexcept;
	bool is_oneway_spam_detection_enabled() noexcept;
	bool needs_thread() noexcept;

	int request_death(UserSliceReader &reader, Thread &thread) noexcept;
	int clear_death(UserSliceReader &reader, Thread &thread) noexcept;
	void dead_binder_done(uint64_t cookie, Thread &thread) noexcept;

	/* Freeze notification methods (implemented in freeze.cpp) */
	int request_freeze_notif(UserSliceReader &reader) noexcept;
	int freeze_notif_done(UserSliceReader &reader) noexcept;
	int clear_freeze_notif(UserSliceReader &reader) noexcept;
	Optional<FreezeCookie> get_freeze_cookie(const RefPtr<Node> &node) noexcept;
	int prepare_freeze_messages(FreezeMessages &out) noexcept;
	int ioctl_freeze_self(const struct minder_freeze_info &info) noexcept;
	void drop_outstanding_txn() noexcept;

	void notify_poll(bool sync) noexcept;

	/* File-op equivalents */
	void on_release() noexcept;
	int on_flush() noexcept;
	int on_ioctl(void *os_file, enum minder_ioctl_op op, uint32_t raw_cmd,
		     void *karg, size_t karg_size, uint64_t raw_arg) noexcept;
	int on_mmap(void *os_vma) noexcept;
	uint32_t on_poll(void *os_file, void *os_poll_table) noexcept;

private:
	template <typename U, typename... Args>
	friend U *knew_flags(uint32_t, Args &&...) noexcept;
	Process(RefPtr<Context> c, TaskHandle t, CredHandle cr) noexcept;
	int init_resources() noexcept;

	int get_node_inner(uint64_t ptr, uint64_t cookie, uint32_t flags,
			   bool strong, Thread &thread,
			   Optional<CritIncrWrapper> &wrapper,
			   Optional<NodeRef> &out) noexcept;

	int create_mapping(void *os_vma) noexcept;
	int get_node_debug_info(struct minder_node_debug_info *info) noexcept;
	int get_node_info_for_ref(struct minder_node_info_for_ref *info) noexcept;

	static void deferred_work_cb(void *ctx) noexcept;
	void deferred_flush() noexcept;
	void deferred_release() noexcept;
};

int get_frozen_status(struct minder_frozen_status_info *info) noexcept;
int ioctl_freeze_all(const struct minder_freeze_info &info) noexcept;

} /* namespace minder */

#endif /* _MINDER_CORE_PROCESS_HPP_ */
