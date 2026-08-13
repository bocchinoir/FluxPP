#include <fluxer.h>
#include <iostream>
#include <thread>
#include <chrono>

const std::string DEFAULT_GUILD_ID = "GUILD_ID";
const std::string DEFAULT_VOICE_CHANNEL_ID = "VC_ID";

int main() {
    std::cout << "--- Starting Fluxer Voice Bot ---\n";

    fluxer::FluxerClient bot("BOT_TOKEN");

    bot.OnReady([&bot](const fluxer::ReadyEvent& e) {
        std::cout << "Bot online as " << e.bot_username << " (ID: " << e.bot_id << ")\n";
        });

    bot.OnMessageCreate([&bot](const fluxer::Message& msg) {
        if (msg.author_username == "bocchi_TEST") return;

        std::cout << "[" << msg.author_username << "]: " << msg.content << "\n";
        std::string guild_id = msg.guild_id.empty() ? DEFAULT_GUILD_ID : msg.guild_id;

        if (msg.content == "!ping") {
            bot.CreateMessage(msg.channel_id, "Pong! The Fluxer C++ client is active.");
        }
        else if (msg.content == "!die") {
            std::cout << "[Bot] Received !die command. Shutting down...\n";
            bot.CreateMessage(msg.channel_id, "Goodbye! Shutting down process...");

            if (bot.IsVoiceConnected()) {
                bot.LeaveVoiceChannel(guild_id);
            }

            // Unblocks bot.Run()
            bot.Disconnect();
        }
        else if (msg.content == "!join") {
            bot.CreateMessage(msg.channel_id, "Joining voice channel...");
            bot.JoinVoiceChannel(guild_id, DEFAULT_VOICE_CHANNEL_ID);
        }
        else if (msg.content == "!play") {
            std::thread([&bot, guild_id]() {
                if (!bot.IsVoiceConnected()) {
                    std::cout << "[Bot] Connecting to voice channel...\n";
                    bot.JoinVoiceChannel(guild_id, DEFAULT_VOICE_CHANNEL_ID);

                    int timeout_ms = 5000;
                    while (!bot.IsVoiceConnected() && timeout_ms > 0) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        timeout_ms -= 100;
                    }

                    // If we timed out, the server is stuck in a Zombie State.
                    if (!bot.IsVoiceConnected()) {
                        std::cout << "[Bot] Server ignored join request. Forcing state reset...\n";
                        bot.LeaveVoiceChannel(guild_id);
                        std::this_thread::sleep_for(std::chrono::milliseconds(500));

                        std::cout << "[Bot] Retrying voice connection...\n";
                        bot.JoinVoiceChannel(guild_id, DEFAULT_VOICE_CHANNEL_ID);

                        timeout_ms = 5000;
                        while (!bot.IsVoiceConnected() && timeout_ms > 0) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(100));
                            timeout_ms -= 100;
                        }
                    }
                }

                if (bot.IsVoiceConnected()) {
                    std::cout << "[Bot] Starting audio playback...\n";
                    bot.PlayAudioFile("media/track.mp3");
                }
                else {
                    std::cerr << "[Bot] FATAL: Could not establish voice connection.\n";
                }
                }).detach();
        }
        else if (msg.content == "!leave") {
            bot.CreateMessage(msg.channel_id, "Disconnecting from voice.");
            bot.LeaveVoiceChannel(guild_id);
        }
        });
    
    // Background console thread for manual Enter key exit
    std::thread console_thread([&bot]() {
        std::cin.get();
        std::cout << "[Console] Enter pressed. Shutting down...\n";
        bot.Disconnect();
        });
    console_thread.detach();

    std::cout << "Bot running. Press Enter in console or send !die in chat to exit...\n";

    // Blocks here until bot.Disconnect() is called from chat OR console
    bot.Run();

    std::cout << "[Main] Exiting main function cleanly.\n";
    return 0; // Triggers ~FluxerClient() -> livekit::shutdown() runs cleanly
}