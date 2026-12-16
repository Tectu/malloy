#pragma once

#include "connection_config.hpp"
#include "connection_t.hpp"
#include "../websocket/connection.hpp"
#include "../../core/awaitable.hpp"
#include "../../core/error.hpp"
#include "../../core/http/request.hpp"
#include "../../core/http/generator.hpp"

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/http/detail/type_traits.hpp>
#include <spdlog/logger.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <expected>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <concepts>
#include <vector>

namespace spdlog
{
    class logger;
}

namespace malloy::server::http
{

    /**
     * An HTTP server connection.
     *
     * @details The connection is a coroutine (see @ref run()) which handles one request after the other.
     *
     * @note This uses CRTP to allow using the same code for different connection types (eg. plain or TLS).
     *
     * @sa connection_plain
     * @sa connection_tls
     */
    template<class Derived>
    class connection
    {
    public:
        class request_generator
        {
            friend class connection;

        public:
            using h_parser_t = std::unique_ptr<boost::beast::http::request_parser<boost::beast::http::empty_body>>;
            using header_t = boost::beast::http::request_header<>;

            [[nodiscard]]
            header_t&
            header() { return m_header; }

            [[nodiscard]]
            const header_t&
            header() const { return m_header; }

            /**
             * Read the request body.
             *
             * @note If this returns an error there is nothing left to do for the caller: The error was logged and the
             *       client was notified (if possible).
             *
             * @tparam Body The body type.
             * @param setup Invoked with the body's value before reading into it.
             * @return The request or the error.
             */
            template<typename Body, typename SetupCb>
            [[nodiscard]]
            awaitable< std::expected<malloy::http::request<Body>, malloy::error_code> >
            body(SetupCb setup)
            {
                using body_t = std::decay_t<Body>;

                auto& conn = *m_parent;

                boost::beast::http::request_parser<body_t> parser{ std::move(*m_parser) };
                parser.get().base() = m_header;
                std::invoke(setup, parser.get().body());

                // Read the body piece by piece.
                // The timeout applies to each piece rather than to the entire body: A large body or a slow connection
                // may take its time, while a client which stops sending gets dropped. It's set anew in any case, the
                // one set for reading the header might have (nearly) expired by now.
                // Note: We're reading into the connection's buffer so that any data following the body (eg. pipelined requests) is not lost.
                malloy::error_code ec;
                parser.eager(true);
                while (!parser.is_done()) {
                    boost::beast::get_lowest_layer(conn.derived().stream()).expires_after(std::chrono::seconds(30));

                    const auto [read_ec, bytes_transferred] = co_await boost::beast::http::async_read_some(
                        conn.derived().m_stream,
                        conn.m_buffer,
                        parser,
                        boost::asio::as_tuple(boost::asio::use_awaitable)
                    );
                    if (read_ec) {
                        ec = read_ec;
                        break;
                    }
                }
                if (ec) {    // TODO: see #40
                    conn.m_logger->error("failed to read http request body: '{}'", ec.message());

                    // Let the client know if the body is too large
                    if (ec == boost::beast::http::error::body_limit)
                        co_await conn.send_payload_too_large();

                    co_return std::unexpected(ec);
                }

                conn.m_body_pending = false;

                co_return malloy::http::request<Body>{ parser.release() };
            }

            /**
             * Read the request body.
             *
             * @sa body(SetupCb)
             *
             * @tparam Body The body type.
             * @return The request or the error.
             */
            template<typename Body>
            [[nodiscard]]
            awaitable< std::expected<malloy::http::request<Body>, malloy::error_code> >
            body()
            {
                return body<Body>([](auto&){ });
            }

        private:
            request_generator(h_parser_t hparser, header_t header, std::shared_ptr<connection> parent) :
                m_parser{ std::move(hparser) },
                m_header{ std::move(header) },
                m_parent{ std::move(parent) }
            {
                assert(m_parent); // ToDo: Should this be BOOST_ASSERT?
            }

            h_parser_t m_parser;
            header_t m_header;
            std::shared_ptr<connection> m_parent;
        };

        /**
         * @details This is needed to break the dependency cycle between connection and router.
         *
         * @note The references passed to these functions need to stay valid until the returned awaitable completed.
         */
        // ToDo: Can the connections be moved? At least there is an inconsistency between WS and HTTP connection passing. Intentional?
        class handler
        {
        public:
            using request = malloy::http::request<>;
            using http_conn_t = const connection_t&;
            using path = std::filesystem::path;
            using req_t = std::shared_ptr<request_generator>;

            virtual
            ~handler() = default;

            [[nodiscard]]
            virtual
            awaitable<void>
            websocket(const path& root, const req_t& req, const std::shared_ptr<malloy::server::websocket::connection>&) = 0;

            [[nodiscard]]
            virtual
            awaitable<void>
            http(const path& root, const req_t& req, http_conn_t) = 0;

            [[nodiscard]]
            virtual
            awaitable<bool>
            websocket_rejected_by_policy(const req_t& req, http_conn_t) = 0;

            /**
             * Rejects a WebSocket upgrade request if there is no endpoint for it.
             *
             * @return Whether the request was rejected. If so, the response was sent already.
             */
            [[nodiscard]]
            virtual
            awaitable<bool>
            websocket_rejected_without_endpoint(const req_t& req, http_conn_t) = 0;
        };

        /**
         * Session configuration structure.
         */
        using config = connection_config;

        /**
         * The connection configuration.
         */
        config cfg;

        /**
         * Constructor
         *
         * @param logger
         * @param buffer
         * @param router
         * @param http_doc_root
         */
        connection(
            std::shared_ptr<spdlog::logger> logger,
            boost::beast::flat_buffer buffer,
            std::shared_ptr<handler> router,
            std::shared_ptr<const std::filesystem::path> http_doc_root
        ) :
            m_buffer(std::move(buffer)),
            m_logger(std::move(logger)),
            m_doc_root(std::move(http_doc_root)),
            m_router(std::move(router))
        {
            // Sanity check logger
            if (!m_logger)
                throw std::runtime_error("did not receive a valid logger instance.");

            // Sanity check router
            if (!m_router)
                throw std::runtime_error("did not receive a valid router instance.");
        }

        /**
         * Get the logger instance.
         *
         * @details This allows different components to log to the connection specific logger.
         *
         * @return The logger instance.
         */
        [[nodiscard]]
        std::shared_ptr<spdlog::logger>
        logger() const noexcept
        {
            return m_logger;
        }

        /**
         * Run the connection.
         *
         * @details Handles one request after the other until the connection gets closed or upgraded to a WebSocket
         *          connection.
         *
         * @note This needs to be executed within the strand of the stream.
         */
        [[nodiscard]]
        awaitable<void>
        run()
        {
            // The router and the request generators refer to us
            const connection_t self{ derived().shared_from_this() };

            // Let the derived class get the stream ready (eg. TLS handshake)
            if (const auto ec = co_await derived().hook_start(); ec) {
                report_err(ec, "hook_start()");
                co_return;
            }

            while (true) {
                m_logger->trace("run(): reading request");

                // Construct a new parser for each message
                m_parser = std::make_unique<std::decay_t<decltype(*m_parser)>>();

                // Apply a reasonable limit to the allowed size
                // of the body in bytes to prevent abuse.
                m_parser->body_limit(cfg.request_body_limit);

                m_response_started = false;
                m_response_written = false;

                // Set the timeout.
                boost::beast::get_lowest_layer(derived().stream()).expires_after(std::chrono::seconds(30));

                // Read a request using the parser-oriented interface
                const auto [ec, bytes_transferred] = co_await boost::beast::http::async_read_header(
                    derived().m_stream,
                    m_buffer,
                    *m_parser,
                    boost::asio::as_tuple(boost::asio::use_awaitable)
                );
                m_logger->trace("run(): bytes read: {}", bytes_transferred);

                // This means the connection was closed
                if (ec == boost::beast::http::error::end_of_stream || ec == boost::beast::error::timeout)
                    break;

                // Check for errors
                if (ec) {
                    m_logger->error("run(): {}", ec.message());

                    // Anything else: There is nothing we can tell the client
                    if (ec != boost::beast::http::error::body_limit)
                        co_return;

                    // The Content-Length is already checked against the limit when reading the header
                    co_await send_payload_too_large();
                }

                // Handle the request
                else {
                    // Get the header
                    auto header = m_parser->get().base();

                    // Keep track of whether the request body still needs to be read
                    m_body_pending = !m_parser->is_done();

                    // Parse the request into something more useful from hereon
                    const auto gen = std::shared_ptr<request_generator>{ new request_generator{ std::move(m_parser), std::move(header), derived().shared_from_this() } }; // Private ctor

                    // Hand over to the router
                    // Any exception thrown by a handler, policy or filter ends up here. Don't let it take down the server.
                    // Note: We can't respond from within the catch block, awaiting is not possible there.
                    std::optional<std::string> exception;
                    try {
                        co_await route(gen, self);
                    }
                    catch (const std::exception& e) {
                        exception = e.what();
                    }
                    catch (...) {
                        exception = "unknown exception";
                    }
                    if (exception)
                        m_logger->error("exception while handling request: {}", *exception);

                    // Once upgraded to a WS connection, the stream no longer belongs to us.
                    if (m_stream_released)
                        co_return;

                    // Let the client know and close the connection afterwards
                    // A response might already be on its way. In that case there is nothing left we can do.
                    if (exception && !m_response_started)
                        co_await send_server_error();
                }

                // Without a response (eg. reading the request body or writing the response failed) the connection is of
                // no use anymore.
                if (!m_response_written)
                    co_return;

                // This means we should close the connection, usually because
                // the response indicated the "Connection: close" semantic.
                if (m_close)
                    break;
            }

            // Let the derived class handle closing the connection
            m_logger->trace("run(): closing");
            co_await derived().hook_close();

            // At this point the connection is closed gracefully
            m_logger->info("HTTP connection closed gracefully");
        }

        /**
         * Write a message.
         *
         * @tparam isRequest Whether the message is a request (or a response).
         * @tparam Body The request body type.
         * @tparam Fields The request fields type.
         * @param msg The message.
         */
        template<bool isRequest, class Body, class Fields>
        [[nodiscard]]
        awaitable<void>
        write(boost::beast::http::message<isRequest, Body, Fields> msg)
        {
            // Make sure that no header field contains line breaks. Otherwise, user controlled data ending up in a header
            // field (eg. a cookie or a redirect location) could be used to inject additional header fields.
            const bool invalid_field = std::ranges::any_of(msg, [](const auto& field) {
                constexpr std::string_view invalid_chars{ "\r\n\0", 3 };
                return
                    field.name_string().find_first_of(invalid_chars) != std::string_view::npos ||
                    field.value().find_first_of(invalid_chars) != std::string_view::npos;
            });
            if (invalid_field) {
                m_logger->error("refusing to send message containing invalid header field.");

                co_await send_server_error();
                co_return;
            }

            // If nobody read the request body, it's still sitting in the stream. We cannot continue reading
            // the next request from this connection as the body would be interpreted as a new request.
            if (m_body_pending)
                msg.keep_alive(false);

            m_response_started = true;

            // Write the message piece by piece.
            // The timeout applies to each piece rather than to the entire message: A large body (eg. a file) or a slow
            // connection may take its time, while a client which stops receiving gets dropped. It's set anew in any
            // case: The one set for reading the request also covered the time the handler took. A write started
            // after the timeout expired fails right away and the client would never receive the response.
            boost::beast::http::serializer<isRequest, Body, Fields> serializer{ msg };
            malloy::error_code ec;
            std::size_t bytes_transferred = 0;
            while (!serializer.is_done()) {
                boost::beast::get_lowest_layer(derived().stream()).expires_after(std::chrono::seconds(30));

                const auto [write_ec, bytes_written] = co_await boost::beast::http::async_write_some(
                    derived().m_stream,
                    serializer,
                    boost::asio::as_tuple(boost::asio::use_awaitable)
                );
                bytes_transferred += bytes_written;
                if (write_ec) {
                    ec = write_ec;
                    break;
                }
            }
            m_logger->trace("write(): bytes written: {}", bytes_transferred);

            // Check for errors
            if (ec) {
                m_logger->error("write(): {}", ec.message());
                co_return;
            }

            m_response_written = true;
            m_close = msg.need_eof();
        }

    protected:
        boost::beast::flat_buffer m_buffer;

        void
        report_err(malloy::error_code ec, std::string_view context)
        {
            m_logger->error("{}: {} (code: {})", context, ec.message(), ec.value());
        }

    private:
        friend class request_generator;

        std::shared_ptr<spdlog::logger> m_logger;
        std::shared_ptr<const std::filesystem::path> m_doc_root;
        std::shared_ptr<handler> m_router;
        bool m_body_pending = false;        ///< Whether the body of the current request still needs to be read.
        bool m_response_started = false;    ///< Whether writing a response to the current request was started.
        bool m_response_written = false;    ///< Whether a response to the current request was written successfully.
        bool m_close = false;               ///< Whether the connection needs to be closed after the last response.
        bool m_stream_released = false;     ///< Whether the stream was handed over (upgrade to a WebSocket connection).

        // Pointer to allow handoff to generator since it cannot be copied or moved
        typename request_generator::h_parser_t m_parser;

        /**
         * Cast to derived class type.
         *
         * @return Reference to the derived class type.
         */
        [[nodiscard]]
        Derived&
        derived()
        {
            return static_cast<Derived&>(*this);
        }

        /**
         * Hand a request over to the router.
         *
         * @param gen The request.
         * @param self This connection.
         */
        [[nodiscard]]
        awaitable<void>
        route(const std::shared_ptr<request_generator>& gen, const connection_t& self)
        {
            // This is an HTTP request
            if (!boost::beast::websocket::is_upgrade(gen->header())) {
                co_await m_router->http(*m_doc_root, gen, self);
                co_return;
            }

            // Access policies apply to WS requests too. Check them while we still own the stream so that we can respond.
            if (co_await m_router->websocket_rejected_by_policy(gen, self))
                co_return;

            // Same for a missing endpoint: Once upgraded, there is no way to tell the client that there is nothing here.
            if (co_await m_router->websocket_rejected_without_endpoint(gen, self))
                co_return;

            m_logger->info("upgrading HTTP connection to WS connection");

            // Create a websocket connection, transferring ownership
            // of both the socket and the HTTP request.
            boost::beast::get_lowest_layer(derived().stream()).expires_never();
            m_stream_released = true;
            const auto ws_connection = server::websocket::connection::make(
                m_logger,
                malloy::websocket::stream{derived().release_stream()},
                cfg.agent_string
            );

            // Hand over to router
            co_await m_router->websocket(*m_doc_root, gen, ws_connection);
        }

        [[nodiscard]]
        awaitable<void>
        send_payload_too_large()
        {
            malloy::http::response<> resp{ malloy::http::status::payload_too_large };
            resp.keep_alive(false);
            resp.prepare_payload();

            co_await write(std::move(resp));
        }

        [[nodiscard]]
        awaitable<void>
        send_server_error()
        {
            auto resp = malloy::http::generator::server_error("internal server error");
            resp.keep_alive(false);
            resp.prepare_payload();

            co_await write(std::move(resp));
        }
    };

}
