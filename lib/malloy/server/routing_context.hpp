#pragma once

#include "../core/controller.hpp"
#include "../core/detail/controller_run_result.hpp"
#include "../server/listener.hpp"
#include "../server/routing/router.hpp"

#include <chrono>
#include <memory>
#include <filesystem>
#include <string>
#include <system_error>

namespace boost::asio::ssl
{
    class context;
}

namespace malloy::server
{

    class router;
    class listener;

    /**
     * This is a high-level controller for convenience.
     * It will setup the necessary I/O context and worker threads.
     *
     * @brief A high-level controller.
     */
    class routing_context
    {
    public:
        using session = malloy::detail::controller_run_result<std::shared_ptr<malloy::server::listener>>;

        /**
         * Controller configuration.
         */
        struct config :
            malloy::controller::config
        {
            /**
             * The logger instance for connection logging.
             */
            std::shared_ptr<spdlog::logger> connection_logger;

            /**
             * The interface to bind to (an IP address).
             */
            std::string interface = "127.0.0.1";

            /**
             * The port to listen on.
             */
            std::uint16_t port = 8080;

            /**
             * The root path for HTTP documents.
             *
             * This is a filesystem path that can either be an absolute or relative
             * to the working directory.
             */
            std::filesystem::path doc_root = ".";

            /**
             * @brief Agent string used for connections
             * @details Set as the Server field in http headers
             */
            std::string agent_string{"malloy"};

            /**
             * The maximum allowed size of a request body in bytes.
             *
             * @details Requests with a larger body are rejected.
             */
            std::uint64_t request_body_limit = 10'000'000;

            /**
             * Whether to also accept plain (non-TLS) connections if TLS is enabled.
             */
            bool allow_plain = false;

            /**
             * How long to wait for a client to send or receive something. Must be positive.
             *
             * @details A connection is closed if the client doesn't send a (complete) request header within this time,
             *          or if it stops sending the request body or receiving the response for this long. It does not
             *          limit how long a body takes in total.
             */
            std::chrono::seconds timeout{ 30 };
        };

        explicit routing_context(config cfg);
        routing_context(const routing_context& other) = delete;
        routing_context(routing_context&& other) noexcept = default;
        ~routing_context() = default;

        routing_context& operator=(const routing_context& rhs) = delete;
        routing_context& operator=(routing_context&& rhs) noexcept = default;

        #if MALLOY_FEATURE_TLS
            /**
             * Initialize the TLS context.
             *
             * @note This must be called before `start()` if TLS is to be used.
             *
             * @param cert_path Path to the certificate file.
             * @param key_path Path to the key file.
             * @return Whether the initialization was successful.
             */
            bool
            init_tls(const std::filesystem::path& cert_path, const std::filesystem::path& key_path);

            /**
             * Initialize the TLS context.
             *
             * @note This must be called before `start()` if TLS is to be used.
             *
             * @param cert The certificate file (contents).
             * @param key The key file (contents).
             * @return Whether the initialization was successful.
             */
            bool
            init_tls(const std::string& cert, const std::string& key);
        #endif

        /**
         * Get the top-level router.
         *
         * @return The top-level router.
         */
        [[nodiscard]]
        constexpr
        const malloy::server::router&
        router() const noexcept
        {
            return m_router;
        }

        /**
         * Get the top-level router.
         *
         * @return The top-level router.
         */
        [[nodiscard]]
        constexpr
        malloy::server::router&
        router() noexcept
        {
            return m_router;
        }

    private:
        config m_cfg;
        malloy::server::router m_router;
        #if MALLOY_FEATURE_TLS
            std::unique_ptr<boost::asio::ssl::context> m_tls_ctx;
        #endif

        /**
         * Start the server.
         *
         * @throws std::system_error if the server can't listen on the configured interface and port (eg. the interface
         *         is not a valid address or the port is in use). The routing context can't be used anymore afterwards.
         *
         * @param ctrl The routing context.
         * @return The session. The server runs for as long as it is alive.
         */
        [[nodiscard("ignoring result will cause the server to instantly stop")]]
        friend
        session
        start(routing_context&& ctrl)
        {
            // Log
            ctrl.m_cfg.logger->debug("starting server.");
            auto ioc = std::make_unique<boost::asio::io_context>();

            // The interface to listen on
            boost::system::error_code ec;
            const auto address = boost::asio::ip::make_address(ctrl.m_cfg.interface, ec);
            if (ec) {
                ctrl.m_cfg.logger->critical("invalid interface \"{}\": {}", ctrl.m_cfg.interface, ec.message());

                throw std::system_error{ ec, "invalid interface" };
            }

            // Create the listener
            auto l = std::make_shared<malloy::server::listener>(
                ctrl.m_cfg.logger->clone("listener"),
                ctrl.m_cfg.connection_logger,
                *ioc,
#if MALLOY_FEATURE_TLS
                std::move(ctrl.m_tls_ctx),
#else
                nullptr,
#endif
                boost::asio::ip::tcp::endpoint{address, ctrl.m_cfg.port},
                std::make_shared<class router>(std::move(ctrl.m_router)),
                std::make_shared<std::filesystem::path>(ctrl.m_cfg.doc_root),
                http::connection_config{
                    .request_body_limit = ctrl.m_cfg.request_body_limit,
                    .agent_string = ctrl.m_cfg.agent_string,
                    .allow_plain = ctrl.m_cfg.allow_plain,
                    .timeout = ctrl.m_cfg.timeout
                }
            );

            // Run the listener
            l->run();

            return session{ctrl.m_cfg, std::move(l), std::move(ioc)};
        }
    };

    auto start(routing_context&&) -> routing_context::session;

}
