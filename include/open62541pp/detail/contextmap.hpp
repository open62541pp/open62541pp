#pragma once

#include <atomic>
#include <functional>  // invoke
#include <map>
#include <memory>
#include <mutex>
#include <type_traits>
#include <utility>

namespace opcua::detail {

/**
 * Check if an object as a boolean `stale` flag.
 *
 * Context objects e.g. for MonitoredItems may have a lifetime and a callback might be called when
 * the item is deleted. So the context objects should be able to delete itself.
 * The context object passed to the callback as a parameter but the callback has no access to the
 * container owning this context object. Each context object could carry a reference to its owning
 * container and delete itself, but this can be problematic... Instead a simple flag `stale` can be
 * set if the item is deleted and should be removed from its container, the `ContextMap`.
 */
template <typename T, typename = void>
struct IsStaleable : std::false_type {};

template <typename T>
struct IsStaleable<T, std::void_t<decltype(std::declval<T>().stale)>>
    : std::is_same<decltype(std::declval<T>().stale), bool> {};

/**
 * RAII guard to mark a context object as being in a callback.
 *
 * A callback might delete its own context object from within the callback (same-thread
 * re-entrancy), e.g. a callback removing itself. Staleable context objects therefore have an
 * `inCallback` counter, which is incremented by this guard while the callback is running. The
 * `ContextMap` does not delete objects in a callback, but marks them stale instead. They are
 * removed later by `ContextMap::eraseStale`.
 *
 * This does not guard against removal from other threads. Those are serialized by open62541's
 * locks (with UA_MULTITHREADING) or unsupported otherwise.
 * `ContextMap::insert` could still replace an object in a callback if its key is reused. This is
 * not expected: open62541 assigns timer and server monitored item ids monotonically (client
 * monitored item ids are assigned by the remote server).
 */
class InCallbackGuard {
public:
    explicit InCallbackGuard(std::atomic<int>& counter) noexcept
        : counter_{counter} {
        ++counter_;
    }

    ~InCallbackGuard() {
        --counter_;
    }

    InCallbackGuard(const InCallbackGuard&) = delete;
    InCallbackGuard(InCallbackGuard&&) = delete;
    InCallbackGuard& operator=(const InCallbackGuard&) = delete;
    InCallbackGuard& operator=(InCallbackGuard&&) = delete;

private:
    std::atomic<int>& counter_;
};

template <typename T>
struct Staleable {
    bool stale{false};
    std::atomic<int> inCallback{0};
    T item;
};

/**
 * Thread-safe map for context objects.
 * Context objects are reference as `void*` pointers in open62541 functions/callbacks. To prevent
 * pointer-invalidation, the objects are stored as unique pointers.
 * Stale objects will be removed when new objects are stored in the map.
 * Staleable objects in a callback (see `InCallbackGuard`) are not erased but marked stale.
 */
template <typename Key, typename Item>
class ContextMap {
public:
    /// Access or insert specified element
    Item* operator[](Key key) {
        eraseStale();
        auto lock = acquireLock();
        auto& item = map_[key];
        if (item == nullptr) {
            item = std::make_unique<Item>();  // allocate item if empty
        }
        return item.get();
    }

    /// Inserts an element or assigns to the current element if the key already exists
    Item* insert(Key key, std::unique_ptr<Item>&& item) {
        eraseStale();
        auto lock = acquireLock();
        return map_.insert_or_assign(key, std::move(item)).first->second.get();
    }

    size_t erase(Key key) {
        auto lock = acquireLock();
        if constexpr (IsStaleable<Item>::value) {
            auto it = map_.find(key);
            if (it != map_.end() && it->second->inCallback > 0) {
                it->second->stale = true;  // defer erase until the callback returns
                return 1;
            }
        }
        return map_.erase(key);
    }

    size_t eraseStale() {
        if constexpr (IsStaleable<Item>::value) {
            auto lock = acquireLock();
            const size_t count = map_.size();
            for (auto it = map_.begin(); it != map_.end();) {
                if (it->second->inCallback == 0 && it->second->stale) {
                    it = map_.erase(it);
                } else {
                    ++it;
                }
            }
            return count - map_.size();
        }
        return 0;
    }

    bool contains(Key key) const {
        auto lock = acquireLock();
        return map_.count(key) > 0;
    }

    const Item* find(Key key) const {
        auto lock = acquireLock();
        auto it = map_.find(key);
        if (it != map_.end()) {
            return it->second.get();
        }
        return nullptr;
    }

    template <typename F>
    void iterate(F&& func) const {  // NOLINT(cppcoreguidelines-missing-std-forward)
        auto lock = acquireLock();
        for (const auto& pair : map_) {
            std::invoke(func, pair);
        }
    }

private:
    [[nodiscard]] auto acquireLock() const {
        return std::scoped_lock(mutex_);
    }

    std::map<Key, std::unique_ptr<Item>> map_;
    mutable std::mutex mutex_;
};

}  // namespace opcua::detail
