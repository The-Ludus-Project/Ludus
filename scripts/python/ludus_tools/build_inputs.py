"""Bind a native game build tree to the selected install, including repaired presets."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

from .errors import GENERATION_FAILED, ToolingError
from .native import WINDOWS_CONFIGURATIONS, is_visual_studio_profile, visual_studio_configure_fields
from .resolve import (Resolution, assert_stamp_unchanged, needs_reconfigure, read_stamp,
                      stamp_path, write_stamp)


@dataclass(frozen=True)
class BuildInputs:
    tree: Path
    sdk: Resolution
    cache: dict[str, str]

    @classmethod
    def select(cls, source: Path, tree: Path, profile: str, sdk: Resolution,
               compiler: Path | None = None) -> BuildInputs:
        from .project_setup import OWNER, read_object

        presets = read_object(source / "CMakeUserPresets.json").get("configurePresets", [])
        local = next((item for item in presets if item.get("vendor", {}).get(OWNER) == profile), {})
        variables = local.get("cacheVariables", {})
        prefix = sdk.prefix.resolve()
        # Repair owns the first search root. Keep its prepared dependencies
        # in order, even when --sdk replaces the saved Ludus installation.
        search = variables.get("CMAKE_PREFIX_PATH", "").split(";")
        search[0] = prefix.as_posix()
        cache = {"Ludus_DIR": (prefix / "lib/cmake/Ludus").as_posix(),
                 "CMAKE_PREFIX_PATH": ";".join(search)}
        for key in ("CMAKE_CXX_COMPILER", "CMAKE_MAKE_PROGRAM"):
            if key in variables:
                cache[key] = variables[key]
        if compiler is not None:
            cache["CMAKE_CXX_COMPILER"] = compiler.as_posix()
        configuration = WINDOWS_CONFIGURATIONS[sdk.identity.flavor]
        if is_visual_studio_profile(profile):
            fields = visual_studio_configure_fields(configuration)
            cache["CMAKE_GENERATOR"] = fields["generator"]
            cache.update(fields["cacheVariables"])
        else:
            cache["CMAKE_GENERATOR"] = "Ninja"
            cache["CMAKE_BUILD_TYPE"] = configuration
        return cls(tree, sdk, cache)

    def mismatch(self) -> str | None:
        try:
            lines = (self.tree / "CMakeCache.txt").read_text(encoding="utf-8").splitlines()
        except (OSError, UnicodeError):
            return "CMakeCache.txt"
        values = {}
        for line in lines:
            if not line.startswith(("//", "#")) and "=" in line:
                key, value = line.split("=", 1)
                values[key.split(":", 1)[0]] = value
        for key, expected in self.cache.items():
            actual = values.get(key)
            if actual == expected:
                continue
            if actual and key in ("Ludus_DIR", "CMAKE_PREFIX_PATH", "CMAKE_CXX_COMPILER", "CMAKE_MAKE_PROGRAM"):
                if [Path(item) for item in actual.split(";")] == [Path(item) for item in expected.split(";")]:
                    continue
            return key
        return None

    def stale(self) -> bool:
        return needs_reconfigure(self.tree, self.sdk) or self.mismatch() is not None

    def configure_options(self) -> list[str]:
        options = [f"-D{key}={value}" for key, value in self.cache.items() if key != "CMAKE_GENERATOR"]
        if self.stale():
            # Drop cached dependency discoveries as well as Ludus_DIR.
            options.append("--fresh")
        return options

    def verify(self) -> None:
        assert_stamp_unchanged(self.tree, self.sdk)
        mismatch = self.mismatch()
        if mismatch:
            stamp_path(self.tree).unlink(missing_ok=True)
            raise ToolingError(GENERATION_FAILED, f"Unexpected {mismatch} for SDK {self.sdk.prefix}. "
                               "Check the project presets and repair project setup before rebuilding.")

    def configured(self, *, fresh: bool) -> None:
        self.verify()
        # --fresh resets the cache but can leave objects in subdirectories.
        # Carry the clean request across configure-only and interrupted builds.
        write_stamp(self.tree, self.sdk, clean_required=fresh or self.clean_required())

    def clean_required(self) -> bool:
        return read_stamp(self.tree).get("clean_required", True)

    def build_options(self) -> list[str]:
        return ["--clean-first"] if self.clean_required() else []

    def built(self) -> None:
        self.verify()
        if self.clean_required():
            write_stamp(self.tree, self.sdk)
