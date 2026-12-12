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

        /**
         * Start the asynchronous operation
         */
        void
        run()
        {
            // We need to be executing within a strand to perform async operations
            // on the I/O objects in this session. Although not strictly necessary
            // for single-threaded contexts, this example code is written to be
            // thread-safe by default.
            boost::asio::dispatch(m_stream.get_executor(),
                boost::beast::bind_front_handler(
                    &connection_plain::do_read,
                    shared_from_this()
                )
            );
        }

        /**
         * Close the connection.
         */
        void
        do_close()
        {
            // Send a TCP shutdown
            boost::beast::error_code ec;
            m_stream.socket().shutdown(boost::asio::ip::tcp::socket::shutdown_send, ec);

            // Lingering close: Keep reading (and discarding) until the client closes its side or the timeout expires.
            // Closing the socket while the client is still sending (eg. a request body nobody read) makes the TCP stack
            // reset the connection. Some clients (notably on Windows) then discard the response they already received.
            m_linger_buffer.resize(linger_buffer_size);
            m_stream.expires_after(linger_timeout);
            do_linger();
        }

    private:
        static constexpr std::size_t linger_buffer_size = 4096;
        static constexpr std::chrono::seconds linger_timeout{ 5 };

        malloy::tcp::stream<> m_stream;
        std::vector<char> m_linger_buffer;

        void
        do_linger()
        {
            m_stream.async_read_some(
                boost::asio::buffer(m_linger_buffer),
                [self = shared_from_this()](const boost::beast::error_code ec, [[maybe_unused]] const std::size_t bytes_transferred) {
                    // EOF, timeout or another error: We're done, the socket gets closed once the last reference is gone
                    if (ec)
                        return;

                    self->do_linger();
                }
            );
        }
    };

}
