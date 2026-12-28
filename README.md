# glfall

**Minimalist bare-metal OpenGL SDR & VLF waterfall + FFT spectrum analyzer in pure C11.**

![glfall RF 60 FPS plasma waterfall and spectrum](screenshots/glfall-rf.png)

*RF view: simulated 100.000 MHz band at 2.40 MS/s, FFT 1024, plasma colormap, locked 60 FPS.*

![glfall VLF 96 kHz waterfall with 300 Hz crop and station landmarks](screenshots/glfall-vlf.png)

*VLF view: simulated 96.0 kS/s band cropped below 300 Hz, FFT 2048, with sferics, whistlers, and station carriers.*

![glfall phosphor colormap with live mouse frequency readout](screenshots/glfall-phosphor.png)

*Phosphor colormap: simulated 99.531 MHz band at 2.40 MS/s, with the live mouse frequency and level readout (99.7131 MHz, -80.2 dB).*

Native Linux **C11 + SDL2 + OpenGL 2.1**. No Qt, no GNU Radio, no FFTW, no ALSA headers, no external fonts or textures.

## Features

- **GPU ring-buffer waterfall:** one 1-row `glTexSubImage2D` upload per frame, with texture scrolling done on the GPU, for a locked 60 FPS at minimal CPU.
- **Zero side panel:** the spectrum and waterfall use the full window width, with a compact single-line status HUD.
- **Burn-in-free display:** `--no-hud` (or `H`) strips every static HUD pixel, grid line, and label.
- **Layout modes:** `--waterfall-only` (`2`) and `--spectrum-only` (`3`), or both (`1`).
- **Direct RF:** `--rtl [index]` reads a local RTL-SDR dongle through an `rtl_sdr` pipe.
- **Over-LAN RF:** `--tcp host:port` is a built-in `rtl_tcp` client with live tuning (bracketed IPv6 such as `[::1]:1234` works too).
- **Pipes:** `--stdin` with `--format u8|cf32|s16`, carrying partial samples across short reads so I/Q framing never slips.
- **USB audio VLF:** `--vlf [dev]` captures through SDL2 audio, defaulting to **96 kHz** (so NLK 24.8 kHz and NML 25.2 kHz sit under Nyquist) with an automatic **48 kHz fallback** if 96 kHz cannot be opened.
- **VLF DSP:** 50% FFT overlap for lightning sferics and whistlers, percentile auto-level that ignores < 500 Hz hum, `--vlf-min-hz` to crop the low end, and subtle VLF station landmarks (`NWC 19.8k`, `NLK 24.8k`, and friends) that disappear with the HUD.
- **6 colormaps:** `phosphor`, `plasma`, `amber`, `ice`, `viridis`, `mono` (`C` or `--cmap`).
- **Built-in self-test:** `--self-test` runs **193/193** DSP, protocol, and CLI checks.

## Build

Dependencies (Debian / Ubuntu):

```bash
sudo apt install build-essential libsdl2-dev libgl-dev
```

```bash
git clone https://github.com/odgerz/glfall.git && cd glfall && make
./glfall --self-test
```

`make` builds pure C11 and links `-lSDL2 -lGL -lm -lpthread`. `make test` runs the self-test, and `make clean` removes the binary and object files.

## Quick start

```bash
# Synthetic RF band (no hardware required)
./glfall --sim

# Synthetic VLF band at 96 kHz (sferics, whistlers, NWC/NPM/NAA/NLK/NML)
./glfall --sim-vlf
./glfall --sim-vlf --vlf-min-hz 300

# Over-LAN rtl_tcp from a headless node
./glfall --tcp pinky:1234 --freq 144.39M --rate 2.4M

# Direct local RTL-SDR dongle
./glfall --rtl 0 --freq 100M --rate 2.4M

# Raw samples on stdin
rtl_sdr -f 100M -s 2.4M - | ./glfall --stdin --format u8

# USB audio card VLF capture (list devices first)
./glfall --list-audio
./glfall --vlf 0

# Burn-in-free fullscreen waterfall
./glfall --tcp pinky:1234 --waterfall-only --no-hud --fullscreen
```

## Command-line options

```
Input Sources:
  --sim                    Synthetic 2.4 MHz RF band (default)
  --sim-vlf                Synthetic VLF band (sferics, whistlers, NWC/NPM/NAA/NLK)
  --tcp <host:port>        Over-LAN rtl_tcp IQ stream with live tuning
  --rtl [index]            Direct local RTL-SDR dongle via rtl_sdr pipe
  --stdin                  Read raw IQ/audio from stdin
  --format <u8|cf32|s16>   Sample format for --stdin (default: u8)
  --vlf [dev|index]        USB audio card VLF capture via SDL2 audio
  --vlf-max <hz>           Upper frequency zoom for VLF mode (default: Fs/2)
  --vlf-min-hz <hz>        Crop VLF display below this frequency (0..10000, default 0)
  --list-audio             List detected audio capture devices and exit

Tuning & DSP:
  --freq <hz>              Center frequency in Hz (supports k/M/G suffix, default 100M)
  --rate <hz>              Sample rate in Hz (default 2.4M RF / 96k VLF)
  --gain <db|auto>         RF tuner gain in dB or 'auto' (default: auto)
  --fft <512|1024|2048|4096>  FFT size (default: 1024 RF / 2048 VLF)

Display & Minimalist Mode:
  --cmap <name>            phosphor|plasma|amber|ice|viridis|mono (default: plasma)
  --waterfall-only         100% GPU waterfall view (no top spectrum)
  --spectrum-only          100% FFT spectrum view (no waterfall)
  --no-hud                 Zero-burn-in mode: strip ALL static HUD/grid/labels
  --fullscreen             Launch in fullscreen desktop mode
  --width <px>             Window width (default: 1280)
  --height <px>            Window height (default: 720)

Diagnostics:
  --screenshot <path.png>  Pre-warm waterfall, render one PNG, and exit
  --self-test              Run built-in DSP/protocol/CLI self-test suite
  -h, --help               Show this help
```

## Hotkeys

| Key | Action |
| --- | --- |
| `1` / `2` / `3` | Both / Waterfall-Only / Spectrum-Only |
| `H` | Toggle HUD completely off/on (zero burn-in) |
| `F` | Toggle fullscreen |
| `C` | Cycle colormap (phosphor, plasma, amber, ice, viridis, mono) |
| `M` / `V` | Switch live between RF and VLF mode |
| `P` | Toggle peak-hold trace |
| `A` | Auto-level dB floor & ceiling |
| `[` / `]` | Adjust dB floor |
| `-` / `+` | Adjust dB ceiling |
| `Left` / `Right` / Wheel / Click | Tune RF center frequency (or zoom VLF) |
| `Space` | Pause / resume |
| `Esc` / `Q` | Quit |

## License

MIT License. Copyright (c) 2026 odgerz. See [LICENSE](LICENSE).
