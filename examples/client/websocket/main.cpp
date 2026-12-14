#include "../../example.hpp"

#include <malloy/client/controller.hpp>

#include <iostream>
#include <string>

/**
 * @note This example works together with the server websocket example.
 */
malloy::awaitable<void>
example()
{
    // Create the controller config
    malloy::client::controller::config cfg;
    cfg.num_threads = 1;
    cfg.logger      = create_example_logger();

    // Create the controller
    malloy::client::controller c{cfg};

#if MALLOY_FEATURE_TLS
    // Initialize TLS
    // This is only needed for secure connections (wss://).
    if (!c.init_tls()) {
        spdlog::error("initializing TLS context failed.");
        co_return;
    }
    c.add_ca_file("../../examples/server/static_content/malloy.cert");

    const std::string base_url = "wss://127.0.0.1:8080";
#else
    const std::string base_url = "ws://127.0.0.1:8080";
#endif

    // Start
    [[maybe_unused]] auto session = start(c);

    // Connect to the /echo endpoint of the websocket example server
    {
        // Make connection
        auto conn_exp = co_await c.ws_connect(base_url + "/echo");
        if (!conn_exp) {
            spdlog::error("could not connect: {}", conn_exp.error().message());
            co_return;
        }
        const auto conn = std::move(*conn_exp);

        // Send a message
        const auto bytes_written = co_await conn->send("Hello from Malloy!");
        if (!bytes_written) {
            spdlog::error("could not send message to server: {}", bytes_written.error().message());
            co_return;
        }

        // Read the echo
        const auto message = co_await conn->read();
        if (!message) {
            spdlog::error("could not read message from server: {}", message.error().message());
            co_return;
        }
        std::cout << malloy::buffers_to_string(message->cdata()) << '\n';

        // Close the connection
        co_await conn->disconnect();
    }

    // Connect to the /timer endpoint of the websocket example server
    {
        // Make connection
        auto conn_exp = co_await c.ws_connect(base_url + "/timer");
        if (!conn_exp) {
            spdlog::error("could not connect: {}", conn_exp.error().message());
            co_return;
        }
        const auto conn = std::move(*conn_exp);

        // Read until the server closes the connection
        while (true) {
            const auto message = co_await conn->read();
            if (!message) {
                if (message.error() == malloy::websocket::error::closed)
                    spdlog::info("server closed the connection");
                else
                    spdlog::error("could not read message from server: {}", message.error().message());

                break;
            }

            std::cout << malloy::buffers_to_string(message->cdata()) << std::endl;
        }
    }

    // Session will stop the client controller when it goes out of scope
}

// Include main() which will invoke the example() coroutine
#include "../client_example_main.hpp"
