#pragma once

#include <string>

#include "redbridge/error.hpp"

namespace rb {

struct SetupInfo {
    std::string code; ///< "XXX-XX-XXX"
    std::string id;   ///< 4 characters, A-Z0-9
};

/// Returns this unit's HomeKit setup code, generating and storing a random one on first boot,
/// so every RedBridge has its own code instead of a shared default.
[[nodiscard]] Result<SetupInfo> loadOrCreateSetupInfo();

/// True for the codes HomeKit rejects: all one digit, 12345678 and 87654321.
[[nodiscard]] bool isTrivialSetupCode(const std::string& digits);

} // namespace rb
