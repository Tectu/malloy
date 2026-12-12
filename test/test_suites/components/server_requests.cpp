#include "../../test.hpp"
#include "../../tls_data.hpp"

#include <malloy/server/routing_context.hpp>
#include <malloy/server/routing/router.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/write.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>

namespace ms = malloy::server;

namespace
{
    constexpr auto addr = "127.0.0.1";

    /**
     * Sends raw data to the server and returns everything received until the server closes the connection (or a timeout).
     */
    std::string
    raw_request(const std::uint16_t port, const std::string_view data, const std::string_view data_delayed = { })
    {
        boost::asio::ip::tcp::iostream s;
        s.expires_after(std::chrono::seconds(1));
        s.connect(addr, std::to_string(port));
        s << data;
        s.flush();

        if (!data_delayed.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            s << data_delayed;
            s.flush();
        }

        return { std::istreambuf_iterator<char>(s), { } };
    }

    std::size_t
    count_responses(const std::string_view str)
    {
        std::size_t cnt = 0;
        for (auto pos = str.find("HTTP/1.1 "); pos != std::string_view::npos; pos = str.find("HTTP/1.1 ", pos + 1))
            cnt++;

        return cnt;
    }

    ms::routing_context
    make_ctx(const std::uint16_t port, const std::uint64_t body_limit = 10'000)
    {
        ms::routing_context::config cfg;
        cfg.request_body_limit = body_limit;
        cfg.logger = spdlog::default_logger();
        cfg.connection_logger = spdlog::default_logger();
        cfg.interface = addr;
        cfg.port = port;

        return ms::routing_context{cfg};
    }

    const auto deny_policy = [](const auto&) -> std::optional<malloy::http::response<>> {
        return malloy::http::response<>{ malloy::http::status::unauthorized };
    };
}

TEST_SUITE("server - requests")
{
    TEST_CASE("request body is never interpreted as a new request")
    {
        constexpr std::uint16_t port = 55130;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::get, "/ok", [](auto&&) {
            return malloy::http::generator::ok();
        });
        auto session = start(std::move(ctx));

        constexpr std::string_view smuggled = "GET /ok HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";
        const std::string req =
            "POST /unknown HTTP/1.1\r\n"
            "Host: x\r\n"
            "Content-Length: " + std::to_string(smuggled.size()) + "\r\n"
            "\r\n";

        // Send the body separately so that it's not already in the buffer when the header gets parsed
        const auto resp = raw_request(port, req, smuggled);
        CHECK_EQ(count_responses(resp), 1);
        CHECK(resp.starts_with("HTTP/1.1 400"));
    }

    TEST_CASE("pipelined requests are all handled")
    {
        constexpr std::uint16_t port = 55131;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::get, "/ok", [](auto&&) {
            return malloy::http::generator::ok();
        });
        auto session = start(std::move(ctx));

        const auto resp = raw_request(
            port,
            "GET /ok HTTP/1.1\r\nHost: x\r\n\r\n"
            "GET /ok HTTP/1.1\r\nHost: x\r\n\r\n"
            "GET /ok HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n"
        );
        CHECK_EQ(count_responses(resp), 3);
    }

    TEST_CASE("access policies can not be bypassed")
    {
        constexpr std::uint16_t port = 55132;

        // Create some files to serve
        const auto doc_root = std::filesystem::temp_directory_path() / "malloy-test-policies";
        std::filesystem::create_directories(doc_root / "secret");
        std::ofstream{ doc_root / "secret" / "flag.txt" } << "flag";
        std::ofstream{ doc_root / "private.txt" } << "private";
        std::ofstream{ doc_root / "public.txt" } << "public";

        auto ctx = make_ctx(port);
        ctx.router().add_policy("/secret/.*", deny_policy);
        ctx.router().add_policy("/private\\.txt", deny_policy);
        ctx.router().add_file_serving("/", doc_root);
        auto session = start(std::move(ctx));

        const auto get = [](const std::string_view target) {
            return raw_request(port, "GET " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\n\r\n");
        };

        CHECK(get("/public.txt").starts_with("HTTP/1.1 200"));

        for (const std::string_view target : { "/secret/flag.txt", "//secret/flag.txt", "/./secret/flag.txt", "/secret//flag.txt", "/private.txt", "/private.txt?", "/private.txt?foo=bar", "//private.txt" }) {
            CAPTURE(target);
            CHECK(get(target).starts_with("HTTP/1.1 401"));
        }

        std::filesystem::remove_all(doc_root);
    }

    TEST_CASE("access policies apply to websocket upgrades")
    {
        constexpr std::uint16_t port = 55133;

        bool handler_invoked = false;

        auto ctx = make_ctx(port);
        ctx.router().add_policy("/ws", deny_policy);
        ctx.router().add_websocket("/ws", [&](const auto&, const auto&) {
            handler_invoked = true;
        });
        auto session = start(std::move(ctx));

        const auto resp = raw_request(
            port,
            "GET /ws HTTP/1.1\r\n"
            "Host: x\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
            "Sec-WebSocket-Version: 13\r\n"
            "\r\n"
        );
        CHECK(resp.starts_with("HTTP/1.1 401"));
        CHECK_FALSE(handler_invoked);
    }

    TEST_CASE("request body limit")
    {
        constexpr std::uint16_t port = 55134;

        auto ctx = make_ctx(port, 100);
        ctx.router().add(malloy::http::method::post, "/echo", [](const auto& req) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.body() = req.body();
            return resp;
        });
        auto session = start(std::move(ctx));

        const auto post = [](const std::size_t size) {
            return raw_request(port, "POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: " + std::to_string(size) + "\r\n\r\n" + std::string(size, 'a'));
        };

        CHECK(post(100).starts_with("HTTP/1.1 200"));
        CHECK(post(101).starts_with("HTTP/1.1 413"));
    }

    TEST_CASE("header injection")
    {
        constexpr std::uint16_t port = 55137;

        // Returns the URL decoded query string
        const auto query = [](const auto& req) {
            const std::string_view target = req.target();
            std::string str{ target.substr(target.find('?') + 1) };
            malloy::url_decode(str);
            return str;
        };

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::get, "/cookie.*", [query](const auto& req) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.add_cookie({ .name = "foo", .value = query(req) });
            return resp;
        });
        ctx.router().add(malloy::http::method::get, "/redirect.*", [query](const auto& req) {
            return malloy::http::generator::redirect(malloy::http::status::found, query(req));
        });
        auto session = start(std::move(ctx));

        for (const std::string_view target : { "/cookie?foo%0d%0aInjected:%20yes", "/redirect?/foo%0d%0aInjected:%20yes" }) {
            CAPTURE(target);

            const auto resp = raw_request(port, "GET " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\n\r\n");
            CHECK(resp.starts_with("HTTP/1.1 500"));
            CHECK_EQ(resp.find("Injected"), std::string::npos);
        }
    }

#if MALLOY_FEATURE_TLS
    TEST_CASE("plain connections on TLS listener")
    {
        constexpr std::string_view req = "GET /ok HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n";

        const auto start_server = [](const std::uint16_t port, const bool allow_plain) {
            ms::routing_context::config cfg;
            cfg.logger = spdlog::default_logger();
            cfg.connection_logger = spdlog::default_logger();
            cfg.interface = addr;
            cfg.port = port;
            cfg.allow_plain = allow_plain;

            ms::routing_context ctx{cfg};
            REQUIRE(ctx.init_tls(std::string{ malloy::tests::embedded::tls_cert }, std::string{ malloy::tests::embedded::tls_key }));
            ctx.router().add(malloy::http::method::get, "/ok", [](auto&&) {
                return malloy::http::generator::ok();
            });

            return start(std::move(ctx));
        };

        SUBCASE("rejected by default")
        {
            constexpr std::uint16_t port = 55135;
            auto session = start_server(port, false);

            CHECK(raw_request(port, req).empty());
        }

        SUBCASE("accepted if allowed")
        {
            constexpr std::uint16_t port = 55136;
            auto session = start_server(port, true);

            CHECK(raw_request(port, req).starts_with("HTTP/1.1 200"));
        }
    }
#endif

    TEST_CASE("no body in response to HEAD request")
    {
        constexpr std::uint16_t port = 55138;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::head, "/", [](auto&&) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.body() = "this is the body";
            return resp;
        });
        auto session = start(std::move(ctx));

        const auto resp = raw_request(port, "HEAD / HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        REQUIRE(resp.starts_with("HTTP/1.1 200"));
        CHECK_NE(resp.find("Content-Length: 16\r\n"), std::string::npos);
        CHECK(resp.ends_with("\r\n\r\n"));
    }

    TEST_CASE("file serving")
    {
        constexpr std::uint16_t port = 55139;

        const auto doc_root = std::filesystem::temp_directory_path() / "malloy-test-file-serving";
        std::filesystem::remove_all(doc_root);
        std::filesystem::create_directories(doc_root);
        std::ofstream{ doc_root / "file.txt" } << "file content";

        auto ctx = make_ctx(port);
        ctx.router().add_file_serving("/", doc_root);
        auto session = start(std::move(ctx));

        const auto request = [](const std::string_view method, const std::string_view target) {
            return raw_request(port, std::string{ method } + " " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        };

        SUBCASE("GET")
        {
            const auto resp = request("GET", "/file.txt");
            CHECK(resp.starts_with("HTTP/1.1 200"));
            CHECK(resp.ends_with("file content"));
        }

        SUBCASE("HEAD")
        {
            const auto resp = request("HEAD", "/file.txt");
            CHECK(resp.starts_with("HTTP/1.1 200"));
            CHECK(resp.ends_with("\r\n\r\n"));
        }

        SUBCASE("other methods")
        {
            for (const auto method : { "POST", "PUT", "DELETE", "PATCH" }) {
                const auto resp = request(method, "/file.txt");
                CHECK_FALSE(resp.starts_with("HTTP/1.1 200"));
                CHECK_EQ(resp.find("file content"), std::string::npos);
            }
        }

        std::filesystem::remove_all(doc_root);
    }

    TEST_CASE("sub-router matching")
    {
        constexpr std::uint16_t port = 55140;

        const auto respond_with = [](std::string body) {
            return [body = std::move(body)](auto&&) {
                malloy::http::response<> resp{ malloy::http::status::ok };
                resp.body() = body;
                return resp;
            };
        };

        auto ctx = make_ctx(port);
        {
            auto api = std::make_unique<ms::router>();
            api->add(malloy::http::method::get, "/x", respond_with("api"));

            auto api_v2 = std::make_unique<ms::router>();
            api_v2->add(malloy::http::method::get, "/x", respond_with("api-v2"));

            ctx.router().add_subrouter("/api", std::move(api));
            ctx.router().add_subrouter("/api/v2", std::move(api_v2));
            ctx.router().add(malloy::http::method::get, "/apix", respond_with("main"));
        }
        auto session = start(std::move(ctx));

        const auto get = [](const std::string_view target) {
            return raw_request(port, "GET " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        };

        CHECK(get("/api/x").ends_with("\r\n\r\napi"));
        CHECK(get("/api/v2/x").ends_with("\r\n\r\napi-v2"));
        CHECK(get("/apix").ends_with("\r\n\r\nmain"));
    }

    TEST_CASE("connection is closed if requested by client")
    {
        constexpr std::uint16_t port = 55144;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::get, "/ok", [](auto&&) {
            return malloy::http::generator::ok();
        });
        auto session = start(std::move(ctx));

        // Don't close our side of the connection, the server has to do it.
        boost::asio::io_context ioc;
        boost::asio::ip::tcp::socket socket{ ioc };
        socket.connect({ boost::asio::ip::make_address(addr), port });
        boost::asio::write(socket, boost::asio::buffer(std::string_view{ "GET /ok HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n" }));

        std::string resp;
        boost::system::error_code ec;
        boost::asio::read(socket, boost::asio::dynamic_buffer(resp), ec);  // Returns once the server closes the connection
        CHECK_EQ(ec, boost::asio::error::eof);
        CHECK(resp.starts_with("HTTP/1.1 200"));
        CHECK_NE(resp.find("Connection: close\r\n"), std::string::npos);
    }

    TEST_CASE("connection is not reset while client is still sending")
    {
        constexpr std::uint16_t port = 55145;

        auto ctx = make_ctx(port);
        auto session = start(std::move(ctx));

        boost::asio::io_context ioc;
        boost::asio::ip::tcp::socket socket{ ioc };
        socket.connect({ boost::asio::ip::make_address(addr), port });
        boost::asio::write(socket, boost::asio::buffer(std::string_view{ "POST /unknown HTTP/1.1\r\nHost: x\r\nContent-Length: 20\r\n\r\n" }));

        // The server responds and closes the connection without reading the body
        std::string resp;
        boost::system::error_code ec;
        boost::asio::read(socket, boost::asio::dynamic_buffer(resp), ec);
        CHECK_EQ(ec, boost::asio::error::eof);
        CHECK(resp.starts_with("HTTP/1.1 400"));

        // Send the body afterwards. If the server closed its socket already, its TCP stack answers with a reset. On some
        // platforms (eg. Windows) a reset makes the client discard any response it already received but not yet read.
        for (int i = 0; i < 2; i++) {
            boost::asio::write(socket, boost::asio::buffer(std::string_view{ "0123456789" }), ec);
            CHECK_FALSE(ec);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}
