#include "connection_detector.hpp"
#include "connection_plain.hpp"
#include "../routing/router.hpp"
#include "../../core/tcp/stream.hpp"

#if MALLOY_FEATURE_TLS
    #include "connection_tls.hpp"
#endif

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <spdlog/logger.h>

#include <chrono>
#include <stdexcept>

using namespace malloy::server::http;

/**
 * Router adaptor.
 *
 * @details This is needed to break the dependency cycle between connection and router.
 *
 * @sa connection
 */
template<typename Derived>
class router_adaptor :
    public connection<Derived>::handler
{
    using router_t = std::shared_ptr<malloy::server::router>;

public:
    using http_conn_t = const connection_t&;
    using req_t = std::shared_ptr<typename connection<Derived>::request_generator>;

    /**
     * Constructor.
     *
     * @param router The router.
     */
    explicit
    router_adaptor(router_t router) :
        m_router{ std::move(router) }
    {
    }

    malloy::awaitable<void>
    websocket(const std::filesystem::path& root, const req_t& req, const std::shared_ptr<malloy::server::websocket::connection>& conn) override
    {
        conn->logger()->info(
            "WS request: {} {}",
            std::string_view{req->header().method_string()},
            std::string_view{req->header().target()}
        );

        return m_router->template handle_request<true, Derived>(root, req, conn);
    }

    malloy::awaitable<void>
    http(const std::filesystem::path& root, const req_t& req, http_conn_t conn) override
    {
        malloy::log(
            conn,
            spdlog::level::info,
            "HTTP request: {} {}",
            std::string_view{req->header().method_string()},
            std::string_view{req->header().target()}
        );

        return m_router->template handle_request<false, Derived>(root, req, conn);
    }

    malloy::awaitable<bool>
    websocket_rejected_by_policy(const req_t& req, http_conn_t conn) override
    {
        return m_router->is_handled_by_policies_recursive(req->header(), conn);
    }

    malloy::awaitable<bool>
    websocket_rejected_without_endpoint(const req_t& req, http_conn_t conn) override
    {
        if (m_router->has_websocket_endpoint(req->header()))
            co_return false;

        malloy::log(
            conn,
            spdlog::level::info,
            "no endpoint for WS request: {}",
            std::string_view{req->header().target()}
        );

        co_await malloy::server::detail::send_response(
            req->header(),
            malloy::http::generator::not_found(malloy::http::resource_string(req->header())),
            conn,
            m_router->server_string()
        );

        co_return true;
    }

private:
    router_t m_router;
};

malloy::awaitable<void>
malloy::server::http::detect_and_run(
    std::shared_ptr<spdlog::logger> logger,
    boost::asio::ip::tcp::socket socket,
    [[maybe_unused]] std::shared_ptr<boost::asio::ssl::context> ctx,
    std::shared_ptr<const std::filesystem::path> doc_root,
    std::shared_ptr<malloy::server::router> router,
    connection_config cfg
)
{
    // Sanity check logger
    if (!logger)
        throw std::invalid_argument("no valid logger provided.");

    malloy::tcp::stream<> stream{ std::move(socket) };
    boost::beast::flat_buffer buffer;

    // Set the timeout.
    boost::beast::get_lowest_layer(stream).expires_after(cfg.timeout);

    // Detect a TLS handshake
    [[maybe_unused]] const auto [ec, is_tls] = co_await boost::beast::async_detect_ssl(
        stream,
        buffer,
        boost::asio::as_tuple(boost::asio::use_awaitable)
    );
    if (ec) {
        // Note: This is nothing unusual, it's just a client which connected and went away again (or never sent anything)
        logger->debug("connection type detection error: {}", ec.message());
        co_return;
    }

#if MALLOY_FEATURE_TLS
    // TLS connection
    if (is_tls && ctx) {
        auto conn = std::make_shared<connection_tls>(
            logger,
            stream.release_socket(),
            ctx,
            std::move(buffer),
            doc_root,
            std::make_shared<router_adaptor<connection_tls>>(router)
        );
        conn->cfg = cfg;
        co_await conn->run();

        co_return;
    }

    // Don't serve plain connections on a TLS listener unless explicitly allowed
    if (ctx && !cfg.allow_plain) {
        logger->info("rejecting plain connection on TLS listener.");
        co_return;
    }
#endif

    // Plain connection
    auto conn = std::make_shared<connection_plain>(
        logger,
        stream.release_socket(),
        std::move(buffer),
        doc_root,
        std::make_shared<router_adaptor<connection_plain>>(router)
    );
    conn->cfg = cfg;
    co_await conn->run();
}
