#include "../../coroutine_executor.hpp"
#include "../../test.hpp"
#include "../../tls_data.hpp"

#include <malloy/client/controller.hpp>
#include <malloy/server/routing_context.hpp>
#include <malloy/server/routing/router.hpp>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/write.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <variant>
#include <vector>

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

    /**
     * Suspends the calling coroutine.
     */
    malloy::awaitable<void>
    sleep_for(const std::chrono::milliseconds duration)
    {
        boost::asio::steady_timer timer{ co_await boost::asio::this_coro::executor, duration };
        co_await timer.async_wait(boost::asio::use_awaitable);
    }

    /**
     * A response with a body.
     */
    malloy::http::response<>
    make_response(std::string body)
    {
        malloy::http::response<> resp{ malloy::http::status::ok };
        resp.body() = std::move(body);

        return resp;
    }
}

TEST_SUITE("server - requests")
{
    TEST_CASE("request body is never interpreted as a new request")
    {
        constexpr std::uint16_t port = 25130;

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
        CHECK(resp.starts_with("HTTP/1.1 404"));
    }

    TEST_CASE("pipelined requests are all handled")
    {
        constexpr std::uint16_t port = 25131;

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
        constexpr std::uint16_t port = 25132;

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

        for (const std::string_view target : { "/secret/flag.txt", "//secret/flag.txt", "/./secret/flag.txt", "/secret//flag.txt", "/private.txt", "/private.txt?", "/private.txt?foo=bar", "//private.txt", "/%70rivate.txt", "/secret/%66lag.txt", "/secret%2Fflag.txt" }) {
            CAPTURE(target);
            CHECK(get(target).starts_with("HTTP/1.1 401"));
        }

        // Whatever passes the policies in another way must not end up at the protected files
        for (const std::string_view target : { "/private.txt%00", "/private.txt%00.txt", "/secret/flag.txt%00" }) {
            CAPTURE(target);

            const auto resp = get(target);
            CHECK_FALSE(resp.starts_with("HTTP/1.1 200"));
            CHECK_FALSE(resp.ends_with("private"));
            CHECK_FALSE(resp.ends_with("flag"));
        }

        std::filesystem::remove_all(doc_root);
    }

    TEST_CASE("access policies apply to websocket upgrades")
    {
        constexpr std::uint16_t port = 25133;

        bool handler_invoked = false;

        auto ctx = make_ctx(port);
        ctx.router().add_policy("/ws", deny_policy);
        ctx.router().add_websocket("/ws", [&](const auto&, const auto&) -> malloy::awaitable<void> {
            handler_invoked = true;
            co_return;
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

    TEST_CASE("websocket upgrade without endpoint is answered")
    {
        constexpr std::uint16_t port = 25163;

        const auto handler = [](const auto& req, const auto& conn) -> malloy::awaitable<void> {
            // Dropping the connection right after the handshake makes the server close the socket
            co_await conn->accept(req);
        };

        auto ctx = make_ctx(port);
        {
            auto sub = std::make_unique<ms::router>();
            sub->add_websocket("/ws", handler);

            ctx.router().add_websocket("/ws", handler);
            ctx.router().add_subrouter("/sub", std::move(sub));
        }
        auto session = start(std::move(ctx));

        const auto upgrade = [](const std::string_view target) {
            return raw_request(
                port,
                "GET " + std::string{ target } + " HTTP/1.1\r\n"
                "Host: x\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                "Sec-WebSocket-Version: 13\r\n"
                "\r\n"
            );
        };

        // The client gets a response instead of a closed connection
        CHECK(upgrade("/unknown").starts_with("HTTP/1.1 404"));
        CHECK(upgrade("/sub/unknown").starts_with("HTTP/1.1 404"));
        CHECK(upgrade("/sub").starts_with("HTTP/1.1 404"));

        // The endpoints are not affected
        CHECK(upgrade("/ws").starts_with("HTTP/1.1 101"));
        CHECK(upgrade("/ws?foo=bar").starts_with("HTTP/1.1 101"));
        CHECK(upgrade("/sub/ws").starts_with("HTTP/1.1 101"));
    }

    TEST_CASE("websocket upgrade response carries the agent string")
    {
        constexpr std::uint16_t port = 25153;

        auto ctx = make_ctx(port);
        ctx.router().add_websocket("/ws", [&](const auto& req, const auto& conn) -> malloy::awaitable<void> {
            // Dropping the connection right after the handshake makes the server close the socket
            co_await conn->accept(req);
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
        CHECK(resp.starts_with("HTTP/1.1 101"));
        CHECK_NE(resp.find("Server: malloy\r\n"), std::string::npos);
    }

    TEST_CASE("access policies can be coroutines")
    {
        constexpr std::uint16_t port = 25152;

        using namespace std::chrono_literals;

        bool handler_invoked = false;

        auto ctx = make_ctx(port);
        ctx.router().add_policy("/denied.*", [](const auto&) -> malloy::awaitable<std::optional<malloy::http::response<>>> {
            co_await sleep_for(20ms);

            co_return malloy::http::response<>{ malloy::http::status::unauthorized };
        });
        ctx.router().add_policy("/allowed", [](const auto& header) -> malloy::awaitable<std::optional<malloy::http::response<>>> {
            co_await sleep_for(20ms);

            // The header needs to be still alive after resuming
            if (header.target() != "/allowed")
                co_return malloy::http::response<>{ malloy::http::status::internal_server_error };

            co_return std::nullopt;
        });
        ctx.router().add(malloy::http::method::get, "/(denied|allowed)", [](const auto&) {
            return make_response("handler");
        });
        ctx.router().add_websocket("/denied-ws", [&](const auto&, const auto&) -> malloy::awaitable<void> {
            handler_invoked = true;
            co_return;
        });
        auto session = start(std::move(ctx));

        const auto get = [](const std::string_view target) {
            return raw_request(port, "GET " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        };

        SUBCASE("rejecting a request")
        {
            const auto resp = get("/denied");
            CHECK(resp.starts_with("HTTP/1.1 401"));
            CHECK_EQ(resp.find("handler"), std::string::npos);
        }

        SUBCASE("letting a request pass")
        {
            const auto resp = get("/allowed");
            CHECK(resp.starts_with("HTTP/1.1 200"));
            CHECK(resp.ends_with("\r\n\r\nhandler"));
        }

        SUBCASE("rejecting a websocket upgrade")
        {
            const auto resp = raw_request(
                port,
                "GET /denied-ws HTTP/1.1\r\n"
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
    }

    TEST_CASE("request body limit")
    {
        constexpr std::uint16_t port = 25134;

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

    TEST_CASE("request body limit [chunked]")
    {
        constexpr std::uint16_t port = 25146;

        auto ctx = make_ctx(port, 100);
        ctx.router().add(malloy::http::method::post, "/echo", [](const auto& req) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.body() = req.body();
            return resp;
        });
        auto session = start(std::move(ctx));

        // Without a Content-Length the limit can only be enforced while reading the body
        const auto post = [](const std::size_t size) {
            std::ostringstream chunk_size;
            chunk_size << std::hex << size;

            return raw_request(
                port,
                "POST /echo HTTP/1.1\r\nHost: x\r\nTransfer-Encoding: chunked\r\nConnection: close\r\n\r\n" +
                chunk_size.str() + "\r\n" + std::string(size, 'a') + "\r\n0\r\n\r\n"
            );
        };

        const auto resp_ok = post(100);
        CHECK(resp_ok.starts_with("HTTP/1.1 200"));
        CHECK(resp_ok.ends_with(std::string(100, 'a')));

        const auto resp_too_large = post(101);
        CHECK(resp_too_large.starts_with("HTTP/1.1 413"));
        CHECK_EQ(count_responses(resp_too_large), 1);
    }

    TEST_CASE("consecutive requests on the same connection")
    {
        constexpr std::uint16_t port = 25147;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::post, "/echo", [](const auto& req) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.body() = req.body();
            return resp;
        });
        auto session = start(std::move(ctx));

        boost::asio::io_context ioc;
        boost::asio::ip::tcp::socket socket{ ioc };
        socket.connect({ boost::asio::ip::make_address(addr), port });

        // Each request is only sent after the response to the previous one arrived
        boost::beast::flat_buffer buffer;
        for (const std::string_view body : { "first", "second", "third" }) {
            CAPTURE(body);

            boost::asio::write(socket, boost::asio::buffer("POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + std::string{ body }));

            boost::beast::http::response<boost::beast::http::string_body> resp;
            boost::system::error_code ec;
            boost::beast::http::read(socket, buffer, resp, ec);
            REQUIRE_FALSE(ec);
            CHECK_EQ(resp.result(), malloy::http::status::ok);
            CHECK_EQ(resp.body(), body);
            CHECK(resp.keep_alive());
        }
    }

    TEST_CASE("pipelined request following a request body")
    {
        constexpr std::uint16_t port = 25148;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::post, "/echo", [](const auto& req) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.body() = req.body();
            return resp;
        });
        ctx.router().add(malloy::http::method::get, "/ok", [](auto&&) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.body() = "second";
            return resp;
        });
        auto session = start(std::move(ctx));

        // The data following the body must not be lost
        const auto resp = raw_request(
            port,
            "POST /echo HTTP/1.1\r\nHost: x\r\nContent-Length: 5\r\n\r\nfirst"
            "GET /ok HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n"
        );
        CHECK_EQ(count_responses(resp), 2);
        CHECK_NE(resp.find("\r\n\r\nfirstHTTP/1.1 200"), std::string::npos);
        CHECK(resp.ends_with("\r\n\r\nsecond"));
    }

    TEST_CASE("connections are accepted after a client reset its connection")
    {
        constexpr std::uint16_t port = 25149;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::get, "/ok", [](auto&&) {
            return malloy::http::generator::ok();
        });
        auto session = start(std::move(ctx));

        // Closing with a zero linger timeout sends a reset instead of a regular close
        boost::asio::io_context ioc;
        for (int i = 0; i < 5; i++) {
            boost::asio::ip::tcp::socket socket{ ioc };
            socket.connect({ boost::asio::ip::make_address(addr), port });
            socket.set_option(boost::asio::socket_base::linger{ true, 0 });
            socket.close();
        }

        CHECK(raw_request(port, "GET /ok HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n").starts_with("HTTP/1.1 200"));
    }

    TEST_CASE("header injection")
    {
        constexpr std::uint16_t port = 25137;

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
    TEST_CASE("invalid certificate or key is reported, not thrown")
    {
        auto ctx = make_ctx(25169);

        CHECK_FALSE(ctx.init_tls(std::string{ "this is not a certificate" }, std::string{ malloy::tests::embedded::tls_key }));
        CHECK_FALSE(ctx.init_tls(std::string{ malloy::tests::embedded::tls_cert }, std::string{ "this is not a key" }));
        CHECK_FALSE(ctx.init_tls(std::filesystem::path{ "/this/file/does/not/exist.cert" }, std::filesystem::path{ "/this/file/does/not/exist.key" }));
        CHECK(ctx.init_tls(std::string{ malloy::tests::embedded::tls_cert }, std::string{ malloy::tests::embedded::tls_key }));
    }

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
            constexpr std::uint16_t port = 25135;
            auto session = start_server(port, false);

            CHECK(raw_request(port, req).empty());
        }

        SUBCASE("accepted if allowed")
        {
            constexpr std::uint16_t port = 25136;
            auto session = start_server(port, true);

            CHECK(raw_request(port, req).starts_with("HTTP/1.1 200"));
        }
    }

    TEST_CASE("HTTPS requests")
    {
        constexpr std::uint16_t port = 25150;

        auto ctx = make_ctx(port);
        REQUIRE(ctx.init_tls(std::string{ malloy::tests::embedded::tls_cert }, std::string{ malloy::tests::embedded::tls_key }));
        ctx.router().add(malloy::http::method::post, "/echo", [](const auto& req) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.body() = req.body();
            return resp;
        });
        auto session = start(std::move(ctx));

        co_spawn([]() -> malloy::awaitable<void> {
            malloy::client::controller::config cfg;
            cfg.logger = spdlog::default_logger();
            malloy::client::controller ctrl{ cfg };
            REQUIRE(ctrl.init_tls());
            ctrl.add_ca(std::string{ malloy::tests::embedded::tls_cert });

            auto client_session = start(ctrl);

            // Each request uses its own connection: Handshake, request with body, response and TLS shutdown
            for (const std::string_view body : { "first", "second" }) {
                CAPTURE(body);

                malloy::http::request<> req{ malloy::http::method::post, addr, port, "/echo" };
                req.body() = body;
                req.prepare_payload();

                auto resp = co_await ctrl.https_request(req);
                REQUIRE(resp);
                CHECK_EQ(resp->result(), malloy::http::status::ok);
                CHECK_EQ(resp->body(), body);
            }
        });
    }
#endif

    TEST_CASE("no body in response to HEAD request")
    {
        constexpr std::uint16_t port = 25138;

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

    TEST_CASE("HEAD requests are served by GET routes")
    {
        constexpr std::uint16_t port = 25161;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::get, "/get", [](auto&&) {
            return make_response("this is the body");
        });
        ctx.router().add(malloy::http::method::get, "/both", [](auto&&) {
            return make_response("GET");
        });
        ctx.router().add(malloy::http::method::head, "/both", [](auto&&) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.set("X-Route", "HEAD");
            return resp;
        });
        ctx.router().add(malloy::http::method::post, "/post", [](auto&&) {
            return make_response("POST");
        });
        auto session = start(std::move(ctx));

        const auto head = [](const std::string_view target) {
            return raw_request(port, "HEAD " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        };

        SUBCASE("same header as for GET, without the body")
        {
            const auto resp = head("/get");
            REQUIRE(resp.starts_with("HTTP/1.1 200"));
            CHECK_NE(resp.find("Content-Length: 16\r\n"), std::string::npos);
            CHECK(resp.ends_with("\r\n\r\n"));
        }

        SUBCASE("a HEAD route takes precedence")
        {
            const auto resp = head("/both");
            REQUIRE(resp.starts_with("HTTP/1.1 200"));
            CHECK_NE(resp.find("X-Route: HEAD\r\n"), std::string::npos);
        }

        SUBCASE("only GET routes")
        {
            CHECK(head("/post").starts_with("HTTP/1.1 405"));
        }
    }

    TEST_CASE("preflight")
    {
        constexpr std::uint16_t port = 25176;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::get, "/foo", [](auto&&) {
            return malloy::http::generator::ok();
        });
        ctx.router().add(malloy::http::method::post, "/foo", [](auto&&) {
            return malloy::http::generator::ok();
        });
        ctx.router().add(malloy::http::method::delete_, "/bar", [](auto&&) {
            return malloy::http::generator::ok();
        });
        {
            ms::http::preflight_config cfg;
            cfg.origin = "http://example.com";
            ctx.router().add_preflight("/foo", cfg);

            cfg.allow_headers = "Content-Type, Authorization";
            ctx.router().add_preflight("/bar", cfg);
        }
        auto session = start(std::move(ctx));

        const auto options = [](const std::string_view target) {
            return raw_request(port, "OPTIONS " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        };

        SUBCASE("origin and methods of the resource")
        {
            const auto resp = options("/foo");
            REQUIRE(resp.starts_with("HTTP/1.1 200"));
            CHECK_NE(resp.find("Access-Control-Allow-Origin: http://example.com\r\n"), std::string::npos);
            CHECK_NE(resp.find("Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n"), std::string::npos);
            CHECK_EQ(resp.find("Access-Control-Allow-Headers"), std::string::npos);
        }

        SUBCASE("allowed header fields")
        {
            const auto resp = options("/bar");
            REQUIRE(resp.starts_with("HTTP/1.1 200"));
            CHECK_NE(resp.find("Access-Control-Allow-Methods: DELETE, OPTIONS\r\n"), std::string::npos);
            CHECK_NE(resp.find("Access-Control-Allow-Headers: Content-Type, Authorization\r\n"), std::string::npos);
        }
    }

    TEST_CASE("requests nobody handles")
    {
        constexpr std::uint16_t port = 25162;

        const auto doc_root = std::filesystem::temp_directory_path() / "malloy-test-unhandled";
        std::filesystem::create_directories(doc_root);
        std::ofstream{ doc_root / "file.txt" } << "file";

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::get, "/get", [](auto&&) {
            return malloy::http::generator::ok();
        });
        ctx.router().add(malloy::http::method::post, "/multiple", [](auto&&) {
            return malloy::http::generator::ok();
        });
        ctx.router().add(malloy::http::method::put, "/multiple", [](auto&&) {
            return malloy::http::generator::ok();
        });
        ctx.router().add_file_serving("/files", doc_root);
        auto session = start(std::move(ctx));

        const auto request = [](const std::string_view method, const std::string_view target) {
            return raw_request(port, std::string{ method } + " " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        };

        SUBCASE("unknown resource")
        {
            CHECK(request("GET", "/unknown").starts_with("HTTP/1.1 404"));
            CHECK(request("POST", "/unknown").starts_with("HTTP/1.1 404"));
        }

        SUBCASE("wrong method")
        {
            const auto resp = request("POST", "/get");
            CHECK(resp.starts_with("HTTP/1.1 405"));
            CHECK_NE(resp.find("Allow: GET, HEAD\r\n"), std::string::npos);
        }

        SUBCASE("wrong method, multiple routes")
        {
            const auto resp = request("GET", "/multiple?foo=bar");
            CHECK(resp.starts_with("HTTP/1.1 405"));
            CHECK_NE(resp.find("Allow: POST, PUT\r\n"), std::string::npos);
        }

        SUBCASE("wrong method, file serving location")
        {
            const auto resp = request("DELETE", "/files/file.txt");
            CHECK(resp.starts_with("HTTP/1.1 405"));
            CHECK_NE(resp.find("Allow: GET, HEAD\r\n"), std::string::npos);
        }

        std::filesystem::remove_all(doc_root);
    }

    TEST_CASE("file serving")
    {
        constexpr std::uint16_t port = 25139;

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

    TEST_CASE("file serving location only matches entire path segments")
    {
        constexpr std::uint16_t port = 25170;

        const auto doc_root = std::filesystem::temp_directory_path() / "malloy-test-file-serving-location";
        std::filesystem::remove_all(doc_root);
        std::filesystem::create_directories(doc_root / "ystem");
        std::ofstream{ doc_root / "file.txt" } << "file content";
        std::ofstream{ doc_root / "ystem" / "file.txt" } << "other content";

        auto ctx = make_ctx(port);
        ctx.router().add_file_serving("/files", doc_root);
        auto session = start(std::move(ctx));

        const auto get = [](const std::string_view target) {
            return raw_request(port, "GET " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        };

        CHECK(get("/files/file.txt").ends_with("file content"));
        CHECK(get("/files/ystem/file.txt").ends_with("other content"));

        // Not below "/files"
        CHECK(get("/filesystem/file.txt").starts_with("HTTP/1.1 404"));
        CHECK(get("/filesfile.txt").starts_with("HTTP/1.1 404"));

        std::filesystem::remove_all(doc_root);
    }

    TEST_CASE("file serving decodes the resource")
    {
        constexpr std::uint16_t port = 25171;

        const auto tmp = std::filesystem::temp_directory_path() / "malloy-test-file-serving-decode";
        const auto doc_root = tmp / "root";
        std::filesystem::remove_all(tmp);
        std::filesystem::create_directories(doc_root / "sub dir");
        std::filesystem::create_directories(doc_root / ".hidden");
        std::ofstream{ doc_root / "my file.txt" } << "content #1";
        std::ofstream{ doc_root / "sub dir" / "100%.txt" } << "content #2";
        std::ofstream{ doc_root / ".hidden" / "file.txt" } << "content #3";
        std::ofstream{ tmp / "outside.txt" } << "content #4";

        auto ctx = make_ctx(port);
        ctx.router().add_file_serving("/files", doc_root);
        auto session = start(std::move(ctx));

        const auto get = [](const std::string_view target) {
            return raw_request(port, "GET " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        };

        CHECK(get("/files/my%20file.txt").ends_with("content #1"));
        CHECK(get("/files/sub%20dir/100%25.txt").ends_with("content #2"));
        CHECK(get("/files/sub%20dir%2F100%25.txt").ends_with("content #2"));

        // Encoding does not get anything past the checks
        for (const std::string_view target : { "/files/%2e%2e/outside.txt", "/files/%2E%2E%2Foutside.txt", "/files/%2ehidden/file.txt", "/files/my%20file.txt%00", "/files/my%20file.txt%00.png" }) {
            CAPTURE(target);

            // Note: The response may name the resource, look for the content of the files
            const auto resp = get(target);
            CHECK_FALSE(resp.starts_with("HTTP/1.1 200"));
            CHECK_EQ(resp.find("content"), std::string::npos);
        }

        std::filesystem::remove_all(tmp);
    }

    TEST_CASE("sub-router matching")
    {
        constexpr std::uint16_t port = 25140;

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

    TEST_CASE("routes match targets with a query string")
    {
        constexpr std::uint16_t port = 25160;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::get, "/plain", [](const auto& req) {
            return make_response(std::string{ std::string_view{ req.target() } });
        });
        ctx.router().add(malloy::http::method::get, R"(/query\?id=(\d+))", [](const auto&, const std::vector<std::string>& captures) {
            return make_response("id " + captures.at(0));
        });
        ctx.router().add(malloy::http::method::get, R"(/item/(.*))", [](const auto&, const std::vector<std::string>& captures) {
            return make_response("item " + captures.at(0));
        });
        auto session = start(std::move(ctx));

        const auto get = [](const std::string_view target) {
            return raw_request(port, "GET " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        };

        // A query string does not keep a route from matching. The handler still gets to see it.
        CHECK(get("/plain").ends_with("\r\n\r\n/plain"));
        CHECK(get("/plain?").ends_with("\r\n\r\n/plain?"));
        CHECK(get("/plain?foo=bar").ends_with("\r\n\r\n/plain?foo=bar"));

        // The query string is not part of the match
        CHECK_FALSE(get("/query?id=42").starts_with("HTTP/1.1 200"));

        // The capture groups never contain the query string
        CHECK(get("/item/abc").ends_with("\r\n\r\nitem abc"));
        CHECK(get("/item/abc?foo=bar").ends_with("\r\n\r\nitem abc"));
    }

    TEST_CASE("route handlers can be coroutines")
    {
        constexpr std::uint16_t port = 25151;

        using namespace std::chrono_literals;

        auto ctx = make_ctx(port);
        ctx.router().add(malloy::http::method::post, "/echo", [](const auto& req) -> malloy::awaitable<malloy::http::response<>> {
            co_await sleep_for(20ms);

            // The request needs to be still alive after resuming
            co_return make_response(req.body());
        });
        ctx.router().add(malloy::http::method::get, "/captures/(\\w+)/(\\d+)", [](const auto&, const std::vector<std::string>& captures) -> malloy::awaitable<malloy::http::response<>> {
            co_await sleep_for(20ms);

            // The captures need to be still alive after resuming
            co_return make_response(captures.at(0) + "-" + captures.at(1));
        });
        ctx.router().add(malloy::http::method::get, "/variant", [](const auto&) -> malloy::awaitable<std::variant<malloy::http::response<>, malloy::http::response<boost::beast::http::empty_body>>> {
            co_await sleep_for(20ms);

            co_return make_response("variant");
        });
        ctx.router().add(malloy::http::method::get, "/immediate", [](const auto&) -> malloy::awaitable<malloy::http::response<>> {
            co_return make_response("immediate");
        });
        ctx.router().add(malloy::http::method::get, "/throw", [](const auto&) -> malloy::awaitable<malloy::http::response<>> {
            co_await sleep_for(20ms);

            throw std::runtime_error{ "oops" };
        });
        ctx.router().add(malloy::http::method::get, "/delay/(\\d+)", [](const auto&, const std::vector<std::string>& captures) -> malloy::awaitable<malloy::http::response<>> {
            co_await sleep_for(std::chrono::milliseconds{ std::stoi(captures.at(0)) });

            co_return make_response("delayed-" + captures.at(0));
        });
        auto session = start(std::move(ctx));

        const auto get = [](const std::string_view target) {
            return raw_request(port, "GET " + std::string{ target } + " HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n");
        };

        SUBCASE("request is valid after suspending")
        {
            const std::string body(1000, 'b');
            const auto resp = raw_request(port, "POST /echo HTTP/1.1\r\nHost: x\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
            CHECK(resp.starts_with("HTTP/1.1 200"));
            CHECK(resp.ends_with("\r\n\r\n" + body));
        }

        SUBCASE("captures are valid after suspending")
        {
            const auto resp = get("/captures/foo/42");
            CHECK(resp.starts_with("HTTP/1.1 200"));
            CHECK(resp.ends_with("\r\n\r\nfoo-42"));
        }

        SUBCASE("variant of responses")
        {
            CHECK(get("/variant").ends_with("\r\n\r\nvariant"));
        }

        SUBCASE("without suspending")
        {
            CHECK(get("/immediate").ends_with("\r\n\r\nimmediate"));
        }

        SUBCASE("exception after suspending")
        {
            CHECK(get("/throw").starts_with("HTTP/1.1 500"));

            // The server must have survived this
            CHECK(get("/immediate").starts_with("HTTP/1.1 200"));
        }

        SUBCASE("pipelined requests are answered in order")
        {
            // The first request takes the longest
            const auto resp = raw_request(
                port,
                "GET /delay/150 HTTP/1.1\r\nHost: x\r\n\r\n"
                "GET /delay/1 HTTP/1.1\r\nHost: x\r\n\r\n"
                "GET /immediate HTTP/1.1\r\nHost: x\r\nConnection: close\r\n\r\n"
            );
            REQUIRE_EQ(count_responses(resp), 3);

            const auto pos1 = resp.find("delayed-150");
            const auto pos2 = resp.find("delayed-1HTTP");
            const auto pos3 = resp.find("immediate");
            REQUIRE_NE(pos1, std::string::npos);
            REQUIRE_NE(pos2, std::string::npos);
            REQUIRE_NE(pos3, std::string::npos);
            CHECK_LT(pos1, pos2);
            CHECK_LT(pos2, pos3);
        }

        SUBCASE("connections are handled concurrently")
        {
            // A suspended handler must not keep other connections waiting (the server uses a single I/O thread here)
            std::string resp_slow;
            std::jthread slow{ [&] { resp_slow = get("/delay/300"); } };
            std::this_thread::sleep_for(50ms);

            const auto begin = std::chrono::steady_clock::now();
            const auto resp_fast = get("/immediate");
            const auto duration = std::chrono::steady_clock::now() - begin;

            CHECK(resp_fast.ends_with("\r\n\r\nimmediate"));
            CHECK_LT(duration, 200ms);

            slow.join();
            CHECK(resp_slow.ends_with("\r\n\r\ndelayed-300"));
        }
    }

    TEST_CASE("timeout")
    {
        using namespace std::chrono_literals;

        constexpr std::uint16_t port = 25173;

        ms::routing_context::config cfg;
        cfg.logger = spdlog::default_logger();
        cfg.connection_logger = spdlog::default_logger();
        cfg.interface = addr;
        cfg.port = port;
        cfg.timeout = 1s;

        ms::routing_context ctx{cfg};
        ctx.router().add(malloy::http::method::post, "/echo", [](const auto& req) {
            return make_response(req.body());
        });
        auto session = start(std::move(ctx));

        // Note: The stream has its own (longer) timeout so that the test can't hang
        boost::asio::ip::tcp::iostream s;
        s.expires_after(10s);
        s.connect(addr, std::to_string(port));
        REQUIRE(s);

        const auto read_all = [&s] {
            return std::string{ std::istreambuf_iterator<char>(s), { } };
        };
        const auto start_time = std::chrono::steady_clock::now();
        const auto elapsed = [&start_time] {
            return std::chrono::steady_clock::now() - start_time;
        };

        constexpr std::string_view header = "POST /echo HTTP/1.1\r\nHost: x\r\nConnection: close\r\nContent-Length: 8\r\n\r\n";

        SUBCASE("applies to each piece of a request body, not to the entire body")
        {
            s << header;
            s.flush();
            for (int i = 0; i < 4; i++) {
                std::this_thread::sleep_for(400ms);
                s << "ab";
                s.flush();
            }

            const auto resp = read_all();
            CHECK_GT(elapsed(), 1500ms);
            CHECK(resp.starts_with("HTTP/1.1 200"));
            CHECK(resp.ends_with("\r\n\r\nabababab"));
        }

        SUBCASE("client which stops sending the request body gets dropped")
        {
            s << header << "abab";
            s.flush();

            const auto resp = read_all();
            CHECK_GT(elapsed(), 900ms);
            CHECK_LT(elapsed(), 5s);
            CHECK_FALSE(resp.starts_with("HTTP/1.1 200"));
        }

        SUBCASE("client which does not send a request gets dropped")
        {
            const auto resp = read_all();
            CHECK_GT(elapsed(), 900ms);
            CHECK_LT(elapsed(), 5s);
            CHECK(resp.empty());
        }
    }

    TEST_CASE("connection is closed if requested by client")
    {
        constexpr std::uint16_t port = 25144;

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
        constexpr std::uint16_t port = 25145;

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
        CHECK(resp.starts_with("HTTP/1.1 404"));

        // Send the body afterwards. If the server closed its socket already, its TCP stack answers with a reset. On some
        // platforms (eg. Windows) a reset makes the client discard any response it already received but not yet read.
        for (int i = 0; i < 2; i++) {
            boost::asio::write(socket, boost::asio::buffer(std::string_view{ "0123456789" }), ec);
            CHECK_FALSE(ec);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}
