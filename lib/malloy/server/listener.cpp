#include "listener.hpp"
#include "http/connection_detector.hpp"

#include <boost/asio/strand.hpp>
#include <spdlog/logger.h>

using namespace malloy;
using namespace malloy::server;

listener::listener(
    std::shared_ptr<spdlog::logger> logger,
    std::shared_ptr<spdlog::logger> connection_logger,
    boost::asio::io_context& ioc,
    std::shared_ptr<boost::asio::ssl::context> tls_ctx,
    const boost::asio::ip::tcp::endpoint& endpoint,
    std::shared_ptr<server::router> router,
    std::shared_ptr<const std::filesystem::path> http_doc_root,
    http::connection_config connection_cfg
) :
    m_logger(std::move(logger)),
    m_connection_logger(std::move(connection_logger)),
    m_io_ctx(ioc),
    m_tls_ctx(std::move(tls_ctx)),
    m_acceptor(boost::asio::make_strand(ioc)),
    m_accept_retry_timer(m_acceptor.get_executor()),
    m_router(std::move(router)),
    m_doc_root(std::move(http_doc_root)),
    m_connection_cfg{std::move(connection_cfg)}
{
    boost::beast::error_code ec;

    // Sanity check on logger
    if (!m_logger)
        throw std::invalid_argument("did not receive a valid logger instance.");
    if (!m_connection_logger)
        throw std::invalid_argument("did not receive a valid connection logger instance.");

    // Open the acceptor
    m_acceptor.open(endpoint.protocol(), ec);
    if (ec) {
        m_logger->critical("listener::listener(): could not open acceptor: {}", ec.message());
        return;
    }

    // Allow address reuse
    m_acceptor.set_option(boost::asio::socket_base::reuse_address(true), ec);
    if (ec) {
        m_logger->critical("listener::listener(): could not set option to allow address reuse: {}", ec.message());
        m_acceptor.close(ec);
        return;
    }

    // Bind to the server address
    m_acceptor.bind(endpoint, ec);
    if (ec) {
        m_logger->critical("could not bind to end-point: {}", ec.message());
        m_acceptor.close(ec);
        return;
    }

    // Start listening for connections
    m_acceptor.listen(boost::asio::socket_base::max_listen_connections, ec);
    if (ec) {
        m_logger->critical("could not start listening: {}", ec.message());
        m_acceptor.close(ec);
        return;
    }
}

// Start accepting incoming connections
void
listener::run()
{
    m_logger->trace("listener::run()");

    // Setting up the acceptor failed (the constructor logged why). Don't spin on accept errors.
    if (!m_acceptor.is_open()) {
        m_logger->critical("listener::run(): acceptor is not open, not accepting any connections.");
        return;
    }

    // ToDo: This can most likely be replaced to a call to this->do_accept()

    // We need to be executing within a strand to perform async operations on the I/O objects in this connection.
    boost::asio::dispatch(
        m_acceptor.get_executor(),
        boost::beast::bind_front_handler(
            &listener::do_accept,
            this->shared_from_this()
        )
    );
}

void
listener::do_accept()
{
    m_logger->trace("listener::do_accept()");

    // The new connection gets its own strand.
    m_acceptor.async_accept(
        boost::asio::make_strand(m_io_ctx),
        boost::beast::bind_front_handler(
            &listener::on_accept,
            shared_from_this())
    );
}

void
listener::on_accept(boost::beast::error_code ec, boost::asio::ip::tcp::socket socket)
{
    m_logger->trace("listener::on_accept()");

    // Check for errors
    if (ec) {
        // The acceptor was closed (eg. server shutting down)
        if (ec == boost::asio::error::operation_aborted || !m_acceptor.is_open())
            return;

        m_logger->error("listener::on_accept(): {}", ec.message());

        // Out of resources (eg. file descriptors). Wait a bit before trying again instead of spinning.
        if (ec == boost::asio::error::no_descriptors || ec == boost::asio::error::no_buffer_space || ec == boost::asio::error::no_memory) {
            m_accept_retry_timer.expires_after(std::chrono::milliseconds(100));
            m_accept_retry_timer.async_wait(
                [self = shared_from_this()](const boost::beast::error_code& timer_ec) {
                    if (!timer_ec)
                        self->do_accept();
                }
            );
            return;
        }

        // Accept another connection
        do_accept();
        return;
    }

    // Get the remote endpoint
    // The peer might have already reset the connection at this point.
    const auto remote = socket.remote_endpoint(ec);
    if (ec) {
        m_logger->debug("listener::on_accept(): could not get remote endpoint: {}", ec.message());
        do_accept();
        return;
    }

    // Setup connection logger
    auto connection_logger = m_connection_logger->clone(
        fmt::format(
            "{}:{}",
            remote.address().to_string(),
            remote.port()
        )
    );
    connection_logger->info("accepting incoming connection");

    // Create the http detector connection
    // This will automatically spawn the correct type of connection (eg. plain or TLS).
    auto connection = std::make_shared<http::connection_detector>(
        connection_logger,
        std::move(socket),
        m_tls_ctx,
        m_doc_root,
        m_router,
        m_connection_cfg
    );

    // Run the HTTP connection
    connection->run();

    // Accept another connection
    do_accept();
}
