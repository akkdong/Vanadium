// PinGenerator.cpp
// Generates a 6-digit device access PIN at boot using hardware entropy
// (Zynq XADC sensor noise, Global Timer counter, and MAC address).
//

#include "PinGenerator.h"
#include "AppConfig.h"
#include "DisplayDriver.h"

#include <stdio.h>
#include <string.h>

extern "C" {
#include "xparameters.h"
#ifdef XPAR_XADCPS_0_DEVICE_ID
#include "xadcps.h"
#endif
}

static uint32_t mixHash(uint32_t h, uint32_t v)
{
    h ^= v;
    h *= 0x85EBCA6BU;
    h ^= (h >> 13);
    h *= 0xC2B2AE35U;
    h ^= (h >> 16);
    return h;
}

void PinGenerator::generate(char* outPin, size_t outSize, const uint8_t* macAddr)
{
    if (!outPin || outSize < (APP_ACCESS_PIN_LEN + 1))
        return;

#ifdef APP_FIXED_ACCESS_PIN
    (void)macAddr;
    snprintf(outPin, outSize, "%s", APP_FIXED_ACCESS_PIN);
#else
    uint32_t seed = 0x9E3779B9U;

    // Mix Zynq 64-bit global timer timestamp
    uint64_t now = DisplayDriver::getGlobalTimerCount();
    seed = mixHash(seed, static_cast<uint32_t>(now & 0xFFFFFFFFULL));
    seed = mixHash(seed, static_cast<uint32_t>(now >> 32));

    // Mix MAC address bytes if provided
    if (macAddr != NULL)
    {
        for (int i = 0; i < 6; ++i)
            seed = mixHash(seed, static_cast<uint32_t>(macAddr[i]));
    }

#ifdef XPAR_XADCPS_0_DEVICE_ID
    // Sample Zynq on-chip XADC LSB thermal/voltage noise for per-boot entropy
    XAdcPs xadc;
    XAdcPs_Config* cfg = XAdcPs_LookupConfig(XPAR_XADCPS_0_DEVICE_ID);
    if (cfg != NULL && XAdcPs_CfgInitialize(&xadc, cfg, cfg->BaseAddress) == XST_SUCCESS)
    {
        for (int i = 0; i < 16; ++i)
        {
            u16 tempRaw   = XAdcPs_GetAdcData(&xadc, XADCPS_CH_TEMP);
            u16 vccIntRaw = XAdcPs_GetAdcData(&xadc, XADCPS_CH_VCCINT);
            u16 vccAuxRaw = XAdcPs_GetAdcData(&xadc, XADCPS_CH_VCCAUX);
            seed = mixHash(seed, ((uint32_t)tempRaw << 16) ^ (uint32_t)vccIntRaw ^ ((uint32_t)vccAuxRaw << 8));

            now = DisplayDriver::getGlobalTimerCount();
            seed = mixHash(seed, static_cast<uint32_t>(now & 0xFFFFFFFFULL));
        }
    }
#endif

    // Final xorshift avalanche and format as 6 decimal digits
    seed ^= (seed << 13);
    seed ^= (seed >> 17);
    seed ^= (seed << 5);

    uint32_t pinNum = seed % 1000000U;
    snprintf(outPin, outSize, "%06u", (unsigned)pinNum);
#endif
}
