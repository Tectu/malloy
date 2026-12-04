#include "../../test.hpp"

#include <malloy/core/http/session/manager.hpp>
#include <malloy/core/http/session/storage_memory.hpp>

#include <algorithm>
#include <set>

using namespace malloy::http::sessions;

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
}
