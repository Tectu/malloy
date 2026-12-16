#pragma once

#include "request_result.hpp"
#include "../type_traits.hpp"
#include "../../core/awaitable.hpp"
#include "../../core/mp.hpp"
#include "../../core/type_traits.hpp"
#include "../../core/http/request.hpp"
#include "../../core/http/response.hpp"
#include "../../core/http/type_traits.hpp"

#include <boost/asio/strand.hpp>
#include <boost/asio.hpp>
#include <boost/beast/core.hpp>
#include <spdlog/logger.h>

#include <coroutine>
#include <future>
#include <optional>

namespace malloy::client::http
{

    /**
     * An HTTP connection.
     *
     * @tparam Derived The type inheriting from this class.
     */
    template<
        class Derived,
        malloy::http::concepts::body ReqBody,
        concepts::response_filter Filter
    >
    class connection
    {
    public:
        connection(std::shared_ptr<spdlog::logger> logger, const std::uint64_t body_limit) :
            m_logger(std::move(logger))
        {
            // Sanity check
            if (!m_logger)
                throw std::invalid_argument("no valid logger provided.");

            // Set body limit
            m_parser.body_limit(body_limit);
        }

        // Note: We pass by copy as we need to make sure that these members stay alive until the coroutine co_returns.
        //       The consuming application passes in the request and filter via malloy::client::controller::http_request(). If those callables
        //       are for example a lambda, they are being destroyed once the http_request() function returns. http_request() will actually return
        //       before the execution of this run() function completed.
        // ToDo: Don't deal with ec1, ec2, ec3 and so on. Reuse the same ec instance each time.
        awaitable< request_result<Filter> >
        run(
            malloy::http::request<ReqBody> req,
            Filter filter
        )
        {
            // Get the executor
            auto executor = co_await boost::asio::this_coro::executor;

            // We need to know where to connect to
            if (req.host().empty())
                co_return std::unexpected(boost::system::errc::make_error_code(boost::system::errc::invalid_argument));

            // Look up the domain name
            // Note: Not bound by value because of GCC bug 124584 (GCC 15.1 to 15.3 and 16.1, fixed in 16.2): The object
            //       behind the binding would be destroyed once too often, or never. Use the intended code again once
            //       those are out of use.
            auto resolver = boost::asio::ip::tcp::resolver{ executor };
#if 0
            const auto [ec1, results] = co_await resolver.async_resolve(
                req.host(),
                std::to_string(req.port()),
                boost::asio::as_tuple(boost::asio::use_awaitable)
            );
#else
            const auto resolved = co_await resolver.async_resolve(
                req.host(),
                std::to_string(req.port()),
                boost::asio::as_tuple(boost::asio::use_awaitable)
            );
            const auto& [ec1, results] = resolved;
#endif
            if (ec1)
                co_return std::unexpected(ec1);

            // Make the connection on the IP address we get from a lookup
            malloy::error_code ec2;
            set_stream_timeout(std::chrono::seconds(30));   // ToDo: Don't hard-code
            co_await boost::beast::get_lowest_layer(derived().stream()).async_connect(results, boost::asio::redirect_error(boost::asio::use_awaitable, ec2));
            if (ec2)
                co_return std::unexpected(ec2);

            // Call "connected" hook
            if (const auto ec = co_await derived().hook_connected(); ec)
                co_return std::unexpected(ec);

            // Send the HTTP request to the remote host, piece by piece.
            // The timeout applies to each piece rather than to the entire request: A large body or a slow connection
            // may take its time, what counts is that the server keeps receiving.
            boost::beast::http::request_serializer<ReqBody> serializer{ req };
            while (!serializer.is_done()) {
                set_stream_timeout(std::chrono::seconds(30));   // ToDo: Don't hard-code

                malloy::error_code ec_write;
                co_await boost::beast::http::async_write_some(derived().stream(), serializer, boost::asio::redirect_error(boost::asio::use_awaitable, ec_write));
                if (ec_write)
                    co_return std::unexpected(ec_write);
            }

            // The response to a HEAD request never has a body, whatever its header fields say
            if (req.method() == malloy::http::method::head)
                m_parser.skip(true);

            // Read the response header
            // Note: The timeout is how long the server may take to start responding.
            // Note: The buffer is shared with reading the body as it may hold (part of) the body already.
            boost::beast::flat_buffer buffer;
            malloy::error_code ec_header;
            set_stream_timeout(std::chrono::seconds(30));   // ToDo: Don't hard-code
            co_await boost::beast::http::async_read_header(
                derived().stream(),
                buffer,
                m_parser,
                boost::asio::redirect_error(boost::asio::use_awaitable, ec_header)
            );
            if (ec_header)
                co_return std::unexpected(ec_header);

            // Let the filter pick a body based on the header and parse it from the stream
            auto bodies = filter.body_for(m_parser.get().base());
            auto resp = co_await std::visit(
                [&filter, &buffer, this](auto&& body) -> awaitable< request_result<Filter> > {
                    using body_t = std::decay_t<decltype(body)>;

                    auto parser = std::make_shared<boost::beast::http::response_parser<body_t>>(std::move(m_parser));
                    filter.setup_body(parser->get().base(), parser->get().body());

                    // Read the body piece by piece.
                    // Again, the timeout applies to each piece: What counts is that the server keeps sending.
                    parser->eager(true);
                    while (!parser->is_done()) {
                        this->set_stream_timeout(std::chrono::seconds(30));   // ToDo: Don't hard-code

                        malloy::error_code ec_read;
                        co_await boost::beast::http::async_read_some(
                            derived().stream(),
                            buffer,
                            *parser,
                            boost::asio::redirect_error(boost::asio::use_awaitable, ec_read)
                        );
                        if (ec_read)
                            co_return std::unexpected(ec_read);
                    }

                    co_return malloy::http::response<body_t>{ parser->release() };
                },
                std::move(bodies)
            );
            if (!resp)
                co_return std::unexpected(resp.error());

            // Call "shutdown" hook (eg. TLS shutdown)
            co_await derived().hook_shutdown();

            // Gracefully close the socket
            malloy::error_code ec;
            set_stream_timeout(std::chrono::seconds(30));   // ToDo: Don't hard-code
            // ToDo: This should be co_await too!
            boost::beast::get_lowest_layer(derived().stream()).socket().shutdown(boost::asio::ip::tcp::socket::shutdown_both, ec);

            // not_connected happens sometimes
            // so don't bother reporting it.
            //
            if (ec && ec != boost::beast::errc::not_connected)
                m_logger->error("shutdown: {}", ec.message());

            // If we get here then the connection is closed gracefully

            co_return std::move(resp);  // ToDo: Move correct?
        }

    protected:
        std::shared_ptr<spdlog::logger> m_logger;

        template<typename Rep, typename Period>
        void
        set_stream_timeout(const std::chrono::duration<Rep, Period> duration)
        {
            // ToDo: Which one is correct?!?!

            //derived().stream().expires_after(duration);
            boost::beast::get_lowest_layer(derived().stream()).expires_after(duration);
        }

    private:
        boost::beast::http::response_parser<boost::beast::http::empty_body> m_parser;

        [[nodiscard]]
        constexpr
        Derived&
        derived() noexcept
        {
            return static_cast<Derived&>(*this);
        }
    };

}
