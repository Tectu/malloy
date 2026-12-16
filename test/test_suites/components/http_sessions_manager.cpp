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

    TEST_CASE("session cookie")
    {
        manager mgr{ std::make_shared<storage_memory>() };

        const auto start = [&mgr] {
            malloy::http::request<> req;
            malloy::http::response<> resp;
            const auto ses = mgr.start(req, resp);
            REQUIRE(ses);

            return std::pair{ ses->id(), std::string{ std::string_view{ resp[malloy::http::field::set_cookie] } } };
        };

        SUBCASE("applies to the entire site")
        {
            const auto [id, cookie] = start();

            CHECK_EQ(cookie, "sessionId=" + id + ";Path=/;SameSite=Strict;Secure;HttpOnly;");
        }

        SUBCASE("plain HTTP")
        {
            mgr.cookie_secure = false;
            const auto [id, cookie] = start();

            CHECK_EQ(cookie, "sessionId=" + id + ";Path=/;SameSite=Strict;HttpOnly;");
        }

        SUBCASE("destroying a session clears the cookie of the same path")
        {
            const auto [id, cookie] = start();

            malloy::http::request<> req;
            req.set(malloy::http::field::cookie, "sessionId=" + id);
            malloy::http::response<> resp;
            mgr.destroy(req, resp);

            CHECK_FALSE(mgr.is_valid(id));
            CHECK_EQ(resp[malloy::http::field::set_cookie], "sessionId=;Expires=Thu, 01 Jan 1970 00:00:00 GMT;Path=/;SameSite=Strict;Secure;HttpOnly;");
        }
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

    TEST_CASE("regenerate session ID")
    {
        manager mgr{ std::make_shared<storage_memory>() };

        std::string old_id;
        {
            malloy::http::request<> req;
            malloy::http::response<> resp;
            const auto ses = mgr.start(req, resp);
            REQUIRE(ses);
            REQUIRE(ses->set("user", "joel"));
            old_id = ses->id();
        }

        malloy::http::request<> req;
        req.set(malloy::http::field::cookie, std::string{ manager::cookie_name } + "=" + old_id);
        malloy::http::response<> resp;

        const auto ses = mgr.regenerate(req, resp);
        REQUIRE(ses);
        const auto new_id = ses->id();

        CHECK_NE(new_id, old_id);
        CHECK_FALSE(mgr.is_valid(old_id));
        CHECK(mgr.is_valid(new_id));
        CHECK_EQ(mgr.get(new_id)->get("user"), "joel");

        // New cookie is sent back
        const auto set_cookie = std::string{ resp[malloy::http::field::set_cookie] };
        CHECK(set_cookie.starts_with(std::string{ manager::cookie_name } + "=" + new_id));

        SUBCASE("without existing session")
        {
            malloy::http::request<> req2;
            malloy::http::response<> resp2;
            const auto ses2 = mgr.regenerate(req2, resp2);
            REQUIRE(ses2);
            CHECK(mgr.is_valid(ses2->id()));
            CHECK_FALSE(resp2[malloy::http::field::set_cookie].empty());
        }
    }
}
