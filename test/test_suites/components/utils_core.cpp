#include "../../test.hpp"

#include <malloy/core/utils.hpp>

TEST_SUITE("components - utils - core")
{
    using namespace malloy;
    using namespace std::literals;

    TEST_CASE("string splitting")
    {
        SUBCASE("empty string")
        {
            const auto& out = split(""sv, ","sv);
            REQUIRE_EQ(out.size(), 0);
        }

        SUBCASE("empty delimiter")
        {
            const std::string_view in{ "hello,world,test!"sv };
            const auto& out = split(in, ""sv);
            REQUIRE_EQ(out.size(), 1);
            CHECK_EQ(out[0], in);
        }

        SUBCASE("empty string and empty delimiter")
        {
            const auto& out = split(""sv, ""sv);
            REQUIRE_EQ(out.size(), 0);
        }

        SUBCASE("one-char delimiter")
        {
            const std::string_view in{ "hello,world,test!"sv };
            const auto& out = split(in, ",");
            REQUIRE_EQ(out.size(), 3);
            CHECK_EQ(out[0], "hello");
            CHECK_EQ(out[1], "world");
            CHECK_EQ(out[2], "test!");
        }

        SUBCASE("multi-char delimiter")
        {
            const std::string_view in{ "hello,;,world,;,test!"sv };
            const auto& out = split(in, ",;,");
            REQUIRE_EQ(out.size(), 3);
            CHECK_EQ(out[0], "hello");
            CHECK_EQ(out[1], "world");
            CHECK_EQ(out[2], "test!");

        }

        SUBCASE("leading delimiter")
        {
            const std::string_view in{ ",hello,world,test!"sv };
            const auto& out = split(in, ","sv);
            REQUIRE_EQ(out.size(), 3);
            CHECK_EQ(out[0], "hello");
            CHECK_EQ(out[1], "world");
            CHECK_EQ(out[2], "test!");
        }

        SUBCASE("trailing delimiter")
        {
            const std::string_view in{ "hello,world,test!,"sv };
            const auto& out = split(in, ","sv);
            REQUIRE_EQ(out.size(), 3);
            CHECK_EQ(out[0], "hello");
            CHECK_EQ(out[1], "world");
            CHECK_EQ(out[2], "test!");
        }
    }

    TEST_CASE("lazy string splitting")
    {
        const auto collect = [](const std::string_view str, const std::string_view delimiter) {
            std::vector<std::string_view> parts;
            malloy::for_each_split(str, delimiter, [&parts](const std::string_view part) { parts.emplace_back(part); });
            return parts;
        };

        CHECK(collect("", "&").empty());
        CHECK(collect("&&&&", "&").empty());
        CHECK_EQ(collect("foo", ""), std::vector<std::string_view>{ "foo" });
        CHECK_EQ(collect("a=1&b=2", "&"), std::vector<std::string_view>{ "a=1", "b=2" });
        CHECK_EQ(collect("&&a=1&&&b=2&", "&"), std::vector<std::string_view>{ "a=1", "b=2" });
        CHECK_EQ(collect("foo\r\nbar\r\n\r\nbaz", "\r\n"), std::vector<std::string_view>{ "foo", "bar", "baz" });
    }

    TEST_CASE("URL decoding")
    {
        /**
         * Performs URL decoding and checks against expected output.
         */
        auto test = [](std::string&& input, const std::string& expected_output)
        {
            REQUIRE_NOTHROW(url_decode(input));
            CHECK_EQ(input, expected_output);
        };

        SUBCASE("empty")
        {
            test("", "");
        }

        SUBCASE("no replacement needed")
        {
            test("nothing to do here", "nothing to do here");
        }

        SUBCASE("regular")
        {
            test("some%25thi%3Eng%20here%3f", "some%thi>ng here?");
        }

        SUBCASE("incomplete sequence")
        {
            test("%", "%");
            test("foo%", "foo%");
            test("foo%2", "foo%2");
            test("%2%41", "%2A");
        }

        SUBCASE("invalid sequence")
        {
            test("foo%zz", "foo%zz");
            test("%4g%41", "%4gA");
        }
    }
}
