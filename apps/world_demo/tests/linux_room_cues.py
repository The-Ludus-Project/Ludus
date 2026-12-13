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
    """Sum absolute samples in 10 ms windows starting every 2 ms."""
    samples = array("h", data)
    parts = [sum(map(abs, samples[i * rate // 500:(i + 1) * rate // 500]))
             for i in range(len(samples) * 500 // rate)]
    return [sum(parts[i:i + 5]) for i in range(len(parts) - 4)]


def check_output(data, phrases):
    # Mixer and server conversion change sample rates, level and startup latency.
    # Locate each full speech envelope in order. The offline test checks exact samples.
    signal = envelope(data, 48000)
    for name in phrases:
        with wave.open(str(ROOT / "apps/world_demo/room-cues" / name)) as sound:
            reference = envelope(sound.readframes(sound.getnframes()), sound.getframerate())[::5]
        energy = sum(value * value for value in reference)
        width = len(reference) * 5
        best = 0.0
        end = 0
        for start in range(len(signal) - width + 1):
            segment = signal[start:start + width:5]
            norm = math.sqrt(energy * sum(value * value for value in segment))
            if norm:
                score = sum(a * b for a, b in zip(segment, reference)) / norm
                if score > best:
                    best = score
                    end = start + width
        print(f"{name} monitor envelope similarity {best:.3f}", flush=True)
        # With these fixed clips the closest wrong bearing scores below 0.98.
        if best < 0.985:
            raise RuntimeError(f"Missing or incorrect {name} on the isolated playback monitor")
        signal = signal[end:]


def exercise(env, runtime, mode, mark, key, code, labels):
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
                # The player reads physical evdev codes. A symbol-only virtual
                # keyboard can assign arbitrary codes to Right and L.
                subprocess.run(["xdotool", "mousemove", "200", "200", "sleep", "1", "keydown", key, "sleep", "0.15",
                                "keyup", key, "sleep", "5"], env=env, check=True, timeout=15)
                subprocess.run(["swaymsg", '[app_id="ludus"] kill'], env=env, check=True, timeout=10)
                if game.wait(timeout=15) != 0:
                    raise RuntimeError(f"{mode} player failed")
            finally:
                trace = log.read_text(errors="replace")
                for line in trace.splitlines():
                    if "Room " in line or "unavailable" in line or "ERROR" in line or "wl_keyboard" in line:
                        print(line, flush=True)
    if not re.search(rf"wl_keyboard[@#]\d+\.key\([^\n]*, {code}, 1\)", trace):
        raise RuntimeError(f"Wayland did not deliver {key} as evdev {code}")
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
    env = dict(os.environ, XDG_RUNTIME_DIR=str(runtime), WLR_BACKENDS="x11",
               WLR_RENDERER="pixman", VK_DRIVER_FILES=str(driver), PULSE_SERVER=f"unix:{socket}",
               PULSE_SINK="pilot", PULSE_RUNTIME_PATH=str(runtime / "pulse"))
    config = runtime / "sway.conf"
    config.write_text('xwayland disable\nseat seat0 fallback true\n'
                      'default_floating_border none\nfor_window [app_id="ludus"] floating enable\n'
                      'output X11-1 mode 1280x960 scale 1\n')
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
            exercise(env, runtime, "scan", "room.world.json", "Right", 106, [("post", "east")])
            exercise(env, runtime, "list", "split.world.json", "l", 38, [("exit-a", "east"), ("post", "north")])


if __name__ == "__main__":
    # Keep synthetic input on a private display, including when invoked locally.
    if len(sys.argv) == 1:
        subprocess.run(["xvfb-run", "-a", "-s", "-screen 0 1280x960x24",
                        sys.executable, __file__, "--nested"], check=True)
    elif sys.argv[1:] == ["--nested"]:
        with tempfile.TemporaryDirectory() as directory:
            try:
                run(Path(directory))
            except (OSError, RuntimeError, subprocess.SubprocessError):
                for name in ("sway.log", "pulse.log"):
                    path = Path(directory) / name
                    if path.exists():
                        print(path.read_text(errors="replace")[-2000:], file=sys.stderr)
                raise
