#include "../../test.hpp"

#include <malloy/core/detail/action_queue.hpp>

#include <boost/asio/io_context.hpp>
#include <boost/asio/post.hpp>

#include <memory>

namespace
{
    using executor_t = boost::asio::io_context::executor_type;

    struct owner
    {
        explicit
        owner(boost::asio::io_context& ioc, bool& destroyed) :
            queue{ boost::asio::make_strand(ioc) },
            m_destroyed{ destroyed }
        {
        }

        ~owner()
        {
            m_destroyed = true;
        }

        malloy::detail::action_queue<executor_t> queue;

    private:
        bool& m_destroyed;
    };
}

TEST_SUITE("components - action_queue")
{
    TEST_CASE("actions are executed in order")
    {
        boost::asio::io_context ioc;
        bool destroyed = false;
        owner o{ ioc, destroyed };

        std::vector<int> order;
        for (int i = 0; i < 3; ++i) {
            o.queue.push([&ioc, &order, i](const auto& on_done) {
                boost::asio::post(ioc, [&order, i, on_done] {
                    order.push_back(i);
                    on_done();
                });
            });
        }
        o.queue.run();
        ioc.run();

        CHECK_EQ(order, std::vector<int>{ 0, 1, 2 });
    }

    // Note: This needs ASan to detect the use-after-free reliably.
    TEST_CASE("owner is kept alive by the last action")
    {
        boost::asio::io_context ioc;
        bool destroyed = false;

        {
            auto o = std::make_shared<owner>(ioc, destroyed);
            o->queue.run();

            // The action keeps the owner alive (just like websocket::connection does)
            o->queue.push([&ioc, me = o](const auto& on_done) {
                // Complete asynchronously
                boost::asio::post(ioc, [on_done] {
                    on_done();
                });
            });
        }

        ioc.run();
        CHECK(destroyed);
    }
}
