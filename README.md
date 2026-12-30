# XRE Better Passthrough

Magisk module and 2D app for the VIVE XR Elite, system build 13028 (Android 12). Three passthrough modes, switched live:

| Mode | Picture | Depth |
|---|---|---|
| Stock | colour camera | HTC's |
| Infrared | the four tracking cameras, black and white | new stereo engine |
| Colour + IR depth | colour camera | new stereo engine |

**Night vision** (infrared and colour modes) lights the headset's infrared dot projector while the passthrough is drawn **and** the room is too
dark for the cameras alone, controllers in hand or not. Darkness is judged on the exposure the projector never lights. In the dark it shows hands, faces and a desk in infrared mode; walls a few metres away barely.

- The orders use HTC's room-scanning pattern and go through HTC's own function, with its limits in place (6.25 flashes a second at that power,
  0.776 mW on average; the module asks for 5: the chip once cut at just 6.25) and the laser's protection chip untouched. So the projector cannot follow the cameras' 75 pictures a second.
- No flicker: with light in the room only pictures without the flash are shown (50 a second); in the dark only those with it (5 a second), each
  quickly faded into the next and turned to follow the head. Moving things therefore step in the dark.
- In the dark up to four lit pictures are stacked (`native/src/night.cpp`), each turned with the head; what moved starts again. Then a Wiener
  filter, and an exposure worked out place by place, as a hand gets fifty times the light of a wall. The depth uses these pictures too.
- What is left is the light itself: the flashes are already at HTC's highest power and longest time, and a metre away they add about one gray
  level in 255. Hands and near things show, the rest stays dark and grainy. A diffuse 850 nm LED lamp, of the kind made for security
  cameras, should do far better: the ordinary infrared mode then has the light it needs (not tried).
- If the protection chip ever cuts the laser (`laser_cuts` in `ctl.sh status`), **only a full restart of the headset** brings it back, for HTC's
  room scan too. HTC's driver goes on reporting the power as applied meanwhile.

With the controllers on, one exposure in three only shows their LEDs: pictures are chosen by their real exposure, never by their place in
the camera's cycle.

Nothing runs while no passthrough is drawn: no depth, no copies, no projector.

## How it works

HTC's passthrough lives in the tracking service `com.htc.vr.device.ser`. Its renderer draws a 108 x 108 half-sphere mesh, asks
`libscene_api.so` for one depth per vertex, and projects the colour camera on it. Stock depth already comes from the infrared cameras, but from
sparse points, smoothed into a blob.

The module puts its own `libscene_api.so` in front of HTC's (kept, renamed, as a dependency):

- `native/src/main.cpp`: copies the infrared frames on their way to the tracking, runs the depth 25 times a second, answers the renderer. With no
  depth newer than 0.4 s, the frame stays stock.
- `native/src/depth.cpp`: the stereo engine of [Quest1-SteamOS](https://github.com/nicolas-riera/Quest1-SteamOS) (MIT, `native/third_party/quest1`)
  set up for this headset's front pair (12.9 cm apart), with its factory calibration.
- `native/src/ir_render.cpp`: infrared mode, the same mesh textured with the four infrared cameras.

The depth takes 10 ms per run and a quarter of a core; the stock depth is paused meanwhile, so the service uses about as much CPU as before
(measured on a desk: 174 % of a core stock, 176 % infrared, 182 % colour). A depth is 20 ms old when ready, against 67 ms for the stock one at display.
GPU, same scene, three alternating series: 83 % stock, 77 % infrared, 83 % colour.

## Install

Flash `out/xre_better_passthrough.zip` in Magisk (it installs the app too), restart, open **Better Passthrough** and allow root access.

By hand, as root: `sh /data/adb/modules/xre_better_passthrough/ctl.sh status | mode <0-2> | night <0-1> | gain <20-400> | reset`

## Safeguards

- Nothing is written to `/vendor`. The module only mounts if HTC's library has the expected SHA-256.
- Three starts of the service within two minutes, or three boots in a row that were not confirmed: stock passthrough.
- To remove it: Magisk, or `adb shell "su -c 'touch /data/adb/modules/xre_better_passthrough/disable'"` and restart.

## Build

`sh native/build.sh`, `sh app/build.sh`, `python tools/make_zip.py` (Git Bash; an Android NDK, SDK and JDK, by default those of Unity 6).
`tools/dev_push.sh` tries a library without a restart, `tools/shot.sh` saves what the renderer draws, `tools/raw.sh` the infrared pictures,
`tools/dots.sh` measures the projector's light in them. `sh native/build.sh night` builds a tool that runs the night picture on
recorded frames (`setprop debug.passthrough.xrebp.rec <n>` records the next 40 in the dark).
