# Explode-and-compress video

Renders a ~34 s video of the Wormhole node from `wormhole_node.blend`: the big node (Pi Zero 2 W,
LiPo, Heltec, CC1101, IR board) opens up, every part is labelled, the boards come apart, the small
LoRa-only node opens too, then both snap back together and a LoRa link pulses between them.

The script adds the animation, labels and camera path on top of the model. It does not edit the
`.blend` itself.

    blender -b wormhole_node.blend --python build_video.py -- --stills 100,200,340,470,640,760   # half-size previews
    blender -b wormhole_node.blend --python build_video.py -- --render                            # all 820 frames
    python encode.py                                                                              # frames/ -> wormhole_explode.mp4

- Tested with Blender 5.2 (EEVEE), 1280x720, 24 fps. Frames go to `frames/` and previews to `stills/`
  (both ignored by git); the edited scene is saved as `wormhole_video.blend`.
- `encode.py` needs `pip install imageio-ffmpeg` (it ships its own ffmpeg).
- The labels describe the model: CC1101 and a 30 mm 868 MHz antenna. Edit the `label(...)` calls near
  the middle of `build_video.py` to match the hardware you actually demo.
- Timeline constants (`T_MACRO`, `T_MICRO`, `T_C_MACRO`, `T_SQUASH`) and the `SHOTS` list set the pacing.
