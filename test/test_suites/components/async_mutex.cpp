#include "../../test.hpp"

#include <malloy/core/detail/async_mutex.hpp>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <chrono>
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
}
