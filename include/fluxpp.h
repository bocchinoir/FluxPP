#ifndef FLUXPP_H
#define FLUXPP_H

#include <string>
#include <vector>
#include <cstdint>
#include <functional>

#ifdef FLUXPP_EXPORTS
#define FLUXPP_API __declspec(dllexport)
#else
#define FLUXPP_API __declspec(dllimport)
#endif

#include "fluxpp_events.h"

namespace fluxpp {

    class FLUXPP_API FluxppClient {
    public:
        using MessageCallback = std::function<void(const Message&)>;
        using ReadyCallback = std::function<void(const ReadyEvent&)>;

        explicit FluxppClient(const std::string& bot_token);
        ~FluxppClient();

        void Run();
        void Disconnect();

        void JoinVoiceChannel(const std::string& guild_id, const std::string& channel_id);
        void LeaveVoiceChannel(const std::string& guild_id);

        // Event Registration Methods
        void OnMessageCreate(MessageCallback cb);
        void OnReady(ReadyCallback cb);

        bool IsVoiceConnected() const;

        // Single declaration with default argument
        bool PublishAudioTrack(const std::string& track_name = "bot_audio");

        void SendPcmFrame(const std::vector<int16_t>& pcm_data, uint32_t sample_rate = 48000, uint32_t num_channels = 1);
        bool PlayAudioFile(const std::string& file_path);
        void StopAudio();

        // Generic REST Executor
        std::string HttpsRequest(const std::string& method, const std::string& target, const std::string& payload = "");

        // Specific API Helpers
        bool CreateMessage(const std::string& channel_id, const std::string& content);

    private:
        struct Impl;
        Impl* impl_;
    };

} // namespace fluxpp

#endif // FLUXPP_H