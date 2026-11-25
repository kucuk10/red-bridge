#pragma once

#include <cstdint>
#include <string>

#include "redbridge/error.hpp"

namespace rb::wifi {

/// Connects as a station with the credentials from menuconfig, reconnecting with backoff
/// whenever the link drops. Blocks until an IP is assigned or `timeoutMs` passes; on
/// timeout it keeps trying in the background and returns ErrorCode::Timeout.
[[nodiscard]] Result<void> connect(std::uint32_t timeoutMs);

/// Dotted IPv4 address, or empty when not connected.
[[nodiscard]] std::string ipAddress();
[[nodiscard]] int rssi();

} // namespace rb::wifi
