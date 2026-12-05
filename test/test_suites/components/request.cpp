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

