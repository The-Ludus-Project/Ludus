"""Source/installed CMake adapter for the shared offline graph services."""
import argparse
import sys

from ludus_tools import render_graph_build, render_graph_execution
from ludus_tools.errors import ToolingError


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('manifest', 'root', 'output', 'header', 'name', 'configuration', 'helper', 'compiler'):
        parser.add_argument('--' + name, required=True)
    parser.add_argument('--worker-socket')
    parser.add_argument('--validator')
    parser.add_argument('--spirv-cross')
    parser.add_argument('--dxc-path')
    parser.add_argument('--runtime-package')
    parser.add_argument('--runtime-fallback', nargs=2, action='append', default=[])
    parser.add_argument('--ray-path-capture', action='store_true')
    parser.add_argument('--ray-path-capture-package')
    parser.add_argument('--capture-profile', action='store_true')
    parser.add_argument('--capture-profile-package')
    parser.add_argument('--luslc')
    parser.add_argument('--lusl-style', choices=('strict', 'warn', 'off'))
    parser.add_argument('--bounds-checks', action='store_true')
    parser.add_argument('--shared-stages', help='directory of compiled stages shared with other graphs')
    args = parser.parse_args()
    try:
        report = render_graph_build.build_package(args.manifest, args.output, root=args.root,
                    helper=args.helper, compiler=args.compiler, validator=args.validator, spirv_cross=args.spirv_cross, worker_socket=args.worker_socket,
                    ray_path_capture=args.ray_path_capture, capture_profile=args.capture_profile,
                    luslc=args.luslc, lusl_style=args.lusl_style, dxc=args.dxc_path, bounds_checks=args.bounds_checks,
                    shared_stages=args.shared_stages)
        render_graph_execution.emit_runtime(report['package'], args.header,
                    configuration=args.configuration, name=args.name)
        if args.runtime_package:
            render_graph_execution.cook_runtime(report['package'], args.runtime_package,
                    configuration=args.configuration)
        for configuration, destination in args.runtime_fallback:
            render_graph_execution.cook_runtime(report['package'], destination,
                    configuration=configuration, is_raster_fallback=True)
        if args.capture_profile_package:
            render_graph_execution.cook_capture_profile(report['package'], args.capture_profile_package,
                    configuration=args.configuration)
        if args.ray_path_capture_package:
            render_graph_execution.cook_ray_path_capture(report['package'], args.ray_path_capture_package,
                    configuration=args.configuration)
    except (ToolingError, OSError, ValueError) as error:
        print(str(error), file=sys.stderr)
        # Which copy of each named source the compiler read, so a failure that does not reproduce
        # still shows whether its input differed from the sources.
        for line in getattr(error, 'staged_sources', None) or ():
            print(line, file=sys.stderr)
        return 1
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
