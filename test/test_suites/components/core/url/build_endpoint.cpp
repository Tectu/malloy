#include "../../../../test.hpp"

#include <malloy/core/websocket/url.hpp>

TEST_SUITE("components - core - url - build_endpoint()")
{

    TEST_CASE("url string")
    {
        SUBCASE("plain")
        {
            const auto ep = malloy::websocket::build_endpoint("ws://example.com/foo?bar=1");
            REQUIRE(ep);

            CHECK_FALSE(ep->use_tls);
            CHECK_EQ(ep->host, "example.com");
            CHECK_EQ(ep->port, 80);
            CHECK_EQ(ep->target, "/foo?bar=1");
        }

        SUBCASE("TLS")
        {
            const auto ep = malloy::websocket::build_endpoint("wss://example.com:4242");
            REQUIRE(ep);

            CHECK(ep->use_tls);
            CHECK_EQ(ep->host, "example.com");
            CHECK_EQ(ep->port, 4242);
            CHECK_EQ(ep->target, "/");
        }

        SUBCASE("IPv6 address")
        {
            const auto ep = malloy::websocket::build_endpoint("ws://[::1]:8080/foo");
            REQUIRE(ep);

            // Without brackets: This is what gets resolved
            CHECK_EQ(ep->host, "::1");
            CHECK_EQ(ep->port, 8080);
        }

        SUBCASE("other schemes")
        {
            CHECK_FALSE(malloy::websocket::build_endpoint("http://example.com/"));
            CHECK_FALSE(malloy::websocket::build_endpoint("not a url"));
        }
    }
}
