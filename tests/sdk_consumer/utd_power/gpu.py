"""One-shot LUSL dispatch. Read only the last reduction tile unless auditing the frozen snapshot."""

import shutil
import subprocess

import numpy as np
import wgpu

TILE = 64
ROW_BYTES = 4 * np.dtype("f").itemsize


class Device:
    def __init__(self, sdk, output, compiler, shader):
        adapter = wgpu.gpu.request_adapter_sync()
        self.info = dict(adapter.info)
        self.device = adapter.request_device_sync()
        self.pipelines = {}
        # Resolve the same declarations and UTD implementation as an installed graph.
        stage = output / "shaders"
        shutil.copytree(sdk / "lib/cmake/Ludus/shaders", stage)
        shutil.copyfile(shader, stage / shader.name)
        lowered = output / "measure.slang"
        subprocess.run([sdk / "bin/luslc", "lower", "--root", stage, "--style", "strict",
                        shader.name, "--output", lowered], check=True, timeout=120)
        for entry in ("Measure", "Reduce"):
            binary = output / (entry + ".spv")
            subprocess.run([compiler, lowered, "-entry", entry,
                            "-stage", "compute", "-target", "spirv", "-profile", "sm_6_0",
                            "-I", stage, "-o", binary], check=True, timeout=120)
            module = self.device.create_shader_module(code=binary.read_bytes())
            self.pipelines[entry] = self.device.create_compute_pipeline(layout="auto", compute={"module": module})

    def submit(self, probes, revision):
        """Keep the producing revision and buffers together until the host consumes the readback."""
        count = len(probes) - 2
        usage = wgpu.BufferUsage
        source = self.device.create_buffer_with_data(data=probes, usage=usage.STORAGE)
        encoder = self.device.create_command_encoder()

        def dispatch(entry, data, groups, size):
            destination = self.device.create_buffer(size=size * ROW_BYTES, usage=usage.STORAGE | usage.COPY_SRC)
            pipeline = self.pipelines[entry]
            bindings = self.device.create_bind_group(
                layout=pipeline.get_bind_group_layout(0),
                entries=[{"binding": index, "resource": {"buffer": buffer}}
                         for index, buffer in enumerate((data, destination))])
            compute = encoder.begin_compute_pass()
            compute.set_pipeline(pipeline)
            compute.set_bind_group(0, bindings)
            compute.dispatch_workgroups(groups)
            compute.end()
            return destination

        raw = dispatch("Measure", source, (count + TILE - 1) // TILE, count)
        partial = raw
        while count > 1:
            count = (count + TILE - 1) // TILE
            partial = dispatch("Reduce", partial, count, count)
        queue = self.device.queue
        queue.submit([encoder.finish()])

        def read(current_revision, *, snapshot=False):
            total = np.frombuffer(queue.read_buffer(partial), dtype="f").astype("d")
            rows = None
            if snapshot:
                rows = np.frombuffer(queue.read_buffer(raw), dtype="f").reshape(-1, 4).astype("d")
            return ("Current" if current_revision == revision else "Previous"), total, rows

        return read
