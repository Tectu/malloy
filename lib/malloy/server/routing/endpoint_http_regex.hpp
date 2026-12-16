#pragma once

#include "endpoint_http.hpp"
#include "type_traits.hpp"
#include "../../core/awaitable.hpp"
#include "../../core/http/response.hpp"
#include "../../core/http/utils.hpp"
#include "../../core/type_traits.hpp"

#include <cassert>
#include <functional>
#include <optional>
#include <regex>
#include <string>
#include <vector>

namespace malloy::server
{
    struct resource_matcher
    {
        [[nodiscard]]
        virtual
        bool
        matches_resource(const boost::beast::http::request_header<>& req) const = 0;
    };

    /**
     * An HTTP endpoint matching the resource with a regex.
     *
     * @tparam Response The response type (a variant of responses).
     * @tparam Handler The request filter.
     * @tparam WantsCapture Whether the handler takes the capture groups of the regex as second parameter.
     * @tparam Awaitable Whether the handler returns `awaitable<Response>` instead of `Response`.
     */
    template<typename Response, concepts::request_filter Handler, bool WantsCapture, bool Awaitable = false>
    class endpoint_http_regex :
        public endpoint_http, public resource_matcher
    {
    public:
        template<typename Derived>
        using req_gen_t = std::shared_ptr<typename http::connection<Derived>::request_generator>;

        using handler_result_t = std::conditional_t<Awaitable, awaitable<Response>, Response>;

        template<typename Req>
        using handler_t = std::conditional_t<
            WantsCapture,
            std::function<handler_result_t(const Req&, const std::vector<std::string>&)>,
            std::function<handler_result_t(const Req&)>
        >;


        Handler filter;
        std::regex resource_base;
        handler_t<typename Handler::request_type> handler;
        std::function<awaitable<void>(const boost::beast::http::request_header<>&, Response&&, const http::connection_t&)> writer;

        [[nodiscard]]
        bool
        matches_resource(const req_header_t& req) const override
        {
            std::cmatch captures;

            return match(req, captures);
        }

        [[nodiscard]]
        bool
        matches(const req_header_t& req) const override
        {
            // Resource
            if (!matches_resource(req))
                return false;

            // Base class
            return endpoint_http::matches(req);
        }


        [[nodiscard]]
        awaitable<handle_retr>
        handle(const req_t& gens, const http::connection_t& conn) const override
        {
            if (!handler)
                co_return malloy::http::generator::server_error("no valid handler available.");

            co_await std::visit(
                [this, &conn](const auto& gen) {
                    return this->visit_bodies(gen, conn);
                },
                gens
            );

            co_return std::nullopt;
        }

    private:
        /**
         * Match the resource path of a request.
         *
         * @details The regex is matched against the path of the target only: Query string and fragment are not part
         *          of it. This way a route for "/foo" also handles "/foo?bar=1", and the capture groups never contain
         *          the query string. Handlers find the query string in the target of the request.
         *
         * @note The capture groups refer to the target of the request.
         *
         * @param req The request header.
         * @param captures Where to store the capture groups.
         * @return Whether the path matches.
         */
        [[nodiscard]]
        bool
        match(const req_header_t& req, std::cmatch& captures) const
        {
            const std::string_view path = malloy::http::resource_string(req);

            return std::regex_match(path.data(), path.data() + path.size(), captures, resource_base);
        }

        [[nodiscard]]
        awaitable<void>
        handle_req(const auto& req, const http::connection_t& conn) const
        {
            // Note: The request and the capture groups are passed to the handler by reference. A handler which is a
            //       coroutine relies on them staying alive until it completed.
            std::optional<Response> resp;
            if constexpr (WantsCapture) {
                std::cmatch url_matches;
                if (!match(req, url_matches)) {
                    throw std::logic_error{
                        R"(endpoint_http_regex passed request which does not match: )" +
                        std::string{req.target()} };
                }

                // Note: match_results[0] is the input string
                const std::vector<std::string> matches(url_matches.begin() + 1, url_matches.end());

                if constexpr (Awaitable)
                    resp.emplace(co_await handler(req, matches));
                else
                    resp.emplace(handler(req, matches));
            }
            else {
                if constexpr (Awaitable)
                    resp.emplace(co_await handler(req));
                else
                    resp.emplace(handler(req));
            }

            co_await writer(req, std::move(*resp), conn);
        }

        [[nodiscard]]
        awaitable<void>
        visit_bodies(const auto& gen, const http::connection_t& conn) const
        {
            using body_t = typename Handler::request_type::body_type;

            const auto req = co_await gen->template body<body_t>(
                [&gen, this](auto& body) {
                    filter.setup_body(gen->header(), body);
                }
            );
            if (!req)
                co_return;

            co_await handle_req(*req, conn);
        }
    };

}
