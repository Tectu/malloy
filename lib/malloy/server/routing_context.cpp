#include "routing_context.hpp"
#include "listener.hpp"
#include "routing/router.hpp"
#if MALLOY_FEATURE_TLS
    #include "../core/tls/manager.hpp"
#endif

#include <spdlog/logger.h>
#include <spdlog/sinks/null_sink.h>

#include <memory>

using namespace malloy::server;

routing_context::routing_context(config cfg) :
    m_cfg{std::move(cfg)},
    m_router{m_cfg.logger != nullptr ? m_cfg.logger->clone("router") : nullptr, m_cfg.agent_string}
{
    m_cfg.validate();

    // If no connection logger is provided, use a logger without sinks.
    // Note: Don't use spdlog::null_logger_mt(): It registers the logger globally, which throws if the name is taken
    //       already (eg. by another routing context).
    if (!m_cfg.connection_logger)
        m_cfg.connection_logger = std::make_shared<spdlog::logger>("connection", std::make_shared<spdlog::sinks::null_sink_mt>());
}

#if MALLOY_FEATURE_TLS
    bool
    routing_context::init_tls(
        const std::filesystem::path& cert_path,
        const std::filesystem::path& key_path
    )
    {
        // Sanity check cert_path
        if (!std::filesystem::is_regular_file(cert_path)) {
            m_cfg.logger->critical("could not create TLS context: invalid certificate file path: {}", cert_path.string());
            return false;
        }

        // Sanity check key_path
        if (!std::filesystem::is_regular_file(key_path)) {
            m_cfg.logger->critical("could not create TLS context: invalid key file path: {}", key_path.string());
            return false;
        }

        // Create the context
        // Note: Loading the certificate or the key throws if they are not valid.
        try {
            m_tls_ctx = tls::manager::make_context(cert_path, key_path);
        }
        catch (const std::exception& e) {
            m_cfg.logger->critical("could not create TLS context: {}", e.what());
            return false;
        }

        return m_tls_ctx != nullptr;
    }

    bool
    routing_context::init_tls(const std::string& cert, const std::string& key)
    {
        // Note: Loading the certificate or the key throws if they are not valid.
        try {
            m_tls_ctx = tls::manager::make_context(cert, key);
        }
        catch (const std::exception& e) {
            m_cfg.logger->critical("could not create TLS context: {}", e.what());
            return false;
        }

        return m_tls_ctx != nullptr;
    }
#endif
