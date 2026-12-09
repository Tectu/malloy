#pragma once

#include "connection_config.hpp"
#include "connection_t.hpp"
#include "../websocket/connection.hpp"
#include "../../core/http/request.hpp"
#include "../../core/http/generator.hpp"

#include <boost/asio/dispatch.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/http/detail/type_traits.hpp>
#include <spdlog/logger.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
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
     * @note This uses CRTP to allow using the same code for different connection types (eg. plain or TLS).
     *
     * @sa connection_plain
     * @sa connection_tls
     */
    template<class Derived>
    class connection
    {
    public:
        class request_generator :
            public std::enable_shared_from_this<request_generator>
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

            template<typename Body, std::invocable<malloy::http::request<Body>&&> Callback, typename SetupCb>
            auto
            body(Callback&& done, SetupCb&& setup)
            {
                using namespace boost::beast::http;
                using body_t = std::decay_t<Body>;
                auto parser = std::make_shared<boost::beast::http::request_parser<body_t>>(std::move(*m_parser));
                parser->get().base() = m_header;
                std::invoke(setup, parser->get().body());

                // The body gets its own timeout. The one set for reading the header might have (nearly) expired by now.
                boost::beast::get_lowest_layer(m_parent->derived().stream()).expires_after(std::chrono::seconds(30));

                // Note: We're reading into the connection's buffer so that any data following the body (eg. pipelined requests) is not lost.
                boost::beast::http::async_read(
                    m_parent->derived().m_stream, m_parent->m_buffer, *parser,
                    [_ = m_parent,
                        done = std::forward<Callback>(done),
                        p = parser, this_ = this->shared_from_this(),
                        this
                    ](const auto& ec, auto) {
                        if (ec) {    // TODO: see #40
                            m_parent->m_logger->error("failed to read http request body: '{}'", ec.message());

                            // Let the client know if the body is too large
                            if (ec == boost::beast::http::error::body_limit)
                                m_parent->send_payload_too_large();

                            return;
                        }

                        m_parent->m_body_pending = false;

                        try {
                            done(malloy::http::request<Body>{p->release()});
                        }
                        catch (const std::exception& e) {
                            m_parent->on_handler_exception(e.what());
                        }
                        catch (...) {
                            m_parent->on_handler_exception("unknown exception");
                        }
                    }
                );
            }

            template<typename Body, std::invocable<malloy::http::request<Body>&&> Callback>
            auto
            body(Callback&& done)
            {
                return body<Body>(std::forward<Callback>(done), [](auto){});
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

            virtual
            void
            websocket(const path& root, const req_t& req, const std::shared_ptr<malloy::server::websocket::connection>&) = 0;

            virtual
            void
            http(const path& root, const req_t& req, http_conn_t) = 0;

            virtual
            bool
            websocket_rejected_by_policy(const req_t& req, http_conn_t) = 0;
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
         * Perform an asynchronous write.
         *
         * @tparam isRequest Whether the message is a request (or a response).
         * @tparam Body The request body type.
         * @tparam Fields The request fields type.
         * @param msg The request.
         */
        template<bool isRequest, class Body, class Fields>
        void
        do_write(boost::beast::http::message<isRequest, Body, Fields>&& msg)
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

                auto resp = malloy::http::generator::server_error("internal server error");
                resp.keep_alive(false);
                resp.prepare_payload();
                do_write(std::move(resp));
                return;
            }

            // If nobody read the request body, it's still sitting in the stream. We cannot continue reading
            // the next request from this connection as the body would be interpreted as a new request.
            if (m_body_pending)
                msg.keep_alive(false);

            // The lifetime of the message has to extend
            // for the duration of the async operation so
            // we use a shared_ptr to manage it.
            auto sp = std::make_shared<boost::beast::http::message<isRequest, Body, Fields>>(std::move(msg));

            // Store a type-erased version of the shared
            // pointer in the class to keep it alive.
            m_response = sp;

            // Set the timeout.
            // The one set for reading the request also covered the time the handler took. A write started after the
            // timeout expired fails right away and the client would never receive the response.
            boost::beast::get_lowest_layer(derived().stream()).expires_after(std::chrono::seconds(30));

            // Write the response
            boost::beast::http::async_write(
                derived().m_stream,
                *sp,
                boost::beast::bind_front_handler(
                    &connection::on_write,
                    derived().shared_from_this(),
                    sp->need_eof()
                )
            );
        }

        void
        do_read()
        {
            m_logger->trace("do_read()");

            // Construct a new parser for each message
            m_parser = std::make_unique<std::decay_t<decltype(*m_parser)>>();

            // Apply a reasonable limit to the allowed size
            // of the body in bytes to prevent abuse.
            m_parser->body_limit(cfg.request_body_limit);

            // Set the timeout.
            boost::beast::get_lowest_layer(derived().stream()).expires_after(std::chrono::seconds(30));

            // Read a request using the parser-oriented interface
            boost::beast::http::async_read_header(
                derived().m_stream,
                m_buffer,
                *m_parser,
                boost::beast::bind_front_handler(
                    &connection::on_read,
                    derived().shared_from_this()
                )
            );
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
        std::shared_ptr<void> m_response;
        bool m_body_pending = false;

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

        void
        on_read(boost::beast::error_code ec, std::size_t bytes_transferred)
        {
            m_logger->trace("on_read(): bytes read: {}", bytes_transferred);

            // This means the connection was closed
            if (ec == boost::beast::http::error::end_of_stream || ec == boost::beast::error::timeout)
                return do_close();

            // Check for errors
            if (ec) {
                m_logger->error("on_read(): {}", ec.message());

                // The Content-Length is already checked against the limit when reading the header
                if (ec == boost::beast::http::error::body_limit)
                    send_payload_too_large();

                return;
            }

            // Get the header
            auto header = m_parser->get().base();

            // Keep track of whether the request body still needs to be read
            m_body_pending = !m_parser->is_done();

            // Parse the request into something more useful from hereon
            auto gen = std::shared_ptr<request_generator>{new request_generator{  std::move(m_parser), std::move(header), derived().shared_from_this() }}; // Private ctor

            // Hand over to the router
            // Any exception thrown by a handler, policy or filter ends up here. Don't let it take down the server.
            // Once upgraded to a WS connection, the stream no longer belongs to us. Don't attempt to respond in that case.
            const bool is_ws = boost::beast::websocket::is_upgrade(gen->header());
            try {
                route(std::move(gen), is_ws);
            }
            catch (const std::exception& e) {
                on_handler_exception(e.what(), !is_ws);
            }
            catch (...) {
                on_handler_exception("unknown exception", !is_ws);
            }
        }

        void
        route(std::shared_ptr<request_generator> gen, const bool is_ws)
        {
            // Check if this is a WS request
            if (is_ws) {
                // Access policies apply to WS requests too. Check them while we still own the stream so that we can respond.
                if (m_router->websocket_rejected_by_policy(gen, derived().shared_from_this()))
                    return;

                m_logger->info("upgrading HTTP connection to WS connection");

                // Create a websocket connection, transferring ownership
                // of both the socket and the HTTP request.
                boost::beast::get_lowest_layer(derived().stream()).expires_never();
                auto ws_connection = server::websocket::connection::make(
                    m_logger,
                    malloy::websocket::stream{derived().release_stream()},
                    cfg.agent_string
                );

                // Hand over to router
                m_router->websocket(*m_doc_root, gen, ws_connection);
            }

            // This is an HTTP request
            else {
                // Hand over to router
                m_router->http(*m_doc_root, std::move(gen), derived().shared_from_this());
            }
        }

        void
        send_payload_too_large()
        {
            malloy::http::response<> resp{ malloy::http::status::payload_too_large };
            resp.keep_alive(false);
            resp.prepare_payload();
            do_write(std::move(resp));
        }

        void
        on_handler_exception(std::string_view what, const bool respond = true)
        {
            m_logger->error("exception while handling request: {}", what);

            // A response might already be on its way. In that case there is nothing left we can do.
            if (!respond || m_response)
                return;

            // Let the client know and close the connection afterwards
            auto resp = malloy::http::generator::server_error("internal server error");
            resp.keep_alive(false);
            resp.prepare_payload();
            do_write(std::move(resp));
        }

        void
        on_write(bool close, boost::beast::error_code ec, std::size_t bytes_transferred)
        {
            m_logger->trace("on_write(): bytes written: {}", bytes_transferred);

            // Check for errors
            if (ec) {
                m_logger->error("on_write(): {}", ec.message());
                return;
            }

            if (close) {
                // This means we should close the connection, usually because
                // the response indicated the "Connection: close" semantic.
                return do_close();
            }

            // We're done with the response so delete it
            m_response = { };

            // Read another request
            do_read();
        }

        /**
         * Close the connection.
         */
        void
        do_close()
        {
            m_logger->trace("do_close()");

            // Let the derived class handle this
            derived().do_close();

            // At this point the connection is closed gracefully
            m_logger->info("HTTP connection closed gracefully");
        }
    };

}
