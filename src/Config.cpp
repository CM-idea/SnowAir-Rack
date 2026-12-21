#include "Config.h"

void RackConfig::Load(const SnowAirHost* host, void* user)
{
    if (!host) {
        return;
    }
    if (host->config_get_bool) {
        enabled = host->config_get_bool(user, config_keys::kEnabled, true);
        autoCapture = host->config_get_bool(user, config_keys::kAutoCapture, true);
        hideEnvelope = host->config_get_bool(user, config_keys::kHideEnvelope, false);
        hideBasket = host->config_get_bool(user, config_keys::kHideBasket, false);
    }
    int mode = -1;
    if (host->config_get_int) {
        mode = host->config_get_int(user, config_keys::kDisplayMode, -1);
    }
    if (mode < 0) {
        /* 旧版本只有 rack.auto_retract：true → 悬停展开，false → 常驻显示。 */
        const bool legacyAuto =
            host->config_get_bool ? host->config_get_bool(user, config_keys::kAutoRetract, true)
                                  : true;
        mode = legacyAuto ? kDisplayHover : kDisplayAlways;
    }
    displayMode = rack::ClampInt(mode, kDisplayHover, kDisplayAlways);
    autoRetract = displayMode == kDisplayHover;
    if (host->config_get_int) {
        hoverDelayMs = host->config_get_int(user, config_keys::kHoverDelay, 250);
        size = host->config_get_int(user, config_keys::kSize, 1);
        autoHideMs = host->config_get_int(user, config_keys::kAutoHide, 500);
        maxMode = host->config_get_int(user, config_keys::kMaxMode, 0);
        displayScreen = host->config_get_int(user, config_keys::kDisplayScreen, -1);
    }
    hoverDelayMs = rack::ClampInt(hoverDelayMs, 0, 2000);
    autoHideMs = rack::ClampInt(autoHideMs, 0, 5000);
    maxMode = rack::ClampInt(maxMode, 0, 1);
    size = rack::ClampInt(size, 0, 2);
    if (displayScreen < 0) displayScreen = -1;
}

float RackConfig::CardScale() const
{
    switch (size) {
    case 0: return 0.8f;
    case 2: return 1.35f;
    default: return 1.0f;
    }
}
