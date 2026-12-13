#pragma once

#include <boost/asio/awaitable.hpp>

#include <type_traits>

namespace malloy
{

    template<typename T>
    using awaitable = boost::asio::awaitable<T>;

    namespace detail
    {

        template<typename T>
        struct unwrap_awaitable
        {
            using type = T;
            static constexpr bool is_awaitable = false;
        };

        template<typename T>
        struct unwrap_awaitable<awaitable<T>>
        {
            using type = T;
            static constexpr bool is_awaitable = true;
        };

    }

    /**
     * The type a coroutine returning `T` produces: `U` if `T` is `awaitable<U>`, `T` itself otherwise.
     */
    template<typename T>
    using unwrap_awaitable_t = typename detail::unwrap_awaitable<std::remove_cvref_t<T>>::type;

}

namespace malloy::concepts
{

    /**
     * Whether a type is an `awaitable<...>`.
     */
    template<typename T>
    concept is_awaitable = malloy::detail::unwrap_awaitable<std::remove_cvref_t<T>>::is_awaitable;

}
