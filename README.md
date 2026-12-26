# ffmpeg-eac3
This filter decodes E-AC-3 (Dolby Digital Plus), raw or from a demultiplexer, up to 7.1 channels, using a reduced FFmpeg build carrying this decoder only. The objects of Dolby Atmos are ignored: the channels they are carried in are played.

## How to use it

| Source | `with` | Solver |
|---|---|---|
| `.eac3`, `.ec3` | `ffmpeg-eac3_1` | full or minimal |
| MP4 | `isobmff_1;ffmpeg-eac3_1` | full |
| Transport stream | `mpegdmx_1;ffmpeg-eac3_1` | full |

In a video, add an encoder for the sound, `libopusenc_1` for instance. E-AC-3 numbered as
ATSC does it (type 0x87) takes mpegdmx 1.0.4 or later. AC-3, the first of the name, is
decoded by `liba52`.

## What is read

- Independent frames, and the dependent ones that carry the channels beyond 5.1; of a
  stream that holds several programmes, the first.
- Frames of 1, 2, 3 or 6 blocks, coupling, spectral extension, adaptive hybrid transform.
- The sound comes out in 16 bits, the channels in the order of a WAV file: left, right,
  centre, low frequencies, rear, side. The range control of the stream is applied, as a
  decoder does by default; the option `drc=false` leaves the levels of the mix.

Enhanced coupling and the reduction of pre-noise are not decoded, no more than in FFmpeg.

## Checks

- Against the decoder of macOS, on six streams of FFmpeg's test suite made by Dolby's
  encoders and one of the signals of the test, 7.1 included: the same channels at the same
  levels, once the range control is off. What remains is the noise that each decoder puts
  in the bands coded without bits.
- Against FFmpeg itself, on those and on the five signals of the test: two units
  of 32768 at most.
- 12 000 damaged files, run natively with the address and undefined behaviour sanitizers
  of clang: none crashes or runs forever.

## The library

`lib/` holds libavcodec and libavutil of FFmpeg, configured with
`--disable-everything --enable-decoder=eac3`. `build_thirdparties.sh`, in the third-party
libraries of the player, gives the whole command, and `ffmpeg-eac3.patch` the one change:
a dependent frame that adds the rear channels without giving the side ones again made
the latter silent or wrong.

## Licence and patents

LGPL-2.1-or-later, see `LICENCE`. This licence grants no patent rights. E-AC-3 is a public
standard (ETSI TS 102 366, annex E) that Dolby licenses; no search of the patents still in
force has been made. Dolby, Dolby Digital Plus and Dolby Atmos are trademarks of Dolby
Laboratories.

## Requirements

[CMake](https://cmake.org/) is used as a build system. To install it, follow
[Debian build instructions](developing_in_debian.md).

[Emscripten SDK](https://emscripten.org/) is required for building
WebAssembly artifacts. To install it, follow the
[Download and Install](https://emscripten.org/docs/getting_started/downloads.html)
guide:

```bash
cd $OPT

# Get the emsdk repo.
git clone https://github.com/emscripten-core/emsdk.git

# Enter that directory.
cd emsdk

# Download and install the latest SDK tools.
./emsdk install latest

# Make the "latest" SDK "active" for the current user. (writes ~/.emscripten file)
./emsdk activate latest
```

## Building the accessor

```bash
# Setup EMSDK and other environment variables. In practice EMSDK is set to be
# $OPT/emsdk.
source $OPT/emsdk/emsdk_env.sh

# Assuming you are in the root level of the cloned repo :
emcmake cmake .
emmake make
```

Once built, you can use and distribute ffmpeg-eac3_1.wasm with your universal tags.

## Documentation

For more details, please visit our documentation at https://bevara.com/documentation/develop/.
