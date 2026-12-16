#include "../../test.hpp"

#include <malloy/core/http/utils.hpp>

TEST_SUITE("components - utils - core - http")
{
    using namespace malloy;

    TEST_CASE("header value splitting")
    {
        SUBCASE("empty")
        {
            const auto& output = http::split_header_value("");
            REQUIRE_EQ(output.size(), 0);
        }

        SUBCASE("regular 1")
        {
            const auto& output = http::split_header_value("foo");
            REQUIRE_EQ(output.size(), 1);
            CHECK_EQ(output[0], "foo");
        }

        SUBCASE("regular 2")
        {
            const auto& output = http::split_header_value("foo; ");
            REQUIRE_EQ(output.size(), 1);
            CHECK_EQ(output[0], "foo");
        }

        SUBCASE("regular 3")
        {
            const std::string input{ "multipart/form-data; boundary=----WebKitFormBoundarynBjZTMv9eqwyCWhj" };

            const auto& output = http::split_header_value(input);
            REQUIRE_EQ(output.size(), 2);
            CHECK_EQ(output[0], "multipart/form-data");
            CHECK_EQ(output[1], "boundary=----WebKitFormBoundarynBjZTMv9eqwyCWhj");
        }
    }
}

TEST_SUITE("components - core - utils - http - resource prefix")
{
    using malloy::http::is_resource_prefix;

    TEST_CASE("is_resource_prefix()")
    {
        CHECK(is_resource_prefix("/foo", "/foo"));
        CHECK(is_resource_prefix("/foo/", "/foo"));
        CHECK(is_resource_prefix("/foo/bar", "/foo"));
        CHECK(is_resource_prefix("/foo/bar", "/foo/"));
        CHECK(is_resource_prefix("/foo", "/"));
        CHECK(is_resource_prefix("/", "/"));

        CHECK_FALSE(is_resource_prefix("/foobar", "/foo"));
        CHECK_FALSE(is_resource_prefix("/foo", "/foo/"));
        CHECK_FALSE(is_resource_prefix("/bar/foo", "/foo"));
        CHECK_FALSE(is_resource_prefix("/fo", "/foo"));
    }
}

TEST_SUITE("components - core - utils - http - windows paths")
{
    using malloy::http::detail::is_plain_windows_path;

    TEST_CASE("is_plain_windows_path()")
    {
        SUBCASE("plain")
        {
            CHECK(is_plain_windows_path(""));
            CHECK(is_plain_windows_path("file.txt"));
            CHECK(is_plain_windows_path("dir/sub dir/my file.tar.gz"));
            CHECK(is_plain_windows_path(".well-known/security.txt"));
            CHECK(is_plain_windows_path("a..b.txt"));
        }

        SUBCASE("backslash is a separator")
        {
            CHECK_FALSE(is_plain_windows_path("secret\\flag.txt"));
            CHECK_FALSE(is_plain_windows_path("..\\outside.txt"));
        }

        SUBCASE("alternate data streams and drives")
        {
            CHECK_FALSE(is_plain_windows_path("private.txt::$DATA"));
            CHECK_FALSE(is_plain_windows_path("private.txt:stream"));
            CHECK_FALSE(is_plain_windows_path("C:private.txt"));
        }

        SUBCASE("trailing dots and spaces are dropped")
        {
            CHECK_FALSE(is_plain_windows_path("private.txt."));
            CHECK_FALSE(is_plain_windows_path("private.txt..."));
            CHECK_FALSE(is_plain_windows_path("private.txt "));
            CHECK_FALSE(is_plain_windows_path("secret./flag.txt"));
            CHECK_FALSE(is_plain_windows_path("secret /flag.txt"));
        }
    }
}

TEST_SUITE("components - core - utils - http - header parameters")
{
    using malloy::http::header_parameter;

    TEST_CASE("header_parameter()")
    {
        SUBCASE("regular")
        {
            CHECK_EQ(header_parameter("multipart/form-data; boundary=abc", "boundary"), "abc");
            CHECK_EQ(header_parameter("text/html; charset=utf-8; boundary=abc", "boundary"), "abc");
            CHECK_EQ(header_parameter("text/html; charset=utf-8; boundary=abc", "charset"), "utf-8");
        }

        SUBCASE("whitespace")
        {
            CHECK_EQ(header_parameter("multipart/form-data;boundary=abc", "boundary"), "abc");
            CHECK_EQ(header_parameter("multipart/form-data ;  boundary = abc ", "boundary"), "abc");
            CHECK_EQ(header_parameter("multipart/form-data;\tboundary=abc;charset=utf-8", "charset"), "utf-8");
        }

        SUBCASE("quoted")
        {
            CHECK_EQ(header_parameter("multipart/form-data; boundary=\"abc\"", "boundary"), "abc");
            CHECK_EQ(header_parameter("form-data; name=\"a; b\"; filename=\"x=y.txt\"", "name"), "a; b");
            CHECK_EQ(header_parameter("form-data; name=\"a; b\"; filename=\"x=y.txt\"", "filename"), "x=y.txt");
            CHECK_EQ(header_parameter("form-data; name=\"a\\\"; b\"; filename=\"c\"", "filename"), "c");
            CHECK_EQ(header_parameter("form-data; name=\"\"", "name"), "");
        }

        SUBCASE("value containing '='")
        {
            CHECK_EQ(header_parameter("multipart/form-data; boundary=a=b==", "boundary"), "a=b==");
        }

        SUBCASE("name")
        {
            // Case-insensitive
            CHECK_EQ(header_parameter("multipart/form-data; Boundary=abc", "boundary"), "abc");

            // The entire name has to match
            CHECK_EQ(header_parameter("form-data; filename=\"file\"; name=\"field\"", "name"), "field");
            CHECK_EQ(header_parameter("form-data; filename=\"file\"", "name"), std::nullopt);
        }

        SUBCASE("none")
        {
            CHECK_EQ(header_parameter("", "boundary"), std::nullopt);
            CHECK_EQ(header_parameter("multipart/form-data", "boundary"), std::nullopt);
            CHECK_EQ(header_parameter("multipart/form-data;", "boundary"), std::nullopt);
            CHECK_EQ(header_parameter("multipart/form-data; boundary", "boundary"), std::nullopt);
            CHECK_EQ(header_parameter("boundary=abc", "boundary"), std::nullopt);
        }
    }
}

TEST_SUITE("components - core - utils - http - canonical resource")
{
    using malloy::http::canonical_resource;

    TEST_CASE("canonical_resource()")
    {
        CHECK_EQ(canonical_resource(""), "/");
        CHECK_EQ(canonical_resource("/"), "/");
        CHECK_EQ(canonical_resource("/foo/bar"), "/foo/bar");
        CHECK_EQ(canonical_resource("/foo/bar/"), "/foo/bar/");
        CHECK_EQ(canonical_resource("//foo/bar"), "/foo/bar");
        CHECK_EQ(canonical_resource("/foo//bar"), "/foo/bar");
        CHECK_EQ(canonical_resource("/./foo/bar"), "/foo/bar");
        CHECK_EQ(canonical_resource("/foo/x/../bar"), "/foo/bar");
        CHECK_EQ(canonical_resource("/../../foo/bar"), "/foo/bar");
        CHECK_EQ(canonical_resource("/foo/bar?"), "/foo/bar");
        CHECK_EQ(canonical_resource("/foo/bar?a=b"), "/foo/bar");
        CHECK_EQ(canonical_resource("/foo/bar#x"), "/foo/bar");
        CHECK_EQ(canonical_resource("/%66oo/bar"), "/foo/bar");
        CHECK_EQ(canonical_resource("/foo%2F..%2Fbar"), "/bar");
    }
}

TEST_SUITE("components - core - utils - http - cookies")
{

    TEST_CASE("cookie_value()")
    {
        using namespace std::string_view_literals;

        // ToDo: Don't use req.insert() - Use malloy provided infrastructure to set cookies instead.

        malloy::http::request req;

        SUBCASE("none")
        {
            CHECK_EQ(cookie_value(req, "foo"), std::nullopt);
        }

        SUBCASE("one")
        {
            std::string_view cookie_str = "foo=bar"sv;

            SUBCASE("exists")
            {
                req.insert(malloy::http::field::cookie, cookie_str);
                auto o = cookie_value(req, "foo");
                REQUIRE(o.has_value());
                CHECK_EQ(*o, "bar");
            }

            SUBCASE("non-exist")
            {
                auto o = cookie_value(req, "nope");
                CHECK_FALSE(o.has_value());

                req.insert(malloy::http::field::cookie, cookie_str);

                o = cookie_value(req, "nope");
                CHECK_FALSE(o.has_value());
            }
        }

        SUBCASE("multiple")
        {
            std::string_view cookie_str = "foo=bar; one=two; something=else";

            SUBCASE("exists")
            {
                req.insert(malloy::http::field::cookie, cookie_str);
                auto o = cookie_value(req, "foo");
                REQUIRE(o.has_value());
                CHECK_EQ(*o, "bar");
            }

            SUBCASE("non-exist")
            {
                auto o = cookie_value(req, "nope");
                CHECK_FALSE(o.has_value());

                req.insert(malloy::http::field::cookie, cookie_str);

                o = cookie_value(req, "nope");
                CHECK_FALSE(o.has_value());
            }
        }
    }


    TEST_CASE("cookie values containing '='")
    {
        malloy::http::request req;
        req.insert(malloy::http::field::cookie, "foo=bar; data=YWJj==; empty=");

        CHECK_EQ(cookie_value(req, "data"), "YWJj==");
        CHECK_EQ(cookie_value(req, "foo"), "bar");
        CHECK_EQ(cookie_value(req, "empty"), "");
    }

    TEST_CASE("parse_cookies()")
    {
        using vec_t = std::vector<std::pair<std::string_view, std::string_view>>;

        CHECK_EQ(malloy::http::parse_cookies(""), vec_t{ });
        CHECK_EQ(malloy::http::parse_cookies("foo=bar"), vec_t{ { "foo", "bar" } });
        CHECK_EQ(malloy::http::parse_cookies("foo=bar; one=two"), vec_t{ { "foo", "bar" }, { "one", "two" } });
        CHECK_EQ(malloy::http::parse_cookies("foo=bar;one=two ;  x=a=b"), vec_t{ { "foo", "bar" }, { "one", "two" }, { "x", "a=b" } });
        CHECK_EQ(malloy::http::parse_cookies("invalid; =nope; foo=bar;"), vec_t{ { "foo", "bar" } });
    }
}
