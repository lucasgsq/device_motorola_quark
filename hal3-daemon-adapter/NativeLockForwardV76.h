#pragma once
#include <cstdint>
#include <cstring>

// Diagnostic-only parser for the Quark tags observed by the v72 raw trace:
// 7 carries AE lock and 9 carries AWB lock. It does not alter the event.
struct QuarkNativeLockForwardV76 {
    int ae=-1,awb=-1;
    void observe(uint32_t parameter,const void* data) {
        if(!data || (parameter!=7 && parameter!=9))return;
        uint8_t value=0;std::memcpy(&value,data,1);
        const int observed=value<=1?value:-2;
        if(parameter==7)ae=observed;else awb=observed;
    }
};
