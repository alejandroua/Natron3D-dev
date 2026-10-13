# M1 findings — engine/writer discoveries made while building the LiveLink node

These came out of debugging the M1 e2e (fake sender → SHM → LiveLinkSource →
WriteEXR). They are engine/openfx-io observations worth the fork author's
attention; none of them block the LiveLink data path itself.

## 1. `Image::getBounds()` after `WriteAccess` self-deadlocks

`Image::getBounds()` takes a `QReadLocker` on the same `_entryLock` that
`Image::WriteAccess` holds for write. Qt 6's `QReadWriteLock(Recursive)`
explicitly does **not** allow read-after-write in the same thread: the read
lock waits while `writerCount == 1` (our own lock) and deadlocks forever.

```
Image::WriteAccess wa(img.get());
const RectI& b = img->getBounds();   // <-- self-deadlock (Qt 6.11 qreadwritelock)
```

CyclesRender only survives because it happens to call `getBounds()` *before*
taking the WriteAccess (Engine/Dev/Cycles/CyclesRender.cpp, getBounds at ~1287,
WriteAccess at ~1289). Every WriteAccess user is one innocent `getBounds()`
away from a permanent hang that looks like a missing render thread.

Suggestion: document the ordering constraint in `Image.h`, or add a
`getBoundsUnlocked()` (the lock only protects `_bounds` against concurrent
resize; reading it before locking is the established pattern).

## 2. `addAcceptedComponents(-1)` drives output-image allocation

For a non-multiplanar node the engine allocates the render output from the
node's declared accepted components for `inputNb == -1` (the output). A source
node that leaves that list empty produces images with **zero components**
(`params.dataTypeSize * numComponents * bounds.area() == 0` → `allocateRAM(0)`
→ `pixelAt()` returns NULL for every pixel).

`NodeMain.cpp` seeds the metadata with `setDefaultMetadata()` only (which
derives from `addAcceptedComponents`); the plugin's `getPreferredMetadata`
override runs only on later metadata refreshes, so `metadata.setNComps(-1, 4)`
there is not sufficient on its own.

Fix pattern (as FastVolumeRender does): push the produced planes in
`addAcceptedComponents` for **all** inputNb values including -1, and mirror
them in `getPreferredMetadata` (`setNComps(-1, N)`, `setBitDepth(-1, ...)`)
for refreshes.

## 3. Writer encode scrambles pixels when the fetched image is labeled "Alpha"

Observed with both `WriteOIIO` and `WriteEXR` fed by the LiveLinkSource
(0 inputs, non-multiplanar, RGBA/float). Instrumented checkpoints showed:

- the internal image handed to the OFX clip is correct RGBA float
  (`kOfxImagePropData` points at exact pixel values, rowBytes 20480, depth
  float) — verified at the wrap site and again inside
  `WriteOIIOPlugin::encodePart`;
- the tree pass renders the writer at mipmap 0 with rod/win/imgBounds
  (0,0,1280,720) and comps RGBA;
- yet `fetchPlaneConvertAndCopy` sees `pixelComponents = 0x1` (**Alpha**) with
  a component *count* of 4 — the components *string property* says Alpha while
  the buffer is RGBA;
- the resulting EXR contains the source's alpha byte stream reinterpreted as
  RGBA (values = alpha bytes / 255, in chlist order), and WriteOIIO additionally
  relabels the data window to the top of the project format
  (`spec.y = full_height - (spec.y + height)` under `clipToRoD`, WriteOIIO.cpp
  ~line 1182 "Invert y"), while WriteEXR pads to the full project format.

The encode path therefore treats a 4-component buffer as if its components were
sequential alpha samples. This is independent of the LiveLink node (the buffer
content is byte-exact at every probed boundary) and should reproduce with any
non-multiplanar built-in source whose plane negotiation ends in this state.

Suggested follow-up: check the host-side components string set at
`OfxClipInstance` image wrap (`kOfxImageEffectPropComponents`) versus the actual
plane fetched, and the `getClipComponents`/`getPlaneNeeded` path for writers
when the input clip can also produce a derived Alpha plane.

## 4. e2e harness notes (NatronRenderer headless)

- NatronRenderer re-renders the write node's frame range after the script
  exits, at the full project format, overwriting the script's output file.
  The e2e renders frame 777 (outside 1..250) and redirects the writer's
  filename before exiting.
- WriteOIIO's `compression` choice: index 0 is "Auto" (→ zip for EXR);
  index 1 = "none". Uncompressed output keeps `verify_exr.py` dependency-free
  (numpy only).
- oiiotool.exe from MSYS2 cannot launch standalone in this environment
  (missing DLLs), hence the numpy-based verifier.
- `stderr` from the engine is the only visible log channel in headless runs
  (Qt logging is swallowed); LiveLink uses an `fprintf`-based `llLog`.
