![UAC-8 MixEfx for Linux](img.png)

# UAC-8 MixEfx for Linux (Beta)

Unofficial native Linux DSP mixer and control panel for the **ZOOM UAC-8** USB 3.0 audio interface, built in C with GTK+ 3, OpenGL, and ALSA RawMIDI.

## Features
- **Real-Time Hardware DSP Control**: Direct control over Input Gain, +48V Phantom Power, Pad, Hi-Z, Lo-Cut, Phase Invert, Stereo Link, Pan, Faders, Mute/Solo, and FX Send/Return.
- **Custom OpenGL Vector UI**: Hardware-styled faders, rotary knobs, toggle switches, and 8-segment LED peak/level meters rendered smoothly via OpenGL.
- **Multi-Bus Routing & Internal DSP**: Full matrix routing for `MAIN OUT`, `LINE OUT 1-8`, `S/PDIF OUT`, and `ADAT OUT 1-8`, plus onboard Reverb/Delay effect parameters.
- **Hardware Memory & Reset**: Recall and store `MEMORY 1–3` presets directly on the UAC-8 hardware, including Factory Reset support.
- **System Tray Integration**: Minimizes cleanly to the X11 system tray (`GtkStatusIcon`) when closing the window so DSP state stays active in the background.

## Requirements
- Linux with ALSA RawMIDI support (`libasound2-dev`)
- GTK+ 3 (`libgtk-3-dev`)
- OpenGL & Epoxy (`libepoxy-dev`, `libgl-dev`)
- Native ALSA kernel driver supporting ZOOM UAC-8 MIDI control (such as [uac-8_ubuntu_driver_alsa](https://github.com/knmusicstudio/uac-8_ubuntu_driver_alsa))

On Debian / Ubuntu / Linux Mint:
```bash
sudo apt install build-essential libasound2-dev libgtk-3-dev libepoxy-dev libgl-dev
```

## Build & Run
```bash
cd app
make
./uac8-mixefx
```

## Background Persistence (`systemd --user`)
To keep the mixer running in the system tray on login, create `~/.config/systemd/user/uac8-mixefx.service`:

```ini
[Unit]
Description=ZOOM UAC-8 MixEfx Control Panel
After=graphical-session.target sound.target

[Service]
Type=simple
WorkingDirectory=/path/to/uac-8_mixefx_linux_gui/app
ExecStart=/path/to/uac-8_mixefx_linux_gui/app/uac8-mixefx
Restart=on-failure
RestartSec=3

[Install]
WantedBy=graphical-session.target
```

Enable and start the service:
```bash
systemctl --user daemon-reload
systemctl --user enable --now uac8-mixefx.service
```

## Status
**Beta Release** — Core DSP mixing, routing, hardware synchronization, and system tray persistence are functional. Feedback and bug reports are welcome via GitHub Issues.

## Author
**Syo.D** / [KuroNekoMusicStudio](https://knmusicstudio.com)
