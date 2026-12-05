// SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause)
/*
 * Minder Binder IPC - WorkItem Static Dispatch & BinderReturnWriter
 */

#include "work_item.hpp"
#include "freeze.hpp"
#include "node.hpp"
#include "process.hpp"
#include "thread.hpp"
#include "transaction.hpp"

namespace minder {

int BinderReturnWriter::write_code(uint32_t code) noexcept
{
	trace_return(code);
	g_global_stats.inc_br(code);
	thread_->process->stats.inc_br(code);
	return writer_.write(code);
}

void work_destroy(WorkItem *item) noexcept
{
	if (!item)
		return;
	switch (item->kind) {
	case WorkKind::Transaction:
		kdelete(static_cast<Transaction *>(item));
		break;
	case WorkKind::Node:
		kdelete(static_cast<Node *>(item));
		break;
	case WorkKind::NodeWrapper:
		kdelete(static_cast<NodeWrapper *>(item));
		break;
	case WorkKind::NodeDeath:
		kdelete(static_cast<NodeDeath *>(item));
		break;
	case WorkKind::FreezeMessage:
		kdelete(static_cast<FreezeMessage *>(item));
		break;
	case WorkKind::DeliverCode:
		kdelete(static_cast<DeliverCode *>(item));
		break;
	case WorkKind::ThreadError:
		kdelete(static_cast<ThreadError *>(item));
		break;
	}
}

int work_do_work(RefPtr<WorkItem> item, Thread &thread,
		 BinderReturnWriter &writer, bool *out_continue) noexcept
{
	switch (item->kind) {
	case WorkKind::Transaction:
		return static_cast<Transaction *>(item.get())
			->do_work(thread, writer, out_continue);
	case WorkKind::Node:
		return static_cast<Node *>(item.get())
			->do_work(thread, writer, out_continue);
	case WorkKind::NodeWrapper:
		return static_cast<NodeWrapper *>(item.get())
			->do_work(thread, writer, out_continue);
	case WorkKind::NodeDeath:
		return static_cast<NodeDeath *>(item.get())
			->do_work(thread, writer, out_continue);
	case WorkKind::FreezeMessage:
		return static_cast<FreezeMessage *>(item.get())
			->do_work(thread, writer, out_continue);
	case WorkKind::DeliverCode:
		return static_cast<DeliverCode *>(item.get())
			->do_work(thread, writer, out_continue);
	case WorkKind::ThreadError:
		return static_cast<ThreadError *>(item.get())
			->do_work(thread, writer, out_continue);
	}
	*out_continue = true;
	return 0;
}

void work_cancel(RefPtr<WorkItem> item) noexcept
{
	if (!item)
		return;
	switch (item->kind) {
	case WorkKind::Transaction:
		static_cast<Transaction *>(item.get())->cancel();
		break;
	case WorkKind::Node:
		static_cast<Node *>(item.get())->cancel();
		break;
	case WorkKind::NodeWrapper:
		static_cast<NodeWrapper *>(item.get())->cancel();
		break;
	case WorkKind::NodeDeath:
		static_cast<NodeDeath *>(item.get())->cancel();
		break;
	case WorkKind::FreezeMessage:
		static_cast<FreezeMessage *>(item.get())->cancel();
		break;
	case WorkKind::DeliverCode:
		static_cast<DeliverCode *>(item.get())->cancel();
		break;
	case WorkKind::ThreadError:
		static_cast<ThreadError *>(item.get())->cancel();
		break;
	}
}

bool work_should_sync_wakeup(const WorkItem &item) noexcept
{
	switch (item.kind) {
	case WorkKind::Transaction:
		return static_cast<const Transaction &>(item).should_sync_wakeup();
	case WorkKind::Node:
		return static_cast<const Node &>(item).should_sync_wakeup();
	case WorkKind::NodeWrapper:
		return static_cast<const NodeWrapper &>(item).should_sync_wakeup();
	case WorkKind::NodeDeath:
		return static_cast<const NodeDeath &>(item).should_sync_wakeup();
	case WorkKind::FreezeMessage:
		return static_cast<const FreezeMessage &>(item).should_sync_wakeup();
	case WorkKind::DeliverCode:
		return static_cast<const DeliverCode &>(item).should_sync_wakeup();
	case WorkKind::ThreadError:
		return static_cast<const ThreadError &>(item).should_sync_wakeup();
	}
	return false;
}

void work_debug_print(const WorkItem &item, void *seq,
		      const char *prefix, const char *tprefix) noexcept
{
	switch (item.kind) {
	case WorkKind::Transaction:
		static_cast<const Transaction &>(item).debug_print(
			seq, prefix, tprefix);
		break;
	case WorkKind::Node:
		static_cast<const Node &>(item).debug_print(
			seq, prefix, tprefix);
		break;
	case WorkKind::NodeWrapper:
		static_cast<const NodeWrapper &>(item).debug_print(
			seq, prefix, tprefix);
		break;
	case WorkKind::NodeDeath:
		static_cast<const NodeDeath &>(item).debug_print(
			seq, prefix, tprefix);
		break;
	case WorkKind::FreezeMessage:
		static_cast<const FreezeMessage &>(item).debug_print(
			seq, prefix, tprefix);
		break;
	case WorkKind::DeliverCode:
		static_cast<const DeliverCode &>(item).debug_print(
			seq, prefix, tprefix);
		break;
	case WorkKind::ThreadError:
		static_cast<const ThreadError &>(item).debug_print(
			seq, prefix, tprefix);
		break;
	}
}

} /* namespace minder */
