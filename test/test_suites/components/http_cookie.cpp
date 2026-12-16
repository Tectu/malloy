#include "../../test.hpp"

#include <malloy/core/http/cookie.hpp>

#include <chrono>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <utility>

using namespace malloy::http;

TEST_SUITE("components - http - cookie")
{
    TEST_CASE("to_string()")
    {
        SUBCASE("defaults")
        {
            const cookie c{ .name = "foo", .value = "bar" };

            CHECK_EQ(c.to_string(), "foo=bar;SameSite=Strict;Secure;HttpOnly;");
        }

        SUBCASE("path is not quoted")
        {
            cookie c{ .name = "foo", .value = "bar", .path = "/" };
            CHECK_EQ(c.to_string(), "foo=bar;Path=/;SameSite=Strict;Secure;HttpOnly;");

            c.path = "/foo/bar";
            CHECK_EQ(c.to_string(), "foo=bar;Path=/foo/bar;SameSite=Strict;Secure;HttpOnly;");
        }

        SUBCASE("attributes")
        {
            const cookie c{
                .name = "foo",
                .value = "bar",
                .max_age = std::chrono::seconds{ 60 },
                .expires = "Thu, 01 Jan 2099 00:00:00 GMT",
                .domain = "example.com",
                .path = "/",
                .secure = false,
                .http_only = false,
                .same_site = cookie::same_site_t::lax,
            };

            CHECK_EQ(c.to_string(), "foo=bar;Expires=Thu, 01 Jan 2099 00:00:00 GMT;Max-Age=60;Domain=example.com;Path=/;SameSite=Lax;");
        }

        SUBCASE("SameSite=None requires Secure")
        {
            const cookie c{ .name = "foo", .value = "bar", .secure = false, .http_only = false, .same_site = cookie::same_site_t::none };

            CHECK_EQ(c.to_string(), "foo=bar;SameSite=None;Secure;");
        }

        SUBCASE("invalid characters")
        {
            const auto to_string = [](std::string name, std::string value, std::filesystem::path path = { }) {
                cookie c;
                c.name = std::move(name);
                c.value = std::move(value);
                c.path = std::move(path);

                return c.to_string();
            };

            CHECK_NOTHROW((void)to_string("foo", "bar", "/"));
            CHECK_THROWS_AS((void)to_string("fo;o", "bar"), std::invalid_argument);
            CHECK_THROWS_AS((void)to_string("fo=o", "bar"), std::invalid_argument);
            CHECK_THROWS_AS((void)to_string("foo", "bar;Domain=evil.com"), std::invalid_argument);
            CHECK_THROWS_AS((void)to_string("foo", "bar\r\nInjected: yes"), std::invalid_argument);
            CHECK_THROWS_AS((void)to_string("foo", "bar", "/;Secure"), std::invalid_argument);
        }
    }

    TEST_CASE("cookie_clear")
    {
        const cookie_clear c{ "foo" };

        CHECK_EQ(c.to_string(), "foo=;Expires=Thu, 01 Jan 1970 00:00:00 GMT;SameSite=Strict;Secure;HttpOnly;");
    }
}
