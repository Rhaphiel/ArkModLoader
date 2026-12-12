#pragma once

#include <memory>
#include <mutex>

namespace ark::core {

// For native callbacks with no user-data parameter. Only one installed service
// may receive callbacks. Readers keep the state alive after releasing the lock.
template <class State>
class CallbackRoute {
public:
    bool claim(const std::shared_ptr<State>& state) {
        std::lock_guard lock(mutex_);
        if (current_) return current_ == state;
        current_ = state;
        return true;
    }

    std::shared_ptr<State> acquire() const {
        std::lock_guard lock(mutex_);
        return current_;
    }

    void release(const std::shared_ptr<State>& state) {
        std::lock_guard lock(mutex_);
        if (current_ == state) current_.reset();
    }

private:
    mutable std::mutex mutex_;
    std::shared_ptr<State> current_;
};

} // namespace ark::core
