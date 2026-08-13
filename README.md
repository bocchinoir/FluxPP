FluxPP
A WIP C++ library for building Fluxer bots with full support for gateway events, REST API interaction, and low-latency WebRTC voice streaming via LiveKit.

Features
Asynchronous Gateway: Built on Boost.Asio and Boost.Beast for non-blocking event handling and automatic heartbeats.

REST Client: HTTPS client for interacting with channel messaging endpoints.

Voice Support: WebRTC audio streaming to Fluxer voice channels using the LiveKit C++ SDK.

Cross-Platform C++ Core: Native C++ implementation designed for easy integration.

Dependencies
Before building, ensure you have the following installed:

C++20 Compiler (MSVC, GCC, or Clang)

CMake (v3.16+)

Boost (v1.75+ with Asio and Beast)

OpenSSL

LiveKit C++ SDK (for voice functionality)

Build Instructions
Bash
# Clone the repository
git clone https://github.com/bocchinoir/FluxPP.git
cd FluxPP

# Configure and build
cmake -B build
cmake --build build --config Release
Quick Example
C++
#include <fluxer.h>
#include <iostream>

int main() {
    fluxer::FluxerClient bot("YOUR_BOT_TOKEN");

    bot.OnReady([](const fluxer::ReadyEvent& e) {
        std::cout << "Online as " << e.bot_username << "\n";
    });

    bot.OnMessageCreate([&bot](const fluxer::Message& msg) {
        if (msg.author_username == "bocchi_TEST") return;

        if (msg.content == "!ping") {
            bot.CreateMessage(msg.channel_id, "Pong!");
        }
        else if (msg.content == "!join") {
            bot.JoinVoiceChannel(msg.guild_id, "VOICE_CHANNEL_ID");
        }
        else if (msg.content == "!play") {
            bot.PlayAudioFile("media/track.mp3");
        }
    });

    bot.Run();
    return 0;
}
License
Distributed under the MIT License. See LICENSE for details.
