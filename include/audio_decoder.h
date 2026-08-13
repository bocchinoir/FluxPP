#pragma once

#include <string>
#include <vector>
#include <cstdint>
#include <memory>

namespace fluxer {

    class AudioDecoder {
    public:
        AudioDecoder();
        ~AudioDecoder();

        AudioDecoder(AudioDecoder&&) noexcept;
        AudioDecoder& operator=(AudioDecoder&&) noexcept;

        bool OpenFile(const std::string& file_path);
        std::vector<int16_t> ReadNextPcmFrame();
        void Reset();

    private:
        class Impl;
        std::unique_ptr<Impl> pimpl_;
    };

} // namespace fluxer