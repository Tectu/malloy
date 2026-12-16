#include "controller.hpp"

#if MALLOY_FEATURE_TLS 
    #include <boost/certify/extensions.hpp>
    #include <boost/certify/https_verification.hpp>
#endif
#include <fmt/format.h>

using namespace malloy::client;

controller::controller(config cfg) :
    m_cfg{std::move(cfg)}
{
    m_cfg.validate();
}

#if MALLOY_FEATURE_TLS
    bool
    controller::init_tls()
    {
        try {
            // Allow TLS 1.2 and newer
            auto ctx = std::make_shared<boost::asio::ssl::context>(boost::asio::ssl::context::tls_client);
            if (::SSL_CTX_set_min_proto_version(ctx->native_handle(), TLS1_2_VERSION) != 1)
                return false;
            ctx->set_verify_mode(boost::asio::ssl::verify_peer | boost::asio::ssl::context::verify_fail_if_no_peer_cert);
            ctx->set_default_verify_paths();
            boost::certify::enable_native_https_server_verification(*ctx);

            m_tls_ctx = std::move(ctx);
        }
        catch (const std::exception& e) {
            m_cfg.logger->error("could not initialize TLS context: {}", e.what());
            return false;
        }

        return true;
    }

    std::expected<void, std::string>
    controller::add_ca_file(const std::filesystem::path& file)
    {
        if (!tls_context_valid())
            return std::unexpected("TLS context not initialized");

        // Note: Loading the file reports why it failed (eg. missing or not a certificate)
        boost::system::error_code ec;
        m_tls_ctx->load_verify_file(file.string(), ec);
        if (ec)
            return std::unexpected(fmt::format("could not load CA file '{}': {}", file.string(), ec.message()));

        return { };
    }

    std::expected<void, std::string>
    controller::add_ca(const std::string& contents)
    {
        if (!tls_context_valid())
            return std::unexpected("TLS context not initialized");

        boost::system::error_code ec;
        m_tls_ctx->add_certificate_authority(malloy::buffer(contents), ec);
        if (ec)
            return std::unexpected(fmt::format("could not add CA: {}", ec.message()));

        return { };
    }
#endif // MALLOY_FEATURE_TLS
