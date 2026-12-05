/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Binder Context & Context Manager (from context.rs)
 */

#ifndef _MINDER_CORE_CONTEXT_HPP_
#define _MINDER_CORE_CONTEXT_HPP_

#include "error.hpp"
#include "node.hpp"

namespace minder {

class Process;

class Context final : public RefCounted {
public:
	static RefPtr<Context> create(const char *name) noexcept;
	~Context() noexcept;

	void deregister() noexcept;
	int register_process(RefPtr<Process> proc) noexcept;
	void deregister_process(const Process *proc) noexcept;

	int set_manager_node(NodeRef &&node_ref) noexcept;
	void unset_manager_node() noexcept;
	int get_manager_node(bool strong, Optional<NodeRef> &out,
			     BinderError *out_err) noexcept;

	int get_all_procs(KVec<RefPtr<Process>> &out) noexcept;
	int get_procs_with_pid(int32_t pid, KVec<RefPtr<Process>> &out) noexcept;

	const char *name() const noexcept { return name_ ? name_ : ""; }

private:
	template <typename U, typename... Args>
	friend U *knew_flags(uint32_t, Args &&...) noexcept;
	Context() noexcept = default;

	Mutex manager_lock_;
	Optional<NodeRef> manager_node_;
	Optional<uint32_t> manager_uid_;
	KVec<RefPtr<Process>> all_procs_;
	char *name_ = nullptr;
};

int contexts_init() noexcept;
void contexts_exit() noexcept;
int get_all_contexts(KVec<RefPtr<Context>> &out) noexcept;

} /* namespace minder */

#endif /* _MINDER_CORE_CONTEXT_HPP_ */
