#include "../../test.hpp"

#include <malloy/server/auth/basic.hpp>

using namespace malloy::server::http::auth;

namespace
{
    /**
     * Not actually base64. Keeps the tests readable.
     */
    struct identity_decoder
    {
        template<typename Buff>
        static
        void
        decode(std::string_view in, Buff& out)
        {
            const auto n = boost::asio::buffer_copy(out.prepare(in.size()), boost::asio::buffer(in));
            out.commit(n);
        }
    };

    bool
    is_authed(basic<identity_decoder>& policy, const std::string& auth)
    {
        boost::beast::http::request_header<> hdr;
        hdr.set(malloy::http::field::authorization, auth);

        return !policy(hdr).has_value();
    }
}

TEST_SUITE("components - auth - basic")
{
    TEST_CASE("credentials")
    {
        basic<identity_decoder> policy{ "user", "pass", "realm" };

        CHECK(is_authed(policy, "Basic user:pass"));
        CHECK_FALSE(is_authed(policy, "Basic user:wrong"));
        CHECK_FALSE(is_authed(policy, "Basic wrong:pass"));
        CHECK_FALSE(is_authed(policy, "Basic user:"));
        CHECK_FALSE(is_authed(policy, "Basic user"));
        CHECK_FALSE(is_authed(policy, "Basic :pass"));
        CHECK_FALSE(is_authed(policy, "Bearer user:pass"));

        // The scheme is case-insensitive
        CHECK(is_authed(policy, "basic user:pass"));
        CHECK(is_authed(policy, "BASIC user:pass"));
        CHECK_FALSE(is_authed(policy, "basic user:wrong"));

        boost::beast::http::request_header<> hdr;
        const auto resp = policy(hdr);
        REQUIRE(resp);
        CHECK_EQ(resp->result(), malloy::http::status::unauthorized);
    }

    TEST_CASE("password containing a colon")
    {
        basic<identity_decoder> policy{ "user", "pa:ss", "realm" };

        CHECK(is_authed(policy, "Basic user:pa:ss"));
        CHECK_FALSE(is_authed(policy, "Basic user:pa"));
    }

    TEST_CASE("constant time comparison")
    {
        using detail::constant_time_equals;

        CHECK(constant_time_equals("", ""));
        CHECK(constant_time_equals("secret", "secret"));
        CHECK_FALSE(constant_time_equals("secreT", "secret"));
        CHECK_FALSE(constant_time_equals("secret", "secret2"));
        CHECK_FALSE(constant_time_equals("secret2", "secret"));
        CHECK_FALSE(constant_time_equals("secretsecret", "secret"));
        CHECK_FALSE(constant_time_equals("", "secret"));
        CHECK_FALSE(constant_time_equals("secret", ""));
    }
}
