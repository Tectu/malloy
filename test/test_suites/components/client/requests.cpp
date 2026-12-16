#include "../../../test.hpp"
#include "../../../coroutine_executor.hpp"

#include <malloy/client/controller.hpp>
#include <malloy/server/routing_context.hpp>

#include <cstdint>
#include <memory>
#include <string>
#include <variant>

namespace mc = malloy::client;
namespace ms = malloy::server;

namespace
{
    constexpr auto addr = "127.0.0.1";

    /**
     * A response filter which records the header it gets to see.
     */
    struct recording_filter
    {
        using response_type = malloy::http::response<>;
        using header_type = boost::beast::http::response_header<>;
        using value_type = std::string;

        struct record
        {
            unsigned body_for_status = 0;
            unsigned setup_body_status = 0;
            std::string field;
        };

        /// Shared as the filter itself gets moved into the request.
        std::shared_ptr<record> rec = std::make_shared<record>();

        [[nodiscard]]
        std::variant<boost::beast::http::string_body>
        body_for(const header_type& header) const
        {
            rec->body_for_status = header.result_int();
            rec->field = std::string{ std::string_view{ header["X-Test"] } };

            return { };
        }

        void
        setup_body(const header_type& header, std::string&) const
        {
            rec->setup_body_status = header.result_int();
        }
    };

    [[nodiscard]]
    ms::routing_context
    make_server(const std::uint16_t port)
    {
        ms::routing_context::config cfg;
        cfg.logger = spdlog::default_logger();
        cfg.connection_logger = spdlog::default_logger();
        cfg.interface = addr;
        cfg.port = port;

        ms::routing_context ctx{ cfg };
        ctx.router().add(malloy::http::method::get, "/teapot", [](auto&&) {
            malloy::http::response<> resp{ malloy::http::status::i_am_a_teapot };
            resp.set("X-Test", "yes");
            resp.body() = "tea";
            return resp;
        });
        ctx.router().add(malloy::http::method::get, "/host", [](const auto& req) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.body() = std::string{ std::string_view{ req[malloy::http::field::host] } };
            return resp;
        });
        ctx.router().add(malloy::http::method::get, "/large", [](auto&&) {
            malloy::http::response<> resp{ malloy::http::status::ok };
            resp.body() = std::string(200'000, 'x');
            return resp;
        });

        return ctx;
    }

    [[nodiscard]]
    mc::controller::config
    client_config()
    {
        mc::controller::config cfg;
        cfg.logger = spdlog::default_logger();
        cfg.num_threads = 1;

        return cfg;
    }

    [[nodiscard]]
    std::string
    url(const std::uint16_t port, const std::string_view target)
    {
        return "http://" + std::string{ addr } + ":" + std::to_string(port) + std::string{ target };
    }
}

TEST_SUITE("client - requests")
{
    TEST_CASE("response filter gets to see the header of the response")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            constexpr std::uint16_t port = 25164;

            auto server_session = start(make_server(port));
            mc::controller ctrl{ client_config() };
            auto client_session = start(ctrl);

            recording_filter filter;
            const auto rec = filter.rec;

            const auto resp = co_await ctrl.http_request(malloy::http::method::get, url(port, "/teapot"), std::move(filter));
            REQUIRE(resp);
            CHECK_EQ(resp->result(), malloy::http::status::i_am_a_teapot);
            CHECK_EQ(resp->body(), "tea");

            CHECK_EQ(rec->body_for_status, 418);
            CHECK_EQ(rec->setup_body_status, 418);
            CHECK_EQ(rec->field, "yes");
        });
    }

    TEST_CASE("Host header field carries the port")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            constexpr std::uint16_t port = 25167;

            auto server_session = start(make_server(port));
            mc::controller ctrl{ client_config() };
            auto client_session = start(ctrl);

            SUBCASE("URL")
            {
                const auto resp = co_await ctrl.http_request(url(port, "/host"));
                REQUIRE(resp);
                CHECK_EQ(resp->body(), std::string{ addr } + ":" + std::to_string(port));
            }

            SUBCASE("assembled request")
            {
                const malloy::http::request<> req{ malloy::http::method::get, addr, port, "/host" };
                const auto resp = co_await ctrl.http_request(req);
                REQUIRE(resp);
                CHECK_EQ(resp->body(), std::string{ addr } + ":" + std::to_string(port));
            }

            SUBCASE("request without host")
            {
                malloy::http::request<> req;
                req.method(malloy::http::method::get);
                req.target("/host");
                const auto resp = co_await ctrl.http_request(req);
                REQUIRE_FALSE(resp);
                CHECK_EQ(resp.error(), boost::system::errc::invalid_argument);
            }
        });
    }

    TEST_CASE("HEAD request")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            constexpr std::uint16_t port = 25166;

            auto server_session = start(make_server(port));
            mc::controller ctrl{ client_config() };
            auto client_session = start(ctrl);

            // The header announces a body which is never sent
            const auto resp = co_await ctrl.http_request(malloy::http::method::head, url(port, "/large"));
            REQUIRE_MESSAGE(resp, resp.error().message());
            CHECK_EQ(resp->result(), malloy::http::status::ok);
            CHECK_EQ((*resp)[malloy::http::field::content_length], "200000");
            CHECK(resp->body().empty());
        });
    }

    TEST_CASE("response body which does not arrive together with the header")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            constexpr std::uint16_t port = 25165;

            auto server_session = start(make_server(port));
            mc::controller ctrl{ client_config() };
            auto client_session = start(ctrl);

            const auto resp = co_await ctrl.http_request(url(port, "/large"));
            REQUIRE(resp);
            CHECK_EQ(resp->result(), malloy::http::status::ok);
            CHECK_EQ(resp->body(), std::string(200'000, 'x'));
        });
    }
}
