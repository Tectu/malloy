#ifndef BOOST_CERTIFY_IMPL_RFC2818_VERIFICATION_IPP
#define BOOST_CERTIFY_IMPL_RFC2818_VERIFICATION_IPP

#include <boost/certify/https_verification.hpp>

#include <boost/asio/ip/address.hpp>
#include <openssl/x509v3.h>

namespace boost
{
namespace certify
{
namespace detail
{

// malloy: X509_verify_cert() fails before it gets to check the peer identity (hostname / IP address) if it cannot
//         build the chain. The native verification (Windows / macOS) used as a fallback only verifies the chain.
//         Therefore, we need to check the identity ourselves.
inline bool
verify_peer_identity(::X509_STORE_CTX* ctx) noexcept
{
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
    auto* param = ::X509_STORE_CTX_get0_param(ctx);
    auto* cert = ::X509_STORE_CTX_get0_cert(ctx);
    if (!param || !cert)
        return false;

    // Hostname(s)
    if (::X509_VERIFY_PARAM_get0_host(param, 0)) {
        const auto flags = ::X509_VERIFY_PARAM_get_hostflags(param);
        for (int i = 0; const char* host = ::X509_VERIFY_PARAM_get0_host(param, i); ++i) {
            if (::X509_check_host(cert, host, 0, flags, nullptr) == 1)
                return true;
        }
        return false;
    }

    // IP address
    if (char* ip = ::X509_VERIFY_PARAM_get1_ip_asc(param)) {
        const bool ok = ::X509_check_ip_asc(cert, ip, 0) == 1;
        ::OPENSSL_free(ip);
        return ok;
    }

    // Nothing to check against
    return true;
#else
    // Can't retrieve the expected identity. Fail closed.
    (void)ctx;
    return false;
#endif
}

extern "C" BOOST_CERTIFY_DECL int
verify_server_certificates(::X509_STORE_CTX* ctx, void*) noexcept
{
    if (::X509_verify_cert(ctx) == 1)
        return true;

    auto const err = ::X509_STORE_CTX_get_error(ctx);
    if ((err == X509_V_ERR_SELF_SIGNED_CERT_IN_CHAIN ||
         err == X509_V_ERR_DEPTH_ZERO_SELF_SIGNED_CERT ||
         err == X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY) &&
        detail::verify_certificate_chain(ctx))
    {
        if (!verify_peer_identity(ctx)) {
            ::X509_STORE_CTX_set_error(ctx, X509_V_ERR_HOSTNAME_MISMATCH);
            return false;
        }

        ::X509_STORE_CTX_set_error(ctx, X509_V_OK);
        return true;
    }

    return false;
}

void
set_server_hostname(::SSL* handle, string_view hostname, system::error_code& ec)
{
    auto* param = ::SSL_get0_param(handle);
    ::X509_VERIFY_PARAM_set_hostflags(param,
                                      X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    // TODO(djarek): OpenSSL doesn't report an error here?
    if (!X509_VERIFY_PARAM_set1_host(param, hostname.data(), hostname.size()))
        ec = {static_cast<int>(::ERR_get_error()),
              asio::error::get_ssl_category()};
    else
        ec = {};
}

} // namespace detail

BOOST_CERTIFY_DECL void
enable_native_https_server_verification(asio::ssl::context& context)
{
    ::SSL_CTX_set_cert_verify_callback(
      context.native_handle(), &detail::verify_server_certificates, nullptr);
}

} // namespace certify
} // namespace boost

#endif // BOOST_CERTIFY_IMPL_RFC2818_VERIFICATION_IPP
