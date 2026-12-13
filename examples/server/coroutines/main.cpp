#include "../../example.hpp"

#include <malloy/server/routing_context.hpp>
#include <malloy/server/routing/router.hpp>
#ifdef MALLOY_EXAMPLE_WITH_CLIENT
    #include <malloy/client/controller.hpp>
#endif

#include <boost/asio/steady_timer.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>

#include <algorithm>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

int main()
{
    // Create malloy controller config
    malloy::server::routing_context::config cfg;
    setup_example_config(cfg);
    cfg.interface   = "127.0.0.1";
    cfg.port        = 8080;

    // Create malloy controller
    malloy::server::routing_context c{cfg};

#ifdef MALLOY_EXAMPLE_WITH_CLIENT
    // Create a client for making requests to other servers from within route handlers
    malloy::client::controller::config client_cfg;
    client_cfg.logger      = cfg.logger;
    client_cfg.num_threads = 1;
    malloy::client::controller client{client_cfg};
    [[maybe_unused]] auto client_session = start(client);
#endif

    // Create the router
    auto& router = c.router();
    {
        using namespace malloy::http;

        // A regular route handler: It returns the response right away
        router.add(method::get, "/", [](const auto& req) {
            response resp{ status::ok };
            resp.body() = "<html><body><h1>Hello Malloy!</h1><p>Demo: server-coroutines</p></body></html>";

            return resp;
        });

        // A route handler which is a coroutine: It returns an awaitable of the response.
        // While waiting for the timer the handler is suspended, the I/O thread is free to serve other connections.
        //
        // Note: The request and the captures stay valid until the coroutine completed.
        router.add(method::get, "/delay/(\\d+)", [](const auto& req, const std::vector<std::string>& captures) -> malloy::awaitable<response<>> {
            const auto delay = std::chrono::milliseconds{ std::min(std::stoi(captures.at(0)), 60'000) };

            boost::asio::steady_timer timer{ co_await boost::asio::this_coro::executor, delay };
            co_await timer.async_wait(boost::asio::use_awaitable);

            response resp{ status::ok };
            resp.body() = "delayed by " + std::to_string(delay.count()) + " ms";

            co_return resp;
        });

        // A coroutine has to spell out its return type, also when returning a variant of responses
        router.add(method::get, "/file", [](const auto& req) -> malloy::awaitable<generator::file_response> {
            co_return generator::file(examples_doc_root, "index.html");
        });

#ifdef MALLOY_EXAMPLE_WITH_CLIENT
        // Make a request to another server and respond with what it returned
        router.add(method::get, "/upstream", [&client](const auto& req) -> malloy::awaitable<response<>> {
            auto upstream = co_await client.http_request("http://www.example.com");
            if (!upstream) {
                response resp{ status::bad_gateway };
                resp.body() = upstream.error().message();

                co_return resp;
            }

            response resp{ status::ok };
            resp.set(field::content_type, (*upstream)[field::content_type]);
            resp.body() = upstream->body();

            co_return resp;
        });
#endif

        // Access policies can be coroutines too
        router.add_policy("/delay/9.*", [](const auto& header) -> malloy::awaitable<std::optional<response<>>> {
            boost::asio::steady_timer timer{ co_await boost::asio::this_coro::executor, std::chrono::milliseconds{ 100 } };
            co_await timer.async_wait(boost::asio::use_awaitable);

            response resp{ status::forbidden };
            resp.body() = "delays starting with a 9 are not allowed";

            co_return resp;
        });
    }

    // Start
    start(std::move(c)).run();

    return EXIT_SUCCESS;
}
