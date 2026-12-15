#pragma once

#include <concepts> 
#include <variant>

#include "../../core/awaitable.hpp"
#include "../../core/type_traits.hpp"

namespace malloy::server::concepts
{
    namespace detail
    {
        template<typename T>
        concept route_handler_retr =
            malloy::concepts::is_container_of<T, malloy::http::response, std::variant> ||
            malloy::concepts::is<T, malloy::http::response>;

        template<typename T>
        concept route_handler_result = route_handler_retr<malloy::unwrap_awaitable_t<T>>;

        template<typename Func, typename... Args>
        concept route_handler_helper =
            std::invocable<Func, Args...> &&
            requires(Func f, Args... args) {
                { std::invoke(f, args...) } -> route_handler_result;
        };
    }

    template<typename F, typename Req>
    concept route_handler =
        detail::route_handler_helper<F, const Req&> ||
        detail::route_handler_helper<F, const Req&, const std::vector<std::string>>;

    template<typename Func>
    concept websocket_handler = requires(Func f, const malloy::http::request<>& req, const std::shared_ptr<websocket::connection>& conn)
    {
        { std::invoke(f, req, conn) } -> std::same_as<malloy::awaitable<void>>;
    };

    template<typename H>
    concept request_filter =
        std::move_constructible<H> &&
        requires(const H& f, const typename H::request_type::header_type& h, typename H::request_type::body_type::value_type& v)
    {
        { f.setup_body(h, v) };
    };

    namespace detail
    {
        template<typename T>
        concept request_validator_result = malloy::concepts::is_container_of<malloy::unwrap_awaitable_t<T>, malloy::http::response, std::optional>;
    }

    template<typename P>
    concept request_validator = requires(P p, const boost::beast::http::request_header<>& h) {
        { std::invoke(p, h) } -> detail::request_validator_result;
    };

} // namespace malloy::server::concepts

/**
 * @page route_concepts Route concepts 
 * @section route_handler 
 * @par A callback type for router::add. Requires either f(r) or f(r, v) where f is
 * the (non-const) type, r is a malloy::http::request<T> and v is
 * std::vector<std::string> holding the capture results of the regex expression.
 * 
 * @par If the capture group parameter is omitted the matches will not be
 * extracted from the input regex.
 *
 * @par The handler returns either a `malloy::http::response<T>`, a `std::variant` of
 * such responses or a malloy::awaitable of one of these. The latter makes the
 * handler a coroutine: It may `co_await` other asynchronous operations before it
 * `co_return`s the response. The request (and the capture results) passed to the
 * handler stay valid until the coroutine completed. The coroutine is resumed
 * within the strand of the connection. No timeout applies while it is suspended.
 *
 * @section request_filter 
 * @par A filter type for processing requests before they are passed onto the
 * handler. Must satisfy std::move_constructible and the expression:
 * `f.setup_body(h, v)` must be valid, where f is `const F&`, `F` is the filter
 * type, h is `const F::request_type::header_type&` and v is `F::request_type::body_type::value_type&`.
 *
 * @section request_validator
 * @par An access policy for router::add_policy. The expression `p(h)` must be
 * valid, where `p` is the policy and `h` is `const malloy::http::request_header<>&`.
 * It returns a `std::optional<malloy::http::response<T>>`: Nothing to let the
 * request pass or the response to reject it with.
 *
 * @par A policy may be a coroutine returning a malloy::awaitable of that optional.
 * The request header stays valid until the coroutine completed.
 *
 * @section websocket_handler 
 * @par A handler type for router::add_websocket. The expression `f(r, c)` must
 * be valid and return a `malloy::awaitable<void>`, where `f` is `T&`, r is
 * `const malloy::http::request<>&` and `c` is
 * `const std::shared_ptr<malloy::server::websocket::connection>&`.
 *
 * @par The handler is a coroutine which owns the connection: It usually awaits
 * `c->accept(r)` first and then reads and sends messages until the connection
 * gets closed. The request and the connection stay valid until it completed.
 * 
 */
