// spi_link.h — the SPI wire in nines, as C sees it (the C++ API is spi_link.hpp)
//
// Copyright © 2026 Thor H. Linløkken <thj@thj.no>
// License: CERN-OHL-S v2

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Bring the ESP-IDF SPI master up on these pins at this clock.
void spi_link_init(int mosi_pin, int miso_pin, int sclk_pin, int cs_pin,
                   uint32_t frequency_hz);

// Wait until the gateware runs: its slave answers with the ID nonet and its
// pass counter counts. Power reaches this chip and the FPGA at the same
// moment, and the FPGA has its gateware to load from flash first; what is
// written to it before that is written to nothing. Returns when the gateware
// runs, or after the bound in spi_link.cpp when it never does, and logs which.
void spi_link_await_gateware(void);

// Check the link as tb_spi_bus.sv checks the slave — the ID nonet, a
// scratch dword written and read back whole, a burst, a status dword ignoring
// a write, an address outside every window dropped and read as zero — and
// print each. Returns the number of checks that failed.
int spi_link_boot_check(void);

// Bring the link back up at another clock and check it where it stands: the
// ceiling on a prototype's leads is a property of the leads, and finding it
// by reflashing once per rate measures the build as much as the wire.
void spi_link_set_rate(uint32_t frequency_hz);

#ifdef __cplusplus
}
#endif
