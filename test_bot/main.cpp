#include "fluxpp.h"
#include <iostream>
#include <thread>
#include <chrono>
#include <atomic>
#include <string>
#include <algorithm>

// Set your default fallback IDs here
const std::string DEFAULT_GUILD_ID = "GUILD_ID";
const std::string DEFAULT_VOICE_CHANNEL_ID = "VOICE_ID";

// Helper to extract clean channel ID from "<#123456...>" or raw "123456..."
std::string ExtractChannelId(const std::string& input, const std::string& fallback) {
    size_t start = input.find("<#");
    if (start != std::string::npos) {
        size_t end = input.find('>', start);
        if (end != std::string::npos) {
            return input.substr(start + 2, end - (start + 2));
        }
    }

    // Check if a raw argument was passed after a space (e.g. "!join 1536054750217244676")
    size_t space_pos = input.find(' ');
    if (space_pos != std::string::npos) {
        std::string arg = input.substr(space_pos + 1);
        // Trim whitespace
        arg.erase(arg.begin(), std::find_if(arg.begin(), arg.end(), [](unsigned char ch) { return !std::isspace(ch); }));
        arg.erase(std::find_if(arg.rbegin(), arg.rend(), [](unsigned char ch) { return !std::isspace(ch); }).base(), arg.end());
        if (!arg.empty()) return arg;
    }

    return fallback;
}

int main() {
    std::cout << "--- Starting FluxPP Voice Bot ---\n";

    fluxpp::FluxppClient bot("BOT_TOKEN");
    std::atomic<bool> is_joining_voice{ false };std::string bot_username;

    bot.OnReady([&bot_username](const fluxpp::ReadyEvent& e) {
        bot_username = e.bot_username;
        std::cout << "Bot online as " << e.bot_username << " (ID: " << e.bot_id << ")\n";
        });

    bot.OnMessageCreate([&bot, &bot_username, &is_joining_voice](const fluxpp::Message& msg) {
        // Ignore own messages automatically
        if (msg.author_username == bot_username) return;

        std::cout << "[" << msg.author_username << "]: " << msg.content << "\n";
        std::string guild_id = msg.guild_id.empty() ? DEFAULT_GUILD_ID : msg.guild_id;

        if (msg.content == "!ping") {
            bot.CreateMessage(msg.channel_id, "Pong! The FluxPP C++ client is active.");
        }
        else if (msg.content == "!die") {
            std::cout << "[Bot] Received !die command. Shutting down...\n";
            bot.CreateMessage(msg.channel_id, "Goodbye! Shutting down process...");

            if (bot.IsVoiceConnected()) {
                bot.LeaveVoiceChannel(guild_id);
            }
            bot.Disconnect();
        }
        else if (msg.content.starts_with("!join")) {
            std::string target_vc = ExtractChannelId(msg.content, DEFAULT_VOICE_CHANNEL_ID);
            bot.CreateMessage(msg.channel_id, "Joining voice channel: " + target_vc);
            bot.JoinVoiceChannel(guild_id, target_vc);
        }
        else if (msg.content.starts_with("!play")) {
            if (is_joining_voice.exchange(true)) {
                bot.CreateMessage(msg.channel_id, "Audio connect request already in progress...");
                return;
            }

            std::string target_vc = ExtractChannelId(msg.content, DEFAULT_VOICE_CHANNEL_ID);

            std::thread([&bot, &is_joining_voice, guild_id, target_vc]() {
                if (!bot.IsVoiceConnected()) {
                    std::cout << "[Bot] Connecting to voice channel: " << target_vc << "...\n";
                    bot.JoinVoiceChannel(guild_id, target_vc);

                    int timeout_ms = 5000;
                    while (!bot.IsVoiceConnected() && timeout_ms > 0) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                        timeout_ms -= 100;
                    }

                    // Reset state if gateway timed out
                    if (!bot.IsVoiceConnected()) {
                        std::cout << "[Bot] Server ignored join request. Forcing state reset...\n";
                        bot.LeaveVoiceChannel(guild_id);
                        std::this_thread::sleep_for(std::chrono::milliseconds(500));

                        std::cout << "[Bot] Retrying voice connection to " << target_vc << "...\n";
                        bot.JoinVoiceChannel(guild_id, target_vc);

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

                is_joining_voice = false;
                }).detach();
        }
        else if (msg.content == "!leave") {
            bot.CreateMessage(msg.channel_id, "Disconnecting from voice.");
            bot.LeaveVoiceChannel(guild_id);
        }
        });

    std::thread console_thread([&bot]() {
        std::cin.get();
        std::cout << "[Console] Enter pressed. Shutting down...\n";
        bot.Disconnect();
        });
    console_thread.detach();

    std::cout << "Bot running. Press Enter in console or send !die in chat to exit...\n";
    bot.Run();

    std::cout << "[Main] Exiting main function cleanly.\n";
    return 0;
}