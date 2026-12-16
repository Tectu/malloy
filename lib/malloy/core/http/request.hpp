#pragma once

#include "cookie.hpp"
#include "types.hpp"
#include "utils.hpp"

#include <boost/beast/http/string_body.hpp>

#include <cstdint>
#include <string>
#include <unordered_map>

namespace malloy::http
{

    /**
     * Represents an HTTP request.
     */
    template<typename Body = boost::beast::http::string_body>
    class request :
        public boost::beast::http::request<Body>
    {
        using msg_t = boost::beast::http::request<Body>;

    public:
        request() = default;

        /**
         * Constructor.
         *
         * @note The Host header field carries the port unless it is 80 or 443. The scheme is not known here: Set the
         *       header field yourself when using one of these with the other scheme (eg. HTTPS on port 80).
         *
         * @param method_ The HTTP method
         * @param host The host to connect to (name or IP address).
         * @param port The port at which the host serves requests.
         * @param target_ The target.
         */
        request(http::method method_, std::string_view host, const std::uint16_t port, std::string_view target_) :
            m_port(port)
        {
            // An IPv6 address may come with or without brackets
            if (host.starts_with('[') && host.ends_with(']'))
                host = host.substr(1, host.size() - 2);
            m_host = host;

            msg_t::version(11);
            msg_t::method(method_);
            msg_t::target(target_);
            msg_t::set(http::field::host, host_field(m_host, (port == 80 || port == 443) ? 0 : port));
        }

        /**
         * Constructor
         *
         * @param raw The underlying raw HTTP message
         */
        explicit
        request(msg_t&& raw)
        {
            using namespace boost::beast::http;

            // Underlying
            msg_t::operator=(std::move(raw));

            // Cookies
            {
                const auto& [begin, end] = msg_t::base().equal_range(field::cookie);
                for (auto it = begin; it != end; it++) {
                    // Keep the first occurrence (same as cookie_value())
                    for (const auto& [name, value] : parse_cookies(it->value()))
                        m_cookies.try_emplace(std::string{ name }, value);
                }
            }
        }

        /**
         * Copy constructor.
         *
         * @param other The object to copy construct from.
         */
        request(const request& other) = default;

        /**
         * Move constructor.
         *
         * @param other The object to move-construct from.
         */
        request(request&& other) noexcept = default;

        /**
         * Destructor.
         */
        virtual
        ~request() = default;

        /**
         * Copy assignment operator.
         *
         * @param rhs The object to copy-assign from.
         * @return A reference to the assignee.
         */
        request&
        operator=(const request& rhs) = default;

        /**
         * Move assignment operator.
         *
         * @param rhs The object to move-assign from.
         * @return A reference to the assignee.
         */
        request&
        operator=(request&& rhs) noexcept = default;

        /**
         * Set whether this request requires using TLS encryption.
         *
         * @return Whether this request requires TLS encryption.
         */
        constexpr
        void
        use_tls(const bool enabled) noexcept
        {
            m_use_tls = enabled;
        }

        /**
         * Whether this request requires using TLS encryption.
         *
         * @return Whether this request requires using TLS encryption.
         */
        [[nodiscard]]
        constexpr
        bool
        use_tls() const noexcept
        {
            return m_use_tls;
        }

        /**
         * Retrieve the host to connect to.
         *
         * @details This is the plain host name or IP address. Unlike the Host header field it carries no port and an
         *          IPv6 address is not enclosed in brackets.
         *
         * @return The host.
         */
        [[nodiscard]]
        const std::string&
        host() const noexcept
        {
            return m_host;
        }

        /**
         * Retrieve the port.
         *
         * @return The port.
         */
        [[nodiscard]]
        constexpr
        std::uint16_t
        port() const noexcept
        {
            return m_port;
        }

        /**
         * Returns the request's cookies.
         *
         * @return The cookies.
         */
        [[nodiscard]]
        std::unordered_map<std::string, std::string>
        cookies() const noexcept
        {
            return m_cookies;
        }

        /**
         * Checks whether a particular cookie is present.
         *
         * @return Whether the specified cookie is present.
         */
        [[nodiscard]]
        bool
        has_cookie(const std::string& name) const
        {
            return m_cookies.contains(name);
        }

        /**
         * Gets the value of a cookie.
         */
        [[nodiscard]]
        std::string_view
        cookie(const std::string_view& name) const
        {
            const auto& it = std::find_if(
                std::cbegin(m_cookies),
                std::cend(m_cookies),
                [&name](const auto& pair) {
                    return pair.first == name;
                }
            );

            if (it == std::cend(m_cookies))
                return { };

            return it->second;
        }

    private:
        bool m_use_tls = false;
        std::string m_host;
        std::uint16_t m_port = 0;
        std::unordered_map<std::string, std::string> m_cookies;
    };
}

#include <sstream>

namespace malloy
{

    template<typename Body>
    [[nodiscard]]
    std::string
    to_string(const http::request<Body>& r)
    {
        std::ostringstream ss;
        ss << r;

        return ss.str();
    }

}
