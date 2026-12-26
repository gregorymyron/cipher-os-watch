#pragma once

#include "esp_err.h"

namespace cipher {

class WebPortal {
public:
    static WebPortal &instance();

    esp_err_t start();
    void stop();
    bool isRunning() const;

private:
    WebPortal() = default;
};

} // namespace cipher
