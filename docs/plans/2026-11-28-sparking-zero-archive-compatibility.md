# Sparking! ZERO archive compatibility backport

Base: b6a606beef441fe6aff82098de4c82bd3797d0b7
Reference: seedds/nxnative f5f6d4b547d3a796b99cb54f3c0e61751a77db32 (MIT).

- [x] Backport format classification, inline export-bundle scheduling, Oodle shader-table recognition, and package labels.
- [x] Connect the inline shader splitter to a single local Android decoder process. Retain the existing streamed shared-library writer and memory-bounded archive decode.
- [x] Add synthetic regression fixtures to the normal Python test discovery path.
- [ ] Run the complete Python test suite and signed Android APK workflow.
- [ ] Recompile the user's v0 game on the Galaxy S25 FE. Verify the expected 13,769 unique shader keys and profile-table compatibility.
- [ ] Validate v131072 and investigate v327680 registration/DLC extraction separately.
- [ ] Verify gameplay, allocator initialization, timing, RVT and rendering on Samsung Vulkan and RADV.

No renderer, reconstruction, frame-generation or game runtime C source is changed by this backport. ADB-remote inline decoding is explicitly unsupported in this checkpoint. No game files or production encryption material are included. Local repository cloning was unavailable during this integration; test fixtures and code require CI and device verification.

## CI follow-up

Run 46226875201 failed Python imports because a text splice expanded the regex end anchor in mount_order, duplicating the remainder of the old reader. Restore the exact upstream mount-order/TOC discovery block and remove the duplicate tail. Re-run the suite; do not infer device success from this repair.
