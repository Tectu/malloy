#include "../../test.hpp"

#include <malloy/core/detail/async_mutex.hpp>

#include <boost/asio/bind_cancellation_slot.hpp>
#include <boost/asio/cancellation_signal.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <vector>

namespace
{
    /**
     * Takes the lock, records that it got it and holds it for a while.
     */
    malloy::awaitable<void>
    worker(malloy::detail::async_mutex& mutex, boost::asio::io_context& ioc, std::vector<int>& order, int& holders, int& max_holders, const int id)
    {
        const auto guard = co_await mutex.lock();
        REQUIRE(guard);

        order.push_back(id);
        max_holders = std::max(max_holders, ++holders);

        // Give the others a chance to run while we hold the lock
        boost::asio::steady_timer timer{ ioc, std::chrono::milliseconds{ 5 } };
        co_await timer.async_wait(boost::asio::use_awaitable);

        --holders;
    }
}

TEST_SUITE("components - async_mutex")
{
    TEST_CASE("the lock is held by one coroutine at a time, in the order they asked for it")
    {
        boost::asio::io_context ioc;
        malloy::detail::async_mutex mutex{ ioc.get_executor() };

        std::vector<int> order;
        int holders = 0;
        int max_holders = 0;
        for (int i = 0; i < 5; ++i)
            boost::asio::co_spawn(ioc, worker(mutex, ioc, order, holders, max_holders, i), boost::asio::detached);
        ioc.run();

        CHECK_EQ(order, std::vector<int>{ 0, 1, 2, 3, 4 });
        CHECK_EQ(max_holders, 1);
        CHECK_EQ(holders, 0);
    }

    TEST_CASE("the lock can be taken again after it was released")
    {
        boost::asio::io_context ioc;
        malloy::detail::async_mutex mutex{ ioc.get_executor() };

        int acquired = 0;
        boost::asio::co_spawn(
            ioc,
            [&]() -> malloy::awaitable<void> {
                for (int i = 0; i < 3; ++i) {
                    const auto guard = co_await mutex.lock();
                    REQUIRE(guard);
                    ++acquired;
                }
            },
            boost::asio::detached
        );
        ioc.run();

        CHECK_EQ(acquired, 3);
    }

    TEST_CASE("a waiter which gets cancelled does not get the lock and does not keep others from getting it")
    {
        boost::asio::io_context ioc;
        malloy::detail::async_mutex mutex{ ioc.get_executor() };
        boost::asio::cancellation_signal cancel;

        std::optional<bool> cancelled_got_lock;
        std::optional<bool> next_got_lock;
        bool holder_done = false;

        // Holds the lock while the others queue up and cancels the first one waiting
        boost::asio::co_spawn(
            ioc,
            [&]() -> malloy::awaitable<void> {
                const auto guard = co_await mutex.lock();
                REQUIRE(guard);

                boost::asio::steady_timer timer{ ioc, std::chrono::milliseconds{ 5 } };
                co_await timer.async_wait(boost::asio::use_awaitable);
                cancel.emit(boost::asio::cancellation_type::terminal);

                // Still holding the lock when the cancelled waiter gets resumed
                timer.expires_after(std::chrono::milliseconds{ 5 });
                co_await timer.async_wait(boost::asio::use_awaitable);
                CHECK(cancelled_got_lock.has_value());
                CHECK_FALSE(next_got_lock.has_value());

                holder_done = true;
            },
            boost::asio::detached
        );

        // Gets cancelled while waiting
        boost::asio::co_spawn(
            ioc,
            [&]() -> malloy::awaitable<void> {
                const auto guard = co_await mutex.lock();
                cancelled_got_lock = guard.has_value();
            },
            boost::asio::bind_cancellation_slot(cancel.slot(), boost::asio::detached)
        );

        // Waits behind the cancelled one
        boost::asio::co_spawn(
            ioc,
            [&]() -> malloy::awaitable<void> {
                const auto guard = co_await mutex.lock();
                next_got_lock = guard.has_value();

                // The previous owner released it
                CHECK(holder_done);
            },
            boost::asio::detached
        );
        ioc.run();

        CHECK_EQ(cancelled_got_lock, false);
        CHECK_EQ(next_got_lock, true);
    }
}
