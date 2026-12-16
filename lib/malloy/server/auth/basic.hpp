#pragma once

#include "../../core/http/type_traits.hpp"
#include "../../core/http/response.hpp"
#include "../../core/http/generator.hpp"

#include <boost/beast/core/string.hpp>
#include <fmt/format.h>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>

namespace malloy::server::http::auth
{
    namespace detail
    {
        struct auth_field
        {
            std::string method;
            std::string username;
            std::string password;
        };

        /**
         * Compares two strings in constant time (with respect to the content of the strings).
         *
         * @note This still leaks the length of the expected string.
         */
        [[nodiscard]]
        inline
        bool
        constant_time_equals(const std::string_view a, const std::string_view expected)
        {
            unsigned char diff = (a.size() == expected.size()) ? 0 : 1;
            for (std::size_t i = 0; i < a.size(); ++i)
                diff |= static_cast<unsigned char>(a[i]) ^ static_cast<unsigned char>(expected.empty() ? 0 : expected[i % expected.size()]);

            return diff == 0;
        }

        template<typename D>
        struct base64_decoder_helper
        {
            void operator()(std::string_view v, std::string s)
            {
                auto b = boost::asio::dynamic_buffer(s);
                D::decode(v, s);
            }
        };

        template<typename D>
        concept base64_decoder = requires(std::string_view v, std::string s)
        {
            { base64_decoder_helper<D>{}(v, s) };
        };

        template<base64_decoder Decoder>
        inline
        std::optional<auth_field>
        parse_auth_field(std::string_view txt)
        {
            auto method_pos = txt.find_first_of(' ');
            if (method_pos == std::string::npos)
                return std::nullopt;

            auto encoded_usepass = txt.substr(method_pos+1);
            try {
                std::string out;
                auto outbuff = boost::asio::dynamic_buffer(out);
                Decoder::decode(encoded_usepass, outbuff);
                out.erase(std::find(out.begin(), out.end(), '\0'), out.end());

                // The username can't contain a colon but the password can (RFC 7617)
                const auto colon_pos = out.find(':');
                if (colon_pos == std::string::npos)
                    return std::nullopt;

                return auth_field{std::string{txt.begin(), txt.begin() + method_pos}, out.substr(0, colon_pos), out.substr(colon_pos + 1)};
            }
            catch (const std::exception&) {    // Decoder might throw anything on malformed input
                return std::nullopt;
            }
        }
    }

    template<detail::base64_decoder Decoder, malloy::http::concepts::body BodyType = boost::beast::http::string_body>
    class basic
    {
        static constexpr auto cli_auth_field_name = "Authorization";

    public:
        using body_type = BodyType;
        using response_type = malloy::http::response<body_type>;

        basic(std::string username, std::string password, std::string realm) :
            m_username{std::move(username)},
            m_password{std::move(password)},
            m_realm{std::move(realm)}
        {
            rebuild_www_auth_txt();
        }

        void
        set_charset(const std::string& chset)
        {
            m_charset = chset;
            rebuild_www_auth_txt();
        }

        std::optional<response_type>
        operator()(const boost::beast::http::request_header<>& h)
        {
            auto auth_iter = h.find(cli_auth_field_name);
            if (auth_iter == h.end()) {
                // No auth header
                return not_authed_resp();
            }

            auto maybe_parsed = detail::parse_auth_field<Decoder>(auth_iter->value());
            if (!maybe_parsed)
                return not_authed_resp();

            const auto auth_details = std::move(*maybe_parsed);

            // Don't use short-circuit evaluation or regular string comparison: The response time must not depend on how much of the
            // credentials is correct.
            // Note: The scheme is case-insensitive (RFC 7235)
            const bool method_ok = boost::beast::iequals(auth_details.method, "Basic");
            const bool username_ok = detail::constant_time_equals(auth_details.username, m_username);
            const bool password_ok = detail::constant_time_equals(auth_details.password, m_password);
            if (!(method_ok & username_ok & password_ok))
                return not_authed_resp();

            return std::nullopt;
        }

    private:
        void
        rebuild_www_auth_txt()
        {
            m_www_auth = fmt::format(R"(Basic realm="{}", charset="{}")", m_realm, m_charset);
        }

        response_type
        not_authed_resp()
        {
            response_type resp{malloy::http::status::unauthorized};
            resp.set(malloy::http::field::www_authenticate, m_www_auth);

            return resp;
        }

        std::string m_username;
        std::string m_password;
        std::string m_realm;
        std::string m_www_auth;
        std::string m_charset{"UTF-8"};
    };

}
