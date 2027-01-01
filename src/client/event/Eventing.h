#pragma once
#include "client/event/Event.h"
#include "client/event/Listener.h"
#include <array>
#include <atomic>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <shared_mutex>
#include <vector>
#include <algorithm>
#include <memory>
#include <mutex>
#include <type_traits>
#include <unordered_map>

class Eventing final {
public:
    Eventing() = default;
    ~Eventing() { destroyed.store(true, std::memory_order_release); }

    // Set once the Eventing singleton has been destroyed. Function-local static destructors that
    // run at CRT process detach (after DllMain already destroyed Eventing) still release
    // shared_ptr<Module>, and Module::~Module calls Eventing::unlisten; without this guard that
    // dereferenced the destroyed listener map and crashed right after eject.
    [[nodiscard]] static bool isDestroyed() noexcept { return destroyed.load(std::memory_order_acquire); }

    template<typename T>
    bool dispatch(T&& ev)
        requires std::derived_from<std::remove_reference_t<T>, Event>
    {
        if (destroyed.load(std::memory_order_acquire)) {
            return false;
        }
        using EventType = std::remove_reference_t<T>;
        constexpr size_t kInlineCapacity = 16;
        std::array<Registration, kInlineCapacity> inlineSnapshot;
        size_t inlineCount = 0;
        std::vector<Registration> heapSnapshot;

        {
            std::shared_lock lock { mutex };
            auto bucketIt = listenersByHash.find(EventType::hash);
            if (bucketIt == listenersByHash.end() || bucketIt->second.empty()) {
                return false;
            }

            auto const& bucket = bucketIt->second;
            if (bucket.size() <= kInlineCapacity) {
                for (auto const& registration : bucket) {
                    inlineSnapshot[inlineCount++] = registration;
                }
            } else {
                heapSnapshot = bucket;
            }
        }

        Registration const* snapshotData = heapSnapshot.empty() ? inlineSnapshot.data() : heapSnapshot.data();
        size_t const snapshotSize = heapSnapshot.empty() ? inlineCount : heapSnapshot.size();

        for (size_t i = 0; i < snapshotSize; ++i) {
            auto const& registration = snapshotData[i];
            auto const& state = registration.state;
            std::lock_guard invocationLock { state->invocationMutex };

            if (!state->active || !state->listener) {
                continue;
            }

            if ((registration.callback.callWhileInactive || state->listener->shouldListen()) &&
                state->listener->shouldListenToEvent(EventType::hash)) {
                const bool isCancel = ev.isCancellable();
                (state->listener->*registration.callback.fptr)(ev);
                if (isCancel) {
                    auto& cEv = reinterpret_cast<Cancellable&>(ev);
                    if (cEv.isCancelled()) {
                        return true;
                    }
                }
            }
        }
        return false;
    }

    // DO NOT USE, use listen<Event, &Listener::func> instead
    template<typename T>
    void listen(Listener* ptr, EventListenerFunc listener, int priority = 0, bool callWhileInactive = false)
        requires std::derived_from<T, Event>
    {
        addListener(T::hash, EventListener { listener, ptr, callWhileInactive, priority });
    }

    template<typename T, auto listener>
    void listen(Listener* ptr, int priority = 0, bool callWhileInactive = false)
        requires std::derived_from<T, Event>
    {
        struct MFPtr {
            const EventListenerFunc ptr;
            const ptrdiff_t adj;
        };

        if constexpr (sizeof(listener) == sizeof(EventListenerFunc)) {
            addListener(T::hash,
                        EventListener { static_cast<EventListenerFunc>(listener), ptr, callWhileInactive, priority });
        } else if constexpr (sizeof(listener) == sizeof(MFPtr)) {
            const MFPtr mfp = std::bit_cast<MFPtr>(listener);

            addListener(T::hash, EventListener { mfp.ptr, ptr, callWhileInactive, priority });
        } else {
            static_assert(false, "Unsupported listener function type");
        }
    }

    void unlisten(Listener* ptr) {
        if (!ptr || destroyed.load(std::memory_order_acquire)) {
            return;
        }

        std::shared_ptr<ListenerState> state;
        {
            std::unique_lock lock { mutex };
            auto stateIt = listenerStates.find(ptr);
            if (stateIt == listenerStates.end()) {
                return;
            }

            state = std::move(stateIt->second);
            listenerStates.erase(stateIt);
            for (auto& [hash, bucket] : listenersByHash) {
                std::erase_if(bucket, [&](Registration const& registration) {
                    return registration.state == state;
                });
            }
        }

        std::lock_guard invocationLock { state->invocationMutex };
        state->active = false;
        state->listener = nullptr;
    }

    // Substitute for Latite::getEventing
    [[nodiscard]] static Eventing& get();

private:
    struct ListenerState {
        explicit ListenerState(Listener* listener)
            : listener(listener) {}

        std::recursive_mutex invocationMutex;
        Listener* listener;
        bool active = true;
    };

    struct Registration {
        uint32_t hash = 0;
        EventListener callback { nullptr, nullptr, false, 0 };
        std::shared_ptr<ListenerState> state {};
    };

    void addListener(uint32_t hash, EventListener callback) {
        if (!callback.listener || callback.fptr == nullptr || destroyed.load(std::memory_order_acquire)) {
            return;
        }

        std::unique_lock lock { mutex };
        auto [stateIt, inserted] = listenerStates.try_emplace(callback.listener);
        if (inserted) {
            stateIt->second = std::make_shared<ListenerState>(callback.listener);
        }

        auto& bucket = listenersByHash[hash];
        bucket.push_back({ hash, callback, stateIt->second });
        std::stable_sort(bucket.begin(), bucket.end(), [](Registration const& left, Registration const& right) {
            return left.callback.priority > right.callback.priority;
        });
    }

    std::shared_mutex mutex;
    std::unordered_map<uint32_t, std::vector<Registration>> listenersByHash;
    std::unordered_map<Listener*, std::shared_ptr<ListenerState>> listenerStates;
    static inline std::atomic<bool> destroyed { false };
};
