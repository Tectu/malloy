#pragma once

#include "type_traits.hpp"
#include "http/connection_plain.hpp"
#include "http/request_result.hpp"
#include "websocket/connection.hpp"
#include "../core/controller.hpp"
#include "../core/error.hpp"
#include "../core/detail/controller_run_result.hpp"
#include "../core/http/request.hpp"
#include "../core/http/response.hpp"
#include "../core/http/type_traits.hpp"
#include "../core/http/url.hpp"
#include "../core/http/utils.hpp"
#include "../core/tcp/stream.hpp"
#include "../core/websocket/url.hpp"
#if MALLOY_FEATURE_TLS
    #include "http/connection_tls.hpp"

    #include <boost/beast/ssl.hpp>
#endif

#include <boost/asio/as_tuple.hpp>
#include <boost/asio/co_spawn.hpp>
#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/strand.hpp>
#include <boost/asio/use_awaitable.hpp>
#include <boost/asio/use_future.hpp>
#include <spdlog/logger.h>

#include <chrono>
#include <expected>
#include <filesystem>
#include <optional>
#include <stdexcept>

namespace boost::asio::ssl
{
    class context;
}

namespace malloy::client
{
    namespace websocket
    {
        class connection_plain;
    }

    namespace detail
    {

        /** 
         * @brief Default filter provided to ease use of interface
         * @details Provides an implementation of response_filter @ref client_concepts for 
         * use as the default value of Filter types so that users to not have to
         * deal with them unnecessarily
         */
        struct default_resp_filter
        {
            using response_type = malloy::http::response<>;
            using header_type = boost::beast::http::response_header<>;
            using value_type = std::string;

            [[nodiscard]]
            std::variant<boost::beast::http::string_body>
            body_for(const header_type&) const
            {
                return {};
            }

            void
            setup_body(const header_type&, std::string&) const
            {
            }
        };

        static_assert(malloy::client::concepts::response_filter<default_resp_filter>, "default_resp_filter must satisfy response_filter");

    } // namespace detail

    /**
     * High-level controller for client activities.
     */
    class controller
    {
    public:
        /**
         * Session type.
         */
        using session = malloy::detail::controller_run_result<std::shared_ptr<boost::asio::ssl::context>>;

        /**
         * Configuration type.
         */
        struct config :
            malloy::controller::config
        {
            /**
             * @brief Agent string used for connections
             * @details Set as the User-Agent in http headers
             */
            std::string user_agent{"malloy"};

            /**
             * The maximum allowed response body size in bytes.
             */
            std::uint64_t body_limit = 100'000'000;

            /**
             * How long to wait for a server while making an HTTP request. Must be positive.
             *
             * @details A request fails if connecting takes longer than this, if the server doesn't start to respond within
             *          this time or if it stops receiving the request or sending the response for this long. It does not
             *          limit how long a request takes in total.
             */
            std::chrono::seconds timeout{ 30 };
        };

        /**
         * Constructor.
         *
         * @param cfg The configuration.
         */
        explicit
        controller(config cfg);

        /**
         * Destructor.
         */
        ~controller() = default;

#if MALLOY_FEATURE_TLS
        /**
         * Initialize the TLS context.
         *
         * @return Whether initialization was successful.
         */
        [[nodiscard("init might fail")]]
        bool
        init_tls();
#endif

        /**
         * Perform a plain (unencrypted) HTTP request.
         *
         * @param req The HTTP request.
         * @param filter Filter to use when parsing the response. Must satisfy
         * response_filter @ref client_concepts
         *
         * @return Request result (response or error_code)
         *
         * @sa https_request()
         */
        template<
            malloy::http::concepts::body ReqBody,
            concepts::response_filter Filter = detail::default_resp_filter
        >
        [[nodiscard]]
        awaitable< http::request_result<Filter> >
        http_request(
            malloy::http::request<ReqBody> req,
            Filter filter = {}
        )
        {
            return make_http_connection<false>(std::move(req), std::move(filter));
        }

        /**
         * Perform an HTTP request.
         *
         * @details This will either issue a plain (unencrypted) or TLS request based on the scheme in the URL (http:// vs. https://).
         *          The error is `invalid_argument` if the URL is not valid and `protocol_not_supported` if the URL asks for
         *          TLS but init_tls() was not called (or malloy was built without TLS).
         *
         * @note Parsing the URL from string can be expensive. If you need to issue the same request repeatedly, consider manually building
         *       the HTTP request using malloy::http::build_request() and then using either the http_request() overload or the https_request()
         *       functions accepting a pre-parsed HTTP request as a parameter.
         *
         * @param method_ The HTTP method/verb.
         * @param url The URL.
         * @param filter Filter to use when parsing the response. Must satisfy response_filter @ref client_concepts.
         *
         * @sa http_request()
         * @sa https_request()
         */
        template<
            malloy::http::concepts::body ReqBody = boost::beast::http::string_body,
            concepts::response_filter Filter = detail::default_resp_filter
        >
        [[nodiscard]]
        awaitable< http::request_result<Filter> >
        http_request(
            const malloy::http::method method_,
            const std::string_view url,
            Filter filter = {}
        )
        {
            // Build request
            // Note: This happens right away, not once the returned awaitable gets started: The string `url` refers to
            //       might be gone by then (eg. a temporary passed while spawning the coroutine).
            return make_http_connection_by_scheme(malloy::http::build_request<ReqBody>(method_, url), std::move(filter));
        }

        /**
         * Convenience overload for HTTP GET requests.
         *
         * @param url 
         * @param filter
         *
         * @sa http_request()
         * @sa https_request()
         */
        template<
            malloy::http::concepts::body ReqBody = boost::beast::http::string_body,
            concepts::response_filter Filter = detail::default_resp_filter
        >
        [[nodiscard]]
        awaitable< http::request_result<Filter> >
        http_request(
            const std::string_view url,
            Filter filter = {}
        )
        {
            return http_request<ReqBody>(
                malloy::http::method::get,
                url,
                std::move(filter)
            );
        }

#if MALLOY_FEATURE_TLS
        /**
         * Same as http_request() but encrypted with TLS.
         *
         * @sa http_request()
         */
        template<
            malloy::http::concepts::body ReqBody,
            concepts::response_filter Filter = detail::default_resp_filter
        >
        [[nodiscard]]
        awaitable< http::request_result<Filter> >
        https_request(
            malloy::http::request<ReqBody> req,
            Filter filter = {}
        )
        {
            return make_http_connection<true>(std::move(req), std::move(filter));
        }

        /**
         * @brief Same as ws_connect() but uses TLS
         * @warning tls_init MUST be called before this
         *
         * @sa ws_connect()
         */
        [[nodiscard]]
        awaitable< std::expected<std::shared_ptr<websocket::connection>, malloy::error_code> >
        wss_connect(std::string host, const std::uint16_t port, std::string resource)
        {
            return make_ws_connection<true>(std::move(host), port, std::move(resource));
        }

        /**
         * @brief Load a certificate authority for use with TLS validation
         * @warning tls_init() MUST be called before this.
         * @param file The path to the certificate to be added to the keychain
         *
         * @return void or error message
         *
         * @sa add_ca()
         */
        std::expected<void, std::string>
        add_ca_file(const std::filesystem::path& file);

        /**
         * @brief Like add_ca_file(std::filesystem::path) but loads from an in-memory string
         * @warning tls_init() MUST be called before this.
         * @param contents The certificate to be added to the keychain
         *
         * @return void or error message
         *
         * @sa add_ca_file()
         */
        std::expected<void, std::string>
        add_ca(const std::string& contents);
#endif

        /**
         * Create a websocket connection.
         *
         * @details If the return value does not hold an error, the connection pointer is guaranteed to be non-null.
         *
         * @param host The host.
         * @param port The port.
         * @param resource The suburl to connect to (e.g. `/api/websocket`)
         * @return The connection or the error.
         *
         * @sa wss_connect()
         */
        [[nodiscard]]
        awaitable< std::expected<std::shared_ptr<websocket::connection>, malloy::error_code> >
        ws_connect(std::string host, const std::uint16_t port, std::string resource)
        {
            return make_ws_connection<false>(std::move(host), port, std::move(resource));
        }

        /**
         * Create a websocket connection.
         *
         * @details This will either issue a plain (unencrypted) or TLS request based on the scheme in the URL (ws:// vs. wss://).
         *          The error is `invalid_argument` if the URL is not valid and `protocol_not_supported` if the URL asks for
         *          TLS but init_tls() was not called (or malloy was built without TLS).
         * @details If the return value does not hold an error, the connection pointer is guaranteed to be non-null.
         *
         * @param url The URL.
         * @return The connection or the error.
         */
        [[nodiscard]]
        awaitable< std::expected<std::shared_ptr<websocket::connection>, malloy::error_code> >
        ws_connect(const std::string_view url)
        {
            // Build endpoint
            // Note: This happens right away, not once the returned awaitable gets started: The string `url` refers to
            //       might be gone by then (eg. a temporary passed while spawning the coroutine).
            return make_ws_connection_by_scheme(malloy::websocket::build_endpoint(url));
        }

    private:
        std::shared_ptr<boost::asio::ssl::context> m_tls_ctx{nullptr};
        std::unique_ptr<boost::asio::io_context> m_ioc_sm{std::make_unique<boost::asio::io_context>()};
        boost::asio::io_context* m_ioc{m_ioc_sm.get()};
        config m_cfg;

        /**
         * Start the controller.
         *
         * @note The controller and everything created through it (eg. websocket connections) must not be used anymore
         *       once the returned session is gone.
         *
         * @throws std::logic_error if the controller was started already.
         *
         * @param ctrl The controller.
         * @return The session. Requests are handled for as long as it is alive.
         */
        [[nodiscard]]
        friend
        session
        start(controller& ctrl)
        {
            // The session takes over the I/O context
            if (!ctrl.m_ioc_sm)
                throw std::logic_error{ "the controller was started already." };

            return session{ctrl.m_cfg, ctrl.m_tls_ctx, std::move(ctrl.m_ioc_sm)};
        }

        /**
         * Checks whether the TLS context was initialized.
         *
         * @return void or error code (protocol_not_supported if there is no TLS context)
         */
        [[nodiscard]]
        std::expected<void, malloy::error_code>
        tls_context_valid() const
        {
            if (!m_tls_ctx)
                return std::unexpected(boost::system::errc::make_error_code(boost::system::errc::protocol_not_supported));

            return { };
        }

        /**
         * Run a connection on its own (strand) executor.
         *
         * @note We must not run the connection on the caller's executor: The caller would then be resumed from within the completion
         *       handler of the last stream operation. That handler still references the strand of our I/O context. If the caller
         *       destroys the session (and therefore the I/O context) after the request, destroying that handler is a use-after-free.
         */
        template<typename Conn, typename Req, typename Filter>
        static
        awaitable< http::request_result<Filter> >
        run_connection(std::shared_ptr<Conn> conn, Req req, Filter filter)
        {
            auto executor = conn->stream().get_executor();

            co_return co_await boost::asio::co_spawn(
                executor,
                conn->run(std::move(req), std::move(filter)),
                boost::asio::use_awaitable
            );
        }

        /**
         * Make a plain or a TLS request, based on the scheme of the URL the request was built from.
         *
         * @param req The request (if the URL was valid).
         * @param filter The filter to use when parsing the response.
         * @return Request result (response or error_code)
         */
        template<
            malloy::http::concepts::body Body,
            typename Filter
        >
        [[nodiscard]]
        awaitable< http::request_result<Filter> >
        make_http_connection_by_scheme(std::optional<malloy::http::request<Body>> req, Filter filter)
        {
            if (!req)
                co_return std::unexpected(boost::system::errc::make_error_code(boost::system::errc::invalid_argument));

            // Note: Never fall back to a plain connection if the URL asks for TLS
            if (req->use_tls()) {
#if MALLOY_FEATURE_TLS
                co_return co_await make_http_connection<true>(std::move(*req), std::move(filter));
#else
                co_return std::unexpected(boost::system::errc::make_error_code(boost::system::errc::protocol_not_supported));
#endif
            }

            co_return co_await make_http_connection<false>(std::move(*req), std::move(filter));
        }

        template<
            bool UseTLS,
            malloy::http::concepts::body Body,
            typename Filter
        >
        awaitable< http::request_result<Filter> >
        make_http_connection(malloy::http::request<Body> req, Filter filter)
        {
            // Check TLS context
            if constexpr (UseTLS) {
                if (auto ec = tls_context_valid(); !ec)
                    co_return std::unexpected(ec.error());
            }

            // Set User-Agent header if not already set
            if (!malloy::http::has_field(req, malloy::http::field::user_agent)) {
                req.set(malloy::http::field::user_agent, m_cfg.user_agent);
            }

#if MALLOY_FEATURE_TLS
            if constexpr (UseTLS) {
                // Create connection
                auto conn = std::make_shared<http::connection_tls<Body, Filter>>(
                    m_cfg.logger->clone(m_cfg.logger->name() + " | HTTPS connection"),
                    *m_ioc,
                    *m_tls_ctx,
                    m_cfg.body_limit,
                    m_cfg.timeout
                );

                // Set the hostname for SNI (many hosts need this to handshake successfully) and the certificate verification
                if (const auto ec = set_tls_hostname(conn->stream().native_handle(), req.host()); ec)
                    co_return std::unexpected(ec);

                // Run
                co_return co_await run_connection(conn, std::move(req), std::forward<Filter>(filter));
            }
            else {
#endif
                // Create connection
                auto conn = std::make_shared<http::connection_plain<Body, Filter>>(
                    m_cfg.logger->clone(m_cfg.logger->name() + " | HTTP connection"),
                    *m_ioc,
                    m_cfg.body_limit,
                    m_cfg.timeout
                );

                // Run
                co_return co_await run_connection(conn, std::move(req), std::forward<Filter>(filter));
#if MALLOY_FEATURE_TLS
            }
#endif

            // We should never get here
            std::unreachable();
        }

#if MALLOY_FEATURE_TLS
        /**
         * Set the hostname used for SNI and for the certificate verification of a TLS connection.
         *
         * @param ssl The OpenSSL handle.
         * @param host The hostname (or IP address).
         * @return The error code (if any).
         */
        static
        malloy::error_code
        set_tls_hostname(SSL* ssl, const std::string& host)
        {
            // SNI is not allowed for IP addresses (RFC 6066)
            boost::system::error_code ip_ec;
            boost::asio::ip::make_address(host, ip_ec);
            if (ip_ec) {
                if (!SSL_set_tlsext_host_name(ssl, host.c_str()))
                    return { static_cast<int>(::ERR_get_error()), boost::asio::error::get_ssl_category() };
            }

            // Specify the expected hostname for the peer certificate verification
            if (!SSL_set1_host(ssl, host.c_str()))
                return { static_cast<int>(::ERR_get_error()), boost::asio::error::get_ssl_category() };

            return { };
        }
#endif

        /**
         * Create a websocket connection to an endpoint.
         *
         * @param ep The endpoint (if the URL was valid).
         * @return The connection or the error.
         */
        [[nodiscard]]
        awaitable< std::expected<std::shared_ptr<websocket::connection>, malloy::error_code> >
        make_ws_connection_by_scheme(std::optional<malloy::websocket::endpoint> ep)
        {
            if (!ep)
                co_return std::unexpected(boost::system::errc::make_error_code(boost::system::errc::invalid_argument));

            // Note: Never fall back to a plain connection if the URL asks for TLS
            if (ep->use_tls) {
#if MALLOY_FEATURE_TLS
                co_return co_await make_ws_connection<true>(std::move(ep->host), ep->port, std::move(ep->target));
#else
                co_return std::unexpected(boost::system::errc::make_error_code(boost::system::errc::protocol_not_supported));
#endif
            }

            co_return co_await make_ws_connection<false>(std::move(ep->host), ep->port, std::move(ep->target));
        }

        /**
         * @details If the return value does not hold an error, the connection pointer is guaranteed to be non-null.
         *
         * @return The connection or the error.
         */
        template<bool UseTLS>
        [[nodiscard]]
        awaitable< std::expected<std::shared_ptr<websocket::connection>, malloy::error_code> >
        make_ws_connection(std::string host, const std::uint16_t port, std::string resource)
        {
            // Check TLS context
            if constexpr (UseTLS) {
                if (auto ec = tls_context_valid(); !ec)
                    co_return std::unexpected(ec.error());
            }

            // Look up the domain name
            // Note: Not bound by value because of GCC bug 124584 (GCC 15.1 to 15.3 and 16.1, fixed in 16.2): The object
            //       behind the binding would be destroyed once too often, or never. Use the intended code again once
            //       those are out of use.
            boost::asio::ip::tcp::resolver resolver{ boost::asio::make_strand(*m_ioc) };
#if 0
            const auto [ec_resolve, results] = co_await resolver.async_resolve(
                host,
                std::to_string(port),
                boost::asio::as_tuple(boost::asio::use_awaitable)
            );
#else
            const auto resolved = co_await resolver.async_resolve(
                host,
                std::to_string(port),
                boost::asio::as_tuple(boost::asio::use_awaitable)
            );
            const auto& [ec_resolve, results] = resolved;
#endif
            if (ec_resolve)
                co_return std::unexpected(ec_resolve);

            // Create stream
            std::optional<malloy::websocket::stream> stream;
#if MALLOY_FEATURE_TLS
            if constexpr (UseTLS) {
                boost::beast::ssl_stream<malloy::tcp::stream<>> s{ malloy::tcp::stream<>{boost::asio::make_strand(*m_ioc)}, *m_tls_ctx };
                if (auto ec = set_tls_hostname(s.native_handle(), host); ec)
                    co_return std::unexpected(ec);

                stream.emplace(std::move(s));
            }
            else
#endif
                stream.emplace(malloy::tcp::stream<>{boost::asio::make_strand(*m_ioc)});

            // Create connection
            auto conn = websocket::connection::make(m_cfg.logger->clone("connection"), std::move(*stream), m_cfg.user_agent);

            // Connect
            if (const auto ec = co_await conn->connect(results, resource); ec)
                co_return std::unexpected(ec);

            co_return conn;
        }
    };

    auto start(controller&) -> controller::session;

}   // namespace malloy::client
