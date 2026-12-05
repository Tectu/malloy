#include "../../test.hpp"

#include <malloy/core/http/session/manager.hpp>
#include <malloy/core/http/session/storage_memory.hpp>

#include <algorithm>
#include <set>
#include <thread>
#include <vector>

using namespace malloy::http::sessions;
using namespace std::chrono_literals;

TEST_SUITE("components - http - sessions - manager")
{
    TEST_CASE("session IDs")
    {
        manager mgr{ std::make_shared<storage_memory>() };

        std::set<std::string> ids;
        for (std::size_t i = 0; i < 100; ++i) {
            malloy::http::request<> req;
            malloy::http::response<> resp;

            const auto ses = mgr.start(req, resp);
            REQUIRE(ses);

            const auto id = ses->id();
            CHECK_EQ(id.size(), 64);
            CHECK(std::ranges::all_of(id, [](const char c) { return std::isxdigit(static_cast<unsigned char>(c)); }));

            ids.emplace(id);
        }

        CHECK_EQ(ids.size(), 100);
    }

    TEST_CASE("concurrent access")
    {
        manager mgr{ std::make_shared<storage_memory>() };

        malloy::http::request<> req;
        malloy::http::response<> resp;
        const auto ses = mgr.start(req, resp);
        REQUIRE(ses);

        std::vector<std::jthread> threads;
        for (std::size_t t = 0; t < 4; ++t) {
            threads.emplace_back([&ses, t] {
                for (std::size_t i = 0; i < 10'000; ++i) {
                    const std::string key = std::to_string(t) + "-" + std::to_string(i % 100);
                    ses->set(key, "value");
                    (void)ses->get(key);
                    (void)ses->remove(key);
                }
            });
        }
        threads.emplace_back([&mgr] {
            for (std::size_t i = 0; i < 1'000; ++i)
                (void)mgr.destroy_expired(std::chrono::hours(1));
        });
        threads.clear();

        CHECK(ses->set("foo", "bar"));
        CHECK_EQ(ses->get("foo"), "bar");
    }

    TEST_CASE("automatic expiry")
    {
        manager mgr{ std::make_shared<storage_memory>(), 1s };

        malloy::http::request<> req;
        malloy::http::response<> resp;
        const auto ses = mgr.start(req, resp);
        REQUIRE(ses);
        const auto id = ses->id();

        CHECK(mgr.is_valid(id));

        std::this_thread::sleep_for(1100ms);
        CHECK_FALSE(mgr.is_valid(id));
    }

    TEST_CASE("maximum number of sessions")
    {
        auto storage = std::make_shared<storage_memory>();
        manager mgr{ storage, 0s, 20 };

        std::vector<std::string> ids;
        for (std::size_t i = 0; i < 100; ++i) {
            malloy::http::request<> req;
            malloy::http::response<> resp;

            const auto ses = mgr.start(req, resp);
            REQUIRE(ses);
            ids.emplace_back(ses->id());

            CHECK_LE(storage->size(), 20);
        }

        // The most recent session must still be around
        CHECK(mgr.is_valid(ids.back()));
    }
}
