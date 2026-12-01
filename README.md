# AMR and AMR-WB for Asterisk 24

**Transcoding and pass-through of AMR (narrowband) and AMR-WB (wideband, HD Voice) for Asterisk 24, with
the complete RFC 4867 payload format and protection against packet loss.**

> This repository (branch `asterisk-24`) is based on the work of **Alexander Traud**,
> [traud/asterisk-amr](https://github.com/traud/asterisk-amr) – ported to Asterisk 24 and extended. Like
> the original it is released into the **public domain** ([Unlicense](LICENSE)). Tested with Asterisk 24.0.0
> (Debian 13, x86_64).

## Part of a set

Five repositories for Asterisk 24 that are used together on a production system (VoLTE and SIP trunks, DECT
phones, softphones). Each one also works on its own; [asterisk-hd-voice](https://github.com/gongsearch/asterisk-hd-voice)
builds, tests and installs all of them with one script.

[![build](https://github.com/gongsearch/asterisk-amr/actions/workflows/build.yml/badge.svg)](https://github.com/gongsearch/asterisk-amr/actions/workflows/build.yml)
(every push: Asterisk 24.0.0 with the whole set built and tested)

| Repository | What it adds |
|---|---|
| **asterisk-amr** (this repository) (branch `asterisk-24`) | AMR and AMR-WB: transcoding and pass-through, the complete RFC 4867 payload format, redundancy and CMR rate adaptation |
| [asterisk-evs](https://github.com/gongsearch/asterisk-evs) (branch `asterisk-24`) | 3GPP EVS (the VoLTE codec): transcoding and pass-through, channel-aware mode, CMR, EVS AMR-WB IO <-> AMR-WB |
| [asterisk-opus](https://github.com/gongsearch/asterisk-opus) (branch `asterisk-24`) | open-source Opus transcoding with libopus 1.6: FEC, DRED, deep PLC, FEC adapted to the reported loss |
| [asterisk-plc](https://github.com/gongsearch/asterisk-plc) | packet loss concealment for G.711 and G.722 |
| [asterisk-codec-align](https://github.com/gongsearch/asterisk-codec-align) | re-INVITEs bridged call legs to a common codec, so Asterisk does not transcode; comfort noise for DTX legs, RTCP quality samples |
| [asterisk-hd-voice](https://github.com/gongsearch/asterisk-hd-voice) | `compile.sh`: builds, tests and installs Asterisk 24 with all five |

**Packet loss across the set:** every decoder conceals lost packets itself (no jitter buffer needed), so
Asterisk's `genericplc` can stay off.

| Codec | Recovery and concealment |
|---|---|
| Opus | in-band FEC of the next packet, then Deep REDundancy (DRED, up to 1 s from later packets), then the neural deep PLC of libopus; the FEC strength follows the loss the peer reports via RTCP |
| EVS | redundant frames (switched on by the reported loss; partial copies of a peer's channel-aware mode are used), then the concealment of the 3GPP decoder; comfort noise in DTX pauses |
| AMR, AMR-WB | redundant frames (RFC 4867, switched on by the reported loss), then the concealment of the OpenCORE decoder; CMR asks the peer for a lower bit rate (against congestion) |
| G.711, G.722 | waveform substitution in the spirit of ITU-T G.711 Appendix I, at 8 and 16 kHz |

Which protection pays off at which loss was measured with ViSQOL: [measured speech quality](https://github.com/gongsearch/asterisk-hd-voice#measured-speech-quality).

## What this repository contains

| File | Purpose |
|---|---|
| `codec_amr.patch` | Asterisk core: the formats `amr` and `amrwb`, sample counting, the RTP payload conversion in `res_rtp_asterisk` (canonical form, redundancy, several frames per packet) |
| `build_tools.patch` | `configure`/menuselect checks for OpenCORE AMR and the VisualOn AMR-WB encoder |
| `codecs/codec_amr.c` | the transcoding module (AMR/AMR-WB <-> signed linear) |
| `res/res_format_attr_amr.c` | the SDP parameters (`fmtp`) and their negotiation |
| `include/asterisk/amr.h` | one RTP payload parser/packer for all RFC 4867 configurations |
| `tests/` | unit tests and live tests against a running Asterisk |

## Features

**Codecs and SDP**
* AMR (8 kHz, 8 modes, 4.75–12.2 kbit/s) and AMR-WB (16 kHz, 9 modes, 6.6–23.85 kbit/s), pass-through and
  transcoding (OpenCORE AMR decoders and AMR-NB encoder, VisualOn AMR-WB encoder – recommended from git with the
  overflow fix, see [Installing](#installing)).
* All RFC 4867 SDP parameters are negotiated; the configuration of a call leg is taken from the peer's SDP
  (also from peers that change the parameters in their answer), and the SDP answer echoes them unchanged
  (RFC 4867 8.3.1).

**RTP payload format – complete RFC 4867**
* Octet-aligned and bandwidth-efficient mode, frame CRC (a frame with a CRC mismatch is concealed), robust
  sorting, interleaving (de-interleaving buffer; Asterisk sends ILL=ILP=0, valid for every `interleaving`).
* **Canonical form inside Asterisk:** `res_rtp_asterisk` converts every received payload into one internal form
  and back into the configuration of each call leg when sending, so pass-through between legs with *different*
  `octet-align`, `crc`, `robust-sorting` or `interleaving` works without transcoding.
* Compound payloads (several frames per packet) are decoded completely and counted correctly as samples.
* Length checks: truncated or malformed payloads and reserved frame types are treated as lost instead of being
  read past their end.

**Packet loss**
* Loss detection from the RTP sequence number and timestamp; lost frames are concealed by repeating the last good
  frame for up to 40 ms, then the decoder mutes (OpenCORE's own concealment attenuated the following good frames:
  −0.7 dB at 2 %, −8 dB at 14 % loss).
* Native PLC: interpolated frames of Asterisk's jitter buffer (`JITTERBUFFER()`) are concealed, without
  concealing a gap twice.
* **Sending redundancy (RFC 4867 4.5), adaptive:** while the peer reports loss in its RTCP receiver reports (3 % on,
  1 % off; was 5/2 % before the measurements), every packet also carries the frame before it – unless the peer's
  `max-red` is below 20 ms. Measured with ViSQOL, AMR-WB 23.85 kbit/s: MOS 4.39/4.31/4.19 with redundancy instead of
  4.12/3.98/3.54 at 5/10/20 % random loss ([measurements](https://github.com/gongsearch/asterisk-hd-voice#measured-speech-quality)).
* **Received redundancy, also behind a jitter buffer:** copies of frames already delivered are removed in
  `res_rtp_asterisk`, before a jitter buffer, so it sees ordinary 20 ms packets and the frame of a lost packet arrives
  in time with the next one. Measured behind `JITTERBUFFER(fixed)=60` with 10 % loss: 35.2 dB SNR (per second,
  median) with redundancy, 19.8 dB without.
* **`amr show`** (CLI): what the loss handling did since the module was loaded – lost frames concealed (sequence gaps and frames marked lost), redundant copies skipped, empty jitter-buffer frames filled, malformed packets, the peer's mode requests followed, our CMR requests for a lower mode and loss windows ignored as implausible – and
  the encoders/decoders in use (like `opus show`).

**Modes and packetization**
* The peer's change-mode request (CMR) is applied by the encoder, within the negotiated `mode-set` (a mode
  outside: the next lower mode of the set); `mode-change-period` and `mode-change-neighbor` are enforced
  (RFC 4867 8.1).
* **Change-mode requests to the peer, adaptive:** when we transcode and see 5 % loss or more in the peer's stream
  (10 s windows), our CMR asks the peer for a lower mode – AMR-WB 12.65 / AMR 7.4 kbit/s, within its `mode-set` – to
  take load off a congested link; below 2 % it asks for the highest mode of the set for 2 s, then no request again.
  (AMR has no redundancy mode like EVS, so this helps against congestion, not against pure radio loss.)
* Several frames per packet when the leg's framing is 40 ms or more (the peer's `a=ptime`; pjsip applies it with
  `use_ptime=yes`); a SID/NO_DATA frame (DTX starts) is sent at once.
* DTX/VAD of the encoder (`vad` parameter).

## Installing

The patches touch the core (`main/`), `res/res_rtp_asterisk.c` and the build system, so they have to be re-applied for
every Asterisk update. For Asterisk 13 to 16 use the `master` branch of
[traud/asterisk-amr](https://github.com/traud/asterisk-amr).

    cd /usr/src/
    wget downloads.asterisk.org/pub/telephony/asterisk/asterisk-24.0.0.tar.gz
    tar zxf ./asterisk*
    cd ./asterisk*
    sudo apt --no-install-recommends --assume-yes install autoconf automake build-essential pkg-config libedit-dev libjansson-dev libsqlite3-dev uuid-dev libxslt1-dev xmlstarlet

For transcoding, install the libraries (pass-through alone does not need them):

    sudo apt --assume-yes install libopencore-amrnb-dev libopencore-amrwb-dev libvo-amrwbenc-dev

**Recommended: the VisualOn AMR-WB encoder from git.** The last release, 0.1.3 (2013, what distributions ship), has an
overflow in its 50 Hz high-pass filter (`HP50_12k8`): overdriven input (clipping, a loud speaker into a hot microphone,
loud music on hold) wraps around instead of saturating and gives loud crackle bursts. It is fixed in git (2025-02,
not released). Measured, encode → OpenCORE decode against the input: overdriven speech 1.9 dB SNR with 0.1.3,
10.8 dB with the fix (as normal speech); for normal and full-scale speech the output is bit-identical. Build it
statically and point Asterisk at it after `./configure`:

    git clone https://git.code.sf.net/p/opencore-amr/vo-amrwbenc && cd vo-amrwbenc
    git checkout 884dd247dbeb6b2bd2cd3291c4872de95700291f
    autoreconf -fi && ./configure --prefix=/opt/vo-amrwbenc --disable-shared --with-pic && make && sudo make install
    # in the Asterisk tree, after ./configure:
    sed -i 's|^AMR_WB_ENCODER_INCLUDE=.*|AMR_WB_ENCODER_INCLUDE=-I/opt/vo-amrwbenc/include|; s|^AMR_WB_ENCODER_LIB=.*|AMR_WB_ENCODER_LIB=/opt/vo-amrwbenc/lib/libvo-amrwbenc.a -Wl,--exclude-libs,ALL|' makeopts

OpenCORE AMR 0.1.6 (2022) is current; nothing newer exists.

Apply the patches:

    git clone --branch asterisk-24 https://github.com/gongsearch/asterisk-amr.git
    cp --verbose --recursive ./asterisk-amr/codecs ./asterisk-amr/include ./asterisk-amr/res ./
    patch -p0 <./asterisk-amr/codec_amr.patch
    patch -p0 <./asterisk-amr/build_tools.patch

(`opencore-amr.patch` is a fix for the OpenCORE library 0.1.3 itself; current distributions ship 0.1.6, which does not
need it.) asterisk-evs can be applied before or after these patches.

Build:

    ./bootstrap.sh
    ./configure
    make menuselect.makeopts
    ./menuselect/menuselect --enable-category MENUSELECT_CORE_SOUNDS   # slin16 for transcoding
    make
    sudo make install

If your `modules.conf` uses `autoload=no`, add:

    load => res_format_attr_amr.so
    load => codec_amr.so

and allow the codecs on your endpoints, for example `allow = amrwb,g722,alaw` in `pjsip.conf`.

## Tests

`tests/` contains the tests used for this branch:

* `test_amr.c` – unit tests of `amr.h` against OpenCORE/VisualOn and an independent reference packer (all
  configurations, 1–4 frames, every truncation, CRC errors in class A/B bits); build with
  `-fsanitize=address,undefined`.
* `test_mode_change.sh` – unit test of the encoder's mode rules (`mode-set`, `mode-change-period`,
  `mode-change-neighbor`).
* `plc_test.c` – compares loss concealment variants.
* `gen_pkts.c`, `sip_amr_test.py`, `uas.py`, `ana.py`, `check_rx.c`, `passthrough_test.sh` – live tests against a running
  Asterisk (negotiation, decoding with loss, sending, pass-through between legs with different configurations); see the
  comments at the top of each file. `gen_pkts … red` writes a stream with redundancy; `sip_amr_test.py` drops single
  packets or bursts (`AMR_TEST_BURST`, `AMR_TEST_DROP_UNTIL`), sends RTCP receiver reports with a claimed loss
  (`AMR_TEST_RR_LOSS`), offers another `a=ptime` (`AMR_TEST_SDP_PTIME`), records received RTP with its timestamps
  (`AMR_TEST_RX`, `AMR_TEST_RX_TS`) and has variants for EVS, G.722, G.711 and Opus.
* `isolated_load.sh` – load a changed `codec_amr.so` in a throw-away Asterisk instance first. Pitfall: the translator
  cost calculation feeds sample frames without timing information, so all loss/reordering logic only applies to frames
  from RTP.

## What is still missing

* Multi-channel sessions (`channels` > 1) – Asterisk is mono anyway.
* The frame CRC was implemented literally after RFC 4867 4.4.2.1 and verified against an independent implementation, but
  not against a third-party device.

## Background (from the original README)

To add a codec for SIP/SDP (m=, rtpmap and fmtp), you create a format module in Asterisk. However, this requires both call
legs to support AMR (pass-through only): if one leg does not support AMR, the call has no audio, and the pre-recorded voice
and music files of Asterisk cannot be heard, because they are not in AMR but in slin. Therefore, this repository adds not
just a format module for AMR and AMR-WB but a transcoding module as well.

This is an implementation of IETF [RFC 4867](http://tools.ietf.org/html/rfc4867). Sometimes, AMR is called AMR Narrowband
(AMR-NB). AMR Wideband (ITU-T Recommendation G.722.2) is sometimes abbreviated W-AMR. GSMA Mobile HD Voice is AMR-WB.
Research papers comparing AMR and AMR-WB with other audio codecs:
[InterSpeech 2010](http://research.nokia.com/files/public/%5B12%5D_Interspeech%202010_Voice%20Quality%20Evaluation%20of%20Recent%20Open%20Source%20Codecs.pdf),
[ICASSP 2010](http://research.nokia.com/files/public/%5B11%5D_ICASSP2010_Voice%20Quality%20Evaluation%20of%20Various%20Codecs.pdf),
[InterSpeech 2011](http://research.nokia.com/files/public/%5B16%5D_InterSpeech2011_Voice_Quality_Characterization_of_IETF_Opus_Codec.pdf).

The original repository was created for Nokia mobile phones with AMR (since 2006) and AMR-WB (since 2009) in VoIP/SIP. For
older Asterisk versions with AMR only, see the patches for [Asterisk 11](http://gist.github.com/airend/ad78f1ea0a3e6c13d230)
and [Asterisk 1.8](http://sourceforge.net/projects/asterisk-amr/files/).

## Credits and license

* **Alexander Traud** wrote the original patches and the transcoding module
  ([traud/asterisk-amr](https://github.com/traud/asterisk-amr)); this repository is based on that work.
* From the original: the teams of the Android Open Source Project (AOSP), OpenCORE AMR, Debian Multimedia and Ubuntu
  for the libraries; the Asterisk team, whose architecture made the module possible in one working day;
  [Sean Bright](http://github.com/seanbright/asterisk-opus/) provided the starting point with his Opus patch;
  [Юрий Остапчук](http://code.google.com/p/fs-mod-opencore-amr/source/browse/mod_opencore_amr/mod_opencore_amr.c)
  provided a code example for the bandwidth-efficient mode.

Released into the public domain like the original, see [LICENSE](LICENSE) (Unlicense). The AMR codec libraries
(OpenCORE AMR, VisualOn AMR-WB encoder) have their own licenses; AMR and AMR-WB are subject to patents – check whether
your use of the transcoding module is permitted.
