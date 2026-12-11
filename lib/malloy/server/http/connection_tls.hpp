#pragma once

#include "connection.hpp"
#include "../../core/tcp/stream.hpp"

#include <boost/beast/ssl/ssl_stream.hpp>

#include <chrono>

namespace malloy::server::http
{

    /**
     * A TLS connection.
     */
    class connection_tls :
        public connection<connection_tls>,
        public std::enable_shared_from_this<connection_tls>
    {
        friend connection;

    public:
        connection_tls(
            std::shared_ptr<spdlog::logger> logger,
            boost::asio::ip::tcp::socket&& socket,
            std::shared_ptr<boost::asio::ssl::context> ctx,
            boost::beast::flat_buffer buffer,
            std::shared_ptr<const std::filesystem::path> doc_root,
            std::shared_ptr<handler> router
        ) :
            connection<connection_tls>(
                logger,
                std::move(buffer),
                std::move(router),
                std::move(doc_root)
            ),
            m_ctx(std::move(ctx)),
            m_stream(std::move(socket), *m_ctx)
        {
        }

        // Called by the base class
        [[nodiscard]]
        boost::beast::ssl_stream<malloy::tcp::stream<>>&
        stream()
        {
            return m_stream;
        }

        [[nodiscard]]
        boost::beast::ssl_stream<malloy::tcp::stream<>>
        release_stream()
        {
            return std::move(m_stream);
        }

        // Called by the base class
        [[nodiscard]]
        awaitable<malloy::error_code>
        hook_start()
        {
            // Set the timeout.
            boost::beast::get_lowest_layer(m_stream).expires_after(std::chrono::seconds(30));

            // Perform the SSL handshake
            // Note, this is the buffered version of the handshake.
            const auto [ec, bytes_used] = co_await m_stream.async_handshake(
                boost::asio::ssl::stream_base::server,
                m_buffer.data(),
                boost::asio::as_tuple(boost::asio::use_awaitable)
            );
            if (ec)
                co_return ec;

            // Consume the portion of the buffer used by the handshake
            m_buffer.consume(bytes_used);

            co_return malloy::error_code{ };
        }

        // Called by the base class
        [[nodiscard]]
        awaitable<void>
        hook_close()
        {
            // Set the timeout.
            boost::beast::get_lowest_layer(m_stream).expires_after(std::chrono::seconds(30));

            // Perform the SSL shutdown
            // At this point the connection is closed gracefully, whatever the outcome
            [[maybe_unused]] const auto [ec] = co_await m_stream.async_shutdown(boost::asio::as_tuple(boost::asio::use_awaitable));
        }

    private:
        std::shared_ptr<boost::asio::ssl::context> m_ctx;   // Keep the context alive
        boost::beast::ssl_stream<malloy::tcp::stream<>> m_stream;
    };

}
