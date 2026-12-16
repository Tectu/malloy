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

            // Valid: With parameters
            CHECK_EQ(form::encoding_from_string("application/x-www-form-urlencoded; charset=UTF-8"),    form::encoding::url);
            CHECK_EQ(form::encoding_from_string("multipart/form-data; boundary=abc"),                   form::encoding::multipart);
            CHECK_EQ(form::encoding_from_string("Text/Plain;charset=utf-8"),                            form::encoding::plain);

            // Invalid
            CHECK_EQ(form::encoding_from_string(""),    std::nullopt);
            CHECK_EQ(form::encoding_from_string("abc"), std::nullopt);
            CHECK_EQ(form::encoding_from_string("text/plain2"), std::nullopt);
            CHECK_EQ(form::encoding_from_string("text/html; note=multipart/form-data"), std::nullopt);
        }
    }

    TEST_CASE("parsing")
    {
        using namespace malloy::html;

        const auto parse = [](const std::string_view content_type, std::string body) {
            malloy::http::request<> req;
            req.set(malloy::http::field::content_type, content_type);
            req.body() = std::move(body);

            return form::parse(req);
        };

        SUBCASE("urlencoded")
        {
            const auto data = parse("application/x-www-form-urlencoded", "name=John+Doe&empty=&enc%20key=a%3Db%2Bc&flag&=nameless&last=%C3%A4");
            REQUIRE(data);
            REQUIRE_EQ(data->fields.size(), 5);

            // A '+' is a space, an encoded one is not
            CHECK_EQ(data->content("name"), "John Doe");
            CHECK_EQ(data->content("enc key"), "a=b+c");
            CHECK_EQ(data->content("last"), "\xC3\xA4");

            // Fields without value are not dropped
            CHECK(data->has_data("empty"));
            CHECK_FALSE(data->has_content("empty"));
            CHECK(data->has_data("flag"));
            CHECK_FALSE(data->has_content("flag"));
        }

        SUBCASE("plain")
        {
            const auto data = parse("text/plain", "name=John Doe\r\nformula=1+1=2\r\nempty=\r\nnot a field\r\n");
            REQUIRE(data);
            REQUIRE_EQ(data->fields.size(), 3);

            // Nothing is encoded here
            CHECK_EQ(data->content("name"), "John Doe");
            CHECK_EQ(data->content("formula"), "1+1=2");
            CHECK(data->has_data("empty"));
            CHECK_FALSE(data->has_content("empty"));
        }

        SUBCASE("multipart")
        {
            const auto data = parse(
                "multipart/form-data;boundary=\"abc\"",
                "--abc\r\n"
                "Content-Disposition: form-data; name=\"text\"\r\n"
                "\r\n"
                "foo\r\n"
                "--abc\r\n"
                "Content-Disposition: form-data; filename=\"my; file.txt\"; name=\"upload\"\r\n"
                "Content-Type: text/plain\r\n"
                "\r\n"
                "file content\r\n"
                "--abc--\r\n"
            );
            REQUIRE(data);
            REQUIRE_EQ(data->fields.size(), 2);

            CHECK_EQ(data->content("text"), "foo");

            const auto upload = data->field_by_name("upload");
            REQUIRE(upload);
            CHECK_EQ(upload->filename, "my; file.txt");
            CHECK_EQ(upload->type, "text/plain");
            CHECK_EQ(upload->content, "file content");
        }

        SUBCASE("no or unknown content type")
        {
            CHECK_FALSE(parse("application/json", "name=value"));

            malloy::http::request<> req;
            req.body() = "name=value";
            CHECK_FALSE(form::parse(req));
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
