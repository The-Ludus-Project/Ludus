#!/usr/bin/env python3
"""Run a self-contained two-reflection transport experiment on a physical GPU."""

import argparse
import hashlib
import json
from pathlib import Path
import struct
import time

import numpy as np
import wgpu

from gpu import ROOT, compile_entry
from layout import CONNECTION_POOL_SIZE
import rough_pair
import rough_pair_connections as connections

GROUP_SIZE = 32
REPLICAS_PER_RECEIVER = 32
LIGHT = np.array([0.26, -0.18], dtype=np.float32)
WIDTH = float(np.float32(0.17))
CURVATURE = float(np.float32(0.85))
HALF_EXTENT = float(np.float32(0.68))
SOURCE_OFFSET = np.array([rough_pair.SOURCE_RECEIVER_OFFSET, 0], dtype=np.float32).astype(np.float64)
PARAMETER_LAYOUT = struct.Struct('<4If3I')
TRANSPORT_SOURCE = (ROOT / 'modules/graphics/renderer/render_graphs/rough_pair_slice'
                    / 'main_shaders/rough_pair_transport.luslh')
SCENE_HEADER = ROOT / 'modules/graphics/renderer/shaders/scene_shader.luslh'
MAX_SAMPLES_PER_LANE = 2**24
ENTRIES = {
    'slice': 'RenderRoughPairSlice',
    'bdpt-mis': 'RenderRoughPairBdpt',
    'shift-mixture': 'RenderRoughPairShift',
    'probe': 'ProbeRoughPair',
    'cached-neighbors': 'RenderRoughPairCache',
    'probe-cache': 'ProbeRoughPairCache',
    'pool-uniform': 'RenderUniformConnections',
    'pool-guided': 'RenderGuidedConnections',
    'probe-connections': 'ProbeConnections',
}
DIRECT_METHODS = ('slice', 'bdpt-mis', 'shift-mixture')
POOL_METHODS = ('pool-uniform', 'pool-guided')
METHODS = (*DIRECT_METHODS, 'cached-neighbors', *POOL_METHODS)


class Compute:
    def __init__(self, output, compiler, luslc):
        adapter = wgpu.gpu.request_adapter_sync(power_preference='high-performance')
        self.adapter = dict(adapter.info)
        if self.adapter['adapter_type'] == 'CPU':
            raise RuntimeError('The rough-pair benchmark requires a physical GPU.')
        self.device = adapter.request_device_sync(required_features=['timestamp-query'])
        self.queue = self.device.queue
        self.parameters = self.device.create_buffer(size=PARAMETER_LAYOUT.size, usage=wgpu.BufferUsage.UNIFORM |
                                                    wgpu.BufferUsage.COPY_DST)
        self.pipelines = {}
        self.hashes = {}
        self.slots = {}
        self.setup_seconds = {}
        for method, entry in ENTRIES.items():
            start = time.perf_counter()
            source = 'rough_pair.lusl'
            if method in ('cached-neighbors', 'probe-cache'):
                source = 'rough_pair_cache.lusl'
            elif method in (*POOL_METHODS, 'probe-connections'):
                source = 'rough_pair_connections.lusl'
            code, self.slots[method] = compile_entry(output / method, compiler, luslc, source, entry,
                                                     includes=(TRANSPORT_SOURCE, SCENE_HEADER))
            self.hashes[method] = hashlib.sha256(code.encode()).hexdigest()
            module = self.device.create_shader_module(code=code)
            self.pipelines[method] = self.device.create_compute_pipeline(
                layout='auto', compute=dict(module=module, entry_point=entry))
            self.setup_seconds[method] = time.perf_counter() - start
        self.query = self.device.create_query_set(type='timestamp', count=2)
        self.timestamps = self.device.create_buffer(size=16, usage=wgpu.BufferUsage.QUERY_RESOLVE |
                                                    wgpu.BufferUsage.COPY_SRC)

    def storage(self, data):
        return self.device.create_buffer_with_data(data=np.ascontiguousarray(data),
            usage=wgpu.BufferUsage.STORAGE | wgpu.BufferUsage.COPY_SRC | wgpu.BufferUsage.COPY_DST)

    def bind(self, method, buffers):
        """Bind `buffers`, keyed by the slot constants of rough_pair.luslh, and the parameters."""
        slots = self.slots[method]
        entries = [dict(binding=slots[name], resource=dict(buffer=buffer))
                   for name, buffer in {'PARAMETERS': self.parameters, **buffers}.items()]
        return self.device.create_bind_group(layout=self.pipelines[method].get_bind_group_layout(0),
                                             entries=entries)

    def dispatch(self, method, bindings, count, batch, offset, seed, grid_width=0):
        self.queue.write_buffer(self.parameters, 0, PARAMETER_LAYOUT.pack(
            count, batch, offset, seed, SOURCE_OFFSET[0], REPLICAS_PER_RECEIVER, grid_width, 0))
        encoder = self.device.create_command_encoder()
        compute = encoder.begin_compute_pass(timestamp_writes=dict(query_set=self.query,
            beginning_of_pass_write_index=0, end_of_pass_write_index=1))
        compute.set_pipeline(self.pipelines[method])
        compute.set_bind_group(0, bindings)
        compute.dispatch_workgroups((count+GROUP_SIZE-1)//GROUP_SIZE, 1, 1)
        compute.end()
        encoder.resolve_query_set(self.query, 0, 2, self.timestamps, 0)
        self.queue.submit([encoder.finish()])
        stamps = np.frombuffer(self.queue.read_buffer(self.timestamps), dtype=np.uint64)
        return (int(stamps[1])-int(stamps[0])) * 1e-9

    def probe(self, seed):
        rng = np.random.default_rng(seed)
        count = 4096
        receivers = rng.uniform(-1.1, 1.1, (count, 2)).astype(np.float32)
        draws = rng.random((count, 8), dtype=np.float32)
        draws = np.clip(draws, 2**-23, 1-2**-23)
        records = np.zeros((count, 2 * len(DIRECT_METHODS) + 1, 4), dtype=np.float32)
        gpu = self.storage(records)
        bindings = self.bind('probe', {'RECEIVERS': self.storage(receivers), 'PROBE_DRAWS': self.storage(draws),
                                       'PROBES': gpu})
        self.dispatch('probe', bindings, count, 1, 0, seed)
        raw = np.frombuffer(self.queue.read_buffer(gpu), dtype=np.float32).reshape(records.shape)
        actual = raw[:, :-1].reshape(count, len(DIRECT_METHODS), 8)
        restored = raw[:, -1]
        if not np.isfinite(actual).all() or np.any(actual[..., 6]):
            raise RuntimeError('GPU probe produced invalid values or an unresolved root.')
        report = {}
        arguments = (draws[:, :5].astype(np.float64), receivers.astype(np.float64),
                     LIGHT.astype(np.float64), WIDTH, CURVATURE, HALF_EXTENT)
        for index, method in enumerate(DIRECT_METHODS):
            if method == 'shift-mixture':
                *oracle, jacobian = rough_pair.sample_shift(*arguments)
                np.testing.assert_allclose(actual[:, index, 7], jacobian, rtol=0.001, atol=0.000025)
                accepted = jacobian > 0
                target_density = rough_pair.evaluate(oracle[0], oracle[1], arguments[1],
                                                       LIGHT, WIDTH, CURVATURE)[1]
                fresh_only = (draws[:, 4] >= 0.5) & (oracle[2] > 0) & (oracle[2] < target_density)
                if not accepted.any() or not fresh_only.any():
                    raise RuntimeError('Shift probe needs both accepted shifts and fresh-only support.')
                target = arguments[1][accepted]
                source = target - SOURCE_OFFSET
                source_first, source_second, _, _ = rough_pair.sample('slice', arguments[0][accepted], source,
                    LIGHT.astype(np.float64), WIDTH, CURVATURE, HALF_EXTENT)
                expected_source = np.column_stack((source_first, source_second))
                np.testing.assert_allclose(restored[accepted], expected_source, rtol=0, atol=0.000025)
                # Differentiate the full CPU shift on independent area-coordinate
                # perturbations. Neither the CPU density ratio nor the GPU
                # determinant enters this finite-difference reference.
                coordinates = expected_source[:128]
                step = 1e-5
                columns = []
                for axis in np.eye(4):
                    above = coordinates + step * axis
                    below = coordinates - step * axis
                    mapped_above = rough_pair.shift(above[:, :2], above[:, 2:], source[:128], target[:128],
                                                    LIGHT, CURVATURE)
                    mapped_below = rough_pair.shift(below[:, :2], below[:, 2:], source[:128], target[:128],
                                                    LIGHT, CURVATURE)
                    columns.append((np.column_stack(mapped_above)-np.column_stack(mapped_below))/(2*step))
                finite_difference = np.linalg.det(np.stack(columns, axis=-1))
                np.testing.assert_allclose(jacobian[accepted][:128], finite_difference, rtol=0, atol=1e-7)
            else:
                oracle = rough_pair.sample(method, *arguments)
            expected = np.column_stack(oracle)
            np.testing.assert_array_equal(actual[:, index, 4] > 0, expected[:, 4] > 0)
            np.testing.assert_allclose(actual[:, index, :6], expected, rtol=0.001, atol=0.000025)
            report[method] = dict(draws=count, nulls=int(np.count_nonzero(expected[:, 4] == 0)),
                                  max_absolute_error=np.max(np.abs(actual[:, index, :6]-expected),
                                                            axis=0).tolist())
            if method == 'shift-mixture':
                report[method].update(
                    accepted_shifts=int(accepted.sum()), fresh_only_support=int(fresh_only.sum()),
                    jacobian_max_absolute_error=float(np.max(np.abs(actual[:, index, 7]-jacobian))),
                    round_trip_max_absolute_error=float(np.max(np.abs(restored[accepted]-expected_source))))
        return report

    def probe_cache(self, seed):
        # An odd grid tests the fresh-only tail of every row and ensures that
        # padding lanes take part in barriers without writing a receiver.
        grid_width = 9
        receivers = make_receivers(grid_width)
        rng = np.random.default_rng(seed)
        probe_rounds = 4
        shape = (len(receivers), probe_rounds * REPLICAS_PER_RECEIVER)
        draws = np.clip(rng.random((*shape, 4), dtype=np.float32), 2**-23, 1-2**-23)
        gpu = self.storage(np.zeros((*shape, 5, 4), dtype=np.float32))
        bindings = self.bind('probe-cache', {'RECEIVERS': self.storage(receivers), 'PROBE_DRAWS': self.storage(draws),
                                             'PROBES': gpu})
        self.dispatch('probe-cache', bindings, cache_lane_count(grid_width), probe_rounds, 0, seed, grid_width)
        raw = np.frombuffer(self.queue.read_buffer(gpu), dtype=np.float32).reshape(*shape, 5, 4)
        if not np.isfinite(raw).all() or np.any(raw[..., 4, 2]):
            raise RuntimeError('Cached GPU probe produced invalid values or an unresolved root.')
        expected = rough_pair.sample_cached_grid(draws.astype(np.float64), receivers.astype(np.float64),
                                                grid_width, LIGHT.astype(np.float64), WIDTH, CURVATURE, HALF_EXTENT)
        for index, kind in enumerate(('fresh', 'shifted')):
            actual_density = raw[..., 2 * index + 1, 0]
            expected_density = expected[f'{kind}_density']
            np.testing.assert_array_equal(actual_density > 0, expected_density > 0)
            np.testing.assert_allclose(actual_density, expected_density, rtol=0.001, atol=0.000025)
            np.testing.assert_allclose(raw[..., 2 * index + 1, 1], expected[kind], rtol=0.001, atol=0.000025)
            if kind == 'shifted':
                present = expected_density > 0
                np.testing.assert_allclose(raw[..., 2 * index, :][present], expected[f'{kind}_positions'][present],
                                           rtol=0, atol=0.000025)
            else:
                np.testing.assert_allclose(raw[..., 0, :], expected['fresh_positions'], rtol=0, atol=0.000025)
        np.testing.assert_array_equal(raw[..., 4, 0], expected['weight'])
        np.testing.assert_allclose(raw[..., 3, 3], expected['jacobian'], rtol=0.001, atol=0.000025)
        np.testing.assert_allclose(raw[..., 4, 1], expected['radiance'], rtol=0.001, atol=0.000025)
        paired = expected['has_neighbor'][:, None]
        fresh_only = paired & (expected['fresh_density'] > 0) & (expected['weight'] == 1)
        accepted = expected['shifted_density'] > 0
        null_source = expected['null_source']
        off_target = expected['off_target']
        if not (fresh_only.any() and accepted.any() and null_source.any() and off_target.any() and np.any(~paired)):
            raise RuntimeError('Cache probe requires accepted shifts, both null cases, fresh-only support and singletons.')
        return dict(rounds=int(np.prod(shape)), singleton_rounds=int(np.count_nonzero(~paired) * shape[1]),
                    accepted_shifts=int(accepted.sum()), fresh_only_support=int(fresh_only.sum()),
                    null_sources=int(null_source.sum()), off_target_shifts=int(off_target.sum()),
                    max_radiance_error=float(np.max(np.abs(raw[..., 4, 1]-expected['radiance']))),
                    max_jacobian_error=float(np.max(np.abs(raw[..., 3, 3]-expected['jacobian']))))

    def probe_connections(self, seed):
        rng = np.random.default_rng(seed)
        count = 4096
        receivers = rng.uniform(-1.1, 1.1, (count, 2)).astype(np.float32)
        draws = np.clip(rng.random((count, 8), dtype=np.float32), 2**-23, 1-2**-23)
        # Reuse each pool across many paths, exactly as in a timed lane.
        pools = np.clip(rng.random((64, CONNECTION_POOL_SIZE, 2), dtype=np.float32), 2**-23, 1-2**-23)
        pool_draws = np.repeat(pools, count // len(pools), axis=0)
        # Exercise every ordered choice with the same eye and ranked pool.
        pairs = CONNECTION_POOL_SIZE**2
        # Invert the cosine-slope CDF along +x. The first lobe favors the
        # vertex our second-lobe proxy ranks last, making it the brightest.
        receivers[:pairs] = LIGHT - [0.17, 0]
        draws[:pairs, :2] = [0.32**2 / (1 + 0.32**2), 0]
        slopes = np.array([0.075, 0.095, 0.115, 0.135])
        pool_draws[:pairs, :, 0] = slopes**2 / (1 + slopes**2)
        pool_draws[:pairs, :, 1] = 0
        draws[:pairs, 4] = 0.125
        draws[:pairs, 5] = (np.arange(pairs) + 0.5) / pairs
        output = self.storage(np.zeros((count, 8), dtype=np.float32))
        report = {}
        for method in POOL_METHODS:
            guided = method == 'pool-guided'
            draws[:, 6] = guided
            records = np.column_stack((draws, pool_draws.reshape(count, -1)))
            bindings = self.bind('probe-connections', {'RECEIVERS': self.storage(receivers),
                                 'PROBE_DRAWS': self.storage(records), 'PROBES': output})
            self.dispatch('probe-connections', bindings, count, 1, 0, seed)
            actual = np.frombuffer(self.queue.read_buffer(output), dtype=np.float32).reshape(count, 8)
            expected = connections.sample(draws.astype(np.float64), pool_draws.astype(np.float64),
                                          receivers.astype(np.float64), LIGHT.astype(np.float64),
                                          WIDTH, CURVATURE, HALF_EXTENT, guided)
            if not np.isfinite(actual).all() or np.any(actual[:, 6] <= 0):
                raise RuntimeError(f'{method} produced invalid values or lost support.')
            np.testing.assert_array_equal(actual[:, 6:], expected[:, 6:])
            np.testing.assert_array_equal(actual[:, 4] > 0, expected[:, 4] > 0)
            np.testing.assert_allclose(actual[:, :6], expected[:, :6], rtol=0.001, atol=0.000025)
            slots = actual[:pairs, 7].astype(int)
            mass = np.bincount(slots, minlength=CONNECTION_POOL_SIZE) / pairs
            np.testing.assert_array_equal(actual[:pairs, 6], mass[slots])
            # The diagonal pairs (i,i) select each candidate once in slot order.
            physical = np.prod(actual[:pairs:CONNECTION_POOL_SIZE+1, 4:6], axis=1)
            if not (np.all(physical > 0) and np.all(np.diff(physical) > 0)):
                raise RuntimeError('The connection probe requires increasing physical contributions.')
            if guided and not np.all(np.diff(mass) < 0):
                raise RuntimeError('The guided probe must underestimate the brightest connection.')
            report[method] = dict(draws=count, realized_pmf=mass.tolist(), physical=physical.tolist(),
                                  max_absolute_error=np.max(abs(actual[:, :6]-expected[:, :6]), axis=0).tolist())
        return report

    def render(self, method, receivers, grid_width, seconds, budget, batch, seed):
        start = time.perf_counter()
        lane_count = len(receivers) * REPLICAS_PER_RECEIVER
        is_cached = method == 'cached-neighbors'
        dispatch_count = cache_lane_count(grid_width) if is_cached else lane_count
        zeros = np.zeros((lane_count, 4), dtype=np.float32)
        accumulation = self.storage(zeros)
        bindings = self.bind(method, {'RECEIVERS': self.storage(receivers), 'ACCUMULATION': accumulation})
        # Warm the pipeline before taking timestamps and discard the warm-up.
        self.dispatch(method, bindings, dispatch_count, batch, 0, seed, grid_width)
        self.queue.write_buffer(accumulation, 0, zeros)
        samples = 0
        elapsed = 0.
        beginning = time.perf_counter()
        wall_seconds = 0.
        while (elapsed if budget == 'gpu' else wall_seconds) < seconds:
            if samples + batch > MAX_SAMPLES_PER_LANE:
                raise RuntimeError('Reduce the time budget to keep counts exact in FP32.')
            duration = self.dispatch(method, bindings, dispatch_count, batch, samples, seed, grid_width)
            if duration <= 0:
                raise RuntimeError('GPU timestamp query did not advance.')
            elapsed += duration
            samples += batch
            wall_seconds = time.perf_counter() - beginning
        raw = np.frombuffer(self.queue.read_buffer(accumulation), dtype=np.float32).reshape(-1, 4)
        if not np.isfinite(raw).all() or np.any(raw[:, 3]):
            raise RuntimeError(f'{method} produced an invalid contribution or unresolved root.')
        raw = raw.reshape(len(receivers), REPLICAS_PER_RECEIVER, 4).sum(axis=1, dtype=np.float64)
        samples *= REPLICAS_PER_RECEIVER
        pooled = method in POOL_METHODS
        mean, variance, standard_error = connections.summarize(raw, samples, batch, pooled)
        if pooled:
            vertex_bytes = np.dtype((np.float32, 2)).itemsize
            statistics = dict(independent_pools_per_receiver=samples // batch,
                              mean_pool_variance=float(variance.mean()),
                              peak_retained_path_bytes=lane_count * CONNECTION_POOL_SIZE * vertex_bytes)
        else:
            statistics = dict(mean_round_variance=float(variance.mean()))
            if method == 'bdpt-mis':
                statistics.update(independent_pools_per_receiver=0, peak_retained_path_bytes=0)
        return mean, dict(seed=seed, samples_per_receiver=samples, gpu_seconds=elapsed, wall_seconds=wall_seconds,
                          null_fraction=float(raw[:, 2].sum() / (samples * len(receivers))),
                          shifted_draws_per_round=(grid_width - grid_width % 2) / grid_width if is_cached else 0,
                          total_wall_seconds=time.perf_counter() - start,
                          standard_error=standard_error, **statistics)


def cache_lane_count(grid_width):
    return grid_width * (grid_width + grid_width % 2) * REPLICAS_PER_RECEIVER


def make_receivers(grid_width):
    axis = np.linspace(-0.9, 0.9, grid_width, dtype=np.float32)
    return np.stack(np.meshgrid(axis, axis), axis=-1).reshape(-1, 2)


def capture(output, compute, report, settings, schedule):
    """Checkpoint complete images and account for every scheduled run, even on failure."""
    receivers = make_receivers(settings['extent'])
    arrays = dict(receivers=receivers)
    runs = [dict(id=name, method=name.rsplit('-', 1)[0], seed=seed, status='excluded',
                 reason='Earlier failure prevented capture.') for name, seed in schedule]
    report.update(settings=settings, runs=runs)

    def save():
        np.savez(output / 'linear.npz', **arrays)
        report['linear_sha256'] = hashlib.sha256((output / 'linear.npz').read_bytes()).hexdigest()
        (output / 'report.json').write_text(json.dumps(report, indent=2, allow_nan=False)+'\n')

    try:
        if report.get('plan', {}).get('exploratory'):
            from rough_pair_analysis import PRIMARY, read_study
            original, frames = read_study(PRIMARY)
            report['reference_archive_sha256'] = original['linear_sha256']
            for key in ('coarse', 'reference'):
                arrays[key] = frames[key].ravel()
        else:
            for order, key in ((30, 'coarse'), (34, 'reference')):
                arrays[key] = rough_pair.quadrature(receivers, LIGHT, WIDTH, CURVATURE, HALF_EXTENT, order)
        reference = arrays['reference']
        report['quadrature_max_absolute_difference'] = float(np.max(np.abs(arrays['coarse']-reference)))
        np.testing.assert_allclose(arrays['coarse'], reference, rtol=0, atol=1e-7)
    except Exception as error:
        for run in runs:
            run['reason'] = f'Quadrature failed: {error}'
        save()
        raise

    for run in runs:
        method = run['method']
        name = run['id']
        del run['reason']
        try:
            image, result = compute.render(method, receivers, settings['extent'], settings['seconds'],
                                           settings['budget'], settings['batch'], run['seed'])
            standard_error = result.pop('standard_error')
            arrays[name] = image
            arrays[f"{method}-standard-error-{name.rsplit('-', 1)[1]}"] = standard_error
            error = image-reference
            run.update(result, rmse=float(np.sqrt(np.mean(error**2))), mean_error=float(np.mean(error)),
                       max_standardized_error=float(np.max(np.abs(error) / np.maximum(standard_error, 1e-9))))
            if np.any(np.abs(error) > 6 * standard_error + 0.00001):
                raise RuntimeError(f'{name} disagrees with independent quadrature.')
            run.update(status='completed')
        except Exception as failure:
            run.update(status='failed', reason=str(failure))
            raise
        finally:
            if 'plan' in report or run['status'] != 'completed':
                save()
        print(json.dumps(run), flush=True)
    if len(runs) > len(settings['methods']):
        report['mean_variance_across_seeds'] = {
            method: float(np.var([arrays[r['id']] for r in runs if r['method'] == method],
                                 axis=0, ddof=1).mean()) for method in settings['methods']}
    save()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--compiler', type=Path, required=True)
    parser.add_argument('--luslc', type=Path, help='luslc that lowers the shaders (default: ./scripts/bootstrap-luslc)')
    parser.add_argument('--output', type=Path, required=True)
    parser.add_argument('--study', choices=('primary', 'exploratory'), help='Use a fixed RT1 schedule.')
    parser.add_argument('--seconds', type=float, help='Seconds per estimator per seed (default 0.25).')
    parser.add_argument('--budget', choices=('gpu', 'wall'))
    parser.add_argument('--extent', type=int)
    parser.add_argument('--batch', type=int)
    parser.add_argument('--runs', type=int)
    parser.add_argument('--methods', choices=METHODS, nargs='+')
    parser.add_argument('--probe-only', action='store_true')
    arguments = parser.parse_args()
    report = {}
    if arguments.study:
        if arguments.probe_only or any(value is not None for value in (
                arguments.seconds, arguments.budget, arguments.extent, arguments.batch, arguments.runs,
                arguments.methods)):
            parser.error('Use --study without probe or sampling overrides to preserve the plan.')
        from rough_pair_analysis import PLAN, EXPLORATORY
        plan = PLAN if arguments.study == 'primary' else EXPLORATORY
        report['plan'] = plan
        settings = dict(extent=plan['extent'], batch=plan['batch'], seconds=plan['wall_seconds'],
                        budget='wall', methods=plan['methods'])
        schedule = plan['runs']
    else:
        settings = dict(extent=8, batch=128, seconds=0.25, budget='gpu', methods=DIRECT_METHODS)
        settings.update({key: vars(arguments)[key] for key in settings if vars(arguments)[key] is not None})
        methods = settings['methods']
        trials = 3 if arguments.runs is None else arguments.runs
        schedule = []
        for trial in range(trials):
            first = trial % len(methods)
            schedule.extend((f'{method}-{trial}', 1000+trial) for method in methods[first:] + methods[:first])
    if (not np.isfinite(settings['seconds']) or min(settings['seconds'], settings['extent']) <= 0
            or not schedule or not 2 <= settings['batch'] <= MAX_SAMPLES_PER_LANE):
        parser.error('Use positive benchmark parameters and a batch of at least two samples.')
    settings.update(connection_pool_size=CONNECTION_POOL_SIZE, width=WIDTH, curvature=CURVATURE,
                    half_extent=HALF_EXTENT, light=LIGHT.tolist())
    arguments.output.mkdir(parents=True, exist_ok=False)
    try:
        compute = prepare(arguments, report)
    except Exception as failure:
        if arguments.study:
            report.update(settings=settings, runs=[
                dict(id=name, method=name.rsplit('-', 1)[0], seed=seed, status='excluded',
                     reason=f'Preparation failed: {failure}') for name, seed in schedule])
            (arguments.output / 'report.json').write_text(json.dumps(report, indent=2)+'\n')
        raise
    print(json.dumps(report), flush=True)
    if arguments.probe_only:
        (arguments.output / 'report.json').write_text(json.dumps(report, indent=2)+'\n')
    else:
        capture(arguments.output, compute, report, settings, schedule)


def prepare(arguments, report):
    report['discrete'] = connections.check_discrete()
    compute = Compute(arguments.output, arguments.compiler, arguments.luslc)
    report.update(pipeline_setup_seconds=compute.setup_seconds,
                  adapter=compute.adapter, shader_sha256=compute.hashes, probe=compute.probe(9137))
    report['probe']['cached-neighbors'] = compute.probe_cache(9137)
    report['probe'].update(compute.probe_connections(9137))
    return compute


if __name__ == '__main__':
    main()
