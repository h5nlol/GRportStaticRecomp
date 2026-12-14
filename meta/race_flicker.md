# Gravity-Slide Race Marker / Arrow Flicker at 60 fps

## Grep Audit (`meta/decomp/`)
- `RaceMarker`, `Arrow`, `NaviArrow`: no matches.
- `CheckPoint` (`decomp_007.c:8604`, `FUN_811bdb82..811bdc6c`): Lua spawn-point wrapper only; `checkPoint` (`decomp_004.c:1725` -> `FUN_813ab7fc`) increments debug counter `DAT_81685604`.
- `NaviPointMarker` (`FUN_813c2334`, `decomp_016.c:16792`), `NaviAngleMarker` (`FUN_813c3780`, `decomp_016.c:18017`), `MNavi` (`FUN_81111a98`, `decomp_004.c:11156`): 2D HUD markers with no blink/parity toggle (`0x3d088889` clip steps already patched in `patches_60fps.json`).
- `loc_blinkloop`/`blink` (`decomp_004.c:43729`): status-menu level-up bar. `loc01_fontflash` (`decomp_015.c:36758`, `decomp_016.c:820`): HUD text flash.
- No per-frame blink/fade/parity constant exists for race checkpoint rings (`gp_m_marker02`/`03`, `decomp_003.c:45419`) or 3D next-turn arrows; they are standard 3D `Gfx` renderables culled by `Gfx::VisibilityTestThread`.

## Cause: 1-Frame-Late Occlusion Queries + Broken `runtime/gxm` Hysteresis
- **Game culling (`FUN_81159c46`, `0x81159c46`, `decomp_005.c:16045-16147`):** reads prior frame's query result `[obj+0x1f4]`. If `0` (and not near-clipping), culls the object (`[obj+0x84]=0`, `[obj+0x80]=0`, also pausing `EffectManager` via `FUN_81157b5c`) and sets `[obj+0x1f4]=0` to re-test every frame. Visible objects re-test when `[obj+0x1fc] == (frame % 5)` (`FUN_8115ac34` @ `0x8115acc2`, `decomp_005.c:17325`) — 2x as often at 60 fps (83 ms vs 167 ms).
- **Query submission (`Gfx::VisibilityTestThread` `FUN_8100b86a` -> `FUN_8100b94c` -> `FUN_810186da`, `decomp_000.c:12321, 24906-25245`):** renders AABBs into a `180x102` low-res depth target using an **ephemeral sequential** `vis_index = vis_obj->count++` (`0, 1, 2, ...`, reset to `0` every frame in `FUN_81156aee`, `0x81156aee`, `decomp_005.c:11552`), storing `&obj->0x1f4` in `vis_obj->ptrs[vis_index]`.
- **Runtime bug (`runtime/gxm/gxm_vk_draw.cpp:187-207`, `vkd_complete_rec`):**
  1. Line 199: `hold[rec.vis_buf][v.idx]` keys temporal hysteresis by ephemeral `v.idx` instead of object identity. Because `frame % 5` rotates 5 disjoint cohorts + occluded objects through `v.idx = 0..N-1` each frame, `v.idx` maps to a different object every frame; an occluded object at `v.idx` drains `h[v.idx]` to `0`, letting a single-frame `0` (fast gravity-slide camera motion / `180x102` depth miss on thin ring/arrow AABBs) immediately cull the marker on the next frame.
  2. Line 193: `hold_n` only scales for `GR_FRAMERATE >= 90` (`* 4`), leaving 60 fps at `2` cycles (33 ms).
  3. Line 1144: `GXM_DEPTH_CLAMP` defaults to `0`, allowing Vulkan near/far AABB clipping (Vita does not clip far).

## Fix: Runtime (`runtime/gxm/gxm_vk_draw.cpp`)
- **Recommended (`gxm_vk_draw.cpp:108, 194-205`):** default `g_visforce = true` (always write `r = 1` to `g_gmem + rec.vis_buf + v.idx * 4`, opt-out via `GXM_VIS_FORCE=0`), eliminating 1-frame-late `180x102` occlusion flicker completely (modern GPUs do not need Vita's low-res occlusion culling).
- **Alternative (keep culling, fix hysteresis in `gxm_vk_draw.cpp:193-201, 1144`):** key `hold` by target guest address `*(uint32_t *)(g_gmem + vis_ptrs + v.idx * 4)` (from `DAT_8152659c+0x3ce8+0x14`) rather than ephemeral `v.idx`, scale `hold_n` by `fps/30` (2x at 60, 4x at 120), and enable `rs.depthClampEnable = VK_TRUE` for visibility passes.

## Optional Guest-Side Fallback (`tools/patches60.py`)
- VA `0x81159E16` (`FUN_81159c46`, main-camera occlusion cull branch): orig `10d1` (`bne #0x81159e3a`) -> `10e0` (`b #0x81159e3a`) skips culling when `[obj+0x1f4] == 0`.
```python
("s2x_vis_nocull_main_81159e16", 0x81159E16, 2, "10e0", "10e0",
 "FUN_81159c46: bne->b #0x81159e3a, skip 1-frame-late main-camera occlusion cull (stops race ring/arrow flicker)"),
```
