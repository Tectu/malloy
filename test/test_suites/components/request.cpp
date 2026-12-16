#include "../../test.hpp"

#include <malloy/core/http/request.hpp>

using namespace malloy::http;
namespace bhttp = boost::beast::http;

TEST_SUITE("components - request")
{
    TEST_CASE("ctor")
    {
        const std::string target = "/test";

        SUBCASE("Constructing a request with a beast request results in a uri matching the target")
        {
            bhttp::request<bhttp::string_body> req;
            req.target(target);

            request mreq{std::move(req)};

            CHECK(mreq.target() == target);
        }

        SUBCASE("Constructing a request with a target string results in a uri matching the target")
        {
            request req{method::get, "", 0, target};
            
            CHECK(req.target() == target);
        }

        SUBCASE("host and Host header field")
        {
            const request with_port{method::get, "example.com", 8080, target};
            CHECK_EQ(with_port.host(), "example.com");
            CHECK_EQ(with_port.port(), 8080);
            CHECK_EQ(with_port[field::host], "example.com:8080");

            const request default_port{method::get, "example.com", 80, target};
            CHECK_EQ(default_port.host(), "example.com");
            CHECK_EQ(default_port[field::host], "example.com");

            // An IPv6 address is accepted with and without brackets
            for (const std::string_view host : { "::1", "[::1]" }) {
                const request ipv6{method::get, host, 8080, target};
                CHECK_EQ(ipv6.host(), "::1");
                CHECK_EQ(ipv6[field::host], "[::1]:8080");
            }
        }
    }


    TEST_CASE("cookies")
    {
        bhttp::request<bhttp::string_body> req;
        req.set(field::cookie, "foo=bar; sessionId=abc; data=YWJj==");

        request mreq{ std::move(req) };

        CHECK_EQ(mreq.cookies().size(), 3);
        CHECK(mreq.has_cookie("foo"));
        CHECK(mreq.has_cookie("sessionId"));
        CHECK_EQ(mreq.cookies().at("foo"), "bar");
        CHECK_EQ(mreq.cookies().at("sessionId"), "abc");
        CHECK_EQ(mreq.cookies().at("data"), "YWJj==");
    }
}
