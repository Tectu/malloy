#pragma once

#include <chrono>
#include <cstdint>
#include <string>

namespace malloy::server::http
{

    /**
     * HTTP connection configuration.
     */
    struct connection_config
    {
        std::uint64_t request_body_limit = 10'000'000;      ///< The maximum allowed body request size in bytes.
        std::string agent_string;                           ///< Agent string to use, set by the controller
        bool allow_plain = false;                           ///< Whether to accept plain (non-TLS) connections if TLS is enabled
        std::chrono::seconds timeout{ 30 };                 ///< How long to wait for the client to send or receive something.
    };

}
