#pragma once

#include "endpoint_http.hpp"
#include "endpoint_http_regex.hpp"
#include "endpoint_http_files.hpp"
#include "endpoint_websocket.hpp"
#include "type_traits.hpp"
#include "../http/connection.hpp"
#include "../http/connection_plain.hpp"
#include "../http/connection_t.hpp"
#include "../http/preflight_config.hpp"
#include "../../core/awaitable.hpp"
#include "../../core/type_traits.hpp"
#include "../../core/http/generator.hpp"
#include "../../core/http/http.hpp"
#include "../../core/http/request.hpp"
#include "../../core/http/response.hpp"
#include "../../core/http/utils.hpp"
#if MALLOY_FEATURE_TLS
    #include "../http/connection_tls.hpp"
#endif

#include <boost/asio/co_spawn.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/http.hpp>
#include <boost/beast/version.hpp>
#include <spdlog/logger.h>

#include <algorithm>
#include <concepts>
#include <exception>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

namespace spdlog
{
    class logger;
}

namespace malloy::server
{
    class routing_context;

    namespace detail
    {

        /**
         * @brief Provides a default Filter to ease use of interface
         * @details A default type for Filter in route::add which allows request
         * filters to be opt-in rather than a required piece of boilerplate
         * @class default_route_handler
         */
        struct default_route_filter
        {
            using request_type = malloy::http::request<boost::beast::http::string_body>;
            using header_type = boost::beast::http::request_header<>;

            void setup_body(const header_type&, typename request_type::body_type::value_type&) const {}
        };
        static_assert(concepts::request_filter<default_route_filter>, "Default handler must satisfy route filter");

        /**
         * Whether the client wants to keep the connection alive.
         *
         * @note boost::beast::http::header doesn't provide this, only the message does.
         */
        [[nodiscard]]
        inline
        bool
        keep_alive(const boost::beast::http::request_header<>& req)
        {
            boost::beast::http::token_list tokens{ req[malloy::http::field::connection] };

            if (req.version() >= 11)
                return !tokens.exists("close");

            return tokens.exists("keep-alive");
        }

        /**
         * Send a response.
         *
         * @note The request header and the connection need to stay valid until the returned awaitable completed.
         *
         * @param req The request to which we're responding.
         * @param resp The response.
         * @param connection The connection.
         * @param server_str The value of the Server header field.
         */
        template<typename Body>
        [[nodiscard]]
        awaitable<void>
        send_response(const boost::beast::http::request_header<>& req, malloy::http::response<Body> resp, const http::connection_t& connection, const std::string_view server_str)
        {
            // Add more information to the response
            resp.version(req.version());
            if (!keep_alive(req))
                resp.keep_alive(false);     // Only ever downgrade, the handler might want to close the connection
            if (!malloy::http::has_field(resp, malloy::http::field::server))
                resp.set(malloy::http::field::server, server_str);
            resp.prepare_payload();

            // A response to a HEAD request must not contain a body (but the same header fields as for a GET request).
            // Beast doesn't know about the request so we have to drop the body ourselves.
            if (req.method() == malloy::http::method::head) {
                boost::beast::http::response<boost::beast::http::empty_body> head_resp{ std::move(resp.base()) };
                co_await std::visit(
                    [&head_resp](const auto& c) {
                        return c->write(std::move(head_resp));
                    },
                    connection
                );
                co_return;
            }

            co_await std::visit(
                [&resp](const auto& c) {
                    return c->write(std::move(resp));
                },
                connection
            );
        }
    }    // namespace detail

    /**
     * An HTTP request router.
     *
     * @details This class implements a basic router for HTTP requests.
     */
    class router final
    {
        /**
         * Create the lambda wrapped callback for the writer
         */
        auto
        make_endpt_writer_callback()
        {
            // Note: Don't capture `this` as the router might get moved.
            // Note: The response is moved into the coroutine right away, the references to the request and the connection
            //       need to stay valid until the returned awaitable completed.
            return [server_str = m_server_str]<typename R>(const auto& req, R&& resp, const auto& conn) {
                return std::visit(
                    [&]<typename Re>(Re&& resp) {
                        return detail::send_response(req, std::forward<Re>(resp), conn, *server_str);
                    },
                    std::forward<R>(resp)
                );
            };
        }

        class abstract_req_validator
        {
        public:
            virtual
            ~abstract_req_validator() = default;

            [[nodiscard]]
            virtual
            awaitable<bool>
            process(const boost::beast::http::request_header<>&, const http::connection_t& conn) = 0;
        };

        template<concepts::request_validator V, typename Writer>
        class req_validator_impl :
            public abstract_req_validator
        {
        public:
            Writer writer;

            req_validator_impl(V validator, Writer writer_) :
                writer{std::move(writer_)},
                m_validator{std::move(validator)}
            {
            }

            awaitable<bool>
            process(const boost::beast::http::request_header<>& h, const http::connection_t& conn) override
            {
                using result_t = std::invoke_result_t<V&, const boost::beast::http::request_header<>&>;

                // The policy might be a coroutine
                malloy::unwrap_awaitable_t<result_t> maybe_resp;
                if constexpr (malloy::concepts::is_awaitable<result_t>)
                    maybe_resp = co_await std::invoke(m_validator, h);
                else
                    maybe_resp = std::invoke(m_validator, h);

                if (!maybe_resp)
                    co_return false;

                co_await writer(h, std::move(*maybe_resp), conn);

                co_return true;
            }

        private:
            V m_validator;
        };

        class policy_store
        {
        public:
            policy_store(const std::string& reg, std::unique_ptr<abstract_req_validator> validator) :
                m_validator{std::move(validator)},
                m_reg{reg}
            {
            }

            [[nodiscard]]
            awaitable<bool>
            process(const boost::beast::http::request_header<>& h, const http::connection_t& conn) const
            {
                // Check both the raw target and its canonical form. Otherwise, a policy could be bypassed by writing the
                // same resource differently (eg. "//secret", "/./secret" or "/secret?").
                if (!matches(h.target()) && !matches(malloy::http::canonical_resource(h.target())))
                    co_return false;

                co_return co_await m_validator->process(h, conn);
            }

        private:
            bool
            matches(std::string_view url) const
            {
                std::string surl{url.begin(), url.end()}; // Must be null terminated
                return std::regex_match(surl, m_reg);
            }

            std::unique_ptr<abstract_req_validator> m_validator;
            std::regex m_reg;       // Compiled upfront, policies are evaluated concurrently
        };

    public:
        template<typename Derived>
        using req_generator = std::shared_ptr<typename http::connection<Derived>::request_generator>;

        using request_header = boost::beast::http::request_header<>;

        /**
         * The method type to use.
         */
        using method_type = malloy::http::method;

        /**
         * The request type to use.
         */
        using request_type = malloy::http::request<>;

        /**
         * The response type to use.
         */
        using response_type = malloy::http::response<>;

        /**
         * Default constructor.
         */
        router() = default;

        /**
         * Constructor.
         *
         * @param logger The logger instance to use.
         */
        explicit
        router(std::shared_ptr<spdlog::logger> logger);

        /**
         * Copy constructor.
         */
        router(const router& other) = delete;

        /**
         * Move constructor.
         */
        router(router&& other) noexcept = default;

        /**
         * Destructor.
         */
        ~router() = default;

        /**
         * Copy assignment operator.
         *
         * @param rhs The right-hand-side object to copy-assign from.
         * @return A reference to the assignee.
         */
        router&
        operator=(const router& rhs) = delete;

        /**
         * Move assignment operator.
         *
         * @param rhs The right-hand-side object to move-assign from.
         * @return A reference to the assignee.
         */
        router&
        operator=(router&& rhs) noexcept = default;

        /**
         * Set the logger to use.
         *
         * @param logger The logger to use.
         */
        void
        set_logger(std::shared_ptr<spdlog::logger> logger);

        /**
         * Add a sub-router for a specific resource.
         *
         * @note There can only be one sub-router per resource.
         *
         * @param resource The resource base path for the sub-router.
         * @param sub_router The sub-router.
         * @return Whether adding the sub-router was successful.
         */
        bool
        add_subrouter(std::string resource, std::unique_ptr<router> sub_router);

        /**
         * @copydoc add_subrouter
         */
        bool
        add_subrouter(std::string resource, router&& sub_router);

        /**
         * Add an HTTP regex endpoint.
         *
         * @tparam ExtraInfo a type that satisfies request_filter. Used to provide additional customisation of request handling. 
         *  Must satisfy request_filter @ref route_concepts
         * @tparam Func invoked on a request to the specified target with the specified method. 
         *  Must satisfy route_handler @ref route_concepts. May be a coroutine (returning a malloy::awaitable).
         *
         * @note The regex is matched against the resource path of the request target, without query string and
         *       fragment. The handler finds the query string in the target of the request.
         *
         * @param method The HTTP method.
         * @param target The resource path (regex).
         * @param handler The handler to generate the response.
         * @param extra The request filter.
         * @return Whether adding the route was successful.
         */
        template<
            concepts::request_filter ExtraInfo,
            concepts::route_handler<typename ExtraInfo::request_type> Func>
        bool
        add(const method_type method, const std::string_view target, Func&& handler, ExtraInfo&& extra)
        {
            using func_t = std::decay_t<Func>;

            constexpr bool uses_captures = std::invocable<func_t, const request_type&, const std::vector<std::string>&>;

            if constexpr (uses_captures) {
                return add_regex_endpoint<
                        uses_captures,
                        std::invoke_result_t<func_t, const request_type&, const std::vector<std::string>&>
                    >(
                        method, target, std::forward<Func>(handler), std::forward<ExtraInfo>(extra)
                    );
            }
            else {
                return add_regex_endpoint<
                        uses_captures,
                        std::invoke_result_t<func_t, const request_type&>
                    >(
                        method, target, std::forward<Func>(handler), std::forward<ExtraInfo>(extra)
                    );
            }
        }

        template<concepts::route_handler<typename detail::default_route_filter::request_type> Func>
        auto
        add(const method_type method, const std::string_view target, Func&& handler)
        {
            return add(method, target, std::forward<Func>(handler), detail::default_route_filter{});
        }

        bool
        add_preflight(std::string_view target, http::preflight_config cfg);

        /**
         * Add an HTTP file-servinc location.
         *
         * @tparam CacheControl
         * @param resource
         * @param storage_base_path
         * @param cc
         * @return Whether adding the file serving was successful.
         */
        template<malloy::concepts::callable_string CacheControl>
        bool
        add_file_serving(std::string resource, std::filesystem::path storage_base_path, const CacheControl& cc)
        {
            // Log
            if (m_logger)
                m_logger->trace("adding file serving location: {} -> {}", resource, storage_base_path.string());

            // Create endpoint
            auto ep = std::make_unique<endpoint_http_files>();
            ep->resource_base = resource;
            ep->base_path     = std::move(storage_base_path);
            ep->cache_control = cc();
            ep->writer        = make_endpt_writer_callback();

            // Add
            return add_http_endpoint(std::move(ep));
        }

        /**
         * Add an HTTP file-serving location.
         *
         * @param resource
         * @param storage_base_path
         * @return Whether adding the file serving was successful.
         */
        bool
        add_file_serving(std::string resource, std::filesystem::path storage_base_path)
        {
            return add_file_serving(
                std::move(resource),
                std::move(storage_base_path),
                []() -> std::string { return ""; }
            );
        }

        /**
         * Adds an HTTP redirection rule.
         *
         * @param resource_old
         * @param resource_new
         * @param status The HTTP status code to use. This must be a 3xx status code.
         * @return Whether adding the redirect was successful.
         */
        bool
        add_redirect(malloy::http::status status, std::string&& resource_old, std::string&& resource_new);

        /**
         * Add a websocket endpoint.
         *
         * @details The handler is a coroutine: `malloy::awaitable<void>(const malloy::http::request<>&, const std::shared_ptr<malloy::server::websocket::connection>&)`.
         *          It usually starts by awaiting `connection->accept(request)`. Both the request and the connection stay
         *          valid until it completed. It runs within the strand of the connection.
         *
         * @param resource The resource path.
         * @param handler The handler for incoming websocket requests.
         * @return Whether adding the endpoint was successful.
         */
        bool
        add_websocket(std::string&& resource, typename websocket::connection::handler_t&& handler);

        /**
         * Add an access policy for a specific resource.
         *
         * A policy allow restricting access to any resource registered on this router.
         * It may be a coroutine (returning a malloy::awaitable), see request_validator @ref route_concepts.
         *
         * @note The resource is matched case-sensitively. If a policy protects files of a file serving location on a
         *       case-insensitive file system (Windows, macOS), make the regex case-insensitive or cover the directory
         *       rather than single files. On Windows, a file can also be reached by its short (8.3) name.
         *
         * @param resource The resource path (regex).
         * @param policy The policy.
         *
         * @throws std::regex_error if `resource` is not a valid regex.
         */
        template<concepts::request_validator Policy>
        void
        add_policy(const std::string& resource, Policy&& policy)
        {
            if (m_logger)
                m_logger->trace("adding policy: {}", resource);

            using policy_t = std::decay_t<Policy>;
            auto writer = [server_str = m_server_str](const auto& header, auto&& resp, const http::connection_t& conn) {
                return detail::send_response(header, std::forward<decltype(resp)>(resp), conn, *server_str);
            };

            m_policies.emplace_back(resource, std::make_unique<req_validator_impl<policy_t, decltype(writer)>>(std::forward<Policy>(policy), std::move(writer)));
        }

        /**
         * Handle a request.
         *
         * This function will either:
         *   - Forward to the appropriate sub-router
         *   - Handle the HTTP request
         *   - Handle the WS request
         *
         * HTTP requests are first policy checked.
         *
         * @note The references passed to this function need to stay valid until the returned awaitable completed.
         *
         * @tparam isWebsocket
         * @tparam Connection
         * @param doc_root
         * @param req The HTTP request to handle.
         * @param connection The HTTP or WS connection.
         */
        template<
            bool isWebsocket = false,
            typename Derived,
            typename Connection>
        [[nodiscard]]
        awaitable<void>
        handle_request(
            const std::filesystem::path& doc_root,
            const req_generator<Derived>& req,
            const Connection& connection
        )
        {
            // Handle policy
            // Note: For WS requests this already happened before the upgrade. See is_handled_by_policies_recursive().
            if constexpr (!isWebsocket) {
                if (co_await is_handled_by_policies<Derived>(req, connection))
                    co_return;
            }

            // Check sub-routers
            if (const auto [resource_base, sub_router] = find_sub_router(malloy::http::resource_string(req->header())); sub_router) {
                // Chop request resource path
                malloy::http::chop_resource(req->header(), resource_base);

                // Let the sub-router handle things from here...
                co_await sub_router->template handle_request<isWebsocket, Derived>(doc_root, req, connection);

                // We're done handling this request
                co_return;
            }

            //
            // At this point we know that this particular router is going to handle the request.
            //

            // Forward to appropriate handler.
            if constexpr (isWebsocket)
                handle_ws_request<Derived>(req, connection);
            else
                co_await handle_http_request<Derived>(doc_root, req, connection);
        }

        /**
         * Check whether a request is rejected by any access policy of this router or any of the sub-routers that the
         * request would be forwarded to.
         *
         * @note If rejected, the response is sent via the provided connection.
         * @note The connection needs to stay valid until the returned awaitable completed.
         *
         * @param header The request header.
         * @param connection The HTTP connection.
         * @return Whether the request was rejected.
         */
        [[nodiscard]]
        awaitable<bool>
        is_handled_by_policies_recursive(boost::beast::http::request_header<> header, const http::connection_t& connection) const
        {
            // This router
            for (const auto& policy : m_policies) {
                if (co_await policy.process(header, connection))
                    co_return true;
            }

            // Sub-routers
            if (const auto [resource_base, sub_router] = find_sub_router(malloy::http::resource_string(header)); sub_router) {
                malloy::http::chop_resource(header, resource_base);

                co_return co_await sub_router->is_handled_by_policies_recursive(std::move(header), connection);
            }

            co_return false;
        }

        /**
         * Check whether there is a WebSocket endpoint for a request, either in this router or in the sub-router that
         * the request would be forwarded to.
         *
         * @param header The request header.
         * @return Whether there is an endpoint.
         */
        [[nodiscard]]
        bool
        has_websocket_endpoint(boost::beast::http::request_header<> header) const
        {
            // Sub-routers
            if (const auto [resource_base, sub_router] = find_sub_router(malloy::http::resource_string(header)); sub_router) {
                malloy::http::chop_resource(header, resource_base);

                return sub_router->has_websocket_endpoint(std::move(header));
            }

            // This router
            const auto resource = malloy::http::resource_string(header);

            return std::ranges::any_of(m_endpoints_websocket, [&resource](const auto& ep) {
                return ep->handler && ep->resource == resource;
            });
        }

        /**
         * Find the sub-router responsible for a resource.
         *
         * @details A resource base only matches entire path segments (eg. "/foo" matches "/foo" and "/foo/bar" but not "/foobar").
         *          If multiple sub-routers match, the one with the longest resource base wins.
         *
         * @param resource The resource.
         * @return The resource base and the sub-router (nullptr if none matches).
         */
        [[nodiscard]]
        std::pair<std::string_view, router*>
        find_sub_router(const std::string_view resource) const
        {
            std::pair<std::string_view, router*> ret{ { }, nullptr };

            for (const auto& [resource_base, sub_router] : m_sub_routers) {
                if (!malloy::http::is_resource_prefix(resource, resource_base))
                    continue;

                if (!ret.second || resource_base.size() > ret.first.size())
                    ret = { resource_base, sub_router.get() };
            }

            return ret;
        }

        [[nodiscard]]
        std::string_view
        server_string() const
        {
            return *m_server_str;
        }

    private:
        std::shared_ptr<spdlog::logger> m_logger{nullptr};
        std::unordered_map<std::string, std::unique_ptr<router>> m_sub_routers;
        std::unique_ptr<std::vector<std::unique_ptr<endpoint_http>>> m_endpoints_http = std::make_unique<std::vector<std::unique_ptr<endpoint_http>>>();    // Heap allocated so that it doesn't move with the router
        std::vector<std::unique_ptr<endpoint_websocket>> m_endpoints_websocket;
        std::vector<policy_store> m_policies;                           // Access policies for resources
        std::shared_ptr<std::string> m_server_str = std::make_shared<std::string>();    // Shared with the endpoint writers so that it survives moving the router

        friend class routing_context;

        router(std::shared_ptr<spdlog::logger> logger, std::string_view m_server_str);

        void
        set_server_string(std::string_view str);

        template<typename Derived>
        [[nodiscard]]
        awaitable<bool>
        is_handled_by_policies(const req_generator<Derived>& req, const http::connection_t& connection)
        {
            for (const auto& policy : m_policies) {
                if (co_await policy.process(req->header(), connection))
                    co_return true;
            }

            co_return false;
        }

        /**
         * Find the HTTP endpoint responsible for a request.
         *
         * @param header The request header.
         * @return The first endpoint matching the request (nullptr if there is none).
         */
        [[nodiscard]]
        const endpoint_http*
        find_http_endpoint(const request_header& header) const
        {
            for (const auto& ep : *m_endpoints_http) {
                if (ep->matches(header))
                    return ep.get();
            }

            return nullptr;
        }

        /**
         * Handle an HTTP request.
         *
         * @tparam Connection
         * @param doc_root Path to the HTTP document root.
         * @param req The request to handle.
         * @param connection The HTTP connection.
         */
        template<typename Derived>
        [[nodiscard]]
        awaitable<void>
        handle_http_request(
            const std::filesystem::path&,
            const req_generator<Derived>& req,
            const http::connection_t& connection
        )
        {
            // Log
            if (m_logger) {
                m_logger->trace("handling HTTP request: {} {}",
                    std::string_view{req->header().method_string()},
                    std::string_view{req->header().target()}
                );
            }

            const auto& header = req->header();
            const http::request_generator_t gen{ req };

            // Check routes
            const endpoint_http* ep = find_http_endpoint(header);

            // A HEAD request without a route of its own is served by the route for GET requests.
            // Note: The response is the one for a GET request, the body gets dropped when sending it.
            if (!ep && header.method() == malloy::http::method::head) {
                auto get_header = header;
                get_header.method(malloy::http::method::get);
                ep = find_http_endpoint(get_header);
            }

            if (ep) {
                // Generate the response for the request
                auto resp = co_await ep->handle(gen, connection);
                if (resp) {
                    // Send the response
                    co_await detail::send_response(header, std::move(*resp), connection, *m_server_str);
                }

                // We're done handling this request
                co_return;
            }

            // Nobody handles this request. Tell the client whether it's the resource or just the method.
            std::vector<method_type> allowed;
            for (const auto& endpoint : *m_endpoints_http) {
                if (!endpoint->matches_resource(header))
                    continue;

                for (const auto method : endpoint->methods()) {
                    if (method != method_type::unknown && std::ranges::find(allowed, method) == std::end(allowed))
                        allowed.emplace_back(method);
                }
            }

            // Unknown resource
            if (allowed.empty()) {
                auto resp = malloy::http::generator::not_found(malloy::http::resource_string(header));
                co_await detail::send_response(header, std::move(resp), connection, *m_server_str);
                co_return;
            }

            // Known resource, wrong method
            // Note: GET routes serve HEAD requests too.
            if (std::ranges::find(allowed, method_type::get) != std::end(allowed) && std::ranges::find(allowed, method_type::head) == std::end(allowed))
                allowed.emplace_back(method_type::head);
            auto resp = malloy::http::generator::method_not_allowed(allowed);
            co_await detail::send_response(header, std::move(resp), connection, *m_server_str);
        }

        /**
         * Handle a WebSocket connection.
         *
         * @tparam Connection The connection type.
         * @param req The original HTTP request that was upgraded.
         * @param connection The WebSocket connection.
         */
        template<typename Derived>
        void
        handle_ws_request(
            const req_generator<Derived>& gen,
            const std::shared_ptr<websocket::connection>& connection
        )
        {
            const auto res_string = malloy::http::resource_string(gen->header());
            if (m_logger) {
                m_logger->trace("handling WS request: {} {}",
                    std::string_view{gen->header().method_string()},
                    res_string
                );
            }

            // Check routes
            for (const auto& ep : m_endpoints_websocket) {
                // Check match
                if (ep->resource != res_string)
                    continue;

                // Validate route handler
                if (!ep->handler) {
                    if (m_logger)
                        m_logger->warn("websocket route with resource path \"{}\" has no valid handler assigned.", ep->resource);
                    continue;
                }

                malloy::http::request req;
                req.base() = gen->header();

                // Run the handler in its own coroutine, within the strand of the connection.
                // The HTTP connection which received the upgrade request is done at this point. The route handler will
                // handle everything from hereon.
                boost::asio::co_spawn(
                    connection->get_executor(),
                    run_websocket_handler(ep->handler, std::move(req), connection),
                    [logger = connection->logger()](const std::exception_ptr e) {
                        if (!e)
                            return;

                        // Note: The connection gets closed as nobody refers to it anymore
                        try {
                            std::rethrow_exception(e);
                        }
                        catch (const std::exception& ex) {
                            logger->error("exception in websocket handler: {}", ex.what());
                        }
                        catch (...) {
                            logger->error("exception in websocket handler: unknown exception");
                        }
                    }
                );

                return;
            }
        }

        /**
         * Runs the handler of a WebSocket endpoint.
         *
         * @details This owns everything the handler refers to: The handler itself, the request and the connection.
         */
        [[nodiscard]]
        static
        awaitable<void>
        run_websocket_handler(const websocket::connection::handler_t handler, const malloy::http::request<> req, const std::shared_ptr<websocket::connection> connection)
        {
            co_await handler(req, connection);
        }

        /**
         * Adds an HTTP regex endpoint.
         *
         * @tparam UsesCaptures Whether the handler takes the regex capture groups as second parameter.
         * @tparam Result What the handler returns: A response, a variant of responses or an awaitable of either.
         */
        template<
            bool UsesCaptures,
            typename Result,
            concepts::request_filter ExtraInfo,
            typename Func>
        bool
        add_regex_endpoint(method_type method, std::string_view target, Func&& handler, ExtraInfo&& extra)
        {
            // Log
            if (m_logger)
                m_logger->trace("adding route: {}", target);

            // Build regex
            std::regex regex;
            try {
                regex = std::regex{target.cbegin(), target.cend()};
            }
            catch (const std::regex_error& e) {
                if (m_logger)
                    m_logger->error("invalid route target supplied \"{}\": {}", target, e.what());
                return false;
            }

            using Body = malloy::unwrap_awaitable_t<Result>;
            constexpr bool is_coroutine = malloy::concepts::is_awaitable<Result>;
            constexpr bool wrapped = malloy::concepts::is_variant<Body>;
            using bodies_t = std::conditional_t<wrapped, Body, std::variant<Body>>;

            // Build endpoint
            auto ep = std::make_unique<endpoint_http_regex<bodies_t, std::decay_t<ExtraInfo>, UsesCaptures, is_coroutine>>();
            ep->resource_base = std::move(regex);
            ep->method = method;
            ep->filter = std::forward<ExtraInfo>(extra);
            if constexpr (wrapped) {
                ep->handler = std::move(handler);
            }
            else if constexpr (is_coroutine) {
                // Note: The endpoint owns this closure (and with it the handler) for as long as the coroutine runs.
                ep->handler =
                    [w = std::forward<Func>(handler)](auto&&... args) -> awaitable<bodies_t> {
                        co_return bodies_t{ co_await w(std::forward<decltype(args)>(args)...) };
                    };
            }
            else {
                ep->handler =
                    [w = std::forward<Func>(handler)](auto&&... args) {
                        return std::variant<Body>{w(std::forward<decltype(args)>(args)...)};
                    };
            }

            // Check handler
            if (!ep->handler) {
                if (m_logger)
                    m_logger->warn("route has invalid handler. ignoring.");
                return false;
            }

            ep->writer = make_endpt_writer_callback();

            // Add route
            return add_http_endpoint(std::move(ep));
        }

        /**
         * Adds an HTTP endpoint.
         *
         * @note This uses @ref log_or_throw() internally and might therefore throw if no logger is available.
         *
         * @param ep The endpoint to add.
         * @return Whether adding the endpoint was successful.
         */
        bool
        add_http_endpoint(std::unique_ptr<endpoint_http>&& ep);

        /**
         * Adds a WebSocket endpoint.
         *
         * @note This uses @ref log_or_throw() internally and might therefore throw if no logger is available.
         *
         * @param ep The endpoint to add.
         * @return Whether adding the endpoint was successful.
         */
        bool
        add_websocket_endpoint(std::unique_ptr<endpoint_websocket>&& ep);

        /**
         * Adds a message to the log or throws an exception if no logger is available.
         *
         * @tparam FormatString
         * @tparam Args
         * @param exception
         * @param level
         * @param fmt
         * @param args
         * @return
         */
        template<typename FormatString, typename... Args>
        bool
        log_or_throw(
            const std::exception& exception,
            const spdlog::level::level_enum level,
            const FormatString& fmt,
            Args&&... args
        )
        {
            if (m_logger) {
                m_logger->log(level, fmt::runtime(fmt), std::forward<Args>(args)...);
                return false;
            }

            else
                throw exception;
        }
    };

}    // namespace malloy::server
