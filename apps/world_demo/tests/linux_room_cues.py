"""Check synthetic room requests in a private Wayland session and PulseAudio monitor."""
from array import array
import math
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import wave

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/sdk_consumer/wayland"))
from validate import presented, running, wait_for


def envelope(data, rate):
    """Mean absolute signal over 10 ms windows, including at 22.05 kHz."""
    samples = array("h", data)
    return [sum(map(abs, samples[i * rate // 100:(i + 1) * rate // 100]))
            for i in range(len(samples) * 100 // rate)]


def check_output(data, phrases):
    # Mixer and server conversion change sample rates, level and startup latency.
    # Locate each full speech envelope in order. The offline test checks exact samples.
    signal = envelope(data, 48000)
    for name in phrases:
        with wave.open(str(ROOT / "apps/world_demo/room-cues" / name)) as sound:
            reference = envelope(sound.readframes(sound.getnframes()), sound.getframerate())
        energy = sum(value * value for value in reference)
        width = len(reference)
        best = 0.0
        end = 0
        for start in range(len(signal) - width + 1):
            segment = signal[start:start + width]
            norm = math.sqrt(energy * sum(value * value for value in segment))
            if norm:
                score = sum(a * b for a, b in zip(segment, reference)) / norm
                if score > best:
                    best = score
                    end = start + width
        print(f"{name} monitor envelope similarity {best:.3f}", flush=True)
        if best < 0.93:
            raise RuntimeError(f"Missing or incorrect {name} on the isolated playback monitor")
        signal = signal[end:]


def exercise(env, runtime, mode, mark, key, labels):
    log = runtime / f"{mode}.log"
    output = runtime / f"{mode}.raw"
    player = ["stdbuf", "-oL", "./ludus_world_demo", "--level-pack", "rooms.lupak",
              mark, "--room-cues", mode, "--cue-companion", "active"]
    monitor = ["parec", "--device=pilot.monitor", "--format=s16le", "--channels=1",
               "--rate=48000", "--latency-msec=20", "--raw"]
    with running(monitor, env, output) as recorder:
        wait_for(lambda: output.stat().st_size > 0, recorder, "isolated monitor samples")
        with running(player, dict(env, WAYLAND_DEBUG="client"), log) as game:
            try:
                wait_for(lambda: presented(log.read_text(errors="replace"), 960, 640),
                         game, f"{mode} presentation")
                subprocess.run(["wtype", "-s", "1000", "-P", key, "-s", "150", "-p", key,
                                "-s", "5000"], env=env, check=True, timeout=15)
                subprocess.run(["swaymsg", '[app_id="ludus"] kill'], env=env, check=True, timeout=10)
                if game.wait(timeout=15) != 0:
                    raise RuntimeError(f"{mode} player failed")
            finally:
                trace = log.read_text(errors="replace")
                for line in trace.splitlines():
                    if "Room " in line or "unavailable" in line or "ERROR" in line:
                        print(line, flush=True)
    events = re.findall(r"Room cue world=(\d+) tick=(\d+) id=([\w-]+) bearing=(\w+) "
                        r"mixed=(true|false) marker=(true|false) frame=(\d+)", trace)
    expected = [(name, bearing, active, active) for name, bearing in labels for active in ("true", "false")]
    if [event[2:6] for event in events] != expected or len({event[:2] for event in events}) != 1:
        raise RuntimeError(f"Incorrect {mode} cue or marker sequence: {events}")
    frames = [int(event[-1]) for event in events]
    if frames != sorted(frames) or any(a >= b for a, b in zip(frames[::2], frames[1::2])):
        raise RuntimeError(f"Invalid {mode} playback intervals: {frames}")
    check_output(output.read_bytes(), [f"{name.removesuffix('-a')}-{bearing}.wav" for name, bearing in labels])


def run(runtime):
    driver, = Path("/usr/share/vulkan/icd.d").glob("lvp_icd*.json")
    socket = runtime / "pulse-native"
    env = dict(os.environ, XDG_RUNTIME_DIR=str(runtime), WLR_BACKENDS="headless",
               WLR_RENDERER="pixman", VK_DRIVER_FILES=str(driver), PULSE_SERVER=f"unix:{socket}",
               PULSE_SINK="pilot", PULSE_RUNTIME_PATH=str(runtime / "pulse"))
    config = runtime / "sway.conf"
    config.write_text('xwayland disable\nseat seat0 fallback true\n'
                      'default_floating_border none\nfor_window [app_id="ludus"] floating enable\n'
                      'output HEADLESS-1 mode 1280x960 scale 1\n')
    # No system sources, microphones or speakers are loaded in this server.
    pulse = ["pulseaudio", "-n", "--daemonize=no", "--exit-idle-time=-1",
             "--load=module-null-sink sink_name=pilot rate=48000",
             f"--load=module-native-protocol-unix socket={socket}"]
    with running(pulse, env, runtime / "pulse.log") as server:
        wait_for(socket.is_socket, server, "private PulseAudio socket")
        with running(["sway", "-c", str(config)], env, runtime / "sway.log") as compositor:
            ipc = wait_for(lambda: next(runtime.glob("sway-ipc*.sock"), None), compositor, "Sway IPC")
            display = wait_for(lambda: next((p for p in runtime.glob("wayland-*") if p.is_socket()), None),
                               compositor, "Sway display")
            env.update(SWAYSOCK=str(ipc), WAYLAND_DISPLAY=display.name)
            exercise(env, runtime, "scan", "room.world.json", "Right", [("post", "east")])
            exercise(env, runtime, "list", "split.world.json", "l", [("exit-a", "east"), ("post", "north")])


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as directory:
        run(Path(directory))
