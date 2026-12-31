# Viewers run on the host

This decision revises docs/adr/0018-prebuilt-tools-of-the-deps-image.md.
The deps image carried tev, its window libraries and Mesa, to show images on
the host's display. It now carries no image viewer and no movie player.
A developer who wants tev or mpv installs them on the host.

## Why

A viewer is a program for a person at a display, and the display is the
host's. The image carried tev for that one use, with everything a window
needs:

- tev's AppImage, built with GCC, outside the rules of `/opt/umbra`;
- the X11, Wayland, xkbcommon and OpenGL libraries, libdecor and a cursor
  theme;
- Mesa, whose software renderer drew tev's window, because the NVIDIA
  driver's OpenGL hung creating it;
- two variables of the devcontainer that chose that renderer.

A movie player would have added more. mpv plays the AV1 movies that
`umbra encode` writes. Built against umbra's FFmpeg, it needs an AV1
decoder, libavfilter, libswscale and libplacebo. The decoder would enter the
libraries the release ships
(docs/adr/0028-movies-are-encoded-by-ffmpeg-with-libaom.md).
Ubuntu's mpv brings a second FFmpeg, and a libplacebo that needs the GCC
runtime.

On the host, each viewer is the host's own build. It draws with the host's
GPU, on the host's display, with no forwarding. CI never opens a window,
and no longer pulls the window stack.

## The decision

- The deps image carries no image viewer and no movie player. Its
  Dockerfile has no tev stage, no window libraries and no Mesa. The
  devcontainer sets no OpenGL variables.
- tev and mpv are optional tools of the host. `CONTRIBUTING.md` says how to
  install them, and how to use them on the files of `output/`.
- umbra in a container streams frames to a tev on the host over TCP, as
  `apps/umbra/README.md` says.
- The image keeps `xclip` and `xauth`: they give the programs in the
  terminal a clipboard on the forwarded X11 display.
- The rule of docs/adr/0018-prebuilt-tools-of-the-deps-image.md stays for a
  tool a developer runs in the image. A viewer is not such a tool.

## Consequences

- The deps image is smaller, and pulls no window stack.
- `forge deps --check-downloads` no longer watches tev, and
  `third_party/versions.md` no longer lists it or its window libraries.
- A developer installs tev and mpv once per host, from the host's packages
  or the projects' releases. Without them, nothing in umbra's build or
  tests changes.
- The files of `output/` are the workspace's, which the devcontainer shares
  with the host, so the host's viewers open them where they are.
