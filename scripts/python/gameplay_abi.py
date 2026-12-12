"""Gameplay module ABI bounds the Play tooling accepts.

Mirrors modules/runtime/game_api/include/ludus/runtime/game_api/abi.h: the newest
minor version (kAbiMinor), the Capability bits and the minor version that
introduced each optional capability.
"""

MAX_ABI_MINOR = 2
"""Newest gameplay ABI minor version (ABI 1.2)."""

RELOAD = 1 << 0
PROPERTIES = 1 << 1
ASSET_RELOAD = 1 << 2
SCRIPT_DEBUG = 1 << 3
"""ABI 1.1: ScriptDebug needs a module at minor 1 or later."""
WORLD_FRAME = 1 << 4
"""ABI 1.2: WorldFrame (RenderFrame extraction) needs a module at minor 2 or later."""

KNOWN_CAPABILITIES = RELOAD | PROPERTIES | ASSET_RELOAD | SCRIPT_DEBUG | WORLD_FRAME
