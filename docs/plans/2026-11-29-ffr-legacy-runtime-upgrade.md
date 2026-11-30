# FFR 1.0.1 legacy rewrite runtime upgrade

Builder 641 passed Android CI but rejected a runtime-only FFR upgrade on
patch_nso.py and nso_asm.py after accepting the historical profile fingerprint
and shader product. The previous rewriter at c8d2423 and the current one at
bfafb1c retain the loader key-page contract. nso_asm.py only adds encoders;
the FFR main remains in LEGACY_BUILDS for allocator/region handling, and
hle_uemalloc.c and hle_fpslock.c still implement its registered legacy paths.
New fixed-rate/CVar metadata is optional and is not applied to old modules.

Permit this exact SHA-256 source transition only for the three registered
FFR 1.0.1 module IDs and matching current registered cuts/observations.
Any other source mismatch or unknown hash is still fatal. Preserve old
guest module receipts, shader data, saves and all existing ABI checks.
Do not generalize this exception without equivalent source and device evidence.

Four isolated policy tests passed locally. Full Android CI and device
upgrade validation are pending. The old pack's actual source receipt was
not provided, so its exact membership in the audited transition is unverified.
