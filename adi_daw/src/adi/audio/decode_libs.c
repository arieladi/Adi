/* SPDX-License-Identifier: GPL-3.0-or-later
 *
 * The dr_libs decoder implementations, compiled once, as C, outside the warning
 * wall (ADR-0156). dr_libs are public domain (Unlicense) or MIT-0; see
 * docs/EXTERNAL-CODE.md. dr_libs use the audited C++ callbacks in decode.cpp.
 * Ogg Vorbis is compiled separately from pinned libvorbis/libogg.
 */
#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_STDIO
#include "dr_flac.h"

#define DR_MP3_IMPLEMENTATION
#define DR_MP3_NO_STDIO
#include "dr_mp3.h"

#define DR_WAV_IMPLEMENTATION
#define DR_WAV_NO_STDIO
#include "dr_wav.h"
