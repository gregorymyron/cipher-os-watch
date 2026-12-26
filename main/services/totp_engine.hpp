#pragma once

#include <cstdint>
#include <ctime>
#include <string>

namespace cipher {

struct TotpCode {
    std::string code; // 6-digit zero-padded string, e.g. "482910"
    int seconds_remaining = 30;
    bool valid = false;
};

class TotpEngine {
public:
    static TotpCode generate(const std::string &base32_secret, time_t now_utc = 0, int period = 30);
};

} // namespace cipher
