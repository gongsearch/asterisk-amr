# Asterisk patch for AMR and AMR-WB

> **This is a fork of [traud/asterisk-amr](https://github.com/traud/asterisk-amr), ported to Asterisk 24
> and extended** (branch `asterisk-24`): compound payloads, redundancy, loss concealment, length checks,
> and the complete RFC 4867 payload format including frame CRC, robust sorting and interleaving.
> See [Changes in this fork](#changes-in-this-fork). Tested with Asterisk 24.0.0 only.

To add a codec for SIP/SDP (m=, rtmap, and ftmp), you create a format module in Asterisk: `codec_amr.patch` (for m= and rtmap) and `res/res_format_attr_amr.c` (for fmtp). However, this requires both call legs to support AMR (pass-through only). If one leg does not support AMR, the call has no audio. Or, if you use the pre-recorded voice and music files of Asterisk, these files cannot be heard, because they are not in AMR but in slin. Therefore, this repository adds not just a format module for the audio-codecs AMR and AMR-WB but a transcoding module as well: `codecs/codec_amr.c`.

This is an implementation of IETF [RFC 4867](http://tools.ietf.org/html/rfc4867). Sometimes, AMR is called AMR Narrowband (AMR-NB). AMR Wideband (ITU-T Recommendation G.722.2) is sometimes abbreviated W-AMR ([GSA](http://www.gsacom.com/hdvoice/)). GSMA Mobile [HD Voice](https://www.youtube.com/playlist?&list=PLj1MyDu3jckpSciPQ1Max0W6HDSaY8-n4) is AMR-WB. Research papers comparing AMR and AMR-WB with other audio codecs: [InterSpeech 2010](http://research.nokia.com/files/public/%5B12%5D_Interspeech%202010_Voice%20Quality%20Evaluation%20of%20Recent%20Open%20Source%20Codecs.pdf), [ICASSP 2010](http://research.nokia.com/files/public/%5B11%5D_ICASSP2010_Voice%20Quality%20Evaluation%20of%20Various%20Codecs.pdf), [InterSpeech 2011](http://research.nokia.com/files/public/%5B16%5D_InterSpeech2011_Voice_Quality_Characterization_of_IETF_Opus_Codec.pdf). Further [examples…](http://www.voiceage.com/Audio-Samples-Listening-Room.html)

The original patch was for Asterisk 13. If you use an older version of Asterisk, and AMR without AMR-WB is sufficient in your case, please, have a look at those patches:

* [Asterisk 11…](http://gist.github.com/airend/ad78f1ea0a3e6c13d230)
* [Asterisk 1.8…](http://sourceforge.net/projects/asterisk-amr/files/)

## Installing the patch

This branch was tested with Asterisk 24.0.0 (Debian 13, x86_64). The patches touch the core (`main/`), `res/res_rtp_asterisk.c` and the build system, so they have to be re-applied for every Asterisk update. For Asterisk 13 to 16 use the `master` branch of [traud/asterisk-amr](https://github.com/traud/asterisk-amr).

    cd /usr/src/
    wget downloads.asterisk.org/pub/telephony/asterisk/asterisk-24.0.0.tar.gz
    tar zxf ./asterisk*
    cd ./asterisk*
    sudo apt --no-install-recommends --assume-yes install autoconf automake build-essential pkg-config libedit-dev libjansson-dev libsqlite3-dev uuid-dev libxslt1-dev xmlstarlet

Install libraries:

If you do not want transcoding but pass-through only (because of license issues) please, skip this step. To support transcoding, you’ll need to install OpenCORE AMR, for example in Debian/Ubuntu:

    sudo apt --assume-yes install libopencore-amrnb-dev libopencore-amrwb-dev libvo-amrwbenc-dev

Apply all patches:

    git clone --branch asterisk-24 https://github.com/gongsearch/asterisk-amr.git
    cp --verbose --recursive ./asterisk-amr/codecs ./asterisk-amr/include ./asterisk-amr/res ./
    patch -p0 <./asterisk-amr/codec_amr.patch
    patch -p0 <./asterisk-amr/build_tools.patch

(`opencore-amr.patch` is a fix for the OpenCORE library 0.1.3 itself; current distributions ship 0.1.6, which does not need it.)

Run the bootstrap script to re-generate configure:

    ./bootstrap.sh

Configure your patched Asterisk:

    ./configure

Enable slin16 in menuselect for transcoding, for example via:

    make menuselect.makeopts
    ./menuselect/menuselect --enable-category MENUSELECT_CORE_SOUNDS

Compile and install:

    make
    sudo make install

If your `modules.conf` uses `autoload=no`, add:

    load => res_format_attr_amr.so
    load => codec_amr.so

and allow the codecs on your endpoints, for example `allow = amrwb,g722,alaw` in `pjsip.conf`.

## Testing
You can test AMR-WB out of the box using

A.  (Google Android) [CSipSimple](http://play.google.com/store/apps/details?id=com.csipsimple)

B.  (Google Android) [CounterPath Bria](http://play.google.com/store/apps/details?id=com.bria.voip)

C.  (Apple iOS) [CounterPath Bria](http://itunes.apple.com/app/bria-iphone-edition-voip-softphone/id373968636)

D.  (Windows Phone 8) [Linphone](http://www.windowsphone.com/s?appId=99661466-8c5c-489b-a567-569c1f480d29)

On ingress, this module supports the octet-aligned mode and the bandwidth-efficient mode. Currently on egress, only the bandwidth-efficient mode is advertised when transcoding. However, if the originating party supports AMR, it’s mode is passed transparently. Because Linphone supports only the octet-aligned mode, but does not honor the line `fmtp` in SDP, the mode is not negotiated correctly and ingress calls create distorted audio in Linphone. This bug is reported to the Linphone team. However, these VoIP/SIP clients offer G.722 and Opus, which should be used for wide-band audio instead. G.722 transcoding is build into Asterisk already. Opus can be [added as transcoding module…](http://github.com/seanbright/asterisk-opus/)

Actually, this repository was created for Nokia Mobile Phones which support AMR (since the year 2006) and AMR-WB (since the year 2009) in VoIP/SIP, like:

* [Nokia Asha 503](http://www.gsmarena.com/nokia_asha_503-5794.php) (Asha Software Platform),
* [Nokia 303](http://www.gsmarena.com/nokia_asha_303-4278.php) (Nokia Series 40),
* [Nokia E75](http://www.gsmarena.com/nokia_e75-2688.php) (Symbian/S60), and [Nokia Belle](http://www.gsmarena.com/results.php3?sOSes=5&sOSversions=5400).

## Changes in this fork

Ported to Asterisk 24 (the original patches apply with offsets; `build_tools.patch` and `codec_amr.patch` were regenerated against 24.0.0) and extended:

* **One RTP payload parser/packer** for both packings in `include/asterisk/amr.h`, shared by the decoder, the sample counting in `main/codec_builtin.c` and `res_rtp_asterisk`.
* **Canonical form inside Asterisk.** `res_rtp_asterisk` converts every received AMR/AMR-WB payload into one internal form (bandwidth-efficient, frames in time order, no CRC/sorting/interleaving) and converts it back into the configuration negotiated for each call leg when sending. Pass-through between call legs with *different* `octet-align`, `crc`, `robust-sorting` or `interleaving` therefore works without transcoding; the native RTP bridge forwards packets unchanged only when both legs use the same configuration.
* **Complete RFC 4867 payload format:** octet-aligned and bandwidth-efficient mode, frame CRC (frames with a CRC mismatch get Q=0 and are concealed), robust sorting, interleaving (de-interleaving buffer; Asterisk itself sends ILL=ILP=0, which is valid for every `interleaving=I`). The SDP answer echoes these parameters unchanged (RFC 4867 8.3.1). The configuration of a call leg is taken from the peer's SDP, which also covers peers that change the parameters in their answer.
* **Compound payloads** (`ptime` > 20, several frames per packet) are decoded completely, also counted correctly as samples; **redundancy** (`max-red`) is handled by RTP timestamp (frames already played are skipped).
* **Length checks:** truncated or malformed payloads and reserved frame types are rejected (treated as lost) instead of being read past their end.
* **Native PLC:** the decoder accepts the interpolated (empty) frames of Asterisk's jitter buffer (`Set(JITTERBUFFER(adaptive)=default)`, module `func_jitterbuffer`) and conceals them, without concealing the same gap twice when the next packet arrives.
* **Loss concealment:** gaps in the RTP sequence numbers are concealed by repeating the last good frame for up to 40 ms, then the decoder mutes. (The OpenCORE concealment alone attenuated the following good frames: −0.7 dB at 2 % and −8 dB at 14 % packet loss with a test tone.)
* A pitfall when changing `codec_amr`: the translator cost calculation feeds sample frames without timing information, so all loss/reordering logic only applies to frames from RTP. Load a changed module first in a throw-away instance: `tests/isolated_load.sh`.

### Related
* [asterisk-evs](https://github.com/gongsearch/asterisk-evs) (branch `asterisk-24`) builds on this branch: 3GPP EVS with the same RTP-layer conversion, and EVS AMR-WB IO <-> AMR-WB without transcoding.
* [asterisk-codec-align](https://github.com/gongsearch/asterisk-codec-align): a module that re-INVITEs internal call legs to a common codec after bridging, so Asterisk does not transcode when both parties share a codec.

### What is still missing
* Multi-channel sessions (`channels` > 1) – Asterisk is mono anyway.
* EVS is not part of this repository.
* The frame CRC was implemented literally after RFC 4867 4.4.2.1 and verified against an independent implementation, but not against a third-party device.
* `mode-change-period`, `mode-change-neighbor` are negotiated but not enforced by the encoder; the encoder follows a change-mode request (CMR) of the peer.

### Tests
`tests/` contains the tests used for this branch:

* `test_amr.c` – unit tests of `amr.h` against OpenCORE/VisualOn and an independent reference packer (all configurations, 1–4 frames, every truncation, CRC errors in class A/B bits); build with `-fsanitize=address,undefined`.
* `plc_test.c` – compares loss concealment variants.
* `gen_pkts.c`, `sip_amr_test.py`, `ana.py`, `check_rx.c`, `uas.py`, `passthrough_test.sh` – live tests against a running Asterisk (negotiation, decoding with loss, sending, pass-through between legs with different configurations). See the comments at the top of each file.

## What was missing in the original (kept for reference)
This transcoding module is shoddy work. Therefore, please, double-check the source of `codecs/codec_amr.c` for any feature you need. For example IETF [RFC 4867](http://tools.ietf.org/html/rfc4867) offers frame CRC, robust sorting and interleaving. If you need this, please, [add](http://help.github.com/articles/using-pull-requests/) that code or [report](http://help.github.com/articles/creating-an-issue/) the device/app which requires this. I simply do not have a testing device for this. Several AMR frames per payload (compound payload) are another issue, for example when FEC or a packetization time (`ptime`) longer than 20 ms are used. The transcoding module works for me and contains everything I need. If you cannot code yourself, however, a feature is missing for you, please, [report](http://help.github.com/articles/creating-an-issue/) and send me at least a testing device.

## Thanks goes to
* teams of the Android Open Source Project (AOSP), OpenCORE AMR, Debian Multimedia, and Ubuntu for providing the libraries.
* Asterisk team: Thanks to their efforts and architecture this AMR module was written in one working day.
* [Sean Bright](http://github.com/seanbright/asterisk-opus/) provided the starting point with his Opus patch.
* [Юрий Остапчук](http://code.google.com/p/fs-mod-opencore-amr/source/browse/mod_opencore_amr/mod_opencore_amr.c) provided an code example for the bandwidth-efficient mode.