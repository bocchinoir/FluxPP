#ifndef FLUXPP_H
#define FLUXPP_H

#include <string>
#include <vector>
#include <functional>
#include <memory>
#include "fluxpp_events.h"

#ifdef _WIN32
#ifdef FLUXPP_EXPORTS
#define FLUXPP_API __declspec(dllexport)
#else
#define FLUXPP_API __declspec(dllimport)
#endif
#else
#define FLUXPP_API
#endif

namespace fluxpp {

    using MessageCallback = std::function<void(const Message&)>;
    using ReadyCallback = std::function<void(const ReadyEvent&)>;

    class FLUXPP_API FluxppClient {
    public:
        explicit FluxppClient(const std::string& bot_token);
        ~FluxppClient();

        // Prevent accidental shallow copies
        FluxppClient(const FluxppClient&) = delete;
        FluxppClient& operator=(const FluxppClient&) = delete;

        // Allow move operations
        FluxppClient(FluxppClient&&) noexcept;
        FluxppClient& operator=(FluxppClient&&) noexcept;

        // Lifecycle & Gateway
        void Run();
        void Disconnect();

        // Event Listeners
        void OnMessageCreate(MessageCallback cb);
        void OnReady(ReadyCallback cb);

        // REST API
        bool CreateMessage(const std::string& channel_id, const std::string& content);

        // Voice & Audio
        void JoinVoiceChannel(const std::string& guild_id, const std::string& channel_id);
        void LeaveVoiceChannel(const std::string& guild_id);
        bool IsVoiceConnected() const;
        bool PlayAudioFile(const std::string& file_path);
        void StopAudio();

    private:
        struct Impl;
        std::unique_ptr<Impl> impl_;

        // Internal helpers
        std::string HttpsRequest(const std::string& method, const std::string& target, const std::string& payload = "");
        bool PublishAudioTrack(const std::string& track_name);
        void SendPcmFrame(const std::vector<int16_t>& pcm_data, uint32_t sample_rate, uint32_t num_channels);
    };

} // namespace fluxpp

#endif // FLUXPP_H