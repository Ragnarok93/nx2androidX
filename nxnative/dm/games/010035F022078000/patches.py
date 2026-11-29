# PEANUTS: DRAGON BALL: Sparking! ZERO (010035F022078000): 60 fps patch for base 1.0.0 (v0), keyed by NSO build ID.
# Plus the Unreal Engine 4.27 allocator cut (FMallocBinned3 on a host malloc zone, hle_uemalloc.c / ue_malloc.tsv), as DRAGON QUEST VII Reimagined's.
CUTS = {
  # v0 1.0.0 main: bypass UEngine::bUseFixedFrameRate (bit 6 of [GEngine+0x9c4]) in UEngine::UpdateTimeAndHandleMaxTickRate
  # and in all 6 Spike Chunsoft fixed-frame-rate checks so both engine tick and battle timing take the 60.0f (1/60s) path.
  '764daf48e0d3500e369c1baffa5159d6': [
    (0x4094f30, '68003037', '1f2003d5', 'UpdateTimeAndHandleMaxTickRate: skip fixed frame rate clamp 1 (tbnz w8, #6 -> nop)'),
    (0x4094fb0, 'c8003037', '1f2003d5', 'UpdateTimeAndHandleMaxTickRate: skip fixed frame rate clamp 2 (tbnz w8, #6 -> nop)'),
    (0x4095190, 'e8003036', '07000014', 'UpdateTimeAndHandleMaxTickRate: skip fixed frame rate clamp 3 (tbz w8, #6 -> b +0x1c)'),
    (0x4095248, '48013036', '0a000014', 'UpdateTimeAndHandleMaxTickRate: skip fixed frame rate clamp 4 (tbz w8, #6 -> b +0x28)'),
    (0x4095278, 'a8003037', '1f2003d5', 'UpdateTimeAndHandleMaxTickRate: skip fixed frame rate clamp 5 (tbnz w8, #6 -> nop)'),
    (0x17dbc80, '89003037', '1f2003d5', 'Battle step 1: use 60.0f instead of FixedFrameRate (tbnz w9, #6 -> nop)'),
    (0x17dcaf0, '89003037', '1f2003d5', 'GetTargetFrameRate: return 60.0f instead of FixedFrameRate (tbnz w9, #6 -> nop)'),
    (0x17ea0b0, '89003037', '1f2003d5', 'Battle step 2: use 60.0f instead of FixedFrameRate (tbnz w9, #6 -> nop)'),
    (0x1817390, '89003037', '1f2003d5', 'Frame ratio scale: use 60.0f instead of FixedFrameRate (tbnz w9, #6 -> nop)'),
    (0x196bf38, 'a9003037', '1f2003d5', '60fps mode check 1: treat bUseFixedFrameRate as false (tbnz w9, #6 -> nop)'),
    (0x3b34398, '3f011a72', 'ff031f6b', '60fps mode check 2: treat bUseFixedFrameRate as false (tst w9, #0x40 -> cmp wzr, wzr)'),
    # Unreal Engine 4.27's FMallocBinned3 takes 37 GB of the engine's address region (nninitStartup reserves 62 GB unless
    # -SwitchVirtualAddressSpaceSize= caps it, game_args; the pools are cut out of that region, so a capped region would starve them).
    # The allocator is made on the first allocation, during the static constructors: GCreateMalloc mallocs 0x1c38 bytes (main+0x1e1ebb0),
    # constructs it (main+0x1e169cc) and stores GMalloc (main+0x92076a0). Both constructor calls are cut, and observation gate
    # OBS_UE_MALLOC (OBS below) puts the host allocator's vtable into the new object, still in x19 (hle_uemalloc.c, ue_malloc.tsv).
    # No code outside the allocator reads its pools or calls its methods directly: every FMemory call goes through the vtable.
    (0x1db9b10, 'af730194', '1f2003d5', 'GCreateMalloc (once-init path): bl 0x1e169cc (FMallocBinned3 constructor, 37 GB of address space) -> nop; the host allocator\'s vtable is put in at the gate after it (hle_uemalloc.c)'),
  ],
}
OBS = {
  # v0 1.0.0 main: right after each cut FMallocBinned3 constructor call (CUTS above), x19 = the new allocator object; the host writes its vtable
  # there (hle_uemalloc.c). The original instruction stores GMalloc (str x19, [x20, #0x6a0], x20 = main+0x9207000), position independent.
  '764daf48e0d3500e369c1baffa5159d6': [
    (0x1db9b14, 21, 'f9035293', 'GCreateMalloc (once-init path): the allocator object is in x19, before it is used: the host puts its vtable in; orig str x19, [x20, #0x6a0]'),
  ],
}

BINDING = [
    {
        'what': '60 fps: bypass UEngine::bUseFixedFrameRate (bit 6 of [GEngine+0x9c4]) in engine tick and battle step',
        'now': 'build',
        'goal': 'unreviewed',
        'purpose': 'frame rate',
        'checked': 'v0 main (764daf48e0d3500e369c1baffa5159d6): all 11 bit-6 checks on [GEngine+0x9c4] verified on Android (60 fps at 1.00x battle clock speed)',
        'why': 'DefaultEngine.ini enables bUseFixedFrameRate=True with FixedFrameRate=30.0; bypassing all 11 bit-6 checks routes both UpdateTimeAndHandleMaxTickRate and the 60 Hz battle step onto the native 60 fps path',
    },
]
