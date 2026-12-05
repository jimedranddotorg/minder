/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Freestanding C++17 Foundation Types
 *
 * Zero STL / C++ runtime / OS header dependencies.
 */

#ifndef _MINDER_CORE_TYPES_HPP_
#define _MINDER_CORE_TYPES_HPP_

#include "minder_pal.h"
#include "minder_uapi.h"

namespace minder {

struct PlacementTag {};

} /* namespace minder */

/* Custom placement new/delete that never conflict with host <new>. */
inline void *operator new(size_t, void *p, minder::PlacementTag) noexcept
{
	return p;
}

inline void operator delete(void *, void *, minder::PlacementTag) noexcept
{
}

namespace minder {

/* Basic type traits (freestanding, no <type_traits> needed). */
template <typename T> struct remove_reference { using type = T; };
template <typename T> struct remove_reference<T &> { using type = T; };
template <typename T> struct remove_reference<T &&> { using type = T; };
template <typename T> using remove_reference_t = typename remove_reference<T>::type;

template <typename T>
constexpr remove_reference_t<T> &&move(T &&v) noexcept
{
	return static_cast<remove_reference_t<T> &&>(v);
}

template <typename T>
constexpr T &&forward(remove_reference_t<T> &v) noexcept
{
	return static_cast<T &&>(v);
}

template <typename T>
constexpr T &&forward(remove_reference_t<T> &&v) noexcept
{
	return static_cast<T &&>(v);
}

template <typename T>
inline void swap(T &a, T &b) noexcept
{
	T tmp(move(a));
	a = move(b);
	b = move(tmp);
}

template <typename T>
constexpr T kmin(T a, T b) noexcept
{
	return a < b ? a : b;
}

template <typename T>
constexpr T kmax(T a, T b) noexcept
{
	return a > b ? a : b;
}

inline void *kmemcpy(void *dst, const void *src, size_t n) noexcept
{
	uint8_t *d = static_cast<uint8_t *>(dst);
	const uint8_t *s = static_cast<const uint8_t *>(src);
	for (size_t i = 0; i < n; ++i)
		d[i] = s[i];
	return dst;
}

inline void *kmemset(void *dst, int c, size_t n) noexcept
{
	uint8_t *d = static_cast<uint8_t *>(dst);
	uint8_t v = static_cast<uint8_t>(c);
	for (size_t i = 0; i < n; ++i)
		d[i] = v;
	return dst;
}

inline size_t kstrlen(const char *s) noexcept
{
	size_t n = 0;
	if (!s)
		return 0;
	while (s[n] != '\0')
		++n;
	return n;
}

inline int kstrcmp(const char *a, const char *b) noexcept
{
	while (*a && (*a == *b)) {
		++a;
		++b;
	}
	return static_cast<int>(static_cast<uint8_t>(*a)) -
	       static_cast<int>(static_cast<uint8_t>(*b));
}

template <typename T>
constexpr bool is_aligned(T val, size_t align) noexcept
{
	return (static_cast<size_t>(val) & (align - 1)) == 0;
}

template <typename T>
constexpr T div_ceil(T num, T den) noexcept
{
	return (num + den - 1) / den;
}

inline bool checked_add(size_t a, size_t b, size_t *out) noexcept
{
	if (a > static_cast<size_t>(-1) - b)
		return false;
	*out = a + b;
	return true;
}

inline bool checked_mul(size_t a, size_t b, size_t *out) noexcept
{
	if (a == 0 || b == 0) {
		*out = 0;
		return true;
	}
	if (a > static_cast<size_t>(-1) / b)
		return false;
	*out = a * b;
	return true;
}

inline bool ptr_align(size_t val, size_t *out) noexcept
{
	constexpr size_t mask = sizeof(size_t) - 1;
	size_t tmp = 0;
	if (!checked_add(val, mask, &tmp))
		return false;
	*out = tmp & ~mask;
	return true;
}

inline size_t next_power_of_two(size_t v) noexcept
{
	if (v <= 1)
		return 1;
	--v;
	for (size_t shift = 1; shift < sizeof(size_t) * 8; shift <<= 1)
		v |= v >> shift;
	return v + 1;
}

/* Explicit heap allocation helpers using PAL (zero global operator new/delete). */
template <typename T, typename... Args>
inline T *knew_flags(uint32_t alloc_flags, Args &&...args) noexcept
{
	void *mem = minder_pal_alloc(sizeof(T), alloc_flags);
	if (!mem)
		return nullptr;
	return new (mem, PlacementTag{}) T(forward<Args>(args)...);
}

template <typename T, typename... Args>
inline T *knew(Args &&...args) noexcept
{
	return knew_flags<T>(MINDER_ALLOC_SLEEP, forward<Args>(args)...);
}

template <typename T>
inline void kdelete(T *ptr) noexcept
{
	if (!ptr)
		return;
	ptr->~T();
	minder_pal_free(ptr);
}

/* Optional<T> — freestanding no-exception optional value. */
template <typename T>
class Optional {
public:
	constexpr Optional() noexcept : engaged_(false), dummy_(0) {}

	Optional(const T &val) noexcept : engaged_(true)
	{
		new (&storage_, PlacementTag{}) T(val);
	}

	Optional(T &&val) noexcept : engaged_(true)
	{
		new (&storage_, PlacementTag{}) T(move(val));
	}

	Optional(const Optional &other) noexcept : engaged_(other.engaged_)
	{
		if (engaged_)
			new (&storage_, PlacementTag{}) T(other.value());
	}

	Optional(Optional &&other) noexcept : engaged_(other.engaged_)
	{
		if (engaged_)
			new (&storage_, PlacementTag{}) T(move(other.value()));
	}

	~Optional() noexcept { reset(); }

	Optional &operator=(const Optional &other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		if (other.engaged_) {
			new (&storage_, PlacementTag{}) T(other.value());
			engaged_ = true;
		}
		return *this;
	}

	Optional &operator=(Optional &&other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		if (other.engaged_) {
			new (&storage_, PlacementTag{}) T(move(other.value()));
			engaged_ = true;
		}
		return *this;
	}

	void reset() noexcept
	{
		if (engaged_) {
			value().~T();
			engaged_ = false;
		}
	}

	template <typename... Args>
	T &emplace(Args &&...args) noexcept
	{
		reset();
		new (&storage_, PlacementTag{}) T(forward<Args>(args)...);
		engaged_ = true;
		return value();
	}

	bool has_value() const noexcept { return engaged_; }
	explicit operator bool() const noexcept { return engaged_; }

	T &value() noexcept { return *reinterpret_cast<T *>(storage_); }
	const T &value() const noexcept
	{
		return *reinterpret_cast<const T *>(storage_);
	}

	T *operator->() noexcept { return &value(); }
	const T *operator->() const noexcept { return &value(); }
	T &operator*() noexcept { return value(); }
	const T &operator*() const noexcept { return value(); }

	T take() noexcept
	{
		T out(move(value()));
		reset();
		return out;
	}

private:
	bool engaged_;
	union {
		uint8_t dummy_;
		alignas(T) uint8_t storage_[sizeof(T)];
	};
};

/* Freestanding Atomic<T> using compiler builtins. */
template <typename T>
class Atomic {
public:
	constexpr Atomic() noexcept : val_{} {}
	constexpr explicit Atomic(T init) noexcept : val_(init) {}
	Atomic(const Atomic &) = delete;
	Atomic &operator=(const Atomic &) = delete;

	T load(int order = __ATOMIC_SEQ_CST) const noexcept
	{
		return __atomic_load_n(&val_, order);
	}

	void store(T val, int order = __ATOMIC_SEQ_CST) noexcept
	{
		__atomic_store_n(&val_, val, order);
	}

	T fetch_add(T delta, int order = __ATOMIC_SEQ_CST) noexcept
	{
		return __atomic_fetch_add(&val_, delta, order);
	}

	T fetch_sub(T delta, int order = __ATOMIC_SEQ_CST) noexcept
	{
		return __atomic_fetch_sub(&val_, delta, order);
	}

	T exchange(T val, int order = __ATOMIC_SEQ_CST) noexcept
	{
		return __atomic_exchange_n(&val_, val, order);
	}

	bool compare_exchange_strong(T &expected, T desired,
				     int succ = __ATOMIC_SEQ_CST,
				     int fail = __ATOMIC_SEQ_CST) noexcept
	{
		return __atomic_compare_exchange_n(&val_, &expected, desired,
						   false, succ, fail);
	}

private:
	T val_;
};

/* Intrusive reference-counted base class (analogous to Arc target). */
class RefCounted {
public:
	RefCounted() noexcept = default;
	RefCounted(const RefCounted &) = delete;
	RefCounted &operator=(const RefCounted &) = delete;

	void add_ref() const noexcept
	{
		refcount_.fetch_add(1, __ATOMIC_RELAXED);
	}

	bool release_ref() const noexcept
	{
		return refcount_.fetch_sub(1, __ATOMIC_ACQ_REL) == 1;
	}

	uintptr_t ref_count_debug() const noexcept
	{
		return refcount_.load(__ATOMIC_RELAXED);
	}

private:
	mutable Atomic<uintptr_t> refcount_{1};
};

/* RefPtr<T> — intrusive Arc<T> smart pointer. */
template <typename T>
class RefPtr {
public:
	constexpr RefPtr() noexcept : ptr_(nullptr) {}
	constexpr RefPtr(decltype(nullptr)) noexcept : ptr_(nullptr) {}

	static RefPtr adopt(T *p) noexcept
	{
		RefPtr r;
		r.ptr_ = p;
		return r;
	}

	static RefPtr retain(T *p) noexcept
	{
		if (p)
			p->add_ref();
		return adopt(p);
	}

	RefPtr(const RefPtr &other) noexcept : ptr_(other.ptr_)
	{
		if (ptr_)
			ptr_->add_ref();
	}

	RefPtr(RefPtr &&other) noexcept : ptr_(other.ptr_)
	{
		other.ptr_ = nullptr;
	}

	template <typename U>
	RefPtr(const RefPtr<U> &other) noexcept : ptr_(other.get())
	{
		if (ptr_)
			ptr_->add_ref();
	}

	template <typename U>
	RefPtr(RefPtr<U> &&other) noexcept : ptr_(other.detach())
	{
	}

	~RefPtr() noexcept { reset(); }

	RefPtr &operator=(const RefPtr &other) noexcept
	{
		if (ptr_ == other.ptr_)
			return *this;
		T *old = ptr_;
		ptr_ = other.ptr_;
		if (ptr_)
			ptr_->add_ref();
		if (old && old->release_ref())
			kdelete(old);
		return *this;
	}

	RefPtr &operator=(RefPtr &&other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		ptr_ = other.ptr_;
		other.ptr_ = nullptr;
		return *this;
	}

	RefPtr &operator=(decltype(nullptr)) noexcept
	{
		reset();
		return *this;
	}

	void reset() noexcept
	{
		T *old = ptr_;
		ptr_ = nullptr;
		if (old && old->release_ref())
			kdelete(old);
	}

	T *detach() noexcept
	{
		T *p = ptr_;
		ptr_ = nullptr;
		return p;
	}

	T *get() const noexcept { return ptr_; }
	T *operator->() const noexcept { return ptr_; }
	T &operator*() const noexcept { return *ptr_; }
	explicit operator bool() const noexcept { return ptr_ != nullptr; }

	bool ptr_eq(const RefPtr &other) const noexcept
	{
		return ptr_ == other.ptr_;
	}

	template <typename... Args>
	static RefPtr make(Args &&...args) noexcept
	{
		T *p = knew<T>(forward<Args>(args)...);
		return adopt(p);
	}

private:
	T *ptr_;
};

template <typename T>
class UniquePtr {
public:
	constexpr UniquePtr() noexcept : ptr_(nullptr) {}
	constexpr UniquePtr(decltype(nullptr)) noexcept : ptr_(nullptr) {}
	explicit UniquePtr(T *p) noexcept : ptr_(p) {}

	UniquePtr(const UniquePtr &) = delete;
	UniquePtr &operator=(const UniquePtr &) = delete;

	UniquePtr(UniquePtr &&other) noexcept : ptr_(other.ptr_)
	{
		other.ptr_ = nullptr;
	}

	UniquePtr &operator=(UniquePtr &&other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		ptr_ = other.ptr_;
		other.ptr_ = nullptr;
		return *this;
	}

	~UniquePtr() noexcept { reset(); }

	void reset(T *p = nullptr) noexcept
	{
		if (ptr_)
			kdelete(ptr_);
		ptr_ = p;
	}

	T *detach() noexcept
	{
		T *p = ptr_;
		ptr_ = nullptr;
		return p;
	}

	T *get() const noexcept { return ptr_; }
	T *operator->() const noexcept { return ptr_; }
	T &operator*() const noexcept { return *ptr_; }
	explicit operator bool() const noexcept { return ptr_ != nullptr; }

private:
	T *ptr_;
};

/* Dismissible ScopeGuard (matches Rust ScopeGuard in transaction.rs). */
template <typename Fn>
class ScopeGuard {
public:
	explicit ScopeGuard(Fn &&fn) noexcept
		: fn_(move(fn)), active_(true) {}
	ScopeGuard(const ScopeGuard &) = delete;
	ScopeGuard &operator=(const ScopeGuard &) = delete;

	~ScopeGuard() noexcept
	{
		if (active_)
			fn_();
	}

	void dismiss() noexcept { active_ = false; }

private:
	Fn fn_;
	bool active_;
};

template <typename Fn>
ScopeGuard<Fn> make_scope_guard(Fn &&fn) noexcept
{
	return ScopeGuard<Fn>(move(fn));
}

/* RAII Wrappers around PAL Locks and Condition Variables */
class SpinLock {
public:
	SpinLock() noexcept = default;
	SpinLock(const SpinLock &) = delete;
	SpinLock &operator=(const SpinLock &) = delete;
	~SpinLock() noexcept { destroy(); }

	bool init() noexcept
	{
		if (!handle_)
			handle_ = minder_pal_spinlock_create();
		return handle_ != nullptr;
	}

	void destroy() noexcept
	{
		if (handle_) {
			minder_pal_spinlock_destroy(handle_);
			handle_ = nullptr;
		}
	}

	void lock() noexcept { minder_pal_spinlock_lock(handle_); }
	void unlock() noexcept { minder_pal_spinlock_unlock(handle_); }
	minder_pal_spinlock_t *raw() noexcept { return handle_; }

private:
	minder_pal_spinlock_t *handle_ = nullptr;
};

class SpinLockGuard {
public:
	explicit SpinLockGuard(SpinLock &l) noexcept : lock_(&l), locked_(true)
	{
		lock_->lock();
	}
	SpinLockGuard(const SpinLockGuard &) = delete;
	SpinLockGuard &operator=(const SpinLockGuard &) = delete;

	~SpinLockGuard() noexcept
	{
		if (locked_)
			lock_->unlock();
	}

	void unlock() noexcept
	{
		if (locked_) {
			lock_->unlock();
			locked_ = false;
		}
	}

	void relock() noexcept
	{
		if (!locked_) {
			lock_->lock();
			locked_ = true;
		}
	}

	SpinLock *lock_ptr() noexcept { return lock_; }
	bool is_locked() const noexcept { return locked_; }

private:
	SpinLock *lock_;
	bool locked_;
};

class Mutex {
public:
	Mutex() noexcept = default;
	Mutex(const Mutex &) = delete;
	Mutex &operator=(const Mutex &) = delete;
	~Mutex() noexcept { destroy(); }

	bool init() noexcept
	{
		if (!handle_)
			handle_ = minder_pal_mutex_create();
		return handle_ != nullptr;
	}

	void destroy() noexcept
	{
		if (handle_) {
			minder_pal_mutex_destroy(handle_);
			handle_ = nullptr;
		}
	}

	void lock() noexcept { minder_pal_mutex_lock(handle_); }
	void unlock() noexcept { minder_pal_mutex_unlock(handle_); }

private:
	minder_pal_mutex_t *handle_ = nullptr;
};

class MutexGuard {
public:
	explicit MutexGuard(Mutex &m) noexcept : mutex_(&m), locked_(true)
	{
		mutex_->lock();
	}
	MutexGuard(const MutexGuard &) = delete;
	MutexGuard &operator=(const MutexGuard &) = delete;

	~MutexGuard() noexcept
	{
		if (locked_)
			mutex_->unlock();
	}

	void unlock() noexcept
	{
		if (locked_) {
			mutex_->unlock();
			locked_ = false;
		}
	}

	void relock() noexcept
	{
		if (!locked_) {
			mutex_->lock();
			locked_ = true;
		}
	}

private:
	Mutex *mutex_;
	bool locked_;
};

class CondVar {
public:
	CondVar() noexcept = default;
	CondVar(const CondVar &) = delete;
	CondVar &operator=(const CondVar &) = delete;
	~CondVar() noexcept { destroy(); }

	bool init() noexcept
	{
		if (!handle_)
			handle_ = minder_pal_condvar_create();
		return handle_ != nullptr;
	}

	void destroy() noexcept
	{
		if (handle_) {
			minder_pal_condvar_destroy(handle_);
			handle_ = nullptr;
		}
	}

	enum minder_wait_result wait_interruptible_freezable(SpinLockGuard &guard) noexcept
	{
		return minder_pal_condvar_wait_spin(
			handle_, guard.lock_ptr()->raw(),
			false, 0, true, true, nullptr);
	}

	enum minder_wait_result wait_interruptible_timeout(
		SpinLockGuard &guard, uint32_t timeout_ms, uint32_t *remaining_ms) noexcept
	{
		return minder_pal_condvar_wait_spin(
			handle_, guard.lock_ptr()->raw(),
			true, timeout_ms, true, false, remaining_ms);
	}

	void notify_one() noexcept { minder_pal_condvar_notify_one(handle_); }
	void notify_sync() noexcept { minder_pal_condvar_notify_sync(handle_); }
	void notify_all() noexcept { minder_pal_condvar_notify_all(handle_); }

private:
	minder_pal_condvar_t *handle_ = nullptr;
};

/* RAII Wrappers around PAL Task and Cred handles */
class TaskHandle {
public:
	TaskHandle() noexcept = default;
	explicit TaskHandle(minder_pal_task_t *t) noexcept : task_(t) {}
	TaskHandle(const TaskHandle &other) noexcept
		: task_(other.task_ ? minder_pal_task_ref(other.task_) : nullptr) {}
	TaskHandle(TaskHandle &&other) noexcept : task_(other.task_)
	{
		other.task_ = nullptr;
	}
	~TaskHandle() noexcept { reset(); }

	TaskHandle &operator=(const TaskHandle &other) noexcept
	{
		if (this == &other)
			return *this;
		minder_pal_task_t *old = task_;
		task_ = other.task_ ? minder_pal_task_ref(other.task_) : nullptr;
		if (old)
			minder_pal_task_unref(old);
		return *this;
	}

	TaskHandle &operator=(TaskHandle &&other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		task_ = other.task_;
		other.task_ = nullptr;
		return *this;
	}

	void reset() noexcept
	{
		if (task_) {
			minder_pal_task_unref(task_);
			task_ = nullptr;
		}
	}

	static TaskHandle current_group_leader() noexcept
	{
		return TaskHandle(minder_pal_task_get_current_group_leader());
	}

	static TaskHandle current() noexcept
	{
		return TaskHandle(minder_pal_task_get_current());
	}

	minder_pal_task_t *raw() const noexcept { return task_; }
	int32_t pid() const noexcept { return task_ ? minder_pal_task_pid(task_) : 0; }
	int32_t tgid_in_current_ns() const noexcept
	{
		return task_ ? minder_pal_task_tgid_in_current_ns(task_) : 0;
	}
	bool is_current_group_leader() const noexcept
	{
		return task_ && minder_pal_task_is_current_group_leader(task_);
	}
	bool eq(const TaskHandle &other) const noexcept
	{
		return task_ && other.task_ && minder_pal_task_eq(task_, other.task_);
	}
	explicit operator bool() const noexcept { return task_ != nullptr; }

private:
	minder_pal_task_t *task_ = nullptr;
};

class CredHandle {
public:
	CredHandle() noexcept = default;
	explicit CredHandle(minder_pal_cred_t *c) noexcept : cred_(c) {}
	CredHandle(const CredHandle &other) noexcept
		: cred_(other.cred_ ? minder_pal_cred_ref(other.cred_) : nullptr) {}
	CredHandle(CredHandle &&other) noexcept : cred_(other.cred_)
	{
		other.cred_ = nullptr;
	}
	~CredHandle() noexcept { reset(); }

	CredHandle &operator=(const CredHandle &other) noexcept
	{
		if (this == &other)
			return *this;
		minder_pal_cred_t *old = cred_;
		cred_ = other.cred_ ? minder_pal_cred_ref(other.cred_) : nullptr;
		if (old)
			minder_pal_cred_unref(old);
		return *this;
	}

	CredHandle &operator=(CredHandle &&other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		cred_ = other.cred_;
		other.cred_ = nullptr;
		return *this;
	}

	void reset() noexcept
	{
		if (cred_) {
			minder_pal_cred_unref(cred_);
			cred_ = nullptr;
		}
	}

	static CredHandle from_file(void *os_file) noexcept
	{
		return CredHandle(minder_pal_cred_from_file(os_file));
	}

	const minder_pal_cred_t *raw() const noexcept { return cred_; }
	explicit operator bool() const noexcept { return cred_ != nullptr; }

private:
	minder_pal_cred_t *cred_ = nullptr;
};

} /* namespace minder */

#endif /* _MINDER_CORE_TYPES_HPP_ */
