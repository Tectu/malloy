#pragma once

#include "types.hpp"
#include "../awaitable.hpp"
#include "../error.hpp"
#include "../type_traits.hpp"
#include "../utils.hpp"
#include "../detail/async_mutex.hpp"
#include "../http/request.hpp"
#include "../http/utils.hpp"
#include "../websocket/stream.hpp"

#include <boost/asio/any_io_executor.hpp>
#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/this_coro.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/beast/core/error.hpp>
#include <boost/beast/core/flat_buffer.hpp>
#include <spdlog/spdlog.h>

#include <atomic>
#include <chrono>
#include <concepts>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

namespace malloy::websocket
{

    /**
     * @class connection
     * @tparam isClient: Whether it is the client end of a websocket connection
     * @brief Represents a connection via the WebSocket protocol
     * @details Provides basic management of a websocket connection. The connection is
     * dropped on destruction, without telling the peer: Use disconnect() to close it
     * properly. The interface is entirely asynchronous and uses
     * coroutines: Every operation returns a malloy::awaitable which completes once
     * the operation is done. Errors are returned, not thrown.
     * @note The functions: connect, accept, disconnect, force_disconnect, send and read are fully threadsafe: They may be
     * awaited by coroutines running on any executor.
     * @note Messages sent by multiple coroutines at the same time are sent one after the other, in the order the send
     * operations got started (awaited or spawned). Only one coroutine may read at a time.
     * @note Every operation keeps the connection alive from the moment the awaitable is created until it completed (or
     * got destroyed).
     * @warning Objects passed by reference (buffers, payloads, requests) need to stay valid until the operation completed.
     */
    template<bool isClient>
    class connection :
        public std::enable_shared_from_this<connection<isClient>>
    {
    public:
        /**
         * The handler for an incoming connection (server).
         *
         * @details A coroutine which usually starts by awaiting accept(). The request and the connection stay valid
         *          until it completed.
         */
        using handler_t = std::function<awaitable<void>(const malloy::http::request<>&, const std::shared_ptr<connection>&)>;

        /**
         * The connection state.
         */
        enum class state
        {
            handshaking,
            active,
            closing,
            closed,
            inactive, // Initial state
        };

        /**
         * Destructor.
         */
        virtual
        ~connection() noexcept
        {
            m_logger->trace("destructor()");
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
         * Get the executor of the connection.
         *
         * @details All operations of this connection are executed within this executor (a strand).
         *
         * @return The executor.
         */
        [[nodiscard]]
        boost::asio::any_io_executor
        get_executor() const
        {
            return m_executor;
        }

        /**
         * See stream::set_binary(bool)
         */
        void
        set_binary(const bool enabled)
        {
            m_ws.set_binary(enabled);
        }

        /**
         * See stream::binary()
         */
        [[nodiscard]]
        bool
        binary()
        {
            return m_ws.binary();
        }

        /**
         * See stream::got_binary()
         *
         * @note Like set_binary() this accesses the stream directly: Only use it from within the executor of the
         *       connection and not while a read is in progress, eg. right after read() completed in the handler.
         */
        [[nodiscard]]
        bool
        got_binary() const
        {
            return m_ws.got_binary();
        }

        /**
         * See stream::set_read_message_max(std::size_t)
         */
        void
        set_read_message_max(const std::size_t size)
        {
            m_ws.set_read_message_max(size);
        }

        /**
         * @brief Set an option of the underlying stream.
         * @details Anything `boost::beast::websocket::stream::set_option()` accepts, eg.
         *          `boost::beast::websocket::stream_base::timeout` or `boost::beast::websocket::permessage_deflate`.
         * @note accept() and connect() set the timeouts suggested by Beast. Set your own after they completed.
         *
         * @param option The option.
         */
        void
        set_option(auto&& option)
        {
            m_ws.set_option(std::forward<decltype(option)>(option));
        }

        /**
         * @brief Construct a new connection object
         * @param logger Logger to use. Must not be `nullptr`
         * @param ws Stream to use. May be unopened/connected but in that case
         * `connect` must be called before this connection can be used
         * @param agent_string The value of the User-Agent (client) or Server (server) header field of the handshake
         */
        [[nodiscard]]
        static
        std::shared_ptr<connection>
        make(const std::shared_ptr<spdlog::logger> logger, stream&& ws, const std::string& agent_string)
        {
            // Note: We can't use std::make_shared() because the ctor is private. The shared pointer deletes the
            //       connection itself if its own construction fails.
            return std::shared_ptr<connection>{ new connection{logger, std::move(ws), agent_string} };
        }

        /**
         * @brief Connect to a remote (websocket) endpoint
         * @note Only available if isClient == true
         * @param target The list of resolved endpoints to connect to
         * @param resource A suburl to make the connection on (e.g. `/api/websocket`)
         * @return The error (if any)
         */
        [[nodiscard]]
        awaitable<error_code>
        connect(const boost::asio::ip::tcp::resolver::results_type& target, const std::string& resource)
            requires(isClient)
        {
            return on_strand(do_connect(target, resource));
        }

        /**
         * @brief Accept an incoming connection
         * @note This is only available if isClient == false
         * @note Calling this function is only valid if `make` was passed a
         * connected stream ready to be accepted (e.g. http stream that `req` was
         * read from)
         * @param req The request to accept. boost::beast::websocket::is_upgrade(req) must be true
         * @return The error (if any)
         */
        template<class Body, class Fields>
        [[nodiscard]]
        awaitable<error_code>
        accept(const boost::beast::http::request<Body, Fields>& req)
            requires(!isClient)
        {
            return on_strand(do_accept(req));
        }

        /**
         * @brief Disconnect/stop/close the connection.
         * @details Messages which are still being sent are sent before the connection gets closed.
         * @note Attempting to send or receive after calling this will result in error(s).
         * @note Calling this function will have no effect if the connection state is closed or closing.
         *
         * @param why Reason why the connection is being closed.
         * @return The error (if any)
         *
         * @sa force_disconnect()
         */
        [[nodiscard]]
        awaitable<error_code>
        disconnect(const boost::beast::websocket::close_reason why = boost::beast::websocket::normal)
        {
            return on_strand(do_disconnect(why, true));
        }

        /**
         * @brief Same as disconnect, but does not wait for messages which are still being sent.
         * @note Attempting to send or receive after calling this will result in error(s).
         * @note Calling this function will have no effect if the connection state is closed or closing.
         *
         * @param why Reason why the connection is being closed.
         * @return The error (if any)
         *
         * @sa disconnect()
         */
        [[nodiscard]]
        awaitable<error_code>
        force_disconnect(const boost::beast::websocket::close_reason why = boost::beast::websocket::normal)
        {
            return on_strand(do_disconnect(why, false));
        }

        /**
         * @brief Read a complete message into a buffer
         * @warning The caller is responsible for keeping the memory used by `buff`
         * alive until the operation completed
         *
         * @param buff Buffer to put the message into. Must satisfy dynamic_buffer @ref general_concepts
         * @return Number of bytes read or the error. The error is malloy::websocket::error::closed if the peer closed
         * the connection and boost::asio::error::operation_aborted if the connection got closed by disconnect() or
         * force_disconnect() while reading.
         */
        [[nodiscard]]
        awaitable< std::expected<std::size_t, error_code> >
        read(concepts::dynamic_buffer auto& buff)
        {
            return on_strand(do_read(buff));
        }

        /**
         * @brief Read a complete message
         *
         * @return The message or the error. See read(concepts::dynamic_buffer auto&) for the errors.
         */
        [[nodiscard]]
        awaitable< std::expected<boost::beast::flat_buffer, error_code> >
        read()
        {
            return on_strand(do_read_message());
        }

        /**
         * @brief Send the contents of a buffer to the peer.
         * @warning The caller is responsible for keeping the memory of `payload`
         * alive until the operation completed
         *
         * @param payload The payload to send. Must satisfy const_buffer_sequence
         *  @ref general_concepts
         * @return Number of bytes written or the error
         */
        [[nodiscard]]
        awaitable< std::expected<std::size_t, error_code> >
        send(const concepts::const_buffer_sequence auto& payload)
        {
            return on_strand(do_send(payload));
        }

        /**
         * @brief Send a string to the peer.
         *
         * @param payload The payload to send.
         * @return Number of bytes written or the error
         */
        [[nodiscard]]
        awaitable< std::expected<std::size_t, error_code> >
        send(std::string payload)
        {
            return on_strand(do_send_string(std::move(payload)));
        }

    private:
        std::shared_ptr<spdlog::logger> m_logger;
        stream m_ws;
        boost::asio::any_io_executor m_executor;
        std::string m_agent_string;
        malloy::detail::async_mutex m_write_mutex;
        bool m_reading = false;     // Only accessed within the strand
        std::atomic<state> m_state{ state::inactive };

        connection(
            std::shared_ptr<spdlog::logger> logger, stream&& ws, std::string agent_str) :
            m_logger(std::move(logger)),
            m_ws{std::move(ws)},
            m_executor{m_ws.get_executor()},
            m_agent_string{std::move(agent_str)},
            m_write_mutex{m_executor}
        {
            // Sanity check logger
            if (!m_logger)
                throw std::invalid_argument("no valid logger provided.");
        }

        /**
         * Run an operation within the strand of this connection.
         *
         * @details The stream must not be accessed by multiple threads at the same time. Coroutines running within the
         *          strand already (eg. the handler of a server connection) execute the operation directly.
         *
         * @note This keeps the connection alive until the operation completed. The reference is taken right away, not
         *       when the returned awaitable gets started: The caller might have dropped the connection by then (eg. when
         *       spawning the operation onto another executor).
         */
        template<typename T>
        [[nodiscard]]
        awaitable<T>
        on_strand(awaitable<T> op)
        {
            return run_on_strand(this->shared_from_this(), std::move(op));
        }

        /**
         * See on_strand().
         *
         * @param self The connection `op` operates on.
         * @param op The operation.
         */
        template<typename T>
        [[nodiscard]]
        static
        awaitable<T>
        run_on_strand(const std::shared_ptr<connection> self, awaitable<T> op)
        {
            if ((co_await boost::asio::this_coro::executor) == self->m_executor)
                co_return co_await std::move(op);

            co_return co_await boost::asio::co_spawn(self->m_executor, std::move(op), boost::asio::use_awaitable);
        }

        /**
         * The error to report if the connection is not in the active state.
         */
        [[nodiscard]]
        error_code
        check_active() const
        {
            switch (m_state) {
                case state::active:
                    return { };

                case state::closing:
                case state::closed:
                    return error::closed;

                default:
                    return boost::asio::error::not_connected;
            }
        }

        void
        setup_connection()
        {
            m_logger->trace("setup_connection()");

            // Set suggested timeout settings for the websocket
            m_ws.set_option(
                boost::beast::websocket::stream_base::timeout::suggested(
                    isClient ? boost::beast::role_type::client : boost::beast::role_type::server)
            );

            // Set agent string/field
            // Note: The client decorates the request of the handshake, the server its response. The stream only invokes a
            //       decorator which accepts the respective message type.
            if constexpr (isClient) {
                m_ws.set_option(
                    boost::beast::websocket::stream_base::decorator(
                        [this](boost::beast::websocket::request_type& req) {
                            req.set(malloy::http::field::user_agent, m_agent_string);
                        }
                    )
                );
            }
            else {
                m_ws.set_option(
                    boost::beast::websocket::stream_base::decorator(
                        [this](boost::beast::websocket::response_type& resp) {
                            resp.set(malloy::http::field::server, m_agent_string);
                        }
                    )
                );
            }
        }

        [[nodiscard]]
        awaitable<error_code>
        do_connect(const boost::asio::ip::tcp::resolver::results_type& target, const std::string& resource)
        {
            m_logger->trace("connect()");

            if (m_state != state::inactive)
                co_return boost::asio::error::already_connected;

            // Update state
            m_state = state::handshaking;

            // Set the timeout for the operation
            m_ws.get_lowest_layer([](auto& stream) { stream.expires_after(std::chrono::seconds(30)); });

            // The hostname which was resolved (if any)
            const std::string host_name = target.empty() ? std::string{ } : target.begin()->host_name();

            // Connect
            const auto [ec_connect, ep] = co_await m_ws.async_connect(target, boost::asio::as_tuple(boost::asio::use_awaitable));
            if (ec_connect) {
                m_logger->error("connect(): {}", ec_connect.message());
                m_state = state::closed;
                co_return ec_connect;
            }

            // The value of the Host HTTP header during the WebSocket handshake.
            // See https://tools.ietf.org/html/rfc7230#section-5.4
            const std::string host = malloy::http::host_field(host_name.empty() ? ep.address().to_string() : host_name, ep.port());

#if MALLOY_FEATURE_TLS
            // Perform the TLS handshake
            if (m_ws.is_tls()) {
                const auto [ec_tls] = co_await m_ws.async_handshake_tls(
                    boost::asio::ssl::stream_base::handshake_type::client,
                    boost::asio::as_tuple(boost::asio::use_awaitable)
                );
                if (ec_tls) {
                    m_state = state::closed;
                    co_return ec_tls;
                }
            }
#endif

            // Turn off the timeout on the tcp_stream, because
            // the websocket stream has its own timeout system.
            m_ws.get_lowest_layer([](auto& s) { s.expires_never(); });
            setup_connection();

            // Perform the websocket handshake
            const auto [ec_handshake] = co_await m_ws.async_handshake(host, resource, boost::asio::as_tuple(boost::asio::use_awaitable));
            if (ec_handshake) {
                m_state = state::closed;
                co_return ec_handshake;
            }

            // We're good to go
            m_state = state::active;

            co_return error_code{ };
        }

        template<class Body, class Fields>
        [[nodiscard]]
        awaitable<error_code>
        do_accept(const boost::beast::http::request<Body, Fields>& req)
        {
            m_logger->trace("accept()");

            if (m_state != state::inactive)
                co_return boost::asio::error::already_connected;

            // Update state
            m_state = state::handshaking;

            setup_connection();

            // Accept the websocket handshake
            const auto [ec] = co_await m_ws.async_accept(req, boost::asio::as_tuple(boost::asio::use_awaitable));
            if (ec) {
                m_logger->error("accept(): {}", ec.message());
                m_state = state::closed;
                co_return ec;
            }

            // We're good to go
            m_state = state::active;

            co_return error_code{ };
        }

        [[nodiscard]]
        awaitable<error_code>
        do_disconnect(const boost::beast::websocket::close_reason why, const bool wait_for_writes)
        {
            m_logger->trace("disconnect()");

            if (m_state == state::closed || m_state == state::closing)
                co_return error_code{ };
            if (m_state != state::active)
                co_return boost::asio::error::not_connected;

            // Let the messages which are being sent go out first
            std::optional<malloy::detail::async_mutex::guard> lock;
            if (wait_for_writes) {
                auto locked = co_await m_write_mutex.lock();
                if (!locked)
                    co_return locked.error();
                lock.emplace(std::move(*locked));

                // Check we haven't been beaten to it
                if (m_state != state::active)
                    co_return error_code{ };
            }

            // Update state
            m_state = state::closing;

            const auto [ec] = co_await m_ws.async_close(why, boost::asio::as_tuple(boost::asio::use_awaitable));
            if (ec)
                m_logger->error("could not close websocket: '{}'", ec.message());    // TODO: See #40
            m_state = state::closed;

            co_return ec;
        }

        [[nodiscard]]
        awaitable< std::expected<std::size_t, error_code> >
        do_read(concepts::dynamic_buffer auto& buff)
        {
            m_logger->trace("read()");

            if (const auto ec = check_active(); ec)
                co_return std::unexpected(ec);

            // The stream only supports one read at a time
            if (m_reading)
                co_return std::unexpected(error_code{ boost::asio::error::already_started });

            m_reading = true;
            const auto [ec, size] = co_await m_ws.async_read(buff, boost::asio::as_tuple(boost::asio::use_awaitable));
            m_reading = false;

            if (ec) {
                // The peer (or we) closed the connection
                if (ec == error::closed)
                    m_state = state::closed;

                co_return std::unexpected(ec);
            }

            co_return size;
        }

        /**
         * Same as do_read() but owns the buffer the message is read into.
         */
        [[nodiscard]]
        awaitable< std::expected<boost::beast::flat_buffer, error_code> >
        do_read_message()
        {
            boost::beast::flat_buffer buffer;

            const auto bytes_read = co_await do_read(buffer);
            if (!bytes_read)
                co_return std::unexpected(bytes_read.error());

            co_return buffer;
        }

        [[nodiscard]]
        awaitable< std::expected<std::size_t, error_code> >
        do_send(const concepts::const_buffer_sequence auto& payload)
        {
            m_logger->trace("send(). payload size: {}", boost::asio::buffer_size(payload));

            // The stream only supports one write at a time
            const auto lock = co_await m_write_mutex.lock();
            if (!lock)
                co_return std::unexpected(lock.error());

            if (const auto ec = check_active(); ec)
                co_return std::unexpected(ec);

            const auto [ec, size] = co_await m_ws.async_write(payload, boost::asio::as_tuple(boost::asio::use_awaitable));
            m_logger->trace("send(): wrote '{}' bytes", size);
            if (ec) {
                m_logger->error("send() failed for websocket connection: '{}'", ec.message());
                co_return std::unexpected(ec);
            }

            co_return size;
        }

        /**
         * Same as do_send() but owns the payload.
         */
        [[nodiscard]]
        awaitable< std::expected<std::size_t, error_code> >
        do_send_string(const std::string payload)
        {
            const auto buffer = malloy::buffer(payload);

            co_return co_await do_send(buffer);
        }
    };

}    // namespace malloy::websocket
