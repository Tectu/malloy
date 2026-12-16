#include "listener.hpp"
#include "http/connection_detector.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <spdlog/logger.h>

#include <chrono>
#include <exception>
#include <format>
#include <string>
#include <string_view>
#include <system_error>

using namespace malloy;
using namespace malloy::server;

namespace
{

    /**
     * Logs the exception that escaped a coroutine (if any).
     *
     * @param logger The logger to use.
     * @param level The log level.
     * @param context What the coroutine was doing.
     * @param e The exception (if any).
     */
    void
    log_exception(spdlog::logger& logger, const spdlog::level::level_enum level, const std::string_view context, const std::exception_ptr e)
    {
        if (!e)
            return;

        try {
            std::rethrow_exception(e);
        }
        catch (const std::exception& ex) {
            logger.log(level, "{}: {}", context, ex.what());
        }
        catch (...) {
            logger.log(level, "{}: unknown exception", context);
        }
    }

}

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

    // Setting up the acceptor might fail (eg. the port is in use). There is no point in a listener which can't accept
    // connections: Let the caller know.
    // Note: The acceptor gets closed by its destructor.
    const auto fail = [this](const std::string& what, const boost::beast::error_code& error) {
        m_logger->critical("listener::listener(): {}: {}", what, error.message());

        throw std::system_error{ error, what };
    };

    // Open the acceptor
    m_acceptor.open(endpoint.protocol(), ec);
    if (ec)
        fail("could not open acceptor", ec);

    // Allow address reuse
    m_acceptor.set_option(boost::asio::socket_base::reuse_address(true), ec);
    if (ec)
        fail("could not set option to allow address reuse", ec);

    // Bind to the server address
    m_acceptor.bind(endpoint, ec);
    if (ec)
        fail("could not bind to end-point", ec);

    // Start listening for connections
    m_acceptor.listen(boost::asio::socket_base::max_listen_connections, ec);
    if (ec)
        fail("could not start listening", ec);
}

// Start accepting incoming connections
void
listener::run()
{
    m_logger->trace("listener::run()");

    // Don't spin on accept errors
    if (!m_acceptor.is_open()) {
        m_logger->critical("listener::run(): acceptor is not open, not accepting any connections.");
        return;
    }

    // We need to be executing within a strand to perform async operations on the acceptor.
    // The coroutine keeps the listener alive.
    boost::asio::co_spawn(
        m_acceptor.get_executor(),
        [self = shared_from_this()] {
            return self->accept_loop();
        },
        [logger = m_logger](const std::exception_ptr e) {
            log_exception(*logger, spdlog::level::critical, "listener stopped accepting connections", e);
        }
    );
}

malloy::awaitable<void>
listener::accept_loop()
{
    while (true) {
        m_logger->trace("listener::accept_loop()");

        // The new connection gets its own strand.
        // Note: Not bound by value because of GCC bug 124584 (GCC 15.1 to 15.3 and 16.1, fixed in 16.2): The object
        //       behind the binding would be destroyed once too often, or never. Use the intended code again once those
        //       are out of use.
#if 0
        auto [ec, peer] = co_await m_acceptor.async_accept(
            boost::asio::make_strand(m_io_ctx),
            boost::asio::as_tuple(boost::asio::use_awaitable)
        );
#else
        auto accepted = co_await m_acceptor.async_accept(
            boost::asio::make_strand(m_io_ctx),
            boost::asio::as_tuple(boost::asio::use_awaitable)
        );
        auto& [ec, peer] = accepted;
#endif

        // Check for errors
        if (ec) {
            // The acceptor was closed (eg. server shutting down)
            if (ec == boost::asio::error::operation_aborted || !m_acceptor.is_open())
                co_return;

            m_logger->error("listener::accept_loop(): {}", ec.message());

            // Out of resources (eg. file descriptors). Wait a bit before trying again instead of spinning.
            if (ec == boost::asio::error::no_descriptors || ec == boost::asio::error::no_buffer_space || ec == boost::asio::error::no_memory) {
                m_accept_retry_timer.expires_after(std::chrono::milliseconds(100));
                const auto [timer_ec] = co_await m_accept_retry_timer.async_wait(boost::asio::as_tuple(boost::asio::use_awaitable));
                if (timer_ec)
                    co_return;
            }

            // Accept another connection
            continue;
        }

        // Get the remote endpoint
        // The peer might have already reset the connection at this point.
        boost::asio::ip::tcp::socket socket{ std::move(peer) };
        const auto remote = socket.remote_endpoint(ec);
        if (ec) {
            m_logger->debug("listener::accept_loop(): could not get remote endpoint: {}", ec.message());
            continue;
        }

        // Setup connection logger
        auto connection_logger = m_connection_logger->clone(
            std::format(
                "{}:{}",
                remote.address().to_string(),
                remote.port()
            )
        );
        connection_logger->info("accepting incoming connection");

        // Run the connection in its own coroutine, within its own strand.
        // This will automatically run the correct type of connection (eg. plain or TLS).
        auto executor = socket.get_executor();
        boost::asio::co_spawn(
            std::move(executor),
            http::detect_and_run(
                connection_logger,
                std::move(socket),
                m_tls_ctx,
                m_doc_root,
                m_router,
                m_connection_cfg
            ),
            [connection_logger](const std::exception_ptr e) {
                log_exception(*connection_logger, spdlog::level::err, "unhandled exception in connection", e);
            }
        );
    }
}
