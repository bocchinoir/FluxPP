#include "fluxpp.h"
#include "audio_decoder.h"

#include <iostream>
#include <memory>
#include <thread>
#include <atomic>
#include <chrono>
#include <queue>
#include <mutex>
#include <optional>

#include <nlohmann/json.hpp>

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <boost/beast/http.hpp>

// Official LiveKit Headers
#include <livekit/livekit.h>
#include <livekit/room.h>
#include <livekit/room_delegate.h>
#include <livekit/local_participant.h>
#include <livekit/local_audio_track.h>
#include <livekit/audio_source.h>
#include <livekit/audio_frame.h>

namespace http = boost::beast::http;
namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

namespace fluxpp {

    class VoiceDelegate : public livekit::RoomDelegate {
    public:
        void onConnectionStateChanged(livekit::Room& /*room*/, const livekit::ConnectionStateChangedEvent& event) override {
            if (event.state == livekit::ConnectionState::Connected) {
                std::cout << "[FluxPP Voice] WebRTC Connection ESTABLISHED!\n";
            }
            else if (event.state == livekit::ConnectionState::Disconnected) {
                std::cout << "[FluxPP Voice] WebRTC Disconnected.\n";
            }
        }
    };

    struct FluxppClient::Impl {
        std::string token;
        std::string gateway_host = "gateway.fluxer.app";

        // Asynchronous Gateway Sockets
        asio::io_context ioc;
        asio::ssl::context ssl_ctx{ asio::ssl::context::tlsv12_client };
        std::unique_ptr<websocket::stream<asio::ssl::stream<tcp::socket>>> ws;

        beast::flat_buffer read_buf;
        std::queue<std::string> write_queue;
        bool is_writing = false;

        // Lifecycle & Reconnect Management
        std::atomic<bool> should_terminate{ false };
        std::atomic<int> last_sequence{ -1 };
        std::string session_id;

        // Step 3: Heartbeat ACK & Sequence Tracking
        std::unique_ptr<asio::steady_timer> heartbeat_timer;
        int heartbeat_interval_ms = 41250;
        std::atomic<bool> heartbeat_acked{ true };

        // LiveKit Objects & Dedicated Join Thread
        std::unique_ptr<VoiceDelegate> delegate;
        std::shared_ptr<livekit::Room> room;
        std::shared_ptr<livekit::AudioSource> audio_source;
        std::shared_ptr<livekit::LocalAudioTrack> audio_track;
        std::thread voice_connect_thread;

        // Audio & State Flags
        std::thread audio_thread;
        std::atomic<bool> is_audio_published{ false };
        std::atomic<bool> is_playing{ false };

        // Thread-Safe Event Listeners
        std::mutex callback_mutex;
        std::vector<MessageCallback> message_callbacks;
        std::vector<ReadyCallback> ready_callbacks;

        explicit Impl(std::string t) : token(std::move(t)) {
            livekit::initialize();
            delegate = std::make_unique<VoiceDelegate>();
            room = std::make_shared<livekit::Room>();
            room->setDelegate(delegate.get());
        }

        ~Impl() {
            should_terminate = true;
            StopAudioPlayback();
            StopVoiceConnectThread();

            if (heartbeat_timer) {
                heartbeat_timer->cancel();
            }

            ioc.stop();

            if (room) {
                room->disconnect();
            }

            // Ensures LiveKit cleans up native resources on destruction
            livekit::shutdown();
        }

        void StopAudioPlayback() {
            is_playing = false;
            if (audio_thread.joinable()) {
                audio_thread.join();
            }
        }

        void StopVoiceConnectThread() {
            if (voice_connect_thread.joinable()) {
                voice_connect_thread.join();
            }
        }

        void StartHeartbeat(int interval_ms) {
            heartbeat_interval_ms = interval_ms;
            heartbeat_acked = true;
            heartbeat_timer = std::make_unique<asio::steady_timer>(ioc);
            ScheduleHeartbeat();
        }

        void ScheduleHeartbeat() {
            if (!heartbeat_timer || should_terminate) return;

            heartbeat_timer->expires_after(std::chrono::milliseconds(heartbeat_interval_ms));
            heartbeat_timer->async_wait([this](beast::error_code ec) {
                if (ec || should_terminate) return;

                // Step 3: Zombie Connection Check
                if (!heartbeat_acked.load()) {
                    std::cerr << "[FluxPP Gateway] Heartbeat ACK missed! Connection is dead. Reconnecting...\n";
                    if (ws && ws->is_open()) {
                        beast::error_code close_ec;
                        ws->next_layer().next_layer().close(close_ec);
                    }
                    return;
                }

                // Heartbeat expects latest sequence 's'
                heartbeat_acked = false;
                nlohmann::json heartbeat = { {"op", 1} };
                if (last_sequence.load() >= 0) {
                    heartbeat["d"] = last_sequence.load();
                }
                else {
                    heartbeat["d"] = nullptr;
                }

                PostGatewayMessage(heartbeat.dump());
                ScheduleHeartbeat();
                });
        }

        void PostGatewayMessage(const std::string& msg) {
            asio::post(ioc, [this, msg]() {
                write_queue.push(msg);
                if (!is_writing) {
                    DoWrite();
                }
                });
        }

        void DoWrite() {
            if (write_queue.empty()) {
                is_writing = false;
                return;
            }
            is_writing = true;

            ws->text(true);
            ws->async_write(
                asio::buffer(write_queue.front()),
                [this](beast::error_code ec, std::size_t) {
                    if (ec) {
                        if (!should_terminate) {
                            std::cerr << "[FluxPP Gateway] Write error: " << ec.message() << "\n";
                        }
                        return;
                    }
                    write_queue.pop();
                    DoWrite();
                }
            );
        }

        void DoRead() {
            ws->async_read(
                read_buf,
                [this](beast::error_code ec, std::size_t) {
                    if (ec) {
                        if (!should_terminate && ec != websocket::error::closed) {
                            std::cerr << "[FluxPP Gateway] Read error: " << ec.message() << "\n";
                        }
                        return;
                    }

                    std::string message = beast::buffers_to_string(read_buf.data());
                    read_buf.consume(read_buf.size());

                    OnGatewayMessage(message);
                    DoRead();
                }
            );
        }

        void OnGatewayMessage(const std::string& message_str) {
            try {
                auto json_event = nlohmann::json::parse(message_str);

                // Track Sequence Number 's'
                if (json_event.contains("s") && !json_event["s"].is_null()) {
                    last_sequence = json_event["s"].get<int>();
                }

                // Handle Gateway Opcodes
                if (json_event.contains("op")) {
                    int op = json_event["op"].get<int>();

                    // OP 11: Heartbeat ACK
                    if (op == 11) {
                        heartbeat_acked = true;
                        return;
                    }

                    // OP 1: Heartbeat Requested by Server
                    if (op == 1) {
                        nlohmann::json hb = { {"op", 1}, {"d", (last_sequence.load() >= 0 ? nlohmann::json(last_sequence.load()) : nlohmann::json(nullptr))} };
                        PostGatewayMessage(hb.dump());
                        return;
                    }

                    // OP 9: Invalid Session
                    if (op == 9) {
                        std::cerr << "[FluxPP Gateway] Invalid Session (OP 9). Re-identifying...\n";
                        return;
                    }
                }

                if (!json_event.contains("t") || json_event["t"].is_null()) {
                    return;
                }

                std::string event_type = json_event["t"].get<std::string>();
                auto& d = json_event["d"];

                // 1. Dispatch READY Event (Thread-Safe)
                if (event_type == "READY") {
                    ReadyEvent event;
                    if (d.contains("session_id")) {
                        event.session_id = d["session_id"].get<std::string>();
                        session_id = event.session_id;
                    }
                    if (d.contains("user")) {
                        event.bot_id = d["user"].value("id", "");
                        event.bot_username = d["user"].value("username", "");
                    }

                    std::lock_guard<std::mutex> lock(callback_mutex);
                    for (const auto& cb : ready_callbacks) {
                        cb(event);
                    }
                }
                // 2. Dispatch MESSAGE_CREATE Event (Thread-Safe)
                else if (event_type == "MESSAGE_CREATE") {
                    Message msg;
                    msg.id = d.value("id", "");
                    msg.channel_id = d.value("channel_id", "");
                    msg.guild_id = d.value("guild_id", "");
                    msg.content = d.value("content", "");

                    if (d.contains("author")) {
                        msg.author_id = d["author"].value("id", "");
                        msg.author_username = d["author"].value("username", "");
                    }

                    std::lock_guard<std::mutex> lock(callback_mutex);
                    for (const auto& cb : message_callbacks) {
                        cb(msg);
                    }
                }
                // 3. Internal Voice Server Handlingelse if (event_type == "VOICE_SERVER_UPDATE") {
                std::cout << "[FluxPP Voice] Processing VOICE_SERVER_UPDATE...\n";

                if (!d.contains("endpoint") || d["endpoint"].is_null() ||
                    !d.contains("token") || d["token"].is_null()) {
                    std::cerr << "[FluxPP Voice] Missing endpoint or token in payload.\n";
                    return;
                }

                std::string raw_endpoint = d["endpoint"].get<std::string>();
                std::string voice_token = d["token"].get<std::string>();

                std::string url = raw_endpoint;
                if (url.find("ws://") != 0 && url.find("wss://") != 0) {
                    url = "wss://" + url;
                }

                livekit::RoomOptions options;
                options.auto_subscribe = true;
                options.single_peer_connection = false;

                StopVoiceConnectThread();
                voice_connect_thread = std::thread([this, url, voice_token, options]() {
                    try {
                        // If already connected to a session, disconnect cleanly first
                        if (room && room->connectionState() == livekit::ConnectionState::Connected) {
                            std::cout << "[FluxPP Voice] Disconnecting previous voice session before reconnecting...\n";
                            room->disconnect();
                            std::this_thread::sleep_for(std::chrono::milliseconds(200));
                        }

                        std::cout << "[FluxPP Voice] Connecting LiveKit Room to SFU...\n";
                        room->connect(url, voice_token, options);

                        int timeout = 50; // 5 seconds
                        while (room->connectionState() != livekit::ConnectionState::Connected && timeout > 0 && !should_terminate) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(100));
                            timeout--;
                        }

                        if (room->connectionState() == livekit::ConnectionState::Connected) {
                            std::cout << "[FluxPP Voice] LiveKit Room connected successfully!\n";
                        }
                        else if (!should_terminate) {
                            std::cerr << "[FluxPP Voice] ERROR: LiveKit Room connection timed out internally.\n";
                        }
                    }
                    catch (const std::exception& e) {
                        std::cerr << "[FluxPP Voice] LiveKit connect exception: " << e.what() << "\n";
                    }
                    });
            }
            catch (const std::exception& e) {
                std::cerr << "[FluxPP Gateway] Event parse exception: " << e.what() << "\n";
            }
        }
    };

    // Public Event Registration Implementations (Thread-Safe)
    void FluxppClient::OnMessageCreate(MessageCallback cb) {
        std::lock_guard<std::mutex> lock(impl_->callback_mutex);
        impl_->message_callbacks.push_back(std::move(cb));
    }

    void FluxppClient::OnReady(ReadyCallback cb) {
        std::lock_guard<std::mutex> lock(impl_->callback_mutex);
        impl_->ready_callbacks.push_back(std::move(cb));
    }

    FluxppClient::FluxppClient(const std::string& bot_token)
        : impl_(std::make_unique<Impl>(bot_token)) {
    }

    FluxppClient::~FluxppClient() = default;
    FluxppClient::FluxppClient(FluxppClient&&) noexcept = default;
    FluxppClient& FluxppClient::operator=(FluxppClient&&) noexcept = default;

    // Step 3: Resilient Run Loop with Automated Reconnect & Backoff
    void FluxppClient::Run() {
        int reconnect_attempts = 0;

        while (!impl_->should_terminate) {
            try {
                std::cout << "[FluxPP Gateway] Connecting to " << impl_->gateway_host << "...\n";

                impl_->ioc.restart();

                tcp::resolver resolver(impl_->ioc);
                auto const results = resolver.resolve(impl_->gateway_host, "443");

                impl_->ws = std::make_unique<websocket::stream<asio::ssl::stream<tcp::socket>>>(impl_->ioc, impl_->ssl_ctx);
                asio::connect(beast::get_lowest_layer(*impl_->ws), results);

                SSL_set_tlsext_host_name(impl_->ws->next_layer().native_handle(), impl_->gateway_host.c_str());
                impl_->ws->next_layer().handshake(asio::ssl::stream_base::client);

                impl_->ws->handshake(impl_->gateway_host, "/?v=1&encoding=json");
                std::cout << "[FluxPP Gateway] Connected and encrypted.\n";

                // Reset reconnect counter upon successful handshake
                reconnect_attempts = 0;

                // Read Hello / Initial Payload
                beast::flat_buffer buffer;
                impl_->ws->read(buffer);
                std::string hello_str = beast::buffers_to_string(buffer.data());

                auto hello_json = nlohmann::json::parse(hello_str);
                if (hello_json.contains("d") && hello_json["d"].contains("heartbeat_interval")) {
                    int interval = hello_json["d"]["heartbeat_interval"].get<int>();
                    impl_->StartHeartbeat(interval);
                    std::cout << "[FluxPP Gateway] Automated heartbeat active (" << interval << "ms)\n";
                }
                else {
                    impl_->StartHeartbeat(40000);
                }

                // Send Identify (OP 2)
                nlohmann::json identify = {
                    {"op", 2},
                    {"d", {
                        {"token", impl_->token},
                        {"properties", {{"os", "windows"}, {"browser", "fluxpp"}, {"device", "fluxpp"}}}
                    }}
                };

                impl_->ws->text(true);
                impl_->ws->write(asio::buffer(identify.dump()));

                impl_->DoRead();

                // Block thread inside event loop
                impl_->ioc.run();
            }
            catch (const std::exception& e) {
                if (!impl_->should_terminate) {
                    std::cerr << "[FluxPP Gateway] Connection error: " << e.what() << "\n";
                }
            }

            // Automated Exponential Backoff before Reconnecting
            if (!impl_->should_terminate) {
                reconnect_attempts++;
                int delay_sec = std::min(reconnect_attempts * 3, 30);
                std::cout << "[FluxPP Gateway] Reconnecting in " << delay_sec << " seconds (Attempt " << reconnect_attempts << ")...\n";
                std::this_thread::sleep_for(std::chrono::seconds(delay_sec));
            }
        }
    }

    std::string FluxppClient::HttpsRequest(const std::string& method, const std::string& target, const std::string& payload) {
        try {
            std::string host = "api.fluxer.app";
            std::string port = "443";

            asio::io_context ioc;
            asio::ssl::context ctx{ asio::ssl::context::tlsv12_client };
            ctx.set_default_verify_paths();

            tcp::resolver resolver(ioc);
            auto const results = resolver.resolve(host, port);

            asio::ssl::stream<tcp::socket> stream(ioc, ctx);
            asio::connect(stream.next_layer(), results);

            SSL_set_tlsext_host_name(stream.native_handle(), host.c_str());
            stream.handshake(asio::ssl::stream_base::client);

            http::verb http_method = (method == "POST") ? http::verb::post :
                (method == "GET") ? http::verb::get :
                http::verb::patch;

            http::request<http::string_body> req{ http_method, target, 11 };
            req.set(http::field::host, host);
            req.set(http::field::user_agent, "FluxPP (1.0)");
            req.set(http::field::authorization, "Bot " + impl_->token);

            if (!payload.empty()) {
                req.set(http::field::content_type, "application/json");
                req.body() = payload;
                req.prepare_payload();
            }

            http::write(stream, req);

            beast::flat_buffer buffer;
            http::response<http::string_body> res;
            http::read(stream, buffer, res);

            beast::error_code ec;
            stream.shutdown(ec);

            return res.body();
        }
        catch (const std::exception& e) {
            std::cerr << "[FluxPP REST] Request failed: " << e.what() << "\n";
            return "";
        }
    }

    bool FluxppClient::CreateMessage(const std::string& channel_id, const std::string& content) {
        nlohmann::json payload = {
            {"content", content}
        };

        std::string target = "/api/channels/" + channel_id + "/messages";
        std::string response = HttpsRequest("POST", target, payload.dump());

        if (response.empty()) {
            return false;
        }

        try {
            auto json_res = nlohmann::json::parse(response);
            if (json_res.contains("id")) {
                return true;
            }
            else {
                if (json_res.value("code", "") == "NOT_FOUND") {
                    target = "/channels/" + channel_id + "/messages";
                    response = HttpsRequest("POST", target, payload.dump());
                    auto json_retry = nlohmann::json::parse(response);
                    return json_retry.contains("id");
                }
                std::cerr << "[FluxPP REST] CreateMessage failed: " << response << "\n";
                return false;
            }
        }
        catch (...) {
            return false;
        }
    }

    void FluxppClient::JoinVoiceChannel(const std::string& guild_id, const std::string& channel_id) {
        if (guild_id.empty() || channel_id.empty()) {
            std::cerr << "[FluxPP Gateway] Cannot join VC: empty Guild or Channel ID.\n";
            return;
        }

        nlohmann::json voice_state = {
            {"op", 4},
            {"d", {
                {"guild_id", guild_id},
                {"channel_id", channel_id},
                {"self_mute", false},
                {"self_deaf", false}
            }}
        };

        std::cout << "[FluxPP Gateway] Sent Voice State Update (OP 4) for Channel: " << channel_id << "\n";
        impl_->PostGatewayMessage(voice_state.dump());
    }

    bool FluxppClient::PublishAudioTrack(const std::string& track_name) {
        try {
            if (!impl_->room || impl_->room->connectionState() != livekit::ConnectionState::Connected) {
                std::cerr << "[FluxPP Voice] Cannot publish audio: LiveKit Room is not connected.\n";
                return false;
            }

            auto local_part = impl_->room->localParticipant().lock();
            if (!local_part) {
                std::cerr << "[FluxPP Voice] Cannot publish audio: LocalParticipant handle unavailable.\n";
                return false;
            }

            std::cout << "[FluxPP Voice] Creating AudioSource (48kHz Mono)...\n";
            impl_->audio_source = std::make_shared<livekit::AudioSource>(48000, 1);

            std::cout << "[FluxPP Voice] Creating LocalAudioTrack (" << track_name << ")...\n";
            impl_->audio_track = livekit::LocalAudioTrack::createLocalAudioTrack(track_name, impl_->audio_source);

            livekit::TrackPublishOptions publish_options{};
            publish_options.source = livekit::TrackSource::SOURCE_MICROPHONE;

            std::cout << "[FluxPP Voice] Publishing track to LiveKit SFU...\n";
            local_part->publishTrack(impl_->audio_track, publish_options);

            impl_->is_audio_published = true;
            std::cout << "[FluxPP Voice] Audio track successfully published to SFU!\n";
            return true;
        }
        catch (const std::exception& e) {
            std::cerr << "[FluxPP Voice] Exception inside PublishAudioTrack: " << e.what() << "\n";
            impl_->is_audio_published = false;
            return false;
        }
    }

    void FluxppClient::SendPcmFrame(const std::vector<int16_t>& pcm_data, uint32_t sample_rate, uint32_t num_channels) {
        if (!impl_->is_audio_published || !impl_->audio_source || pcm_data.empty()) return;

        try {
            uint32_t samples_per_channel = static_cast<uint32_t>(pcm_data.size() / num_channels);

            livekit::AudioFrame frame(
                pcm_data,
                sample_rate,
                num_channels,
                samples_per_channel
            );

            impl_->audio_source->captureFrame(frame);
        }
        catch (const std::exception& e) {
            std::cerr << "[FluxPP Voice] Exception in SendPcmFrame: " << e.what() << "\n";
        }
    }

    bool FluxppClient::PlayAudioFile(const std::string& file_path) {
        if (!impl_->is_audio_published) {
            if (!PublishAudioTrack("bot_microphone")) {
                std::cerr << "[FluxPP Audio] Aborting playback: Audio track publication failed.\n";
                return false;
            }
        }

        impl_->StopAudioPlayback();
        impl_->is_playing = true;

        impl_->audio_thread = std::thread([this, file_path]() {
            try {
                AudioDecoder decoder;
                if (!decoder.OpenFile(file_path)) {
                    std::cerr << "[FluxPP Audio] Could not open file for decoding: " << file_path << "\n";
                    impl_->is_playing = false;
                    return;
                }

                std::cout << "[FluxPP Audio] Streaming PCM audio from: " << file_path << "\n";

                // Fixed 10ms frame pacing for 48kHz mono
                const auto frame_duration = std::chrono::milliseconds(10);
                auto next_frame_time = std::chrono::steady_clock::now();

                while (impl_->is_playing) {
                    std::vector<int16_t> pcm_frame = decoder.ReadNextPcmFrame();
                    if (pcm_frame.empty()) {
                        std::cout << "[FluxPP Audio] Playback finished.\n";
                        break;
                    }

                    // Guard against pushing frames into a tearing-down session
                    if (!impl_->is_playing || !IsVoiceConnected()) {
                        break;
                    }

                    SendPcmFrame(pcm_frame, 48000, 1);

                    next_frame_time += frame_duration;
                    std::this_thread::sleep_until(next_frame_time);
                }
            }
            catch (const std::exception& e) {
                std::cerr << "[FluxPP Audio] Playback thread exception: " << e.what() << "\n";
            }
            impl_->is_playing = false;
            });

        return true;
    }

    void FluxppClient::StopAudio() {
        impl_->StopAudioPlayback();
    }

    bool FluxppClient::IsVoiceConnected() const {
        return impl_ && impl_->room && impl_->room->connectionState() == livekit::ConnectionState::Connected;
    }

    void FluxppClient::LeaveVoiceChannel(const std::string& guild_id) {
        nlohmann::json leave_payload = {
            {"op", 4},
            {"d", {
                {"guild_id", guild_id},
                {"channel_id", nullptr},
                {"self_mute", false},
                {"self_deaf", false}
            }}
        };

        impl_->PostGatewayMessage(leave_payload.dump());
        impl_->StopAudioPlayback();
        impl_->StopVoiceConnectThread();

        if (impl_->room && impl_->room->connectionState() == livekit::ConnectionState::Connected) {
            impl_->room->disconnect();
        }

        impl_->is_audio_published = false;
        std::cout << "[FluxPP Voice] Successfully disconnected from voice channel.\n";
    }

    void FluxppClient::Disconnect() {
        std::cout << "[FluxPP] Shutting down client...\n";

        impl_->should_terminate = true;
        impl_->StopAudioPlayback();
        impl_->StopVoiceConnectThread();

        if (impl_->heartbeat_timer) {
            impl_->heartbeat_timer->cancel();
        }

        if (impl_->room && impl_->room->connectionState() == livekit::ConnectionState::Connected) {
            impl_->room->disconnect();
        }

        asio::post(impl_->ioc, [this]() {
            if (impl_->ws && impl_->ws->is_open()) {
                beast::error_code ec;
                impl_->ws->close(websocket::close_code::normal, ec);
            }
            impl_->ioc.stop();
            });
    }

} // namespace fluxpp