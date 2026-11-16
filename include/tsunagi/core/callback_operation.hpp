#pragma once

#include <functional>
#include <utility>

namespace tsunagi::detail
{
    // Delivers the results of an operation to a callback
    template <typename Base, typename Result>
    class CallbackOperation : public Base
    {
    public:
        template <typename... Args>
        explicit CallbackOperation(std::function<void(Result)> callback, Args &&...args)
            : Base(std::forward<Args>(args)...), callback_(std::move(callback))
        {
        }

    protected:
        void deliver(Result result) override
        {
            if (this->armed())
            {
                callback_(std::move(result));
                return;
            }

            // Owner can destroy this object from the callback, so it can't run from the member
            auto callback = this->active() ? callback_ : std::move(callback_);
            callback(std::move(result));
        }

    private:
        std::function<void(Result)> callback_;
    };
} // namespace tsunagi::detail
