#ifndef FLUXPP_EVENTS_H
#define FLUXPP_EVENTS_H

#include <string>

namespace fluxpp {

    struct Message {
        std::string id;
        std::string channel_id;
        std::string guild_id;
        std::string content;
        std::string author_id;
        std::string author_username;
    };

    struct ReadyEvent {
        std::string session_id;
        std::string bot_id;
        std::string bot_username;
    };

} // namespace fluxpp

#endif // FLUXPP_EVENTS_H