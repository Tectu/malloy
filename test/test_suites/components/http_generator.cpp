#include "../../test.hpp"

#include <malloy/core/http/generator.hpp>

#include <filesystem>
#include <fstream>
#include <string>

using namespace malloy::http;

TEST_SUITE("components - http - generator")
{

    TEST_CASE("built-in responses")
    {
        SUBCASE("400 - bad request")
        {
            auto r = generator::bad_request("foobar");

            CHECK_EQ(r.status(), status::bad_request);
            CHECK_EQ(static_cast<int>(r.status()), 400);
            CHECK_EQ(r.body(), "foobar");
            CHECK_EQ(r[field::content_type], "text/plain; charset=utf-8");   // Contains user input, must not be rendered as HTML
        }

        SUBCASE("404 - not found")
        {
            auto r = generator::not_found("foobar");

            CHECK_EQ(r.status(), status::not_found);
            CHECK_EQ(static_cast<int>(r.status()), 404);
            CHECK_EQ(r.body(), "The resource 'foobar' was not found.");
            CHECK_EQ(r[field::content_type], "text/plain; charset=utf-8");   // Contains user input, must not be rendered as HTML
        }

        SUBCASE("500 - server error")
        {
            auto r = generator::server_error("foobar");

            CHECK_EQ(r.status(), status::internal_server_error);
            CHECK_EQ(static_cast<int>(r.status()), 500);
            CHECK_EQ(r.body(), "An error occurred: 'foobar'");
            CHECK_EQ(r[field::content_type], "text/plain; charset=utf-8");   // Contains user input, must not be rendered as HTML
        }
    }

    TEST_CASE("file")
    {
        // Create a storage base path containing a single file
        const auto tmp = std::filesystem::temp_directory_path() / "malloy_test_http_generator_file";
        const auto base = tmp / "base";
        std::filesystem::remove_all(tmp);
        std::filesystem::create_directories(base);
        std::ofstream{ base / "index.html" } << "inside";
        std::ofstream{ tmp / "secret.txt" } << "outside";

        SUBCASE("serves file inside storage base path")
        {
            auto r = generator::file(base, "/index.html");

            REQUIRE(std::holds_alternative<response<boost::beast::http::file_body>>(r));
            CHECK_EQ(std::get<response<boost::beast::http::file_body>>(r).status(), status::ok);
        }

        SUBCASE("rejects relative path traversal")
        {
            auto r = generator::file(base, "/../secret.txt");

            REQUIRE(std::holds_alternative<response<boost::beast::http::string_body>>(r));
            CHECK_EQ(std::get<response<boost::beast::http::string_body>>(r).status(), status::bad_request);
        }

        SUBCASE("rejects relative path traversal in any segment")
        {
            std::filesystem::create_directories(base / "sub");

            for (const auto& p : { "/sub/../index.html", "/sub/..", "..", "/sub/../../secret.txt" }) {
                auto r = generator::file(base, p);

                REQUIRE(std::holds_alternative<response<boost::beast::http::string_body>>(r));
                CHECK_EQ(std::get<response<boost::beast::http::string_body>>(r).status(), status::bad_request);
            }
        }

        SUBCASE("serves file with dots in its name")
        {
            std::ofstream{ base / "a..b.html" } << "inside";
            std::ofstream{ base / "c...html" } << "inside";

            for (const auto& p : { "/a..b.html", "/c...html" }) {
                auto r = generator::file(base, p);

                REQUIRE(std::holds_alternative<response<boost::beast::http::file_body>>(r));
                CHECK_EQ(std::get<response<boost::beast::http::file_body>>(r).status(), status::ok);
            }
        }

        SUBCASE("path the file system refuses")
        {
            // Longer than any file name can be
            generator::file_response r;
            CHECK_NOTHROW(r = generator::file(base, "/" + std::string(5000, 'a')));

            REQUIRE(std::holds_alternative<response<boost::beast::http::string_body>>(r));
            CHECK_EQ(std::get<response<boost::beast::http::string_body>>(r).status(), status::not_found);
        }

        SUBCASE("rejects NUL bytes")
        {
            using namespace std::string_view_literals;

            for (const auto p : { "/index.html\0"sv, "/index.html\0.png"sv, "/\0/index.html"sv }) {
                auto r = generator::file(base, p);

                REQUIRE(std::holds_alternative<response<boost::beast::http::string_body>>(r));
                CHECK_EQ(std::get<response<boost::beast::http::string_body>>(r).status(), status::bad_request);
            }
        }

        SUBCASE("does not percent-decode")
        {
            std::ofstream{ base / "100%25.html" } << "inside";

            auto r = generator::file(base, "/100%25.html");
            REQUIRE(std::holds_alternative<response<boost::beast::http::file_body>>(r));
        }

        SUBCASE("rejects absolute path escaping storage base path")
        {
            for (const auto& p : { "//", "///" }) {
                auto r = generator::file(base, p + (tmp / "secret.txt").relative_path().generic_string());

                REQUIRE(std::holds_alternative<response<boost::beast::http::string_body>>(r));
                CHECK_EQ(std::get<response<boost::beast::http::string_body>>(r).status(), status::not_found);
            }
        }

        SUBCASE("does not serve hidden files")
        {
            std::filesystem::create_directories(base / ".git");
            std::ofstream{ base / ".git" / "config" } << "hidden";
            std::ofstream{ base / ".env" } << "hidden";

            for (const auto& p : { "/.env", "/.git/config", "/./.env" }) {
                auto r = generator::file(base, p);

                REQUIRE(std::holds_alternative<response<boost::beast::http::string_body>>(r));
                CHECK_EQ(std::get<response<boost::beast::http::string_body>>(r).status(), status::not_found);
            }
        }

        SUBCASE("serves .well-known")
        {
            std::filesystem::create_directories(base / ".well-known");
            std::ofstream{ base / ".well-known" / "security.txt" } << "contact";

            auto r = generator::file(base, "/.well-known/security.txt");
            REQUIRE(std::holds_alternative<response<boost::beast::http::file_body>>(r));
            CHECK_EQ(std::get<response<boost::beast::http::file_body>>(r).status(), status::ok);
        }

        SUBCASE("symlinks")
        {
            std::filesystem::create_directories(tmp / "dir");
            std::ofstream{ tmp / "dir" / "secret.txt" } << "outside";

            // Creating symlinks requires special privileges on Windows
            std::error_code ec;
            std::filesystem::create_symlink(tmp / "secret.txt", base / "link_outside.txt", ec);
            if (ec) {
                MESSAGE("cannot create symlinks, skipping: " << ec.message());
                return;
            }
            std::filesystem::create_directory_symlink(tmp / "dir", base / "dir_outside");
            std::filesystem::create_symlink(base / "index.html", base / "link_inside.html");

            for (const auto& p : { "/link_outside.txt", "/dir_outside/secret.txt" }) {
                auto r = generator::file(base, p);

                REQUIRE(std::holds_alternative<response<boost::beast::http::string_body>>(r));
                CHECK_EQ(std::get<response<boost::beast::http::string_body>>(r).status(), status::not_found);
            }

            auto r = generator::file(base, "/link_inside.html");
            REQUIRE(std::holds_alternative<response<boost::beast::http::file_body>>(r));
            CHECK_EQ(std::get<response<boost::beast::http::file_body>>(r).status(), status::ok);
        }

        std::filesystem::remove_all(tmp);
    }

}
