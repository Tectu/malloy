#include "../../test.hpp"
#include "../../coroutine_executor.hpp"

#include <malloy/server/routing_context.hpp>
#include <malloy/server/routing/router.hpp>
#include <malloy/client/controller.hpp>
#include <malloy/core/utils.hpp>

#include <algorithm>
#include <string>

namespace mc = malloy::client;
namespace ms = malloy::server;

template<typename T>
concept check_start_result = requires(T v) {
    { start(std::forward<T>(v)) } -> std::same_as<typename std::remove_cvref_t<T>::session>;
};

template<typename T>
concept check_start_accessible = requires(mc::controller& v) {
    { mc::start(v) };
} && requires(ms::routing_context&& v) {
    { ms::start(std::move(v)) };
};

static_assert(check_start_accessible<std::void_t<>>);
static_assert(check_start_result<mc::controller&>, "start returns the type of start_result for client controller");
static_assert(check_start_result<ms::routing_context>, "start returns the type of start_result for server controller");

TEST_SUITE("controller - compile checks")
{
    TEST_CASE("start(...) is accessible directly from the parent namespace of controller/routing context")
    {
    }
}

TEST_SUITE("controller - roundtrips")
{
    TEST_CASE("A controller_run_result<T> where T is moveable is also movable and well defined")
    {
        mc::controller::config cfg;
        cfg.logger = spdlog::default_logger();
        cfg.num_threads = 1;
        mc::controller ctrl{cfg};

        auto tkn = start(ctrl);
        auto tkn2 = std::move(tkn);

        SUBCASE("calling run on a moved-from run result raises an exception")
        {
            CHECK_THROWS(tkn.run());
        }

        SUBCASE("calling run on the move constructed result is well defined")
        {
            tkn2.run();
        }
    }

    TEST_CASE("Multiple routing contexts can do without connection logger")
    {
        ms::routing_context::config cfg;
        cfg.logger = spdlog::default_logger();

        // Note: No connection logger
        CHECK_NOTHROW(ms::routing_context{cfg});
        CHECK_NOTHROW(ms::routing_context{cfg});

        // The name stays available to the application
        CHECK_FALSE(spdlog::get("connection"));
    }

    TEST_CASE("start() reports a server which can't listen")
    {
        ms::routing_context::config cfg;
        cfg.logger = spdlog::default_logger();
        cfg.port = 25172;

        SUBCASE("interface is not an address")
        {
            cfg.interface = "localhost";

            CHECK_THROWS_AS((void)start(ms::routing_context{cfg}), std::system_error);
        }

        SUBCASE("address of somebody else")
        {
            // Note: Reserved for documentation (RFC 5737), no interface has this address
            cfg.interface = "192.0.2.1";

            CHECK_THROWS_AS((void)start(ms::routing_context{cfg}), std::system_error);
        }

        SUBCASE("regular")
        {
            cfg.interface = "127.0.0.1";

            CHECK_NOTHROW((void)start(ms::routing_context{cfg}));
        }
    }

    TEST_CASE("A client controller can only be started once")
    {
        mc::controller::config cfg;
        cfg.logger = spdlog::default_logger();
        cfg.num_threads = 1;
        mc::controller ctrl{cfg};

        auto session = start(ctrl);
        CHECK_THROWS_AS((void)start(ctrl), std::logic_error);
    }

    // Note: These would technically belong into the TEST_CASE() below. However, for a currently unknown reason, these strings don't survive
    //       until the callbacks are invoked. This should certainly be investigated.
    constexpr auto cli_agent_str = "test-cli";
    constexpr auto serve_agent_str = "test-serve";

    TEST_CASE("Server and client set agent strings based on user_agent")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            constexpr auto addr = "127.0.0.1";
            constexpr uint16_t port = 25123;

            malloy::controller::config general_cfg;
            general_cfg.logger = spdlog::default_logger();

            mc::controller::config cli_cfg{general_cfg};
            ms::routing_context::config serve_cfg{general_cfg};

            cli_cfg.user_agent = cli_agent_str;
            serve_cfg.agent_string = serve_agent_str;
            serve_cfg.interface = addr;
            serve_cfg.port = port;

            mc::controller cli_ctrl{cli_cfg};

            malloy::http::request<> req{
                malloy::http::method::get,
                addr,
                port,
                "/"
            };
            auto resp_aw = cli_ctrl.http_request(req);

            ms::routing_context serve_ctrl{serve_cfg};

            serve_ctrl.router().add(malloy::http::method::get, "/", [&](auto&& req) {
                CHECK_EQ(req[malloy::http::field::user_agent], cli_agent_str);
                return malloy::http::generator::ok();
            });

            auto server_session = start(std::move(serve_ctrl));
            auto client_session = start(cli_ctrl);

            auto resp = co_await std::move(resp_aw);
            REQUIRE(resp);
            CHECK_EQ((*resp)[malloy::http::field::server], serve_agent_str);
        });
    }

    TEST_CASE("Exception thrown by route handler does not take down the server")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            constexpr auto addr = "127.0.0.1";
            constexpr uint16_t port = 25124;

            malloy::controller::config general_cfg;
            general_cfg.logger = spdlog::default_logger();

            mc::controller::config cli_cfg{general_cfg};
            ms::routing_context::config serve_cfg{general_cfg};
            serve_cfg.connection_logger = spdlog::default_logger();
            serve_cfg.interface = addr;
            serve_cfg.port = port;

            mc::controller cli_ctrl{cli_cfg};
            ms::routing_context serve_ctrl{serve_cfg};

            serve_ctrl.router().add(malloy::http::method::get, "/throw", [](auto&&) -> malloy::http::response<> {
                throw std::runtime_error("oops");
            });
            serve_ctrl.router().add(malloy::http::method::get, "/ok", [](auto&&) {
                return malloy::http::generator::ok();
            });

            auto server_session = start(std::move(serve_ctrl));
            auto client_session = start(cli_ctrl);

            auto resp1 = co_await cli_ctrl.http_request(malloy::http::request<>{malloy::http::method::get, addr, port, "/throw"});
            REQUIRE(resp1);
            CHECK_EQ(resp1->result(), malloy::http::status::internal_server_error);

            auto resp2 = co_await cli_ctrl.http_request(malloy::http::request<>{malloy::http::method::get, addr, port, "/ok"});
            REQUIRE(resp2);
            CHECK_EQ(resp2->result(), malloy::http::status::ok);
        });
    }

    TEST_CASE("Sub-router added by move outlives the original router object")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            constexpr auto addr = "127.0.0.1";
            constexpr uint16_t port = 25125;

            malloy::controller::config general_cfg;
            general_cfg.logger = spdlog::default_logger();

            mc::controller::config cli_cfg{general_cfg};
            ms::routing_context::config serve_cfg{general_cfg};
            serve_cfg.connection_logger = spdlog::default_logger();
            serve_cfg.agent_string = "test-serve";
            serve_cfg.interface = addr;
            serve_cfg.port = port;

            mc::controller cli_ctrl{cli_cfg};
            ms::routing_context serve_ctrl{serve_cfg};

            {
                auto sub = std::make_unique<ms::router>(nullptr);
                sub->add(malloy::http::method::get, "/x", [](auto&&) {
                    return malloy::http::generator::ok();
                });
                sub->add_preflight("/x", ms::http::preflight_config{});
                serve_ctrl.router().add_subrouter("/sub", std::move(*sub));
            }

            auto server_session = start(std::move(serve_ctrl));
            auto client_session = start(cli_ctrl);

            auto resp1 = co_await cli_ctrl.http_request(malloy::http::request<>{malloy::http::method::get, addr, port, "/sub/x"});
            REQUIRE(resp1);
            CHECK_EQ(resp1->result(), malloy::http::status::ok);
            CHECK_EQ((*resp1)[malloy::http::field::server], "test-serve");

            auto resp2 = co_await cli_ctrl.http_request(malloy::http::request<>{malloy::http::method::options, addr, port, "/sub/x"});
            REQUIRE(resp2);
            CHECK_EQ(resp2->result(), malloy::http::status::ok);
            CHECK_NE((*resp2)["Access-Control-Allow-Methods"].find("GET"), std::string_view::npos);
        });
    }

    TEST_CASE("Routing context does not need to outlive start()")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            constexpr auto addr = "127.0.0.1";
            constexpr uint16_t port = 25126;

            malloy::controller::config general_cfg;
            general_cfg.logger = spdlog::default_logger();

            mc::controller::config cli_cfg{general_cfg};
            mc::controller cli_ctrl{cli_cfg};

            const auto make_ctx = [&]() {
                ms::routing_context::config serve_cfg{general_cfg};
                serve_cfg.connection_logger = spdlog::default_logger();
                serve_cfg.agent_string = "test-serve-with-a-string-long-enough-to-not-fit-into-sso";
                serve_cfg.interface = addr;
                serve_cfg.port = port;

                ms::routing_context ctx{serve_cfg};
                ctx.router().add(malloy::http::method::get, "/", [](auto&&) {
                    return malloy::http::generator::ok();
                });
                return ctx;
            };

            auto server_session = start(make_ctx());
            auto client_session = start(cli_ctrl);

            auto resp = co_await cli_ctrl.http_request(malloy::http::request<>{malloy::http::method::get, addr, port, "/"});
            REQUIRE(resp);
            CHECK_EQ(resp->result(), malloy::http::status::ok);
            CHECK_EQ((*resp)[malloy::http::field::server], "test-serve-with-a-string-long-enough-to-not-fit-into-sso");
        });
    }

    TEST_CASE("The URL of a client request only needs to be valid while making the call")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            constexpr auto addr = "127.0.0.1";
            constexpr uint16_t port = 25127;

            malloy::controller::config general_cfg;
            general_cfg.logger = spdlog::default_logger();

            mc::controller::config cli_cfg{general_cfg};
            ms::routing_context::config serve_cfg{general_cfg};
            serve_cfg.connection_logger = spdlog::default_logger();
            serve_cfg.interface = addr;
            serve_cfg.port = port;

            mc::controller cli_ctrl{cli_cfg};
            ms::routing_context serve_ctrl{serve_cfg};

            serve_ctrl.router().add(malloy::http::method::get, "/ok", [](auto&&) {
                return malloy::http::generator::ok();
            });
            serve_ctrl.router().add_websocket("/ws", [](const auto& req, const auto& conn) -> malloy::awaitable<void> {
                if (co_await conn->accept(req))
                    co_return;

                co_await conn->send("hello");
                co_await conn->disconnect();
            });

            auto server_session = start(std::move(serve_ctrl));
            auto client_session = start(cli_ctrl);

            SUBCASE("HTTP")
            {
                // The operation gets started after the URL is gone
                std::string url = "http://" + std::string{ addr } + ":" + std::to_string(port) + "/ok";
                auto op = cli_ctrl.http_request(url);
                std::ranges::fill(url, '?');

                const auto resp = co_await std::move(op);
                REQUIRE(resp);
                CHECK_EQ(resp->result(), malloy::http::status::ok);
            }

            SUBCASE("WebSocket")
            {
                // The operation gets started after the URL is gone
                std::string url = "ws://" + std::string{ addr } + ":" + std::to_string(port) + "/ws";
                auto op = cli_ctrl.ws_connect(url);
                std::ranges::fill(url, '?');

                const auto conn = co_await std::move(op);
                REQUIRE_MESSAGE(conn, conn.error().message());

                const auto message = co_await (*conn)->read();
                REQUIRE(message);
                CHECK_EQ(malloy::buffers_to_string(message->cdata()), "hello");
            }

            SUBCASE("invalid URLs are reported")
            {
                const auto resp = co_await cli_ctrl.http_request("not a url");
                REQUIRE_FALSE(resp);
                CHECK_EQ(resp.error(), boost::system::errc::invalid_argument);

                // Not a WebSocket scheme
                const auto conn = co_await cli_ctrl.ws_connect("http://" + std::string{ addr } + ":" + std::to_string(port) + "/ws");
                REQUIRE_FALSE(conn);
                CHECK_EQ(conn.error(), boost::system::errc::invalid_argument);
            }
        });
    }
}
