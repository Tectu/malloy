#pragma once

#include "connection.hpp"
#include "../../core/tcp/stream.hpp"

#include <chrono>
#include <cstddef>
#include <vector>

namespace malloy::server::http
{

    /**
     * A plain connection.
     */
    class connection_plain :
        public connection<connection_plain>,
        public std::enable_shared_from_this<connection_plain>
    {
        friend connection;

    public:
        // Create the session
        connection_plain(
            std::shared_ptr<spdlog::logger> logger,
            boost::asio::ip::tcp::socket&& socket,
            boost::beast::flat_buffer buffer,
            std::shared_ptr<const std::filesystem::path> doc_root,
            std::shared_ptr<handler> router
        ) :
            connection<connection_plain>(
                std::move(logger),
                std::move(buffer),
                std::move(router),
                std::move(doc_root)
            ),
            m_stream(std::move(socket))
        {
        }

        // Called by the base class
        [[nodiscard]]
        malloy::tcp::stream<>&
        stream()
        {
            return m_stream;
        }

        /**
         * Release the stream.
         *
         * @return The stream.
         */
        [[nodiscard]]
        malloy::tcp::stream<>
        release_stream()
        {
            return std::move(m_stream);
        }

        // Called by the base class
        [[nodiscard]]
        awaitable<malloy::error_code>
        hook_start()
        {
            co_return malloy::error_code{ };
        }

        /**
         * Close the connection.
         */
        // Called by the base class
        [[nodiscard]]
        awaitable<void>
        hook_close()
        {
            // Send a TCP shutdown
            boost::beast::error_code ec;
            m_stream.socket().shutdown(boost::asio::ip::tcp::socket::shutdown_send, ec);

            // Lingering close: Keep reading (and discarding) until the client closes its side or the timeout expires.
            // Closing the socket while the client is still sending (eg. a request body nobody read) makes the TCP stack
            // reset the connection. Some clients (notably on Windows) then discard the response they already received.
            std::vector<char> buffer(linger_buffer_size);
            m_stream.expires_after(linger_timeout);
            while (true) {
                const auto [read_ec, bytes_transferred] = co_await m_stream.async_read_some(
                    boost::asio::buffer(buffer),
                    boost::asio::as_tuple(boost::asio::use_awaitable)
                );

                // EOF, timeout or another error: We're done, the socket gets closed once the last reference is gone
                if (read_ec)
                    break;
            }
        }

    private:
        static constexpr std::size_t linger_buffer_size = 4096;
        static constexpr std::chrono::seconds linger_timeout{ 5 };

        malloy::tcp::stream<> m_stream;
    };

}
