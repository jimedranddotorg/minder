// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - Process Freeze Notifications Implementation
 */

#include "freeze.hpp"
#include "process.hpp"
#include "thread.hpp"

namespace minder {

/* -------------------------------------------------------------------------
 * FreezeListener
 * ------------------------------------------------------------------------- */
FreezeListener::FreezeListener(RefPtr<Node> n, FreezeCookie c) noexcept
	: node(move(n)), cookie(c) {}

FreezeListener::FreezeListener(FreezeListener &&) noexcept = default;
FreezeListener &FreezeListener::operator=(FreezeListener &&) noexcept = default;
FreezeListener::~FreezeListener() noexcept = default;

bool FreezeListener::allow_duplicate(const RefPtr<Node> &n) const noexcept
{
	return node.ptr_eq(n) && is_clearing;
}

KVec<RefPtr<Process>>
FreezeListener::on_process_cleanup(const Process *proc) const noexcept
{
	if (!is_clearing)
		return node->remove_freeze_listener(proc);
	return KVec<RefPtr<Process>>();
}

/* -------------------------------------------------------------------------
 * FreezeMessageBatchEntry & FreezeMessages
 * ------------------------------------------------------------------------- */
FreezeMessageBatchEntry::FreezeMessageBatchEntry(RefPtr<Process> p,
						 WorkPtr m) noexcept
	: proc(move(p)), msg(move(m)) {}

FreezeMessageBatchEntry::FreezeMessageBatchEntry(
	FreezeMessageBatchEntry &&) noexcept = default;
FreezeMessageBatchEntry &FreezeMessageBatchEntry::operator=(
	FreezeMessageBatchEntry &&) noexcept = default;
FreezeMessageBatchEntry::~FreezeMessageBatchEntry() noexcept = default;

void FreezeMessages::send_messages() noexcept
{
	for (size_t i = 0; i < batch.len(); ++i) {
		BinderError dummy;
		(void)batch[i].proc->push_work(move(batch[i].msg), &dummy);
	}
	batch.clear();
}

/* -------------------------------------------------------------------------
 * FreezeMessage
 * ------------------------------------------------------------------------- */
Optional<WorkPtr> FreezeMessage::create(FreezeCookie cookie,
					int32_t pid) noexcept
{
	RefPtr<FreezeMessage> m = RefPtr<FreezeMessage>::adopt(
		knew<FreezeMessage>(cookie, pid));
	if (!m)
		return Optional<WorkPtr>();
	return WorkPtr::try_from_derived(move(m));
}

int FreezeMessage::do_work(Thread &thread, BinderReturnWriter &writer,
			   bool *out_continue) noexcept
{
	RBNodeHandle<FreezeCookie, FreezeListener> removed_listener;
	SpinLockGuard nr_guard(thread.process->node_refs_lock);
	auto *entry_node = thread.process->node_refs.freeze_listeners.find_node(cookie_);
	if (!entry_node) {
		*out_continue = true;
		return 0;
	}
	FreezeListener &freeze = entry_node->val();

	if (freeze.num_cleared_duplicates > 0) {
		freeze.num_cleared_duplicates -= 1;
		nr_guard.unlock();
		int rc = writer.write_code(MINDER_BR_CLEAR_FREEZE_NOTIFICATION_DONE);
		if (rc != 0)
			return rc;
		minder_uintptr_t uc = static_cast<minder_uintptr_t>(cookie_.val);
		rc = writer.write_payload(uc);
		if (rc != 0)
			return rc;
		*out_continue = true;
		return 0;
	}

	if (freeze.is_pending) {
		*out_continue = true;
		return 0;
	}

	if (freeze.is_clearing) {
		if (freeze.num_pending_duplicates > 0) {
			freeze.num_pending_duplicates -= 1;
			freeze.is_pending = true;
			freeze.is_clearing = true;
		} else {
			removed_listener =
				thread.process->node_refs.freeze_listeners.remove_node(
					entry_node);
		}
		nr_guard.unlock();
		removed_listener.reset();

		int rc = writer.write_code(MINDER_BR_CLEAR_FREEZE_NOTIFICATION_DONE);
		if (rc != 0)
			return rc;
		minder_uintptr_t uc = static_cast<minder_uintptr_t>(cookie_.val);
		rc = writer.write_payload(uc);
		if (rc != 0)
			return rc;
		*out_continue = true;
		return 0;
	}

	bool is_frozen = false;
	{
		SpinLockGuard owner_guard(freeze.node->owner->inner_lock);
		is_frozen = frozen_is_fully_frozen(
			freeze.node->owner->inner.is_frozen);
	}
	if (freeze.last_is_frozen.has_value() &&
	    *freeze.last_is_frozen == is_frozen) {
		*out_continue = true;
		return 0;
	}

	struct minder_frozen_state_info state_info{};
	state_info.is_frozen = is_frozen ? 1U : 0U;
	state_info.cookie = static_cast<minder_uintptr_t>(freeze.cookie.val);
	freeze.is_pending = true;
	freeze.last_is_frozen.emplace(is_frozen);
	nr_guard.unlock();

	int rc = writer.write_code(MINDER_BR_FROZEN_BINDER);
	if (rc != 0)
		return rc;
	rc = writer.write_payload(state_info);
	if (rc != 0)
		return rc;
	*out_continue = false;
	return 0;
}

void FreezeMessage::cancel() noexcept
{
	MINDER_DEBUG_PID(pid_, DBG_DEAD_TRANSACTION,
			 "undelivered freeze notification, %016llx",
			 static_cast<unsigned long long>(cookie_.val));
}

void FreezeMessage::debug_print(void *seq, const char *prefix,
				const char *) const noexcept
{
	minder_pal_seq_printf(seq, "%shas frozen binder\n", prefix);
}

/* -------------------------------------------------------------------------
 * Process freeze notification methods
 * ------------------------------------------------------------------------- */
int Process::request_freeze_notif(UserSliceReader &reader) noexcept
{
	struct minder_handle_cookie hc{};
	int rc = reader.read(&hc);
	if (rc != 0)
		return rc;

	uint32_t handle = hc.handle;
	FreezeCookie cookie{hc.cookie};

	Optional<WorkPtr> msg = FreezeMessage::create(cookie, task.pid());
	if (!msg.has_value())
		return -MINDER_ENOMEM;

	RBNodeReservation<FreezeCookie, FreezeListener> alloc;
	if (!decltype(alloc)::create(alloc))
		return -MINDER_ENOMEM;

	KVec<RefPtr<Process>> afl_vec_alloc;
	SpinLockGuard nr_guard(node_refs_lock);
	NodeRefInfo *info = nullptr;
	RBNode<FreezeCookie, FreezeListener> *existing_listener = nullptr;

	for (;;) {
		auto *ref_ptr = node_refs.by_handle.find(handle);
		if (!ref_ptr) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_REQUEST_FREEZE_NOTIFICATION invalid ref %u",
				     handle);
			return -MINDER_EINVAL;
		}
		info = ref_ptr->get();
		if (info->freeze.has_value()) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_REQUEST_FREEZE_NOTIFICATION already set");
			return -MINDER_EINVAL;
		}
		const RefPtr<Node> &target_node = info->node_ref->node;
		existing_listener = node_refs.freeze_listeners.find_node(cookie);
		if (existing_listener &&
		    !existing_listener->val().allow_duplicate(target_node)) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_REQUEST_FREEZE_NOTIFICATION duplicate cookie");
			return -MINDER_EINVAL;
		}

		size_t resize_target = 0;
		if (target_node->add_freeze_listener(
			    RefPtr<Process>::retain(this),
			    afl_vec_alloc, &resize_target)) {
			break;
		}

		nr_guard.unlock();
		afl_vec_alloc.reset();
		if (!KVec<RefPtr<Process>>::with_capacity(resize_target, afl_vec_alloc))
			return -MINDER_ENOMEM;
		nr_guard.relock();
	}

	if (!existing_listener) {
		FreezeListener fl(info->node_ref->node, cookie);
		node_refs.freeze_listeners.insert_with(alloc, cookie, move(fl));
	} else {
		FreezeListener &dupe = existing_listener->val();
		if (dupe.is_pending)
			dupe.num_pending_duplicates += 1;
		else
			dupe.num_cleared_duplicates += 1;
		dupe.last_is_frozen.reset();
		dupe.is_pending = false;
		dupe.is_clearing = false;
	}

	info->freeze.emplace(cookie);
	nr_guard.unlock();
	afl_vec_alloc.reset();

	BinderError dummy;
	(void)push_work(move(*msg), &dummy);
	return 0;
}

int Process::freeze_notif_done(UserSliceReader &reader) noexcept
{
	minder_uintptr_t raw_cookie = 0;
	int rc = reader.read(&raw_cookie);
	if (rc != 0)
		return rc;
	FreezeCookie cookie{raw_cookie};

	Optional<WorkPtr> alloc = FreezeMessage::create(cookie, task.pid());
	if (!alloc.has_value())
		return -MINDER_ENOMEM;

	Optional<WorkPtr> clear_msg;
	{
		SpinLockGuard nr_guard(node_refs_lock);
		FreezeListener *freeze = node_refs.freeze_listeners.find(cookie);
		if (!freeze) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_FREEZE_NOTIFICATION_DONE %016llx not found",
				     static_cast<unsigned long long>(cookie.val));
			return -MINDER_EINVAL;
		}
		if (freeze->num_pending_duplicates > 0) {
			clear_msg = move(alloc);
			freeze->num_pending_duplicates -= 1;
			freeze->num_cleared_duplicates += 1;
		} else {
			if (!freeze->is_pending) {
				MINDER_DEBUG(DBG_USER_ERROR,
					     "BC_FREEZE_NOTIFICATION_DONE %016llx not pending",
					     static_cast<unsigned long long>(cookie.val));
				return -MINDER_EINVAL;
			}
			bool is_frozen = false;
			{
				SpinLockGuard owner_guard(freeze->node->owner->inner_lock);
				is_frozen = frozen_is_fully_frozen(
					freeze->node->owner->inner.is_frozen);
			}
			if (freeze->is_clearing ||
			    !freeze->last_is_frozen.has_value() ||
			    *freeze->last_is_frozen != is_frozen) {
				clear_msg = move(alloc);
			}
			freeze->is_pending = false;
		}
	}

	if (clear_msg.has_value()) {
		BinderError dummy;
		(void)push_work(move(*clear_msg), &dummy);
	}
	return 0;
}

int Process::clear_freeze_notif(UserSliceReader &reader) noexcept
{
	struct minder_handle_cookie hc{};
	int rc = reader.read(&hc);
	if (rc != 0)
		return rc;
	uint32_t handle = hc.handle;
	FreezeCookie cookie{hc.cookie};

	Optional<WorkPtr> alloc = FreezeMessage::create(cookie, task.pid());
	if (!alloc.has_value())
		return -MINDER_ENOMEM;

	KVec<RefPtr<Process>> to_free_fl;
	Optional<WorkPtr> msg;
	{
		SpinLockGuard nr_guard(node_refs_lock);
		auto *ref_ptr = node_refs.by_handle.find(handle);
		if (!ref_ptr) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_CLEAR_FREEZE_NOTIFICATION invalid ref %u",
				     handle);
			return -MINDER_EINVAL;
		}
		NodeRefInfo *info = ref_ptr->get();
		if (!info->freeze.has_value()) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_CLEAR_FREEZE_NOTIFICATION freeze notification not active");
			return -MINDER_EINVAL;
		}
		if (*info->freeze != cookie) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_CLEAR_FREEZE_NOTIFICATION freeze notification cookie mismatch");
			return -MINDER_EINVAL;
		}
		FreezeListener *listener = node_refs.freeze_listeners.find(cookie);
		if (!listener) {
			MINDER_DEBUG(DBG_USER_ERROR,
				     "BC_CLEAR_FREEZE_NOTIFICATION invalid cookie %u",
				     handle);
			return -MINDER_EINVAL;
		}
		listener->is_clearing = true;
		to_free_fl = listener->node->remove_freeze_listener(this);
		info->freeze.reset();
		if (!listener->is_pending)
			msg = move(alloc);
	}
	to_free_fl.reset();

	if (msg.has_value()) {
		BinderError dummy;
		(void)push_work(move(*msg), &dummy);
	}
	return 0;
}

Optional<FreezeCookie>
Process::get_freeze_cookie(const RefPtr<Node> &node) noexcept
{
	SpinLockGuard nr_guard(node_refs_lock);
	uint32_t *handle = node_refs.by_node.find(node->global_id());
	if (!handle)
		return Optional<FreezeCookie>();
	auto *ref_ptr = node_refs.by_handle.find(*handle);
	if (!ref_ptr)
		return Optional<FreezeCookie>();
	return (*ref_ptr)->freeze;
}

int Process::prepare_freeze_messages(FreezeMessages &out) noexcept
{
	struct NodeProcPair {
		RefPtr<Node> node;
		RefPtr<Process> proc;
	};
	KVec<NodeProcPair> recipients;
	(void)recipients.reserve_exact(8);

	{
		SpinLockGuard inner_guard(inner_lock);
		auto *curr = inner.nodes.front_node();
		while (curr) {
			uint64_t key = curr->key();
			RefPtr<Node> node = curr->val();
			const auto &list = node->freeze_listeners_locked();
			size_t len = list.len();

			if (recipients.spare_capacity() < len) {
				inner_guard.unlock();
				if (!recipients.reserve(len))
					return -MINDER_ENOMEM;
				inner_guard.relock();
				curr = inner.nodes.lower_bound_node(key);
				continue;
			}

			for (size_t i = 0; i < len; ++i) {
				recipients.push_within_capacity(
					NodeProcPair{node, list[i]});
			}

			curr = decltype(inner.nodes)::next_node(curr);
		}
	}

	if (!out.batch.reserve_exact(recipients.len()))
		return -MINDER_ENOMEM;

	for (size_t i = 0; i < recipients.len(); ++i) {
		Optional<FreezeCookie> cookie =
			recipients[i].proc->get_freeze_cookie(recipients[i].node);
		if (!cookie.has_value())
			continue;
		Optional<WorkPtr> msg = FreezeMessage::create(
			*cookie, recipients[i].proc->task.pid());
		if (!msg.has_value())
			return -MINDER_ENOMEM;
		out.batch.push_within_capacity(
			FreezeMessageBatchEntry(recipients[i].proc, move(*msg)));
	}
	return 0;
}

} /* namespace minder */
