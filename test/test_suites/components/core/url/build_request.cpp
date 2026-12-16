#include "../../../../test.hpp"

#include <malloy/core/http/url.hpp>

TEST_SUITE("components - core - url - build_request()")
{

    TEST_CASE("url string")
    {
        SUBCASE("#1")
        {
            auto req = malloy::http::build_request<boost::beast::http::string_body>(malloy::http::method::get, "http://example.com/");
            REQUIRE(req);

            CHECK_EQ(req->method(), malloy::http::method::get);
            CHECK_EQ(req->use_tls(), false);
            CHECK_EQ(req->port(), 80);
            CHECK_EQ(req->base()[malloy::http::field::host], "example.com");
            CHECK_EQ(req->target(), "/");
        }

        SUBCASE("#2")
        {
            auto req = malloy::http::build_request<boost::beast::http::empty_body>(malloy::http::method::get, "https://example.com/foo/bar?one=1&two=2");
            REQUIRE(req);

            CHECK_EQ(req->method(), malloy::http::method::get);
            CHECK_EQ(req->use_tls(), true);
            CHECK_EQ(req->port(), 443);
            CHECK_EQ(req->base()[malloy::http::field::host], "example.com");
            CHECK_EQ(req->target(), "/foo/bar?one=1&two=2");
        }

        SUBCASE("#3")
        {
            auto req = malloy::http::build_request<boost::beast::http::empty_body>(malloy::http::method::get, "https://example.com:4242/foo#frag");
            REQUIRE(req);

            CHECK_EQ(req->method(), malloy::http::method::get);
            CHECK_EQ(req->use_tls(), true);
            CHECK_EQ(req->port(), 4242);
            CHECK_EQ(req->host(), "example.com");
            CHECK_EQ(req->base()[malloy::http::field::host], "example.com:4242");
            CHECK_EQ(req->target(), "/foo");
        }
    }

    TEST_CASE("Host header field")
    {
        const auto build = [](const std::string_view url) {
            return malloy::http::build_request<boost::beast::http::empty_body>(malloy::http::method::get, url);
        };

        SUBCASE("default port is left out")
        {
            for (const std::string_view url : { "http://example.com/", "http://example.com:80/", "https://example.com/", "https://example.com:443/" }) {
                CAPTURE(url);

                const auto req = build(url);
                REQUIRE(req);
                CHECK_EQ(req->host(), "example.com");
                CHECK_EQ(req->base()[malloy::http::field::host], "example.com");
            }
        }

        SUBCASE("default port of the other scheme is not left out")
        {
            const auto req_http = build("http://example.com:443/");
            REQUIRE(req_http);
            CHECK_EQ(req_http->base()[malloy::http::field::host], "example.com:443");

            const auto req_https = build("https://example.com:80/");
            REQUIRE(req_https);
            CHECK_EQ(req_https->base()[malloy::http::field::host], "example.com:80");
        }

        SUBCASE("IPv4 address")
        {
            const auto req = build("http://127.0.0.1:8080/");
            REQUIRE(req);
            CHECK_EQ(req->host(), "127.0.0.1");
            CHECK_EQ(req->base()[malloy::http::field::host], "127.0.0.1:8080");
        }

        SUBCASE("IPv6 address")
        {
            const auto req = build("http://[::1]:8080/foo");
            REQUIRE(req);
            CHECK_EQ(req->host(), "::1");
            CHECK_EQ(req->port(), 8080);
            CHECK_EQ(req->base()[malloy::http::field::host], "[::1]:8080");

            const auto req_default_port = build("https://[2001:db8::1]/");
            REQUIRE(req_default_port);
            CHECK_EQ(req_default_port->host(), "2001:db8::1");
            CHECK_EQ(req_default_port->base()[malloy::http::field::host], "[2001:db8::1]");
        }
    }
}
