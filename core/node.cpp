// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Node, NodeRef, NodeWrapper & NodeDeath Implementation
 */

#include "node.hpp"
#include "process.hpp"
#include "thread.hpp"
#include "transaction.hpp"

namespace minder {

namespace {

inline NodeRefInfo *node_ref_info_from_link(IntrusiveLink *lnk) noexcept
{
	const uintptr_t off = reinterpret_cast<uintptr_t>(
		&(reinterpret_cast<NodeRefInfo *>(0)->node_links));
	return reinterpret_cast<NodeRefInfo *>(
		reinterpret_cast<uintptr_t>(lnk) - off);
}

inline void raw_list_push_front(IntrusiveLink *head, IntrusiveLink *lnk) noexcept
{
	lnk->next = head->next;
	lnk->prev = head;
	head->next->prev = lnk;
	head->next = lnk;
}

inline void raw_list_unlink(IntrusiveLink *lnk) noexcept
{
	if (!lnk->prev || !lnk->next)
		return;
	lnk->prev->next = lnk->next;
	lnk->next->prev = lnk->prev;
	lnk->prev = nullptr;
	lnk->next = nullptr;
}

} /* namespace */

/* -------------------------------------------------------------------------
 * NodeWrapper & CritIncrWrapper
 * ------------------------------------------------------------------------- */
NodeWrapper::~NodeWrapper() noexcept = default;

void NodeWrapper::set_node(RefPtr<Node> node) noexcept
{
	node_ = move(node);
}

int NodeWrapper::do_work(Thread &, BinderReturnWriter &writer,
			 bool *out_continue) noexcept
{
	SpinLockGuard owner_guard(node_->owner->inner_lock);
	DeliveryState &ds = node_->delivery_state;
	ds.has_pushed_wrapper = false;
	ds.has_strong_zero2one = false;
	return node_->do_work_locked(writer, owner_guard, out_continue);
}

void NodeWrapper::cancel() noexcept
{
	Optional<WorkPtr> rejected;
	{
		SpinLockGuard owner_guard(node_->owner->inner_lock);
		if (node_->owner->inner.is_dead)
			return;

		DeliveryState &ds = node_->delivery_state;
		ds.has_pushed_wrapper = false;
		ds.has_weak_zero2one = false;

		if (!ds.has_pushed_node) {
			Optional<WorkPtr> wp = WorkPtr::try_from_derived(node_);
			if (wp.has_value()) {
				ds.has_pushed_node = true;
				PushWorkResult res = node_->owner->inner.push_work(
					*node_->owner, move(*wp));
				if (res.rejected.has_value())
					rejected.emplace(res.rejected.take());
			} else {
				ds.has_strong_zero2one = false;
			}
		}
	}
	rejected.reset();
}

void NodeWrapper::debug_print(void *seq, const char *prefix,
			      const char *) const noexcept
{
	minder_pal_seq_printf(
		seq, "%snode work %zu: u%016llx c%016llx\n",
		prefix, node_->debug_id,
		static_cast<unsigned long long>(node_->ptr),
		static_cast<unsigned long long>(node_->cookie));
}

Optional<WorkPtr> CritIncrWrapper::init(RefPtr<Node> node) noexcept
{
	wrapper_->set_node(move(node));
	return WorkPtr::try_from_derived(move(wrapper_));
}

/* -------------------------------------------------------------------------
 * Node
 * ------------------------------------------------------------------------- */
Node::Node(uint64_t p, uint64_t c, uint32_t f, RefPtr<Process> own) noexcept
	: WorkItem(WorkKind::Node),
	  debug_id(next_debug_id()),
	  ptr(p),
	  cookie(c),
	  flags(f),
	  owner(move(own))
{
	refs_head.prev = &refs_head;
	refs_head.next = &refs_head;
}

Node::~Node() noexcept = default;

RefPtr<Node> Node::create(uint64_t ptr, uint64_t cookie,
			  uint32_t flags, RefPtr<Process> owner) noexcept
{
	return RefPtr<Node>::adopt(knew<Node>(ptr, cookie, flags, move(owner)));
}

void Node::full_debug_print(void *seq) const noexcept
{
	minder_pal_seq_printf(
		seq,
		"  node %zu: u%016llx c%016llx hs %d hw %d cs %zu cw %zu",
		debug_id,
		static_cast<unsigned long long>(ptr),
		static_cast<unsigned long long>(cookie),
		strong_state.has_count ? 1 : 0,
		weak_state.has_count ? 1 : 0,
		strong_state.count,
		weak_state.count);

	if (refs_head.next != &refs_head) {
		minder_pal_seq_printf(seq, " proc");
		for (IntrusiveLink *cur = refs_head.next; cur != &refs_head;
		     cur = cur->next) {
			NodeRefInfo *info = node_ref_info_from_link(cur);
			minder_pal_seq_printf(seq, " %d", info->process->task.pid());
		}
	}
	minder_pal_seq_printf(seq, "\n");

	for (WorkItem *w = oneway_todo.front(); w; w = oneway_todo.next_of(w)) {
		if (w->kind == WorkKind::Transaction) {
			static_cast<const Transaction *>(w)->debug_print_inner(
				seq, "    pending async transaction ");
		}
	}
}

void Node::insert_node_info(NodeRefInfo *info) noexcept
{
	SpinLockGuard guard(owner->inner_lock);
	info->add_ref();
	raw_list_push_front(&refs_head, &info->node_links);
}

void Node::remove_node_info(NodeRefInfo *info) noexcept
{
	RefPtr<NodeRefInfo> dropped;
	{
		SpinLockGuard guard(owner->inner_lock);
		if (info->node_links.is_linked()) {
			raw_list_unlink(&info->node_links);
			dropped = RefPtr<NodeRefInfo>::adopt(info);
		}
	}
	dropped.reset();
}

void Node::add_death_locked(RefPtr<NodeDeath> death) noexcept
{
	NodeDeath *raw = death.detach();
	death_list.push_back(raw);
}

void Node::remove_death_locked(NodeDeath *death,
			       RefPtr<NodeDeath> *out_ref) noexcept
{
	if (death_list.remove(death)) {
		RefPtr<NodeDeath> adopted = RefPtr<NodeDeath>::adopt(death);
		if (out_ref)
			*out_ref = move(adopted);
	}
}

Optional<WorkPtr> Node::inc_ref_done_locked(bool,
					    ProcessInner &) noexcept
{
	if (active_inc_refs == 0) {
		MINDER_DEBUG(DBG_USER_ERROR,
			     "inc_ref_done called when no active inc_refs");
		return Optional<WorkPtr>();
	}

	--active_inc_refs;
	if (active_inc_refs == 0) {
		bool strong = strong_state.count > 0;
		bool has_strong = strong_state.has_count;
		bool weak = strong || weak_state.count > 0;
		bool has_weak = weak_state.has_count;

		bool should_drop_weak = !weak && has_weak;
		bool should_drop_strong = !strong && has_strong;
		bool need_push = should_drop_weak || should_drop_strong;

		if (need_push && delivery_state.should_normal_push()) {
			Optional<WorkPtr> wp = WorkPtr::try_from_derived(
				RefPtr<Node>::retain(this));
			if (wp.has_value())
				delivery_state.did_normal_push();
			return wp;
		}
	}
	return Optional<WorkPtr>();
}

Optional<WorkPtr> Node::update_refcount_locked(bool inc, bool strong,
					       size_t count,
					       ProcessInner &owner_inner) noexcept
{
	bool is_dead = owner_inner.is_dead;
	CountState &state = strong ? strong_state : weak_state;
	bool need_push = false;

	if (inc) {
		state.count += count;
		need_push = !is_dead && !state.has_count;
	} else {
		if (state.count < count) {
			minder_pal_log(MINDER_LOG_ERR,
				       "Failure: refcount underflow!\n");
			return Optional<WorkPtr>();
		}
		state.count -= count;
		need_push = !is_dead && state.count == 0 && state.has_count;
	}

	if (need_push && delivery_state.should_normal_push()) {
		Optional<WorkPtr> wp = WorkPtr::try_from_derived(
			RefPtr<Node>::retain(this));
		if (wp.has_value())
			delivery_state.did_normal_push();
		return wp;
	}
	return Optional<WorkPtr>();
}

int Node::incr_refcount_allow_zero2one(bool strong,
				      ProcessInner &owner_inner,
				      Optional<WorkPtr> *out_work) noexcept
{
	bool is_dead = owner_inner.is_dead;
	CountState &state = strong ? strong_state : weak_state;
	state.count += 1;

	if (is_dead || state.has_count)
		return 0;

	if (!strong && delivery_state.should_push_weak_zero2one()) {
		Optional<WorkPtr> wp = WorkPtr::try_from_derived(
			RefPtr<Node>::retain(this));
		if (wp.has_value()) {
			delivery_state.did_push_weak_zero2one();
			*out_work = move(wp);
		}
		return 0;
	}

	if (strong && delivery_state.should_push_strong_zero2one()) {
		if (delivery_state.can_push_strong_zero2one_normally()) {
			Optional<WorkPtr> wp = WorkPtr::try_from_derived(
				RefPtr<Node>::retain(this));
			if (wp.has_value()) {
				delivery_state.did_push_strong_zero2one();
				*out_work = move(wp);
			}
			return 0;
		}
		state.count -= 1;
		return -MINDER_EAGAIN;
	}

	return 0;
}

Optional<WorkPtr> Node::incr_refcount_allow_zero2one_with_wrapper(
	bool strong, CritIncrWrapper &wrapper, ProcessInner &owner_inner) noexcept
{
	Optional<WorkPtr> work;
	int rc = incr_refcount_allow_zero2one(strong, owner_inner, &work);
	if (rc == 0)
		return work;

	strong_state.count += 1;
	delivery_state.did_push_strong_zero2one_wrapper();
	return wrapper.init(RefPtr<Node>::retain(this));
}

void Node::update_refcount(bool inc, size_t count, bool strong) noexcept
{
	Optional<WorkPtr> rejected;
	{
		SpinLockGuard guard(owner->inner_lock);
		Optional<WorkPtr> pnode = update_refcount_locked(
			inc, strong, count, owner->inner);
		if (pnode.has_value()) {
			PushWorkResult res = owner->inner.push_work(
				*owner, move(*pnode));
			if (res.rejected.has_value())
				rejected.emplace(res.rejected.take());
		}
	}
	rejected.reset();
}

void Node::populate_counts(struct minder_node_info_for_ref *out) const noexcept
{
	out->strong_count = static_cast<uint32_t>(strong_state.count);
	out->weak_count = static_cast<uint32_t>(weak_state.count);
}

void Node::populate_debug_info(struct minder_node_debug_info *out) const noexcept
{
	out->ptr = static_cast<minder_uintptr_t>(ptr);
	out->cookie = static_cast<minder_uintptr_t>(cookie);
	out->has_strong_ref = strong_state.has_count ? 1U : 0U;
	out->has_weak_ref = weak_state.has_count ? 1U : 0U;
}

void Node::force_has_count() noexcept
{
	strong_state.has_count = true;
	weak_state.has_count = true;
}

int Node::write_node_cmd(BinderReturnWriter &writer, uint32_t code) const noexcept
{
	int rc = writer.write_code(code);
	if (rc != 0)
		return rc;
	struct minder_ptr_cookie pc;
	pc.ptr = static_cast<minder_uintptr_t>(ptr);
	pc.cookie = static_cast<minder_uintptr_t>(cookie);
	return writer.write_payload(pc);
}

int Node::submit_oneway(WorkPtr txn_work, ProcessInner &owner_inner,
			Optional<WorkPtr> *out_rejected_work) noexcept
{
	if (owner_inner.is_dead) {
		*out_rejected_work = move(txn_work);
		return -MINDER_ESRCH;
	}

	if (has_oneway_transaction) {
		oneway_todo.push_back(move(txn_work));
		return 0;
	}

	has_oneway_transaction = true;
	PushWorkResult res = owner_inner.push_work(*owner, move(txn_work));
	if (res.kind == PushWorkResultKind::FailedDead) {
		*out_rejected_work = move(res.rejected);
		return -MINDER_ESRCH;
	}
	return 0;
}

void Node::release() noexcept
{
	SpinLockGuard guard(owner->inner_lock);
	while (!oneway_todo.empty()) {
		Optional<WorkPtr> w = oneway_todo.pop_front();
		guard.unlock();
		if (w.has_value())
			work_cancel(w->into_ref());
		guard.relock();
	}

	while (!death_list.empty()) {
		NodeDeath *raw = death_list.pop_front();
		RefPtr<NodeDeath> death = RefPtr<NodeDeath>::adopt(raw);
		guard.unlock();
		death->set_dead();
		death.reset();
		guard.relock();
	}
}

void Node::pending_oneway_finished() noexcept
{
	Optional<WorkPtr> rejected;
	{
		SpinLockGuard guard(owner->inner_lock);
		if (owner->inner.is_dead)
			return;

		Optional<WorkPtr> txn = oneway_todo.pop_front();
		has_oneway_transaction = txn.has_value();
		if (txn.has_value()) {
			PushWorkResult res = owner->inner.push_work(
				*owner, move(*txn));
			if (res.rejected.has_value())
				rejected.emplace(res.rejected.take());
		}
	}
	rejected.reset();
}

Optional<WorkPtr> Node::take_outdated_transaction(const Transaction &new_txn) noexcept
{
	for (WorkItem *w = oneway_todo.front(); w; w = oneway_todo.next_of(w)) {
		if (w->kind == WorkKind::Transaction) {
			const auto *old = static_cast<const Transaction *>(w);
			if (new_txn.can_replace(*old)) {
				Optional<WorkPtr> removed;
				oneway_todo.remove(w, &removed);
				return removed;
			}
		}
	}
	return Optional<WorkPtr>();
}

int Node::do_work_locked(BinderReturnWriter &writer,
			 SpinLockGuard &owner_guard,
			 bool *out_continue) noexcept
{
	bool strong = strong_state.count > 0;
	bool has_strong = strong_state.has_count;
	bool weak = strong || weak_state.count > 0;
	bool has_weak = weak_state.has_count;

	if (weak && !has_weak) {
		weak_state.has_count = true;
		active_inc_refs += 1;
	}

	if (strong && !has_strong) {
		strong_state.has_count = true;
		active_inc_refs += 1;
	}

	bool no_active = (active_inc_refs == 0);
	bool should_drop_weak = no_active && (!weak && has_weak);
	bool should_drop_strong = no_active && (!strong && has_strong);

	if (should_drop_weak)
		weak_state.has_count = false;
	if (should_drop_strong)
		strong_state.has_count = false;

	RBTree<uint64_t, RefPtr<Node>>::Handle removed_node;
	if (no_active && !weak)
		removed_node = owner->inner.nodes.remove(ptr);

	owner_guard.unlock();
	removed_node.reset();

	if (weak && !has_weak) {
		int rc = write_node_cmd(writer, MINDER_BR_INCREFS);
		if (rc != 0)
			return rc;
	}
	if (strong && !has_strong) {
		int rc = write_node_cmd(writer, MINDER_BR_ACQUIRE);
		if (rc != 0)
			return rc;
	}
	if (should_drop_strong) {
		int rc = write_node_cmd(writer, MINDER_BR_RELEASE);
		if (rc != 0)
			return rc;
	}
	if (should_drop_weak) {
		int rc = write_node_cmd(writer, MINDER_BR_DECREFS);
		if (rc != 0)
			return rc;
	}

	*out_continue = true;
	return 0;
}

int Node::do_work(Thread &, BinderReturnWriter &writer,
		  bool *out_continue) noexcept
{
	SpinLockGuard owner_guard(owner->inner_lock);
	if (delivery_state.has_pushed_wrapper) {
		delivery_state.has_pushed_node = false;
		delivery_state.has_weak_zero2one = false;
		*out_continue = true;
		return 0;
	}

	delivery_state.has_pushed_node = false;
	delivery_state.has_weak_zero2one = false;
	delivery_state.has_strong_zero2one = false;
	return do_work_locked(writer, owner_guard, out_continue);
}

void Node::cancel() noexcept
{
	Optional<WorkPtr> rejected;
	{
		SpinLockGuard owner_guard(owner->inner_lock);
		if (owner->inner.is_dead)
			return;
		Optional<WorkPtr> wp = WorkPtr::try_from_derived(
			RefPtr<Node>::retain(this));
		if (wp.has_value()) {
			PushWorkResult res = owner->inner.push_work(
				*owner, move(*wp));
			if (res.rejected.has_value())
				rejected.emplace(res.rejected.take());
		}
	}
	rejected.reset();
}

void Node::debug_print(void *seq, const char *prefix,
		       const char *) const noexcept
{
	minder_pal_seq_printf(
		seq, "%snode work %zu: u%016llx c%016llx\n",
		prefix, debug_id,
		static_cast<unsigned long long>(ptr),
		static_cast<unsigned long long>(cookie));
}

bool Node::add_freeze_listener(RefPtr<Process> proc,
			       KVec<RefPtr<Process>> &vec_alloc,
			       size_t *out_resize_target) noexcept
{
	SpinLockGuard guard(owner->inner_lock);
	size_t len = freeze_list.len();
	if (len == freeze_list.capacity()) {
		if (len >= vec_alloc.capacity()) {
			*out_resize_target = next_power_of_two(1 + len);
			return false;
		}
		swap(freeze_list, vec_alloc);
		for (size_t i = 0; i < vec_alloc.len(); ++i)
			freeze_list.push_within_capacity(move(vec_alloc[i]));
		vec_alloc.clear();
	}
	freeze_list.push_within_capacity(move(proc));
	return true;
}

KVec<RefPtr<Process>> Node::remove_freeze_listener(const Process *p) noexcept
{
	KVec<RefPtr<Process>> empty_ret;
	{
		SpinLockGuard guard(owner->inner_lock);
		size_t len = freeze_list.len();
		freeze_list.retain([p](const RefPtr<Process> &elem) {
			return elem.get() != p;
		});
		if (len == freeze_list.len()) {
			minder_pal_log(MINDER_LOG_WARN,
				       "Could not remove freeze listener for %d\n",
				       p->pid_in_current_ns());
		}
		if (freeze_list.is_empty())
			swap(empty_ret, freeze_list);
	}
	return empty_ret;
}

/* -------------------------------------------------------------------------
 * NodeRef
 * ------------------------------------------------------------------------- */
NodeRef::NodeRef(RefPtr<Node> n, size_t strong, size_t weak) noexcept
	: node(move(n)),
	  strong_node_count_(strong),
	  weak_node_count_(weak),
	  strong_count_(strong),
	  weak_count_(weak) {}

NodeRef::NodeRef(NodeRef &&other) noexcept
	: node(move(other.node)),
	  strong_node_count_(other.strong_node_count_),
	  weak_node_count_(other.weak_node_count_),
	  strong_count_(other.strong_count_),
	  weak_count_(other.weak_count_)
{
	other.strong_node_count_ = 0;
	other.weak_node_count_ = 0;
	other.strong_count_ = 0;
	other.weak_count_ = 0;
}

NodeRef &NodeRef::operator=(NodeRef &&other) noexcept
{
	if (this == &other)
		return *this;
	if (node) {
		if (strong_node_count_ > 0)
			node->update_refcount(false, strong_node_count_, true);
		if (weak_node_count_ > 0)
			node->update_refcount(false, weak_node_count_, false);
	}
	node = move(other.node);
	strong_node_count_ = other.strong_node_count_;
	weak_node_count_ = other.weak_node_count_;
	strong_count_ = other.strong_count_;
	weak_count_ = other.weak_count_;
	other.strong_node_count_ = 0;
	other.weak_node_count_ = 0;
	other.strong_count_ = 0;
	other.weak_count_ = 0;
	return *this;
}

NodeRef::~NodeRef() noexcept
{
	if (node) {
		if (strong_node_count_ > 0)
			node->update_refcount(false, strong_node_count_, true);
		if (weak_node_count_ > 0)
			node->update_refcount(false, weak_node_count_, false);
	}
}

void NodeRef::absorb(NodeRef &&other) noexcept
{
	strong_node_count_ += other.strong_node_count_;
	weak_node_count_ += other.weak_node_count_;
	strong_count_ += other.strong_count_;
	weak_count_ += other.weak_count_;
	other.strong_count_ = 0;
	other.weak_count_ = 0;
	other.strong_node_count_ = 0;
	other.weak_node_count_ = 0;

	if (strong_node_count_ >= 2 || weak_node_count_ >= 2) {
		SpinLockGuard guard(node->owner->inner_lock);
		if (strong_node_count_ >= 2) {
			node->strong_state.count -= (strong_node_count_ - 1);
			strong_node_count_ = 1;
		}
		if (weak_node_count_ >= 2) {
			node->weak_state.count -= (weak_node_count_ - 1);
			weak_node_count_ = 1;
		}
	}
}

void NodeRef::get_count(size_t *out_strong, size_t *out_weak) const noexcept
{
	*out_strong = strong_count_;
	*out_weak = weak_count_;
}

int NodeRef::clone(bool strong, Optional<NodeRef> &out) const noexcept
{
	if (strong && strong_count_ == 0) {
		MINDER_DEBUG(DBG_USER_ERROR,
			     "tried to use weak ref as strong ref");
		return -MINDER_EINVAL;
	}
	SpinLockGuard guard(node->owner->inner_lock);
	out.emplace(node->owner->inner.new_node_ref(
		node, strong, nullptr, *node->owner));
	return 0;
}

bool NodeRef::update(bool inc, bool strong) noexcept
{
	if (strong && strong_count_ == 0)
		return false;

	size_t &count = strong ? strong_count_ : weak_count_;
	size_t &node_count = strong ? strong_node_count_ : weak_node_count_;
	size_t other_count = strong ? weak_count_ : strong_count_;

	if (inc) {
		if (count == 0) {
			node_count = 1;
			node->update_refcount(true, 1, strong);
		}
		count += 1;
		return false;
	}

	if (count == 0) {
		MINDER_DEBUG(DBG_USER_ERROR,
			     "performed invalid %s decrement on ref",
			     strong ? "strong" : "weak");
		return false;
	}
	count -= 1;
	if (count == 0) {
		node->update_refcount(false, node_count, strong);
		node_count = 0;
		return other_count == 0;
	}
	return false;
}

/* -------------------------------------------------------------------------
 * NodeDeath
 * ------------------------------------------------------------------------- */
NodeDeath::NodeDeath(RefPtr<Node> n, RefPtr<Process> p, uint64_t c) noexcept
	: WorkItem(WorkKind::NodeDeath),
	  node(move(n)),
	  process(move(p)),
	  cookie(c) {}

NodeDeath::~NodeDeath() noexcept
{
	lock_.destroy();
}

RefPtr<NodeDeath> NodeDeath::create(RefPtr<Node> node,
				    RefPtr<Process> proc,
				    uint64_t cookie) noexcept
{
	RefPtr<NodeDeath> d = RefPtr<NodeDeath>::adopt(
		knew<NodeDeath>(move(node), move(proc), cookie));
	if (!d || !d->lock_.init())
		return RefPtr<NodeDeath>();
	return d;
}

bool NodeDeath::set_cleared(bool abort) noexcept
{
	bool needs_removal = false;
	bool needs_queueing = false;
	{
		SpinLockGuard guard(lock_);
		if (abort)
			inner_.aborted = true;
		if (inner_.cleared)
			return false;
		inner_.cleared = true;
		needs_removal = !inner_.dead;
		needs_queueing = !inner_.dead || inner_.notification_done;
	}

	if (needs_removal) {
		RefPtr<NodeDeath> dropped;
		{
			SpinLockGuard owner_guard(node->owner->inner_lock);
			node->remove_death_locked(this, &dropped);
		}
		dropped.reset();
	}
	return needs_queueing;
}

void NodeDeath::set_notification_done(Thread &thread) noexcept
{
	bool needs_queueing = false;
	{
		SpinLockGuard guard(lock_);
		inner_.notification_done = true;
		needs_queueing = inner_.cleared;
	}
	if (needs_queueing) {
		Optional<WorkPtr> wp = WorkPtr::try_from_derived(
			RefPtr<NodeDeath>::retain(this));
		if (wp.has_value()) {
			BinderError dummy;
			(void)thread.push_work_if_looper(move(*wp), &dummy);
		}
	}
}

void NodeDeath::set_dead() noexcept
{
	bool needs_queueing = false;
	{
		SpinLockGuard guard(lock_);
		if (!inner_.cleared) {
			inner_.dead = true;
			needs_queueing = true;
		}
	}
	if (needs_queueing) {
		Optional<WorkPtr> wp = WorkPtr::try_from_derived(
			RefPtr<NodeDeath>::retain(this));
		if (wp.has_value()) {
			BinderError dummy;
			(void)process->push_work(move(*wp), &dummy);
		}
	}
}

int NodeDeath::do_work(Thread &, BinderReturnWriter &writer,
		       bool *out_continue) noexcept
{
	bool done = false;
	{
		SpinLockGuard guard(lock_);
		if (inner_.aborted) {
			*out_continue = true;
			return 0;
		}
		done = inner_.cleared && (!inner_.dead || inner_.notification_done);
	}

	uint32_t cmd = MINDER_BR_CLEAR_DEATH_NOTIFICATION_DONE;
	if (!done) {
		SpinLockGuard proc_guard(process->inner_lock);
		SpinLockGuard guard(lock_);
		if (inner_.aborted) {
			*out_continue = true;
			return 0;
		}
		process->inner.death_delivered(RefPtr<NodeDeath>::retain(this));
		MINDER_DEBUG(DBG_DEATH_NOTIFICATION,
			     "sending death notification, cookie %016llx",
			     static_cast<unsigned long long>(cookie));
		cmd = MINDER_BR_DEAD_BINDER;
	}

	int rc = writer.write_code(cmd);
	if (rc != 0)
		return rc;
	minder_uintptr_t ucookie = static_cast<minder_uintptr_t>(cookie);
	rc = writer.write_payload(ucookie);
	if (rc != 0)
		return rc;

	*out_continue = (cmd != MINDER_BR_DEAD_BINDER);
	return 0;
}

void NodeDeath::cancel() noexcept
{
	MINDER_DEBUG_PID(process->task.pid(), DBG_DEAD_TRANSACTION,
			 "undelivered death notification, %016llx",
			 static_cast<unsigned long long>(cookie));
}

void NodeDeath::debug_print(void *seq, const char *prefix,
			    const char *) const noexcept
{
	/* Note: const_cast only to acquire lock in diagnostic print */
	auto *self = const_cast<NodeDeath *>(this);
	SpinLockGuard guard(self->lock_);
	bool dead_binder = inner_.dead && !inner_.notification_done;
	if (dead_binder) {
		if (inner_.cleared)
			minder_pal_seq_printf(seq, "%shas cleared dead binder\n", prefix);
		else
			minder_pal_seq_printf(seq, "%shas dead binder\n", prefix);
	} else {
		minder_pal_seq_printf(seq, "%shas cleared death notification\n", prefix);
	}
}

} /* namespace minder */
