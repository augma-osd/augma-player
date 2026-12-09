# augma-player

Augma resident player and desktop test UI for MPEG-TS and ISDB-S3 TLV/MMT.
The macOS app uses AppKit, and the Windows and Linux launchers use FLTK.
Each opens a local recording or stream URL. Augma itself continues to own its OSD.

The desktop launcher accepts a URL or local path, offers a file
chooser, and keeps a recent list with individual removal and Clear All. It
automatically identifies the input format and hides when playback opens;
closing the video returns to the launcher.

Live TLV uses the project's `tlvdemux pipe` converter (built on libaribtlv)
to stream fragmented MP4 to libmpv without transcoding. Local recordings
use the recording timeline and remuxer to reopen playback at a random-access
point without writing a converted copy. On Unix the same
raw input feeds libaribtlv for broadcast events. TS playback uses YADIF
send-field, automatic parity, interlaced frames only (the KonomiTV 60p
profile); source dimensions are retained. This TS filter is not applied to TLV.
Desktop playback allows libmpv to select embedded TS subtitles; in resident
mode Augma renders broadcast subtitles from the sideband instead.
Live TLV input is forwarded to the video converter and parsed for broadcast
sideband on a separate thread. A bounded buffer preserves input order; if the
sideband consumer falls behind, stale sideband data is skipped and the parser
is reset at the next available chunk while video input continues.
For TS with a requested service ID, the libmpv input advertises that
service in the PAT while the broadcast sideband continues to receive the
original transport packets.
For TLV audio, `AUDIO_NEXT` cycles tracks and, for dual-mono components,
stereo, main and secondary channels. Live playback requires a `tlvdemux` pipe
with audio-control support.

## Build

On macOS run `nix-shell --run 'make app'` and open **dist/Augma Player.app**.
The native File menu opens a recording or stream URL. On opening a video,
the player fits its display dimensions (including pixel aspect ratio) to
the display's available area; window resizing preserves that aspect ratio.
The native titlebar and playback controls overlay the video.

On Linux use `nix-shell --run make` for a development build.
Run `build/augma-player-ui` in the development shell; optionally pass the
recording path as its first argument. For Windows see [windows/README.md](windows/README.md).
For a distributable Debian package use a Debian 12 build environment and run
`make deb` there, compiling against Debian's libmpv and Wayland libraries
rather than packaging an executable linked to the Nix store. The package is
written under `dist/`; its architecture follows the Debian build environment.

## Resident interface

Launch `augma-player --resident` with an inherited Unix `SOCK_STREAM` socket
in `AUGMA_CONTROL_FD` speaking `augma-protocol` v1 (`<augma/protocol/player_ctl.h>`).
On startup the supervisor emits `AUGMA_PCTL_HELLO` advertising capabilities
(`RESIDENT | PLAYER_URL | AUDIO_NEXT | VIDEO_RECT | VOLUME | DBCAST_FEED`).
Commands (`PLAY`, `PLAY_URL`, `STOP`, `AUDIO_NEXT`, `VIDEO_RECT`, `VOLUME`,
`FEED_ATTACH`, `FEED_DETACH`) and events (`READY`, `FIRST_FRAME`,
`VIDEO_STALLED`, `VIDEO_RESUMED`, `CLOCK`, `BYTES`, `AUDIO_STATUS`,
`AUDIO_MONO`, `STREAM_ERROR`, `SESSION_ERROR`, `DESKTOP_CLOSED`) use binary
`AugmaCtlHdr` frames with `SCM_RIGHTS` file descriptor passing.

`READY` acknowledges handoff, not video lock. `FIRST_FRAME` refers to
presentation rather than file open. Broadcast caption data goes to Augma over
the attached media-event socket (`<augma/protocol/sideband.h>`); data broadcast
carousels stream over `FEED_ATTACH` via `AugmaFeed` (24 MiB binary cache).
Switching sessions retires the previous input, video and event producer.
Video rectangle changes affect the video surface only (`AUGMA_VRECT_HIDDEN`
clears the video framebuffer to black without altering surface geometry).
Resident volume ramps the protocol's linear Q15 gain over 20 ms through
libmpv's cubic volume scale; desktop controls retain their own volume.

The generic backend reports a fresh libmpv frame after a successful EGL
swap. This is a compositor submission, not a physical-display timestamp.
Live catch-up seeks forward within libmpv's available demux cache when
playback trails the cache end by two seconds. A catch-up resets broadcast
sideband state and rediscovers captions and data. It does not reproduce the
XCode6 decoder's per-queue arrival timer. Live TLV access units are deduplicated
before remuxing; recorded playback preserves the source timeline.
Cache seeking is enabled for live custom-stream inputs so catch-up can use
buffered data even when the underlying stream cannot seek. Live demux
readahead is three seconds so the two-second catch-up threshold is observable.
