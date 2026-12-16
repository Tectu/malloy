#pragma once

#include "connection.hpp"
#include "../../core/awaitable.hpp"
#include "../../core/tcp/stream.hpp"

#include <chrono>

namespace malloy::client::http
{

    /**
     * A plain HTTP connection.
     */
    template<typename... ConnArgs>
    class connection_plain :
        public connection<connection_plain<ConnArgs...>, ConnArgs...>,
        public std::enable_shared_from_this<connection_plain<ConnArgs...>>
    {
        using parent_t = connection<connection_plain<ConnArgs...>, ConnArgs...>;

    public:
        connection_plain(std::shared_ptr<spdlog::logger> logger, boost::asio::io_context& io_ctx, const std::uint64_t body_limit, const std::chrono::seconds timeout) :
            parent_t(std::move(logger), body_limit, timeout),
            m_stream(boost::asio::make_strand(io_ctx))      // ToDo: make_strand() necessary since we're using coroutines?
        {
        }

        // Called by base class
        [[nodiscard]]
        constexpr
        malloy::tcp::stream<>&
        stream() noexcept
        {
            return m_stream;
        }

        // Called by base class
        awaitable<malloy::error_code>
        hook_connected()
        {
            co_return malloy::error_code{ };
        }

        // Called by base class
        awaitable<void>
        hook_shutdown()
        {
            co_return;
        }

    private:
        malloy::tcp::stream<> m_stream;
    };
}
