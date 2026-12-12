#include "../../../test.hpp"
#include "../../../coroutine_executor.hpp"

#include <malloy/client/controller.hpp>

#include <boost/asio/ip/tcp.hpp>

#include <thread>

namespace mc = malloy::client;

TEST_SUITE("client - http")
{

    TEST_CASE("nonexisting host")
    {
        co_spawn([]() -> malloy::awaitable<void> {
            mc::controller::config cfg;
            cfg.logger = spdlog::default_logger();
            cfg.num_threads = 1;
            mc::controller ctrl{cfg};

            auto tkn = start(ctrl);

            // Make request
            auto resp = co_await ctrl.http_request(
                malloy::http::method::get,
                "http://www.doesnotexistforsure2390124.com");
            REQUIRE(!resp);
            //CHECK_EQ(resp.error(), malloy::error_code::host_unreachable); // ToDo
        });
    }


    TEST_CASE("server closes connection without response")
    {
        constexpr std::uint16_t port = 25143;

        boost::asio::io_context ioc;
        boost::asio::ip::tcp::acceptor acceptor{ ioc, { boost::asio::ip::make_address("127.0.0.1"), port } };
        std::jthread server{ [&acceptor] {
            boost::asio::ip::tcp::socket socket{ acceptor.get_executor() };
            acceptor.accept(socket);
            socket.close();
        } };

        co_spawn([]() -> malloy::awaitable<void> {
            mc::controller::config cfg;
            cfg.logger = spdlog::default_logger();
            mc::controller ctrl{ cfg };

            auto session = start(ctrl);

            malloy::http::request<> req{ malloy::http::method::get, "127.0.0.1", port, "/" };
            auto resp = co_await ctrl.http_request(req);
            CHECK_FALSE(resp);
        });
    }
}
