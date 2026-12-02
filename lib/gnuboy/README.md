# gnuboy

Game Boy / Game Boy Color emulator core, vendored from
[Retro-Go](https://github.com/ducalex/retro-go) `retro-core/components/gnuboy`
at commit `4ced120` (2026-01-19). Licensed under GPL-2.0, see [COPYING](COPYING) and [CREDITS](CREDITS).

Local changes:

- `gnuboy.h`: outside Retro-Go, take `IRAM_ATTR` from `esp_attr.h` on ESP-IDF instead of defining it empty,
  so the CPU core still runs from IRAM.
