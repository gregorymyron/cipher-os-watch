#include "services/totp_engine.hpp"

#include <cctype>
#include <cstdio>
#include <vector>

#include "mbedtls/md.h"

namespace cipher {

namespace {

bool base32Decode(const std::string &in, std::vector<uint8_t> &out)
{
    out.clear();
    uint32_t buffer = 0;
    int bits_left = 0;
    for (char ch : in) {
        if (ch == ' ' || ch == '-' || ch == '=') continue;
        int val = -1;
        char u = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        if (u >= 'A' && u <= 'Z') val = u - 'A';
        else if (u >= '2' && u <= '7') val = u - '2' + 26;
        else return false;

        buffer = (buffer << 5) | static_cast<uint32_t>(val);
        bits_left += 5;
        if (bits_left >= 8) {
            bits_left -= 8;
            out.push_back(static_cast<uint8_t>((buffer >> bits_left) & 0xFF));
        }
    }
    return !out.empty();
}

} // namespace

TotpCode TotpEngine::generate(const std::string &base32_secret, time_t now_utc, int period)
{
    TotpCode res;
    if (now_utc == 0) {
        now_utc = time(nullptr);
    }
    if (period <= 0) period = 30;

    std::vector<uint8_t> key;
    if (!base32Decode(base32_secret, key)) {
        res.code = "------";
        return res;
    }

    uint64_t counter = static_cast<uint64_t>(now_utc) / static_cast<uint64_t>(period);
    uint8_t msg[8];
    for (int i = 7; i >= 0; --i) {
        msg[i] = static_cast<uint8_t>(counter & 0xFF);
        counter >>= 8;
    }

    uint8_t digest[20] = {};
    const mbedtls_md_info_t *md_info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA1);
    if (!md_info || mbedtls_md_hmac(md_info, key.data(), key.size(), msg, sizeof(msg), digest) != 0) {
        res.code = "ERROR!";
        return res;
    }

    int offset = digest[19] & 0x0F;
    uint32_t bin = ((static_cast<uint32_t>(digest[offset] & 0x7F) << 24) |
                    (static_cast<uint32_t>(digest[offset + 1]) << 16) |
                    (static_cast<uint32_t>(digest[offset + 2]) << 8) |
                    (static_cast<uint32_t>(digest[offset + 3])));
    uint32_t otp = bin % 1000000U;

    char buf[8];
    std::snprintf(buf, sizeof(buf), "%06lu", static_cast<unsigned long>(otp));
    res.code = buf;
    res.seconds_remaining = period - static_cast<int>(now_utc % period);
    res.valid = true;
    return res;
}

} // namespace cipher
