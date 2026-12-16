#pragma once

#include "connection.hpp"
#include "../../core/awaitable.hpp"
#include "../../core/tcp/stream.hpp"

#include <boost/beast/ssl/ssl_stream.hpp>

namespace malloy::client::http
{

    /**
     * A TLS (SSL) HTTPS connection.
     */
    template<typename... ConnArgs>
    class connection_tls :
        public connection<connection_tls<ConnArgs...>, ConnArgs...>,
        public std::enable_shared_from_this<connection_tls<ConnArgs...>>
    {
        using parent_t = connection<connection_tls<ConnArgs...>, ConnArgs...>;

    public:
        connection_tls(
            std::shared_ptr<spdlog::logger> logger,
            boost::asio::io_context& io_ctx,
            boost::asio::ssl::context& tls_ctx,
            const std::uint64_t body_limit
        ) :
            parent_t(std::move(logger), body_limit),
            m_stream(boost::asio::make_strand(io_ctx), tls_ctx)     // ToDo: make_strand() necessary since we're using coroutines?
        {
        }

        // Called by base class
        [[nodiscard]]
        boost::beast::ssl_stream<malloy::tcp::stream<>>&
        stream()
        {
            return m_stream;
        }

        // Called by base class
        awaitable<malloy::error_code>
        hook_connected()
        {
            // Perform the TLS handshake
            parent_t::set_stream_timeout(std::chrono::seconds(30));  // ToDo: Do not hard-code!
            malloy::error_code ec;
            co_await m_stream.async_handshake(boost::asio::ssl::stream_base::client, boost::asio::redirect_error(boost::asio::use_awaitable, ec));
            co_return ec;
        }

        // Called by base class
        awaitable<void>
        hook_shutdown()
        {
            // Let the server know that we're done (close_notify). Errors are expected here (eg. the server just closes the
            // connection) and we got the response anyway.
            parent_t::set_stream_timeout(std::chrono::seconds(30));  // ToDo: Do not hard-code!
            malloy::error_code ec;
            co_await m_stream.async_shutdown(boost::asio::redirect_error(boost::asio::use_awaitable, ec));
        }

    private:
        boost::beast::ssl_stream<malloy::tcp::stream<>> m_stream;
    };
}
