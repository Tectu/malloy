#pragma once

#include "storage.hpp"
#include "session.hpp"

#include <algorithm>
#include <chrono>
#include <unordered_map>
#include <utility>
#include <vector>

namespace malloy::http::sessions
{

    struct session;

    /**
     * A simple in-memory storage manager.
     */
    class storage_memory :
        public storage
    {
    private:
        /**
         * A session with implemented storage interface.
         */
        struct record :
            session_chrono<std::chrono::steady_clock>
        {

            explicit
            record(id_type&& id) :
                session_chrono(std::move(id))
            {
            }

            void
            change_id(id_type id)
            {
                set_id(std::move(id));
            }

            bool
            storage_set(const key_type& key, value_type value) override
            {
                try {
                    m_data.insert_or_assign(key, value);
                }
                catch (...)
                {
                    return false;
                }

                return true;
            }

            [[nodiscard]]
            std::optional<key_type>
            storage_get(const key_type& key) const override
            {
                const auto& it = m_data.find(key);
                if (it != std::cend(m_data))
                    return it->second;
                return std::nullopt;
            }

            [[nodiscard]]
            bool
            storage_remove(const key_type& key) override
            {
                return m_data.erase(key) > 0;
            }

        private:
            std::unordered_map<std::string, std::string> m_data;
        };

    public:
        [[nodiscard]]
        std::shared_ptr<session>
        create(id_type id) override
        {
            auto ses = std::make_shared<record>(
                std::move(id)
            );

            m_sessions.try_emplace(ses->id(), ses);

            return ses;
        }

        [[nodiscard]]
        std::shared_ptr<session>
        get(const id_type& id) override
        {
            if (!m_sessions.contains(id))
                return { };

            return m_sessions.at(id);
        }

        void destroy(id_type id) override
        {
            m_sessions.erase(id);
        }

        std::size_t
        destroy_expired(const std::chrono::seconds& max_lifetime) override
        {
            return std::erase_if(m_sessions, [&max_lifetime](const auto& item) {
                const auto& [id, rec] = item;
                return rec->access_time_older_than(max_lifetime);
            });
        }

        [[nodiscard]]
        std::size_t
        size() const override
        {
            return m_sessions.size();
        }

        std::size_t
        destroy_oldest(std::size_t count) override
        {
            count = std::min(count, m_sessions.size());
            if (count == 0)
                return 0;

            std::vector<std::pair<record::time_point_t, id_type>> sessions;
            sessions.reserve(m_sessions.size());
            for (const auto& [id, rec] : m_sessions)
                sessions.emplace_back(rec->access_time(), id);

            std::ranges::nth_element(sessions, std::next(std::begin(sessions), static_cast<std::ptrdiff_t>(count - 1)));
            for (std::size_t i = 0; i < count; ++i)
                m_sessions.erase(sessions[i].second);

            return count;
        }

        [[nodiscard]]
        std::shared_ptr<session>
        regenerate(const id_type& id, id_type new_id) override
        {
            if (m_sessions.contains(new_id))
                return { };

            auto node = m_sessions.extract(id);
            if (node.empty())
                return { };

            node.mapped()->change_id(new_id);
            node.key() = std::move(new_id);
            auto ses = node.mapped();
            m_sessions.insert(std::move(node));

            return ses;
        }

    private:
        std::unordered_map<id_type, std::shared_ptr<record>> m_sessions;
    };
}
