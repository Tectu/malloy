#pragma once

#include "types.hpp"
#include "../response.hpp"
#include "../request.hpp"

#include <chrono>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

namespace malloy::http::sessions
{
    struct storage;
    struct session;

    class manager
    {
    public:
        /**
         * Name of the session cookie
         */
        constexpr static const char* cookie_name = "sessionId";

        /**
         * Whether clients may only send the session cookie over encrypted connections (`Secure` attribute).
         *
         * @note Only turn this off for an application which is served over plain HTTP. Clients would not send the cookie
         *       back otherwise and every request would start a new session.
         * @note Set this before the manager gets used.
         */
        bool cookie_secure = true;

        /**
         * Constructor.
         *
         * This will throw `std::invalid_argument` if no valid storage is provided.
         *
         * @note By default sessions never expire and there is no limit to their number. Set both if sessions get started
         *       by requests of clients which are not authenticated yet: Every such request without session cookie
         *       creates a session.
         *
         * @details If a maximum lifetime is set, sessions which have not been accessed for longer than that are destroyed automatically
         *          (lazily from within get() and start(), at most once per second).
         *          If a maximum number of sessions is set and start() needs to create a new session while that number is reached, the least
         *          recently accessed sessions are destroyed (10% of the maximum at once).
         *
         * @param storage The session storage to use.
         * @param max_lifetime The maximum lifetime of a session. Zero disables the automatic expiry.
         * @param max_sessions The maximum number of sessions. Zero means unlimited.
         */
        explicit
        manager(std::shared_ptr<storage> storage, std::chrono::seconds max_lifetime = std::chrono::seconds::zero(), std::size_t max_sessions = 0);

        /**
         * Copy constructor.
         *
         * @param other
         */
        manager(const manager& other) = delete;

        /**
         * Move constructor.
         *
         * @param other
         */
        manager(manager&& other) noexcept = delete;

        /**
         * Destructor.
         */
        virtual
        ~manager() = default;

        /**
         * Copy assignment operator.
         *
         * @param rhs
         * @return
         */
        manager&
        operator=(const manager& rhs) = delete;

        /**
         * Move assignment operator.
         *
         * @param rhs
         * @return
         */
        manager&
        operator=(manager&& rhs) noexcept = delete;

        /**
         * Get an existing session (if any).
         *
         * @param hdr The HTTP request header.
         * @return The session (if any).
         *
         * @sa start()
         */
        [[nodiscard]]
        std::shared_ptr<session>
        get(const request_header<>& hdr);

        /**
         * Get an existing session (if any).
         *
         * @param req The HTTP request.
         * @return The session (if any).
         *
         * @sa start()
         */
        [[nodiscard]]
        std::shared_ptr<session>
        get(const request<>& req)
        {
            return get(req.base());
        }

        /**
         * Get an existing session (if any).
         *
         * @param id The session ID.
         * @return The session (if any).
         *
         * @sa start()
         */
        [[nodiscard]]
        std::shared_ptr<session>
        get(const id_type& id);

        /**
         * Get an existing session (if any) or create a new one.
         *
         * @param req The request.
         * @param resp The response.
         * @return The session.
         *
         * @sa get()
         * @sa delete()
         */
        [[nodiscard]]
        std::shared_ptr<session>
        start(const request<>& req, response<>& resp);

        /**
         * Moves the session to a new session ID.
         *
         * @details This should be called whenever the privilege level of a session changes (eg. after a successful login) to prevent session
         *          fixation. The session data is kept, the old session ID is no longer valid afterwards. If there is no valid session, a new
         *          one is created (just like start()).
         *
         * @note The request still contains the old session ID. Use the returned session for the remainder of this request instead of calling
         *       get() or start() again.
         *
         * @param req The request.
         * @param resp The response.
         * @return The session.
         *
         * @sa start()
         */
        [[nodiscard]]
        std::shared_ptr<session>
        regenerate(const request<>& req, response<>& resp);

        /**
         * Destroys an existing session.
         *
         * @param req The request.
         * @param resp The response.
         *
         * @sa start()
         */
        void
        destroy(const request<>& req, response<>& resp);

        /**
         * Destroys any sessions older than the specified max lifetime.
         *
         * @param max_lifetime The maximum lifetime of a session.
         * @return The number of sessions that were expired/destroyed.
         */
        std::size_t
        destroy_expired(const std::chrono::seconds& max_lifetime);

        /**
         * Checks whether the session is valid.
         *
         * @param req The request.
         * @return Whether the session is valid.
         */
        [[nodiscard]]
        bool
        is_valid(const request<>& req)
        {
            return is_valid(req.base());
        }

        /**
         * Checks whether the session is valid.
         *
         * @param hdr The request header.
         * @return Whether the session is valid.
         */
        [[nodiscard]]
        bool
        is_valid(const malloy::http::request_header<>& hdr);

        /**
         * Checks whether the session is valid.
         *
         * @param id The session id.
         * @return Whether the session is valid.
         */
        [[nodiscard]]
        bool
        is_valid(const id_type& id);

    private:
        std::shared_ptr<storage> m_storage;
        std::mutex m_lock; // protects sessions
        std::chrono::seconds m_max_lifetime;
        std::size_t m_max_sessions;
        std::chrono::steady_clock::time_point m_last_expiry;

        /**
         * Destroys expired sessions (if a maximum lifetime is set).
         *
         * @note The caller must hold the lock.
         */
        void
        expire();

        /**
         * Gets the session ID from a request (if any).
         *
         * @param req The request header.
         * @return The session ID (if any).
         */
        [[nodiscard]]
        std::optional<id_type>
        get_id(const request_header<>& hdr) const;

        /**
         * Generates a new, unique session ID
         */
        [[nodiscard]]
        static
        id_type
        generate_id();
    };

}
