// PinGenerator.h
// Generates a 6-digit device access PIN at boot using hardware entropy
// (or a fixed compile-time PIN when APP_FIXED_ACCESS_PIN is defined).
//

#pragma once

#include <stddef.h>
#include <stdint.h>

class PinGenerator
{
public:
    // Populate outPin (must be at least 7 bytes) with a null-terminated 6-digit PIN.
    // macAddr may be NULL or a 6-byte MAC address mixed into the entropy seed.
    static void generate(char* outPin, size_t outSize, const uint8_t* macAddr = NULL);
};
