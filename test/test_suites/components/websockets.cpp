#include "../../coroutine_executor.hpp"
#include "../../test.hpp"
#include "../../tls_data.hpp"

#include <malloy/client/controller.hpp>
#include <malloy/core/utils.hpp>
#include <malloy/server/routing_context.hpp>
#include <malloy/server/routing/router.hpp>

#include <boost/asio/co_spawn.hpp>
#include <boost/asio/detached.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/experimental/awaitable_operators.hpp>
#include <boost/asio/steady_timer.hpp>
#include <boost/asio/system_executor.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/flat_buffer.hpp>

#include <chrono>
#include <functional>
#include <future>
#include <set>
#include <string>

namespace mc = malloy::client;
namespace ms = malloy::server;
using malloy::tests::embedded::tls_cert;
using malloy::tests::embedded::tls_key;

namespace
{

    constexpr auto addr = "127.0.0.1";
    constexpr auto server_msg = "Hello from server";
    constexpr auto cli_msg = "Hello from client";
    constexpr std::chrono::seconds timeout{ 5 };

    using server_connection = std::shared_ptr<ms::websocket::connection>;
    using client_connection = std::shared_ptr<mc::websocket::connection>;

    /**
     * Creates a server. The WebSocket endpoint still needs to be added.
     */
    [[nodiscard]]
    ms::routing_context
    make_server(const std::uint16_t port, const bool tls = false)
    {
        ms::routing_context::config cfg;
        cfg.logger = spdlog::default_logger();
        cfg.connection_logger = spdlog::default_logger();
        cfg.interface = addr;
        cfg.port = port;
        cfg.num_threads = 2;

        ms::routing_context ctx{ cfg };
#if MALLOY_FEATURE_TLS
        if (tls)
            REQUIRE(ctx.init_tls(std::string{ tls_cert }, std::string{ tls_key }));
#else
        REQUIRE_FALSE(tls);
#endif

        return ctx;
    }

    /**
     * Connects a client to the server and runs the supplied coroutine until it completed.
     */
    void
    run_client(const std::uint16_t port, const bool tls, const std::function<malloy::awaitable<void>(client_connection)> f)
    {
        co_spawn([&]() -> malloy::awaitable<void> {
            mc::controller::config cfg;
            cfg.logger = spdlog::default_logger();
            cfg.num_threads = 2;
            mc::controller ctrl{ cfg };
#if MALLOY_FEATURE_TLS
            if (tls) {
                REQUIRE(ctrl.init_tls());
                ctrl.add_ca(std::string{ tls_cert });
            }
#endif
            auto session = start(ctrl);

            auto conn =
#if MALLOY_FEATURE_TLS
                tls ? co_await ctrl.wss_connect(addr, port, "/") :
#endif
                co_await ctrl.ws_connect(addr, port, "/");
            REQUIRE_MESSAGE(conn, conn.error().message());
            REQUIRE(*conn);

            co_await f(*conn);
        });
    }

    /**
     * The contents of a buffer.
     */
    [[nodiscard]]
    std::string
    to_string(const boost::beast::flat_buffer& buffer)
    {
        return malloy::buffers_to_string(buffer.cdata());
    }

    /**
     * Waits for a value provided by the server side.
     */
    template<typename T>
    [[nodiscard]]
    T
    get(std::future<T>& future)
    {
        REQUIRE_EQ(future.wait_for(timeout), std::future_status::ready);

        return future.get();
    }

    /**
     * Server sends a message, client answers, server closes the connection.
     */
    void
    roundtrip(const std::uint16_t port, const bool tls, const bool binary)
    {
        std::promise<std::string> received_by_server;
        auto received_by_server_future = received_by_server.get_future();

        auto ctx = make_server(port, tls);
        ctx.router().add_websocket("/", [&](const malloy::http::request<>& req, const server_connection& conn) -> malloy::awaitable<void> {
            conn->set_binary(binary);

            if (const auto ec = co_await conn->accept(req); ec) {
                received_by_server.set_value("accept failed: " + ec.message());
                co_return;
            }

            const auto bytes_written = co_await conn->send(server_msg);
            CHECK(bytes_written);

            auto message = co_await conn->read();
            received_by_server.set_value(message ? to_string(*message) : "read failed: " + message.error().message());

            const auto ec = co_await conn->disconnect();
            CHECK_FALSE(ec);
        });
        auto session = start(std::move(ctx));

        run_client(port, tls, [&](const client_connection conn) -> malloy::awaitable<void> {
            conn->set_binary(binary);

            // Message from the server
            {
                boost::beast::flat_buffer buffer;
                const auto bytes_read = co_await conn->read(buffer);
                REQUIRE(bytes_read);
                CHECK_EQ(*bytes_read, std::strlen(server_msg));
                CHECK_EQ(to_string(buffer), server_msg);
                CHECK_EQ(conn->got_binary(), binary);
            }

            // Our answer
            {
                const auto bytes_written = co_await conn->send(malloy::buffer(cli_msg, std::strlen(cli_msg)));
                REQUIRE(bytes_written);
                CHECK_EQ(*bytes_written, std::strlen(cli_msg));
            }

            // The server closes the connection
            {
                const auto message = co_await conn->read();
                REQUIRE_FALSE(message);
                CHECK_EQ(message.error(), malloy::websocket::error::closed);
            }

            // Nothing works anymore from hereon
            {
                const auto bytes_written = co_await conn->send("too late");
                REQUIRE_FALSE(bytes_written);
                CHECK_EQ(bytes_written.error(), malloy::websocket::error::closed);

                const auto message = co_await conn->read();
                REQUIRE_FALSE(message);
                CHECK_EQ(message.error(), malloy::websocket::error::closed);

                CHECK_FALSE(co_await conn->disconnect());
            }
        });

        CHECK_EQ(get(received_by_server_future), cli_msg);
    }

}    // namespace

TEST_SUITE("websockets")
{
    TEST_CASE("roundtrips")
    {
        constexpr std::uint16_t port = 13312;

        SUBCASE("plain, text_mode")
        {
            roundtrip(port, false, false);
        }

        SUBCASE("plain, binary_mode")
        {
            roundtrip(port, false, true);
        }

#if MALLOY_FEATURE_TLS
        SUBCASE("tls, text_mode")
        {
            roundtrip(port, true, false);
        }

        SUBCASE("tls, binary_mode")
        {
            roundtrip(port, true, true);
        }
#endif
    }

    TEST_CASE("message size limit")
    {
        constexpr std::uint16_t port = 13316;

        std::promise<malloy::error_code> read_result;
        auto read_result_future = read_result.get_future();

        auto ctx = make_server(port);
        ctx.router().add_websocket("/", [&](const malloy::http::request<>& req, const server_connection& conn) -> malloy::awaitable<void> {
            if (const auto ec = co_await conn->accept(req); ec) {
                read_result.set_value(ec);
                co_return;
            }

            conn->set_read_message_max(16);

            const auto message = co_await conn->read();
            read_result.set_value(message ? malloy::error_code{ } : message.error());
        });
        auto session = start(std::move(ctx));

        run_client(port, false, [&](const client_connection conn) -> malloy::awaitable<void> {
            const auto bytes_written = co_await conn->send(std::string(100, 'x'));
            CHECK(bytes_written);

            // The server closes the connection
            const auto message = co_await conn->read();
            CHECK_FALSE(message);
        });

        CHECK_EQ(get(read_result_future), malloy::websocket::error::message_too_big);
    }

    TEST_CASE("messages sent by multiple coroutines at the same time are not interleaved")
    {
        constexpr std::uint16_t port = 13313;
        constexpr int count = 20;
        constexpr std::size_t size = 256 * 1024;

        auto ctx = make_server(port);
        ctx.router().add_websocket("/", [&](const malloy::http::request<>& req, const server_connection& conn) -> malloy::awaitable<void> {
            if (co_await conn->accept(req))
                co_return;

            // Send all messages at once, half of them from outside of the connection's strand.
            // The stream only supports one write at a time, the connection has to take care of that.
            for (int i = 0; i < count; ++i) {
                std::string message(size, static_cast<char>('a' + i));
                if (i % 2 == 0)
                    boost::asio::co_spawn(conn->get_executor(), conn->send(std::move(message)), boost::asio::detached);
                else
                    boost::asio::co_spawn(boost::asio::system_executor{ }, conn->send(std::move(message)), boost::asio::detached);
            }

            // Wait for the client to close the connection
            const auto message = co_await conn->read();
            CHECK_FALSE(message);
        });
        auto session = start(std::move(ctx));

        std::set<char> received;
        run_client(port, false, [&](const client_connection conn) -> malloy::awaitable<void> {
            for (int i = 0; i < count; ++i) {
                const auto message = co_await conn->read();
                REQUIRE_MESSAGE(message, message.error().message());

                // Each message consists of a single, repeated character
                const auto str = to_string(*message);
                REQUIRE_EQ(str.size(), size);
                CHECK_EQ(str.find_first_not_of(str.front()), std::string::npos);
                received.insert(str.front());
            }

            CHECK_FALSE(co_await conn->disconnect());
        });

        CHECK_EQ(received.size(), count);
    }

    TEST_CASE("force_disconnect aborts a pending read")
    {
        using namespace boost::asio::experimental::awaitable_operators;

        constexpr std::uint16_t port = 13311;

        std::promise<malloy::error_code> server_read;
        auto server_read_future = server_read.get_future();

        auto ctx = make_server(port);
        ctx.router().add_websocket("/", [&](const malloy::http::request<>& req, const server_connection& conn) -> malloy::awaitable<void> {
            if (const auto ec = co_await conn->accept(req); ec) {
                server_read.set_value(ec);
                co_return;
            }

            const auto message = co_await conn->read();
            server_read.set_value(message ? malloy::error_code{ } : message.error());
        });
        auto session = start(std::move(ctx));

        run_client(port, false, [&](const client_connection conn) -> malloy::awaitable<void> {
            // Nobody is ever going to send anything: The read only completes because of the disconnect
            boost::beast::flat_buffer buffer;
            const auto [bytes_read, ec] = co_await (conn->read(buffer) && conn->force_disconnect());
            CHECK_FALSE(ec);
            REQUIRE_FALSE(bytes_read);
            CHECK_EQ(bytes_read.error(), boost::asio::error::operation_aborted);

            // Only one read at a time is possible, a second one must not disturb the first one
            const auto [first, second] = co_await (conn->read(buffer) && conn->read(buffer));
            CHECK_FALSE(first);
            CHECK_FALSE(second);
        });

        // The server got to know about it
        CHECK_EQ(get(server_read_future), malloy::websocket::error::closed);
    }

    TEST_CASE("an operation keeps the connection alive, also when it gets started after everybody else dropped it")
    {
        constexpr std::uint16_t port = 13315;

        auto ctx = make_server(port);
        ctx.router().add_websocket("/", [&](const malloy::http::request<>& req, const server_connection& conn) -> malloy::awaitable<void> {
            if (co_await conn->accept(req))
                co_return;

            // Create the operation now but start it once this handler (the only owner of the connection) is gone
            boost::asio::co_spawn(
                conn->get_executor(),
                [op = conn->send(server_msg), executor = conn->get_executor()]() mutable -> malloy::awaitable<void> {
                    boost::asio::steady_timer timer{ executor, std::chrono::milliseconds{ 100 } };
                    co_await timer.async_wait(boost::asio::use_awaitable);

                    const auto bytes_written = co_await std::move(op);
                    CHECK(bytes_written);
                },
                boost::asio::detached
            );
        });
        auto session = start(std::move(ctx));

        run_client(port, false, [&](const client_connection conn) -> malloy::awaitable<void> {
            const auto message = co_await conn->read();
            REQUIRE_MESSAGE(message, message.error().message());
            CHECK_EQ(to_string(*message), server_msg);

            // The connection is gone once the operation completed
            CHECK_FALSE(co_await conn->read());
        });
    }

    TEST_CASE("operations fail on a connection which was not accepted")
    {
        constexpr std::uint16_t port = 13314;

        std::promise<bool> server_done;
        auto server_done_future = server_done.get_future();

        auto ctx = make_server(port);
        ctx.router().add_websocket("/", [&](const malloy::http::request<>& req, const server_connection& conn) -> malloy::awaitable<void> {
            // Not accepted yet
            {
                const auto bytes_written = co_await conn->send("too early");
                CHECK_FALSE(bytes_written);

                const auto message = co_await conn->read();
                CHECK_FALSE(message);

                CHECK(co_await conn->disconnect());
            }

            CHECK_FALSE(co_await conn->accept(req));

            // Accepting twice is not possible
            CHECK(co_await conn->accept(req));

            CHECK_FALSE(co_await conn->disconnect());
            server_done.set_value(true);
        });
        auto session = start(std::move(ctx));

        run_client(port, false, [&](const client_connection conn) -> malloy::awaitable<void> {
            const auto message = co_await conn->read();
            REQUIRE_FALSE(message);
            CHECK_EQ(message.error(), malloy::websocket::error::closed);
        });

        CHECK(get(server_done_future));
    }
}
