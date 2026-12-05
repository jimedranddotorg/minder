/* SPDX-License-Identifier: (GPL-2.0-only OR BSD-3-Clause) */
/*
 * Minder Binder IPC - Freestanding Containers
 *
 * IntrusiveList, fallible KVec, allocation-free-on-insert RBTree, and IdPool.
 */

#ifndef _MINDER_CORE_CONTAINERS_HPP_
#define _MINDER_CORE_CONTAINERS_HPP_

#include "types.hpp"

namespace minder {

/* -------------------------------------------------------------------------
 * Intrusive Doubly-Linked List
 * ------------------------------------------------------------------------- */
struct IntrusiveLink {
	IntrusiveLink *prev = nullptr;
	IntrusiveLink *next = nullptr;

	bool is_linked() const noexcept { return prev != nullptr && next != nullptr; }
};

template <typename T, IntrusiveLink T::*Member>
class IntrusiveList {
public:
	IntrusiveList() noexcept { reset_head(); }
	IntrusiveList(const IntrusiveList &) = delete;
	IntrusiveList &operator=(const IntrusiveList &) = delete;

	IntrusiveList(IntrusiveList &&other) noexcept
	{
		reset_head();
		splice_from(other);
	}

	IntrusiveList &operator=(IntrusiveList &&other) noexcept
	{
		if (this == &other)
			return *this;
		clear_unlink();
		splice_from(other);
		return *this;
	}

	~IntrusiveList() noexcept { clear_unlink(); }

	bool empty() const noexcept { return head_.next == &head_; }

	void push_front(T *item) noexcept
	{
		IntrusiveLink *lnk = to_link(item);
		lnk->next = head_.next;
		lnk->prev = &head_;
		head_.next->prev = lnk;
		head_.next = lnk;
	}

	void push_back(T *item) noexcept
	{
		IntrusiveLink *lnk = to_link(item);
		lnk->prev = head_.prev;
		lnk->next = &head_;
		head_.prev->next = lnk;
		head_.prev = lnk;
	}

	T *front() const noexcept
	{
		return empty() ? nullptr : from_link(head_.next);
	}

	T *next_of(T *item) const noexcept
	{
		if (!item)
			return nullptr;
		IntrusiveLink *n = to_link(item)->next;
		return (n == &head_) ? nullptr : from_link(n);
	}

	T *pop_front() noexcept
	{
		if (empty())
			return nullptr;
		IntrusiveLink *lnk = head_.next;
		unlink(lnk);
		return from_link(lnk);
	}

	bool remove(T *item) noexcept
	{
		if (!item)
			return false;
		IntrusiveLink *lnk = to_link(item);
		if (!lnk->is_linked())
			return false;
		unlink(lnk);
		return true;
	}

	void clear_unlink() noexcept
	{
		while (!empty())
			unlink(head_.next);
	}

	void splice_from(IntrusiveList &other) noexcept
	{
		if (other.empty())
			return;
		IntrusiveLink *first = other.head_.next;
		IntrusiveLink *last = other.head_.prev;
		first->prev = head_.prev;
		last->next = &head_;
		head_.prev->next = first;
		head_.prev = last;
		other.reset_head();
	}

private:
	void reset_head() noexcept
	{
		head_.prev = &head_;
		head_.next = &head_;
	}

	static void unlink(IntrusiveLink *lnk) noexcept
	{
		lnk->prev->next = lnk->next;
		lnk->next->prev = lnk->prev;
		lnk->prev = nullptr;
		lnk->next = nullptr;
	}

	static IntrusiveLink *to_link(T *item) noexcept
	{
		return &(item->*Member);
	}

	static T *from_link(IntrusiveLink *lnk) noexcept
	{
		const uintptr_t off = reinterpret_cast<uintptr_t>(
			&(reinterpret_cast<T *>(0)->*Member));
		return reinterpret_cast<T *>(reinterpret_cast<uintptr_t>(lnk) - off);
	}

	IntrusiveLink head_;
};

/* -------------------------------------------------------------------------
 * Fallible KVec<T> (no exceptions, explicit OOM checks)
 * ------------------------------------------------------------------------- */
template <typename T>
class KVec {
public:
	constexpr KVec() noexcept : data_(nullptr), len_(0), cap_(0) {}
	KVec(const KVec &) = delete;
	KVec &operator=(const KVec &) = delete;

	KVec(KVec &&other) noexcept
		: data_(other.data_), len_(other.len_), cap_(other.cap_)
	{
		other.data_ = nullptr;
		other.len_ = 0;
		other.cap_ = 0;
	}

	KVec &operator=(KVec &&other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		data_ = other.data_;
		len_ = other.len_;
		cap_ = other.cap_;
		other.data_ = nullptr;
		other.len_ = 0;
		other.cap_ = 0;
		return *this;
	}

	~KVec() noexcept { reset(); }

	static bool with_capacity(size_t cap, KVec &out,
				  uint32_t flags = MINDER_ALLOC_SLEEP) noexcept
	{
		KVec v;
		if (!v.reserve(cap, flags))
			return false;
		out = move(v);
		return true;
	}

	size_t size() const noexcept { return len_; }
	size_t len() const noexcept { return len_; }
	size_t capacity() const noexcept { return cap_; }
	size_t spare_capacity() const noexcept { return cap_ - len_; }
	bool empty() const noexcept { return len_ == 0; }
	bool is_empty() const noexcept { return len_ == 0; }

	T *data() noexcept { return data_; }
	const T *data() const noexcept { return data_; }
	T *begin() noexcept { return data_; }
	const T *begin() const noexcept { return data_; }
	T *end() noexcept { return data_ + len_; }
	const T *end() const noexcept { return data_ + len_; }

	T &operator[](size_t i) noexcept { return data_[i]; }
	const T &operator[](size_t i) const noexcept { return data_[i]; }
	T &back() noexcept { return data_[len_ - 1]; }
	const T &back() const noexcept { return data_[len_ - 1]; }

	bool reserve(size_t additional, uint32_t flags = MINDER_ALLOC_SLEEP) noexcept
	{
		size_t needed = 0;
		if (!checked_add(len_, additional, &needed))
			return false;
		if (needed <= cap_)
			return true;
		size_t new_cap = cap_ ? cap_ * 2 : 4;
		if (new_cap < needed)
			new_cap = needed;
		return reallocate(new_cap, flags);
	}

	bool reserve_exact(size_t new_cap, uint32_t flags = MINDER_ALLOC_SLEEP) noexcept
	{
		if (new_cap <= cap_)
			return true;
		return reallocate(new_cap, flags);
	}

	bool push(const T &val, uint32_t flags = MINDER_ALLOC_SLEEP) noexcept
	{
		if (len_ == cap_ && !reserve(1, flags))
			return false;
		new (data_ + len_, PlacementTag{}) T(val);
		++len_;
		return true;
	}

	bool push(T &&val, uint32_t flags = MINDER_ALLOC_SLEEP) noexcept
	{
		if (len_ == cap_ && !reserve(1, flags))
			return false;
		new (data_ + len_, PlacementTag{}) T(move(val));
		++len_;
		return true;
	}

	bool push_within_capacity(T &&val) noexcept
	{
		if (len_ >= cap_)
			return false;
		new (data_ + len_, PlacementTag{}) T(move(val));
		++len_;
		return true;
	}

	bool push_within_capacity(const T &val) noexcept
	{
		if (len_ >= cap_)
			return false;
		new (data_ + len_, PlacementTag{}) T(val);
		++len_;
		return true;
	}

	bool insert_within_capacity(size_t idx, T &&val) noexcept
	{
		if (idx > len_ || len_ >= cap_)
			return false;
		if (idx == len_)
			return push_within_capacity(move(val));
		new (data_ + len_, PlacementTag{}) T(move(data_[len_ - 1]));
		for (size_t i = len_ - 1; i > idx; --i)
			data_[i] = move(data_[i - 1]);
		data_[idx] = move(val);
		++len_;
		return true;
	}

	T remove(size_t idx) noexcept
	{
		T removed(move(data_[idx]));
		for (size_t i = idx; i + 1 < len_; ++i)
			data_[i] = move(data_[i + 1]);
		--len_;
		data_[len_].~T();
		return removed;
	}

	T pop() noexcept
	{
		--len_;
		T out(move(data_[len_]));
		data_[len_].~T();
		return out;
	}

	void truncate(size_t new_len) noexcept
	{
		while (len_ > new_len) {
			--len_;
			data_[len_].~T();
		}
	}

	void clear() noexcept { truncate(0); }

	template <typename Pred>
	void retain(Pred pred) noexcept
	{
		size_t write = 0;
		for (size_t read = 0; read < len_; ++read) {
			if (pred(data_[read])) {
				if (write != read)
					data_[write] = move(data_[read]);
				++write;
			}
		}
		truncate(write);
	}

	bool shrink_to(size_t min_cap, uint32_t flags = MINDER_ALLOC_SLEEP) noexcept
	{
		size_t target = kmax(min_cap, len_);
		if (target >= cap_)
			return true;
		if (target == 0) {
			minder_pal_free(data_);
			data_ = nullptr;
			cap_ = 0;
			return true;
		}
		return reallocate(target, flags);
	}

	void reset() noexcept
	{
		clear();
		if (data_) {
			minder_pal_free(data_);
			data_ = nullptr;
			cap_ = 0;
		}
	}

private:
	bool reallocate(size_t new_cap, uint32_t flags) noexcept
	{
		size_t bytes = 0;
		if (!checked_mul(new_cap, sizeof(T), &bytes))
			return false;
		T *new_buf = static_cast<T *>(minder_pal_alloc(bytes, flags));
		if (!new_buf)
			return false;
		for (size_t i = 0; i < len_; ++i) {
			new (new_buf + i, PlacementTag{}) T(move(data_[i]));
			data_[i].~T();
		}
		if (data_)
			minder_pal_free(data_);
		data_ = new_buf;
		cap_ = new_cap;
		return true;
	}

	T *data_;
	size_t len_;
	size_t cap_;
};

/* -------------------------------------------------------------------------
 * Red-Black Tree with Pre-Allocated Node Reservations
 *
 * Allows OOM-safe pre-allocation outside spinlocks and deferred node
 * destruction outside spinlocks (matching Linux Rust kernel::rbtree).
 * ------------------------------------------------------------------------- */
template <typename K>
struct DefaultLess {
	bool operator()(const K &a, const K &b) const noexcept { return a < b; }
};

template <typename K, typename V>
struct RBNode {
	enum Color : uint8_t { Red = 0, Black = 1 };

	RBNode *left = nullptr;
	RBNode *right = nullptr;
	RBNode *parent = nullptr;
	Color color = Red;
	bool initialized = false;
	union {
		uint8_t dummy;
		alignas(K) uint8_t key_buf[sizeof(K)];
	};
	union {
		uint8_t dummy2;
		alignas(V) uint8_t val_buf[sizeof(V)];
	};

	RBNode() noexcept : dummy(0), dummy2(0) {}

	~RBNode() noexcept { destroy_payload(); }

	K &key() noexcept { return *reinterpret_cast<K *>(key_buf); }
	const K &key() const noexcept { return *reinterpret_cast<const K *>(key_buf); }
	V &val() noexcept { return *reinterpret_cast<V *>(val_buf); }
	const V &val() const noexcept { return *reinterpret_cast<const V *>(val_buf); }

	template <typename KA, typename VA>
	void init_payload(KA &&k, VA &&v) noexcept
	{
		new (key_buf, PlacementTag{}) K(forward<KA>(k));
		new (val_buf, PlacementTag{}) V(forward<VA>(v));
		initialized = true;
	}

	void destroy_payload() noexcept
	{
		if (initialized) {
			val().~V();
			key().~K();
			initialized = false;
		}
	}
};

template <typename K, typename V>
class RBNodeReservation {
public:
	constexpr RBNodeReservation() noexcept = default;
	RBNodeReservation(const RBNodeReservation &) = delete;
	RBNodeReservation &operator=(const RBNodeReservation &) = delete;

	RBNodeReservation(RBNodeReservation &&other) noexcept : node_(other.node_)
	{
		other.node_ = nullptr;
	}

	RBNodeReservation &operator=(RBNodeReservation &&other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		node_ = other.node_;
		other.node_ = nullptr;
		return *this;
	}

	~RBNodeReservation() noexcept { reset(); }

	static bool create(RBNodeReservation &out,
			   uint32_t flags = MINDER_ALLOC_SLEEP) noexcept
	{
		RBNode<K, V> *n = knew_flags<RBNode<K, V>>(flags);
		if (!n)
			return false;
		out.reset();
		out.node_ = n;
		return true;
	}

	explicit operator bool() const noexcept { return node_ != nullptr; }

	RBNode<K, V> *take() noexcept
	{
		RBNode<K, V> *n = node_;
		node_ = nullptr;
		return n;
	}

	void reset() noexcept
	{
		if (node_) {
			kdelete(node_);
			node_ = nullptr;
		}
	}

private:
	RBNode<K, V> *node_ = nullptr;
};

template <typename K, typename V>
class RBNodeHandle {
public:
	constexpr RBNodeHandle() noexcept = default;
	explicit RBNodeHandle(RBNode<K, V> *n) noexcept : node_(n) {}
	RBNodeHandle(const RBNodeHandle &) = delete;
	RBNodeHandle &operator=(const RBNodeHandle &) = delete;

	RBNodeHandle(RBNodeHandle &&other) noexcept : node_(other.node_)
	{
		other.node_ = nullptr;
	}

	RBNodeHandle &operator=(RBNodeHandle &&other) noexcept
	{
		if (this == &other)
			return *this;
		reset();
		node_ = other.node_;
		other.node_ = nullptr;
		return *this;
	}

	~RBNodeHandle() noexcept { reset(); }

	explicit operator bool() const noexcept { return node_ != nullptr; }
	K &key() noexcept { return node_->key(); }
	const K &key() const noexcept { return node_->key(); }
	V &val() noexcept { return node_->val(); }
	const V &val() const noexcept { return node_->val(); }

	void reset() noexcept
	{
		if (node_) {
			kdelete(node_);
			node_ = nullptr;
		}
	}

	RBNode<K, V> *release_raw() noexcept
	{
		RBNode<K, V> *n = node_;
		node_ = nullptr;
		return n;
	}

private:
	RBNode<K, V> *node_ = nullptr;
};

template <typename K, typename V, typename Less = DefaultLess<K>>
class RBTree {
public:
	using Node = RBNode<K, V>;
	using Reservation = RBNodeReservation<K, V>;
	using Handle = RBNodeHandle<K, V>;

	constexpr RBTree() noexcept = default;
	RBTree(const RBTree &) = delete;
	RBTree &operator=(const RBTree &) = delete;

	RBTree(RBTree &&other) noexcept : root_(other.root_), count_(other.count_)
	{
		other.root_ = nullptr;
		other.count_ = 0;
	}

	RBTree &operator=(RBTree &&other) noexcept
	{
		if (this == &other)
			return *this;
		clear();
		root_ = other.root_;
		count_ = other.count_;
		other.root_ = nullptr;
		other.count_ = 0;
		return *this;
	}

	~RBTree() noexcept { clear(); }

	bool empty() const noexcept { return count_ == 0; }
	size_t size() const noexcept { return count_; }

	Node *find_node(const K &key) const noexcept
	{
		Less less;
		Node *cur = root_;
		while (cur) {
			if (less(key, cur->key()))
				cur = cur->left;
			else if (less(cur->key(), key))
				cur = cur->right;
			else
				return cur;
		}
		return nullptr;
	}

	V *find(const K &key) noexcept
	{
		Node *n = find_node(key);
		return n ? &n->val() : nullptr;
	}

	const V *find(const K &key) const noexcept
	{
		const Node *n = find_node(key);
		return n ? &n->val() : nullptr;
	}

	Node *lower_bound_node(const K &key) const noexcept
	{
		Less less;
		Node *cur = root_;
		Node *cand = nullptr;
		while (cur) {
			if (!less(cur->key(), key)) {
				cand = cur;
				cur = cur->left;
			} else {
				cur = cur->right;
			}
		}
		return cand;
	}

	Node *front_node() const noexcept
	{
		Node *cur = root_;
		if (!cur)
			return nullptr;
		while (cur->left)
			cur = cur->left;
		return cur;
	}

	static Node *next_node(Node *n) noexcept
	{
		if (!n)
			return nullptr;
		if (n->right) {
			n = n->right;
			while (n->left)
				n = n->left;
			return n;
		}
		Node *p = n->parent;
		while (p && n == p->right) {
			n = p;
			p = p->parent;
		}
		return p;
	}

	static Node *prev_node(Node *n) noexcept
	{
		if (!n)
			return nullptr;
		if (n->left) {
			n = n->left;
			while (n->right)
				n = n->right;
			return n;
		}
		Node *p = n->parent;
		while (p && n == p->left) {
			n = p;
			p = p->parent;
		}
		return p;
	}

	template <typename KA, typename VA>
	Node *insert_with(Reservation &res, KA &&key, VA &&val) noexcept
	{
		Node *z = res.take();
		if (!z)
			return nullptr;
		z->init_payload(forward<KA>(key), forward<VA>(val));
		insert_raw_node(z);
		return z;
	}

	template <typename KA, typename VA>
	Node *insert(KA &&key, VA &&val, uint32_t flags = MINDER_ALLOC_SLEEP) noexcept
	{
		Reservation res;
		if (!Reservation::create(res, flags))
			return nullptr;
		return insert_with(res, forward<KA>(key), forward<VA>(val));
	}

	Handle remove_node(Node *z) noexcept
	{
		if (!z)
			return Handle(nullptr);
		unlink_node(z);
		z->left = nullptr;
		z->right = nullptr;
		z->parent = nullptr;
		--count_;
		return Handle(z);
	}

	Handle remove(const K &key) noexcept
	{
		Node *n = find_node(key);
		return n ? remove_node(n) : Handle(nullptr);
	}

	Handle pop_front() noexcept
	{
		Node *n = front_node();
		return n ? remove_node(n) : Handle(nullptr);
	}

	void clear() noexcept
	{
		/* Iterative post-order cleanup (zero kernel stack recursion). */
		Node *cur = root_;
		while (cur) {
			if (cur->left) {
				Node *left = cur->left;
				cur->left = nullptr;
				cur = left;
			} else if (cur->right) {
				Node *right = cur->right;
				cur->right = nullptr;
				cur = right;
			} else {
				Node *parent = cur->parent;
				kdelete(cur);
				cur = parent;
			}
		}
		root_ = nullptr;
		count_ = 0;
	}

private:
	void rotate_left(Node *x) noexcept
	{
		Node *y = x->right;
		x->right = y->left;
		if (y->left)
			y->left->parent = x;
		y->parent = x->parent;
		if (!x->parent)
			root_ = y;
		else if (x == x->parent->left)
			x->parent->left = y;
		else
			x->parent->right = y;
		y->left = x;
		x->parent = y;
	}

	void rotate_right(Node *x) noexcept
	{
		Node *y = x->left;
		x->left = y->right;
		if (y->right)
			y->right->parent = x;
		y->parent = x->parent;
		if (!x->parent)
			root_ = y;
		else if (x == x->parent->right)
			x->parent->right = y;
		else
			x->parent->left = y;
		y->right = x;
		x->parent = y;
	}

	void insert_raw_node(Node *z) noexcept
	{
		Less less;
		Node *y = nullptr;
		Node *x = root_;
		while (x) {
			y = x;
			if (less(z->key(), x->key()))
				x = x->left;
			else
				x = x->right;
		}
		z->parent = y;
		if (!y)
			root_ = z;
		else if (less(z->key(), y->key()))
			y->left = z;
		else
			y->right = z;
		z->left = nullptr;
		z->right = nullptr;
		z->color = Node::Red;
		++count_;
		insert_fixup(z);
	}

	void insert_fixup(Node *z) noexcept
	{
		while (z->parent && z->parent->color == Node::Red) {
			Node *gp = z->parent->parent;
			if (!gp)
				break;
			if (z->parent == gp->left) {
				Node *y = gp->right;
				if (y && y->color == Node::Red) {
					z->parent->color = Node::Black;
					y->color = Node::Black;
					gp->color = Node::Red;
					z = gp;
				} else {
					if (z == z->parent->right) {
						z = z->parent;
						rotate_left(z);
						gp = z->parent ? z->parent->parent : nullptr;
					}
					z->parent->color = Node::Black;
					if (gp) {
						gp->color = Node::Red;
						rotate_right(gp);
					}
				}
			} else {
				Node *y = gp->left;
				if (y && y->color == Node::Red) {
					z->parent->color = Node::Black;
					y->color = Node::Black;
					gp->color = Node::Red;
					z = gp;
				} else {
					if (z == z->parent->left) {
						z = z->parent;
						rotate_right(z);
						gp = z->parent ? z->parent->parent : nullptr;
					}
					z->parent->color = Node::Black;
					if (gp) {
						gp->color = Node::Red;
						rotate_left(gp);
					}
				}
			}
		}
		if (root_)
			root_->color = Node::Black;
	}

	void transplant(Node *u, Node *v) noexcept
	{
		if (!u->parent)
			root_ = v;
		else if (u == u->parent->left)
			u->parent->left = v;
		else
			u->parent->right = v;
		if (v)
			v->parent = u->parent;
	}

	static typename Node::Color node_color(const Node *n) noexcept
	{
		return n ? n->color : Node::Black;
	}

	void unlink_node(Node *z) noexcept
	{
		Node *y = z;
		typename Node::Color y_orig_color = y->color;
		Node *x = nullptr;
		Node *x_parent = nullptr;

		if (!z->left) {
			x = z->right;
			x_parent = z->parent;
			transplant(z, z->right);
		} else if (!z->right) {
			x = z->left;
			x_parent = z->parent;
			transplant(z, z->left);
		} else {
			y = z->right;
			while (y->left)
				y = y->left;
			y_orig_color = y->color;
			x = y->right;
			if (y->parent == z) {
				x_parent = y;
			} else {
				x_parent = y->parent;
				transplant(y, y->right);
				y->right = z->right;
				y->right->parent = y;
			}
			transplant(z, y);
			y->left = z->left;
			y->left->parent = y;
			y->color = z->color;
		}

		if (y_orig_color == Node::Black)
			erase_fixup(x, x_parent);
	}

	void erase_fixup(Node *x, Node *x_parent) noexcept
	{
		while (x != root_ && node_color(x) == Node::Black) {
			if (!x_parent)
				break;
			if (x == x_parent->left) {
				Node *w = x_parent->right;
				if (node_color(w) == Node::Red) {
					w->color = Node::Black;
					x_parent->color = Node::Red;
					rotate_left(x_parent);
					w = x_parent->right;
				}
				if (!w) {
					x = x_parent;
					x_parent = x->parent;
					continue;
				}
				if (node_color(w->left) == Node::Black &&
				    node_color(w->right) == Node::Black) {
					w->color = Node::Red;
					x = x_parent;
					x_parent = x->parent;
				} else {
					if (node_color(w->right) == Node::Black) {
						if (w->left)
							w->left->color = Node::Black;
						w->color = Node::Red;
						rotate_right(w);
						w = x_parent->right;
					}
					if (w) {
						w->color = x_parent->color;
						if (w->right)
							w->right->color = Node::Black;
					}
					x_parent->color = Node::Black;
					rotate_left(x_parent);
					x = root_;
					x_parent = nullptr;
				}
			} else {
				Node *w = x_parent->left;
				if (node_color(w) == Node::Red) {
					w->color = Node::Black;
					x_parent->color = Node::Red;
					rotate_right(x_parent);
					w = x_parent->left;
				}
				if (!w) {
					x = x_parent;
					x_parent = x->parent;
					continue;
				}
				if (node_color(w->right) == Node::Black &&
				    node_color(w->left) == Node::Black) {
					w->color = Node::Red;
					x = x_parent;
					x_parent = x->parent;
				} else {
					if (node_color(w->left) == Node::Black) {
						if (w->right)
							w->right->color = Node::Black;
						w->color = Node::Red;
						rotate_left(w);
						w = x_parent->left;
					}
					if (w) {
						w->color = x_parent->color;
						if (w->left)
							w->left->color = Node::Black;
					}
					x_parent->color = Node::Black;
					rotate_right(x_parent);
					x = root_;
					x_parent = nullptr;
				}
			}
		}
		if (x)
			x->color = Node::Black;
	}

	Node *root_ = nullptr;
	size_t count_ = 0;
};

/* -------------------------------------------------------------------------
 * Dynamic Growing/Shrinking ID Bitmap Pool (matches Linux kernel IdPool)
 * ------------------------------------------------------------------------- */
class IdPool {
public:
	struct BitmapAlloc {
		uint64_t *words = nullptr;
		size_t num_bits = 0;

		BitmapAlloc() noexcept = default;
		BitmapAlloc(const BitmapAlloc &) = delete;
		BitmapAlloc &operator=(const BitmapAlloc &) = delete;
		BitmapAlloc(BitmapAlloc &&other) noexcept
			: words(other.words), num_bits(other.num_bits)
		{
			other.words = nullptr;
			other.num_bits = 0;
		}
		BitmapAlloc &operator=(BitmapAlloc &&other) noexcept
		{
			if (this == &other)
				return *this;
			reset();
			words = other.words;
			num_bits = other.num_bits;
			other.words = nullptr;
			other.num_bits = 0;
			return *this;
		}
		~BitmapAlloc() noexcept { reset(); }

		void reset() noexcept
		{
			if (words) {
				minder_pal_free(words);
				words = nullptr;
				num_bits = 0;
			}
		}

		static bool create(size_t target_bits, BitmapAlloc &out) noexcept
		{
			size_t nwords = target_bits / 64;
			if (nwords == 0)
				nwords = 1;
			size_t bytes = 0;
			if (!checked_mul(nwords, sizeof(uint64_t), &bytes))
				return false;
			uint64_t *buf = static_cast<uint64_t *>(
				minder_pal_alloc(bytes, MINDER_ALLOC_SLEEP | MINDER_ALLOC_ZERO));
			if (!buf)
				return false;
			out.reset();
			out.words = buf;
			out.num_bits = nwords * 64;
			return true;
		}
	};

	IdPool() noexcept : words_(&inline_word_), num_bits_(64), inline_word_(0) {}
	IdPool(const IdPool &) = delete;
	IdPool &operator=(const IdPool &) = delete;

	~IdPool() noexcept
	{
		if (words_ && words_ != &inline_word_)
			minder_pal_free(words_);
		words_ = nullptr;
	}

	bool find_unused_id(uint32_t min_id, uint32_t *out_id) const noexcept
	{
		if (min_id >= num_bits_)
			return false;
		size_t start_word = min_id / 64;
		uint32_t start_bit = min_id % 64;
		size_t nwords = num_bits_ / 64;

		for (size_t w = start_word; w < nwords; ++w) {
			uint64_t word = words_[w];
			if (w == start_word && start_bit > 0)
				word |= (1ULL << start_bit) - 1ULL;
			if (word != ~0ULL) {
				uint64_t inv = ~word;
				unsigned bit = static_cast<unsigned>(__builtin_ctzll(inv));
				size_t id = w * 64 + bit;
				if (id < num_bits_ && id <= 0xFFFFFFFFULL) {
					*out_id = static_cast<uint32_t>(id);
					return true;
				}
			}
		}
		return false;
	}

	void acquire(uint32_t id) noexcept
	{
		if (id >= num_bits_)
			return;
		words_[id / 64] |= (1ULL << (id % 64));
	}

	void release_id(uint32_t id) noexcept
	{
		if (id >= num_bits_)
			return;
		words_[id / 64] &= ~(1ULL << (id % 64));
	}

	Optional<size_t> grow_request() const noexcept
	{
		if (num_bits_ >= (1ULL << 30))
			return Optional<size_t>();
		return Optional<size_t>(num_bits_ * 2);
	}

	void grow(BitmapAlloc &&alloc) noexcept
	{
		if (!alloc.words || alloc.num_bits <= num_bits_)
			return;
		size_t old_words = num_bits_ / 64;
		for (size_t i = 0; i < old_words; ++i)
			alloc.words[i] = words_[i];
		if (words_ != &inline_word_)
			minder_pal_free(words_);
		words_ = alloc.words;
		num_bits_ = alloc.num_bits;
		alloc.words = nullptr;
		alloc.num_bits = 0;
	}

	Optional<size_t> shrink_request() const noexcept
	{
		if (num_bits_ <= 64)
			return Optional<size_t>();
		size_t threshold_words = (num_bits_ / 4) / 64;
		size_t nwords = num_bits_ / 64;
		for (size_t w = threshold_words; w < nwords; ++w) {
			if (words_[w] != 0)
				return Optional<size_t>();
		}
		size_t target = kmax<size_t>(64, num_bits_ / 2);
		return Optional<size_t>(target);
	}

	void shrink(BitmapAlloc &&alloc) noexcept
	{
		if (!alloc.words || alloc.num_bits >= num_bits_)
			return;
		size_t new_words = alloc.num_bits / 64;
		size_t old_words = num_bits_ / 64;
		for (size_t w = new_words; w < old_words; ++w) {
			if (words_[w] != 0)
				return;
		}
		for (size_t w = 0; w < new_words; ++w)
			alloc.words[w] = words_[w];
		if (words_ != &inline_word_)
			minder_pal_free(words_);
		words_ = alloc.words;
		num_bits_ = alloc.num_bits;
		alloc.words = nullptr;
		alloc.num_bits = 0;
	}

private:
	uint64_t *words_;
	size_t num_bits_;
	uint64_t inline_word_;
};

} /* namespace minder */

#endif /* _MINDER_CORE_CONTAINERS_HPP_ */
