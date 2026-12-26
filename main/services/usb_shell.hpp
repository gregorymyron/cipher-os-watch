#pragma once

#include "esp_err.h"

namespace cipher {

class UsbShell {
public:
    static UsbShell &instance();
    esp_err_t start();

private:
    UsbShell() = default;
};

} // namespace cipher
