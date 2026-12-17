#pragma once

#include <stdint.h>

// Values are borrowed only for the call. Failure leaves the output untouched.
extern "C" int32_t nova_probe_last(const uint32_t* values, uint32_t count, uint32_t* output) noexcept;
