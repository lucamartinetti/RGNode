// ─────────────────────────────────────────────────────────────────────────────
//  Emulator.h — what the firmware needs to start in Espressif's QEMU
//
//  Only in the emulator build (rttnode_heltec_v4_emu, RTNODE_EMULATED); a
//  board build compiles none of this.
//
//  QEMU has no ADC. ESP-IDF 5+ calibrates it in a start-up constructor
//  (esp_adc's adc_hw_calibration()), which waits for an ADC event that never
//  comes, so the app hung before setup(). The emulator build links with
//  -Wl,--wrap=adc_calc_hw_calibration_code, and this stands in for it. (The
//  battery guard reads no battery there, PowerGuardEsp32.h.)
//
//  WiFi does not start in QEMU on ESP-IDF 6: the radio's PHY calibration
//  reads the ADC too, and with that skipped the WiFi driver crashes later
//  (it has no radio to set up). So the emulator build gets as far as the
//  setup portal starting WiFi (tests/qemu_firmware).
// ─────────────────────────────────────────────────────────────────────────────
#pragma once

#if defined(RTNODE_EMULATED)
extern "C" void __wrap_adc_calc_hw_calibration_code(int adc_unit, int atten) {
    (void)adc_unit;
    (void)atten;
}

#endif
