"""Encode the rendered PNG sequence into an mp4 (uses the ffmpeg bundled with imageio-ffmpeg)."""
import imageio_ffmpeg, subprocess, os
here = os.path.dirname(os.path.abspath(__file__))
out = os.path.join(here, "wormhole_explode.mp4")
subprocess.run([imageio_ffmpeg.get_ffmpeg_exe(), "-y", "-framerate", "24", "-i",
                os.path.join(here, "frames", "f_%04d.png"), "-c:v", "libx264", "-pix_fmt", "yuv420p",
                "-crf", "17", "-preset", "slow", "-movflags", "+faststart", out], check=True)
print(out, os.path.getsize(out) // 1024, "KB")
