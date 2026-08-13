#include "fluxer.h"
#include "audio_decoder.h"

#include <iostream>
#include <memory>
#include <thread>
#include <atomic>
#include <chrono>
#include <queue>
#include <mutex>

#include <nlohmann/json.hpp>

#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast/core.hpp>
#include <boost/beast/websocket.hpp>
#include <boost/beast/websocket/ssl.hpp>

// Official LiveKit Headers
#include <livekit/livekit.h>
#include <livekit/room.h>
#include <livekit/room_delegate.h>
#include <livekit/local_participant.h>
#include <livekit/local_audio_track.h>
#include <livekit/audio_source.h>
#include <livekit/audio_frame.h>

#include <boost/beast/http.hpp>
namespace http = boost::beast::http;

namespace asio = boost::asio;
namespace beast = boost::beast;
namespace websocket = beast::websocket;
using tcp = asio::ip::tcp;

namespace fluxer {

    class VoiceDelegate : public livekit::RoomDelegate {
    public:
        void onConnectionStateChanged(livekit::Room& room, const livekit::ConnectionStateChangedEvent& event) override {
            if (event.state == livekit::ConnectionState::Connected) {
                std::cout << "[Fluxer Voice] WebRTC Connection ESTABLISHED!\n";
            }
            else if (event.state == livekit::ConnectionState::Disconnected) {
                std::cout << "[Fluxer Voice] WebRTC Disconnected.\n";
            }
        }
    };

    struct FluxerClient::Impl {
        std::string token;
        std::string gateway_host = "gateway.fluxer.app";

        // Asynchronous Gateway Sockets
        asio::io_context ioc;
        asio::ssl::context ssl_ctx{ asio::ssl::context::tlsv12_client };
        std::unique_ptr<websocket::stream<asio::ssl::stream<tcp::socket>>> ws;

        beast::flat_buffer read_buf;
        std::queue<std::string> write_queue;
        bool is_writing = false;
        std::thread io_thread;

        // Heartbeat Timer
        std::unique_ptr<asio::steady_timer> heartbeat_timer;
        int heartbeat_interval_ms = 41250;

        // LiveKit Objects
        std::unique_ptr<VoiceDelegate> delegate;
        std::shared_ptr<livekit::Room> room;
        std::shared_ptr<livekit::AudioSource> audio_source;
        std::shared_ptr<livekit::LocalAudioTrack> audio_track;

        // Audio & State Flags
        bool is_audio_published = false;
        std::thread audio_thread;
        std::atomic<bool> is_playing{ false };

        explicit Impl(std::string t) : token(std::move(t)) {
            livekit::initialize();
            delegate = std::make_unique<VoiceDelegate>();
            room = std::make_shared<livekit::Room>();
            room->setDelegate(delegate.get());
        }

        ~Impl() {
            StopAudioPlayback();

            if (heartbeat_timer) {
                heartbeat_timer->cancel();
            }

            ioc.stop();
            if (io_thread.joinable()) {
                io_thread.join();
            }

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

        void StartHeartbeat(int interval_ms) {
            heartbeat_interval_ms = interval_ms;
            heartbeat_timer = std::make_unique<asio::steady_timer>(ioc);
            ScheduleHeartbeat();
        }

        void ScheduleHeartbeat() {
            if (!heartbeat_timer) return;

            heartbeat_timer->expires_after(std::chrono::milliseconds(heartbeat_interval_ms));
            heartbeat_timer->async_wait([this](beast::error_code ec) {
                if (!ec) {
                    nlohmann::json heartbeat = { {"op", 1}, {"d", nullptr} };
                    PostGatewayMessage(heartbeat.dump());
                    ScheduleHeartbeat();
                }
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
                        std::cerr << "[Fluxer Gateway] Write error: " << ec.message() << "\n";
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
                        if (ec != websocket::error::closed) {
                            std::cerr << "[Fluxer Gateway] Read error: " << ec.message() << "\n";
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

        std::vector<MessageCallback> message_callbacks;
        std::vector<ReadyCallback> ready_callbacks;

        void OnGatewayMessage(const std::string& message_str) {
            try {
                auto json_event = nlohmann::json::parse(message_str);

                if (!json_event.contains("t") || json_event["t"].is_null()) {
                    return;
                }

                std::string event_type = json_event["t"].get<std::string>();

                // This line is crucial for debugging:
                std::cout << "[Fluxer Gateway] Event Received: " << event_type << "\n";

                auto& d = json_event["d"];

                // ... (READY, MESSAGE_CREATE, and VOICE_SERVER_UPDATE blocks follow)

                if (event_type == "MESSAGE_CREATE") {
                    std::cout << "[Raw Message JSON] " << d.dump(4) << "\n";
                }

                // 1. Dispatch READY Event
                if (event_type == "READY") {
                    ReadyEvent event;
                    if (d.contains("session_id")) event.session_id = d["session_id"].get<std::string>();
                    if (d.contains("user")) {
                        event.bot_id = d["user"].value("id", "");
                        event.bot_username = d["user"].value("username", "");
                    }

                    for (const auto& cb : ready_callbacks) {
                        cb(event);
                    }
                }
                // 2. Dispatch MESSAGE_CREATE Event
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

                    for (const auto& cb : message_callbacks) {
                        cb(msg);
                    }
                }
                // 3. Internal Voice Server Handling
                else if (event_type == "VOICE_SERVER_UPDATE") {
                    std::cout << "[Fluxer Voice] Processing VOICE_SERVER_UPDATE...\n";

                    if (!d.contains("endpoint") || d["endpoint"].is_null() ||
                        !d.contains("token") || d["token"].is_null()) {
                        std::cerr << "[Fluxer Voice] Missing endpoint or token in payload.\n";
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

                    // Run connection asynchronously using the persistent 'room' object
                    std::thread([this, url, voice_token, options]() {
                        try {
                            std::cout << "[Fluxer Voice] Connecting LiveKit Room to SFU...\n";
                            room->connect(url, voice_token, options);

                            // Poll to verify internal state transition
                            int timeout = 50; // 5 seconds
                            while (room->connectionState() != livekit::ConnectionState::Connected && timeout > 0) {
                                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                                timeout--;
                            }

                            if (room->connectionState() == livekit::ConnectionState::Connected) {
                                std::cout << "[Fluxer Voice] LiveKit Room connected successfully!\n";
                            }
                            else {
                                std::cerr << "[Fluxer Voice] ERROR: LiveKit Room connection timed out internally.\n";
                            }
                        }
                        catch (const std::exception& e) {
                            std::cerr << "[Fluxer Voice] LiveKit connect exception: " << e.what() << "\n";
                        }
                        }).detach();
                }
            }
            catch (const std::exception& e) {
                std::cerr << "[Fluxer Gateway] Event parse exception: " << e.what() << "\n";
            }
        }
    };

    // Public Event Registration Implementations
    void FluxerClient::OnMessageCreate(MessageCallback cb) {
        impl_->message_callbacks.push_back(cb);
    }

    void FluxerClient::OnReady(ReadyCallback cb) {
        impl_->ready_callbacks.push_back(cb);
    }

    FluxerClient::FluxerClient(const std::string& bot_token) : impl_(new Impl(bot_token)) {}

    FluxerClient::~FluxerClient() {
        delete impl_;
    }

    void FluxerClient::Run() {
        std::cout << "[Fluxer Gateway] Connecting to " << impl_->gateway_host << "...\n";

        try {
            tcp::resolver resolver(impl_->ioc);
            auto const results = resolver.resolve(impl_->gateway_host, "443");

            impl_->ws = std::make_unique<websocket::stream<asio::ssl::stream<tcp::socket>>>(impl_->ioc, impl_->ssl_ctx);
            asio::connect(beast::get_lowest_layer(*impl_->ws), results);

            SSL_set_tlsext_host_name(impl_->ws->next_layer().native_handle(), impl_->gateway_host.c_str());
            impl_->ws->next_layer().handshake(asio::ssl::stream_base::client);

            impl_->ws->handshake(impl_->gateway_host, "/?v=1&encoding=json");
            std::cout << "[Fluxer Gateway] Connected and encrypted.\n";

            // Read Hello / initial payload
            beast::flat_buffer buffer;
            impl_->ws->read(buffer);
            std::string hello_str = beast::buffers_to_string(buffer.data());

            auto hello_json = nlohmann::json::parse(hello_str);
            if (hello_json.contains("d") && hello_json["d"].contains("heartbeat_interval")) {
                int interval = hello_json["d"]["heartbeat_interval"].get<int>();
                impl_->StartHeartbeat(interval);
                std::cout << "[Fluxer Gateway] Automated heartbeat active (" << interval << "ms)\n";
            }
            else {
                // Default 40s heartbeat fallback
                impl_->StartHeartbeat(40000);
            }

            // Send Identify (OP 2)
            nlohmann::json identify = {
                {"op", 2},
                {"d", {
                    {"token", impl_->token},
                    {"properties", {{"os", "windows"}, {"browser", "fluxer-cpp"}, {"device", "fluxer-cpp"}}}
                }}
            };

            impl_->ws->text(true);
            impl_->ws->write(asio::buffer(identify.dump()));

            impl_->DoRead();

            // Block the calling thread right here until bot.Disconnect() calls ioc.stop()
            impl_->ioc.run();
        }
        catch (const std::exception& e) {
            std::cerr << "[Fluxer Gateway] Connection failed: " << e.what() << "\n";
        }
    }

    std::string FluxerClient::HttpsRequest(const std::string& method, const std::string& target, const std::string& payload) {
        try {
            std::string host = "api.fluxer.app"; // Update if Swagger shows a different base URL
            std::string port = "443";

            // Setup a temporary I/O context and SSL stream for the REST request
            asio::io_context ioc;
            asio::ssl::context ctx{ asio::ssl::context::tlsv12_client };
            ctx.set_default_verify_paths();

            tcp::resolver resolver(ioc);
            auto const results = resolver.resolve(host, port);

            asio::ssl::stream<tcp::socket> stream(ioc, ctx);
            asio::connect(stream.next_layer(), results);

            SSL_set_tlsext_host_name(stream.native_handle(), host.c_str());
            stream.handshake(asio::ssl::stream_base::client);

            // Construct the HTTP request
            http::verb http_method = (method == "POST") ? http::verb::post :
                (method == "GET") ? http::verb::get :
                http::verb::patch;

            http::request<http::string_body> req{ http_method, target, 11 };
            req.set(http::field::host, host);
            req.set(http::field::user_agent, "FluxerCpp (1.0)");
            req.set(http::field::authorization, "Bot " + impl_->token); // Critical Authorization header

            if (!payload.empty()) {
                req.set(http::field::content_type, "application/json");
                req.body() = payload;
                req.prepare_payload();
            }

            // Send request
            http::write(stream, req);

            // Receive response
            beast::flat_buffer buffer;
            http::response<http::string_body> res;
            http::read(stream, buffer, res);

            // Graceful shutdown (ignoring standard SSL short read errors)
            beast::error_code ec;
            stream.shutdown(ec);

            // Return the JSON body
            return res.body();
        }
        catch (const std::exception& e) {
            std::cerr << "[Fluxer REST] Request failed: " << e.what() << "\n";
            return "";
        }
    }

    bool FluxerClient::CreateMessage(const std::string& channel_id, const std::string& content) {
        nlohmann::json payload = {
            {"content", content}
        };

        // Fluxer route without /v10 prefix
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
                // Fallback attempt if base route is mounted at root /channels/
                if (json_res.value("code", "") == "NOT_FOUND") {
                    target = "/channels/" + channel_id + "/messages";
                    response = HttpsRequest("POST", target, payload.dump());
                    auto json_retry = nlohmann::json::parse(response);
                    return json_retry.contains("id");
                }
                std::cerr << "[Fluxer REST] CreateMessage failed: " << response << "\n";
                return false;
            }
        }
        catch (...) {
            return false;
        }
    }

    void FluxerClient::JoinVoiceChannel(const std::string& guild_id, const std::string& channel_id) {
        if (guild_id.empty() || channel_id.empty()) {
            std::cerr << "[Fluxer Gateway] Cannot join VC: empty Guild or Channel ID.\n";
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

        std::string payload = voice_state.dump();
        std::cout << "[Fluxer Gateway] Sent Voice State Update (OP 4) for Channel: " << channel_id << "\n";
        impl_->PostGatewayMessage(payload);
    }

    bool FluxerClient::PublishAudioTrack(const std::string& track_name) {
        try {
            if (!impl_->room || impl_->room->connectionState() != livekit::ConnectionState::Connected) {
                std::cerr << "[Fluxer Voice] Cannot publish audio: LiveKit Room is not connected.\n";
                return false;
            }

            auto local_part = impl_->room->localParticipant().lock();
            if (!local_part) {
                std::cerr << "[Fluxer Voice] Cannot publish audio: LocalParticipant handle unavailable.\n";
                return false;
            }

            std::cout << "[Fluxer Voice] Creating AudioSource (48kHz Mono)...\n";
            impl_->audio_source = std::make_shared<livekit::AudioSource>(48000, 1);

            std::cout << "[Fluxer Voice] Creating LocalAudioTrack (" << track_name << ")...\n";
            impl_->audio_track = livekit::LocalAudioTrack::createLocalAudioTrack(track_name, impl_->audio_source);

            // Configure options to explicitly declare source as microphone
            livekit::TrackPublishOptions publish_options{};
            publish_options.source = livekit::TrackSource::SOURCE_MICROPHONE;

            std::cout << "[Fluxer Voice] Publishing track to LiveKit SFU...\n";
            local_part->publishTrack(impl_->audio_track, publish_options);

            impl_->is_audio_published = true;
            std::cout << "[Fluxer Voice] Audio track successfully published to SFU!\n";
            return true;
        }
        catch (const std::exception& e) {
            std::cerr << "[Fluxer Voice] Exception inside PublishAudioTrack: " << e.what() << "\n";
            impl_->is_audio_published = false;
            return false;
        }
    }

    void FluxerClient::SendPcmFrame(const std::vector<int16_t>& pcm_data, uint32_t sample_rate, uint32_t num_channels) {
        if (!impl_->is_audio_published || !impl_->audio_source || pcm_data.empty()) return;

        try {
            uint32_t samples_per_channel = static_cast<uint32_t>(pcm_data.size() / num_channels);

            // Pass the vector reference directly
            livekit::AudioFrame frame(
                pcm_data,
                sample_rate,
                num_channels,
                samples_per_channel
            );

            impl_->audio_source->captureFrame(frame);
        }
        catch (const std::exception& e) {
            std::cerr << "[Fluxer Voice] Exception in SendPcmFrame: " << e.what() << "\n";
        }
    }

    bool FluxerClient::PlayAudioFile(const std::string& file_path) {
        // 1. Ensure track is published and acknowledged before starting PCM decoder
        if (!impl_->is_audio_published) {
            if (!PublishAudioTrack("bot_microphone")) {
                std::cerr << "[Fluxer Audio] Aborting playback: Audio track publication failed.\n";
                return false;
            }
        }

        impl_->StopAudioPlayback();
        impl_->is_playing = true;

        impl_->audio_thread = std::thread([this, file_path]() {
            try {
                AudioDecoder decoder;
                if (!decoder.OpenFile(file_path)) {
                    std::cerr << "[Fluxer Audio] Could not open file for decoding: " << file_path << "\n";
                    std::cerr << "               Verify file exists at: bin/media/track.mp3\n";
                    impl_->is_playing = false;
                    return;
                }

                std::cout << "[Fluxer Audio] Streaming PCM audio from: " << file_path << "\n";
                auto next_frame_time = std::chrono::steady_clock::now();

                while (impl_->is_playing) {
                    std::vector<int16_t> pcm_frame = decoder.ReadNextPcmFrame();
                    if (pcm_frame.empty()) {
                        std::cout << "[Fluxer Audio] Playback finished.\n";
                        break;
                    }

                    SendPcmFrame(pcm_frame, 48000, 1);

                    next_frame_time += std::chrono::milliseconds(10);
                    std::this_thread::sleep_until(next_frame_time);
                }
            }
            catch (const std::exception& e) {
                std::cerr << "[Fluxer Audio] Playback thread exception: " << e.what() << "\n";
            }
            impl_->is_playing = false;
            });

        return true;
    }

    void FluxerClient::StopAudio() {
        impl_->StopAudioPlayback();
    }

    bool FluxerClient::IsVoiceConnected() const {
        return impl_ && impl_->room && impl_->room->connectionState() == livekit::ConnectionState::Connected;
    }

    void FluxerClient::LeaveVoiceChannel(const std::string& guild_id) {
        // 1. Send OP 4 payload with channel_id set to nullptr (JSON null)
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

        // 2. Stop audio playback thread
        impl_->StopAudioPlayback();

        // 3. Disconnect WebRTC session cleanly
        if (impl_->room && impl_->room->connectionState() == livekit::ConnectionState::Connected) {
            impl_->room->disconnect();
        }

        impl_->is_audio_published = false;
        std::cout << "[Fluxer Voice] Successfully disconnected from voice channel.\n";
    }

    void FluxerClient::Disconnect() {
        std::cout << "[Fluxer] Shutting down client...\n";

        impl_->StopAudioPlayback();

        if (impl_->heartbeat_timer) {
            impl_->heartbeat_timer->cancel();
        }

        if (impl_->room && impl_->room->connectionState() == livekit::ConnectionState::Connected) {
            impl_->room->disconnect();
        }

        // Stop Boost.Asio event loop to unblock Run()
        asio::post(impl_->ioc, [this]() {
            if (impl_->ws && impl_->ws->is_open()) {
                beast::error_code ec;
                impl_->ws->close(websocket::close_code::normal, ec);
            }
            impl_->ioc.stop();
            });
    }

} // namespace fluxer