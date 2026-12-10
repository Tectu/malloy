#pragma once

#include "connection_config.hpp"
#include "../../core/awaitable.hpp"

#include <boost/asio/ip/tcp.hpp>

#include <filesystem>
#include <memory>

namespace boost::asio::ssl
{
    class context;
}

namespace spdlog
{
    class logger;
}

namespace malloy::server
{
    class router;
}

namespace malloy::server::http
{

    /**
     * Detects whether a new connection is a plain or a TLS connection and runs it.
     *
     * @details This is done by looking for a TLS handshake. The returned coroutine completes once the connection is done.
     *
     * @note This needs to be executed within the strand of the socket.
     *
     * @param logger The logger of the connection.
     * @param socket The socket of the accepted connection.
     * @param ctx The TLS context (if any).
     * @param doc_root The path to the HTTP doc root.
     * @param router The router.
     * @param cfg The connection configuration.
     */
    [[nodiscard]]
    awaitable<void>
    detect_and_run(
        std::shared_ptr<spdlog::logger> logger,
        boost::asio::ip::tcp::socket socket,
        std::shared_ptr<boost::asio::ssl::context> ctx,
        std::shared_ptr<const std::filesystem::path> doc_root,
        std::shared_ptr<malloy::server::router> router,
        connection_config cfg
    );

}
