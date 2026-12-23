#pragma once
#include <atomic>
#include <memory>
#include <utility>

namespace ovt
{
// Hands immutable objects to the audio thread. Wait-free there: no lock, no allocation, nothing is freed.
//
// An object is deleted only by publish(), collect() and the destructor, and only when the audio thread has either never seen it or has
// handed it back after it switched to the next one. If the audio thread stands still, for a while or for good, publish() takes back what
// it has not picked up yet, so there are never more than four objects.
template <typename Object>
class MapExchange
{
public:
    MapExchange() = default;
    MapExchange (const MapExchange&) = delete;
    MapExchange& operator= (const MapExchange&) = delete;

    ~MapExchange()                                    // the audio thread has finished
    {
        delete incoming.load();
        delete returned.load();
        delete active;
    }

    // Any thread but the audio thread, one at a time.
    void publish (std::unique_ptr<const Object> object)
    {
        delete incoming.exchange (object.release(), std::memory_order_acq_rel);
        collect();                                    // afterwards the audio thread is free to switch, even if nobody calls again
    }

    void collect()                                    { delete returned.exchange (nullptr, std::memory_order_acq_rel); }

    // Audio thread. Calls use (object) if there is a new one; it must let go of the last one there.
    template <typename Use>
    void update (Use&& use) noexcept
    {
        if (returned.load (std::memory_order_acquire) != nullptr)
            return;                                   // the last one was not collected yet: publish() is just about to

        if (const auto* next = incoming.exchange (nullptr, std::memory_order_acq_rel))
        {
            use (next);
            returned.store (std::exchange (active, next), std::memory_order_release);
        }
    }

    const Object* current() const noexcept            { return active; }   // audio thread

private:
    std::atomic<const Object*> incoming { nullptr }, returned { nullptr };
    const Object* active = nullptr;                   // audio thread

    static_assert (std::atomic<const Object*>::is_always_lock_free);
};
} // namespace ovt
