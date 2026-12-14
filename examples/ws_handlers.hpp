#pragma once

#include <malloy/core/awaitable.hpp>
#include <malloy/core/error.hpp>
#include <malloy/core/utils.hpp>
#include <malloy/core/http/request.hpp>
#include <malloy/core/websocket/connection.hpp>

#include <boost/asio/steady_timer.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <fmt/format.h>
#include <spdlog/spdlog.h>

#include <chrono>
#include <memory>

namespace malloy::examples::ws
{

    /**
     * A server-side WebSocket connection.
     */
    using server_connection = std::shared_ptr<malloy::websocket::connection<false>>;

    /**
     * Echoes back every message until the client closes the connection.
     *
     * @param req The request which asked for the upgrade to a WebSocket connection.
     * @param conn The connection.
     */
    inline
    malloy::awaitable<void>
    server_echo(const malloy::http::request<>& req, const server_connection& conn)
    {
        // Accept the connection
        if (const auto ec = co_await conn->accept(req); ec)
            co_return;

        boost::beast::flat_buffer buffer;
        while (true) {
            // Read a message
            const auto bytes_read = co_await conn->read(buffer);
            if (!bytes_read) {
                // Anything but the client closing the connection is worth mentioning
                if (bytes_read.error() != malloy::websocket::error::closed)
                    spdlog::error("oh no, I couldn't read: '{}'", bytes_read.error().message());

                co_return;
            }

            // Send it back
            const auto message = buffer.cdata();
            const auto bytes_written = co_await conn->send(message);
            if (!bytes_written) {
                spdlog::error("I failed to write: '{}'", bytes_written.error().message());
                co_return;
            }

            buffer.consume(buffer.size());
        }
    }

    /**
     * Sends a couple of messages to the client (one per second) and closes the connection afterwards.
     *
     * @param req The request which asked for the upgrade to a WebSocket connection.
     * @param conn The connection.
     */
    inline
    malloy::awaitable<void>
    server_timer(const malloy::http::request<>& req, const server_connection& conn)
    {
        constexpr int count = 5;

        // Accept the connection
        if (const auto ec = co_await conn->accept(req); ec)
            co_return;

        boost::asio::steady_timer timer{ conn->get_executor() };
        for (int i = 0; i < count; i++) {
            // Send a message
            const auto bytes_written = co_await conn->send(fmt::format("i = {}", i));
            if (!bytes_written) {
                spdlog::error("Uh oh, I couldn't write: '{}'", bytes_written.error().message());
                co_return;
            }

            // Wait a bit
            timer.expires_after(std::chrono::seconds{ 1 });
            co_await timer.async_wait(boost::asio::use_awaitable);
        }

        // Close the connection, we've finished our job
        co_await conn->disconnect();
    }

}
