#pragma once

#include "../awaitable.hpp"
#include "../error.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/experimental/channel.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <expected>
#include <utility>

namespace malloy::detail
{

    /**
     * @brief A mutex for coroutines.
     *
     * @details A coroutine waiting for the lock is suspended instead of blocking the thread. Waiting coroutines get the
     *          lock in the order they asked for it.
     *
     * @note This is not thread-safe: All coroutines using the same mutex need to run within the same strand.
     * @warning The mutex needs to outlive all of its guards.
     */
    struct async_mutex
    {
        /**
         * Owns the lock and releases it on destruction.
         */
        struct guard
        {
            explicit
            guard(async_mutex& mutex) noexcept :
                m_mutex{ &mutex }
            {
            }

            guard(const guard&) = delete;

            guard(guard&& other) noexcept :
                m_mutex{ std::exchange(other.m_mutex, nullptr) }
            {
            }

            ~guard()
            {
                if (m_mutex)
                    m_mutex->unlock();
            }

            guard& operator=(const guard&) = delete;
            guard& operator=(guard&&) = delete;

        private:
            async_mutex* m_mutex;
        };

        /**
         * Constructor.
         *
         * @param executor The executor (strand) the users of this mutex run within.
         */
        explicit
        async_mutex(boost::asio::any_io_executor executor) :
            m_slot{ std::move(executor), 1 }
        {
        }

        async_mutex(const async_mutex&) = delete;
        async_mutex(async_mutex&&) = delete;

        async_mutex& operator=(const async_mutex&) = delete;
        async_mutex& operator=(async_mutex&&) = delete;

        /**
         * Acquire the lock.
         *
         * @return The guard owning the lock or an error if waiting for the lock got cancelled. In the latter case the
         *         caller does not own the lock.
         */
        [[nodiscard]]
        awaitable< std::expected<guard, error_code> >
        lock()
        {
            // Not locked: No need to suspend
            if (m_slot.try_send(error_code{ }))
                co_return guard{ *this };

            // Wait until it's our turn
            const auto [ec] = co_await m_slot.async_send(error_code{ }, boost::asio::as_tuple(boost::asio::use_awaitable));
            if (ec)
                co_return std::unexpected(ec);

            co_return guard{ *this };
        }

    private:
        /// The lock is taken while the (only) slot of the channel is occupied. Releasing it hands the slot to the coroutine
        /// which has been waiting the longest.
        boost::asio::experimental::channel<void(error_code)> m_slot;

        void
        unlock()
        {
            m_slot.try_receive([](auto&&...) { });
        }
    };

}
