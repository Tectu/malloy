#include "../../test.hpp"

#include <malloy/core/html/form.hpp>
#include <malloy/core/html/form_renderer.hpp>

#include <algorithm>

using namespace malloy;

TEST_SUITE("components - html - form")
{

    TEST_CASE("encodings")
    {
        using namespace malloy::html;

        SUBCASE("to string")
        {
            CHECK_EQ(form::encoding_to_string(form::encoding::url),         "application/x-www-form-urlencoded");
            CHECK_EQ(form::encoding_to_string(form::encoding::multipart),   "multipart/form-data");
            CHECK_EQ(form::encoding_to_string(form::encoding::plain),       "text/plain");
        }

        SUBCASE("from string")
        {
            // Valid
            CHECK_EQ(form::encoding_from_string("application/x-www-form-urlencoded"),   form::encoding::url);
            CHECK_EQ(form::encoding_from_string("multipart/form-data"),                 form::encoding::multipart);
            CHECK_EQ(form::encoding_from_string("text/plain"),                          form::encoding::plain);

            // Invalid
            CHECK_EQ(form::encoding_from_string(""),    std::nullopt);
            CHECK_EQ(form::encoding_from_string("abc"), std::nullopt);
        }
    }

    TEST_CASE("rendering escapes values")
    {
        using namespace malloy::html;

        form f{ malloy::http::method::post, "/form", form::encoding::url };
        f.add_field({ .name = "username", .type = "text" });

        form_data fd;
        fd.fields.push_back({ .name = "username", .content = "\"><script>alert(1)</script>" });
        f.populate(fd);

        const auto html = form_renderer_basic{}.render(f);
        CHECK_EQ(html.find("<script>"), std::string::npos);
        CHECK_NE(html.find("value=\"&quot;&gt;&lt;script&gt;alert(1)&lt;/script&gt;\""), std::string::npos);
    }

    TEST_CASE("populating does not fill in password fields")
    {
        using namespace malloy::html;

        form f{ malloy::http::method::post, "/form", form::encoding::url };
        f.add_field({ .name = "username", .type = "text" });
        f.add_field({ .name = "password", .type = "password" });

        form_data fd;
        fd.fields.push_back({ .name = "username", .content = "user" });
        fd.fields.push_back({ .name = "password", .content = "secret" });
        f.populate(fd);

        const auto value = [&f](const std::string_view name) {
            const auto fields = f.fields();
            const auto it = std::ranges::find(fields, name, &form_field::name);
            REQUIRE(it != std::cend(fields));
            return it->value;
        };
        CHECK_EQ(value("username"), "user");
        CHECK(value("password").empty());
    }

}
