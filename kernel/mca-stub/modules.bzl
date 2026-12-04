"""Analysis-only placeholder for Xiaomi's unpublished MCA module registry.

The WLAN target does not depend on MCA. This keeps the SoC repository's
unconditional registry load from blocking dependency analysis; it does not
declare or implement any kernel module.
"""

def register_modules(registry):
    _ = registry
