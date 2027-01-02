#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace falcon {

class Sha256 {
public:
    Sha256();
    void update(const void* data, size_t len);
    std::array<uint8_t, 32> finalize();

    static std::string to_hex(const std::array<uint8_t, 32>& digest);
    static std::string hash_bytes(const void* data, size_t len);
    static bool hash_file(const std::string& path, std::string& out_hex, uint64_t* out_size = nullptr);

private:
    void transform(const uint8_t block[64]);

    uint32_t state_[8];
    uint64_t bitlen_ = 0;
    uint8_t  buf_[64];
    size_t   buflen_ = 0;
};

} // namespace falcon
