# CHARONOS MCP — Bouncing Ball Animation: Technical Report

Project: **MCP_BouncingBall_Test** · 1920×1080 · 24 fps · 120 frames (5.00 s) · white background
Engine: CHARONOS 1.2.6 (built-in MCP server, 39 tools) driven over stdio JSON-RPC.

---

## A. Feature Discovery (verified via MCP `tools/list` + live probes)

**Confirmed present & used**
- Project/canvas: `create_animation` (resolution, fps, frame count, background colour), `save_project` / `open_project` (.frvm), `export_animation` (MP4/MOV/sequence), `export_frame`.
- Layer system: `add_layer`, `set_layer` (rename / visible / lock / opacity / active), `move_layer` (up/down/top/bottom/index), `delete_layer`, `duplicate_layer` (with_objects), `list_layers`.
- Drawing: `add_annotation` types text/arrow/line/rect/circle/stroke, normalized 0–1 coords, colour, size, opacity, pen; `clear_frame`; `list_annotations`.
- Animation model: traditional frame-by-frame drawing; `set_animation` (exposure hold/explicit, onion), `list_frames`, `add/delete/reorder_frame`.
- Playback/inspection: `get_frame_image`, `go_to_frame`, `step`, `playback`, `set_onion`, `set_view`.
- Review: `notes`, `bookmark`, `track_point` + `list_tracks` + `motion_analysis`.
- Filters: `set_filter` (silhouette/edges/value/notan/motion_highlight…).

**Probed and found ABSENT (no schema support)** — not invented, not used:
- Layer transforms (position / rotation / scale / pivot / anchor), layer-specific animation or per-layer transform keyframes.
- Grouping / parenting / nested layers; layer blending modes; layer masks / clipping.
- Gradients, vector/Bezier path editing, shape boolean ops.
- Native effects: shadow / blur / motion-blur / particle modifiers.
- Curve editor / dope sheet / easing / interpolation graph. (Timing & spacing are authored by hand per frame.)

**Critical semantic discovered by probe:** the timeline is **frame-based**. A layer holds its most-recent key forward, but to guarantee identical compositing in *both* the viewer and the exporter, static layers were keyed on **every** frame rather than relying on hold. (An early build that keyed statics once rendered the ground line only on frame 0 in export — fixed by keying every frame.)

---

## B. Layer Utilization

**Total layers: 7** (flat stack — CHARONOS has no grouping, so hierarchy is expressed by name + stacking order, top→bottom):

| # | Layer | Responsibility | Keys |
|---|-------|----------------|------|
| 0 | Ball_Impact_Details | 4 short radiating lines on each impact frame, cleared the next frame | 16 (+clears) |
| 1 | Ball_Highlight | White specular dot, upper-left, follows the body & squash | 120 |
| 2 | Ball_Body | Red ellipse; primary squash/stretch animation | 120 |
| 3 | Ball_Shadow | Contact shadow under the ball; opacity fades with height | 120 |
| 4 | Ground_Shadow | Soft ambient ground shadow; widens & fades as ball rises | 120 |
| 5 | Ground_Line | Static gray horizon line | 120 |
| 6 | Background | Pure white fill (static) | 120 |

- **Grouping/parenting:** unsupported → separate named layers with explicit stacking order used instead.
- **Independent animation tracks:** every layer is independently keyed and editable; body/highlight/shadows are separate objects, never flattened.
- **Layer properties used:** name, stacking order, visibility, opacity (per-annotation alpha for shadows/highlight), lock/active (set_layer exercised in Phase 1).

---

## C. Animation

- **Keyframes:** 736 annotation objects total; 6 layers × 120 frame-keys + impact layer.
- **Animated properties:** position (y), size (squash/stretch via ellipse w/h), opacity (shadows), colour (impact). No rotation/scale-transform (unsupported) — squash/stretch is done by ellipse radii.
- **Interpolation:** authored per-frame (baked). Gravity integrated numerically (g = 1.7 px/frame²), restitution e = 0.58; **volume preserved** (sx·sy = 1, verified h×w ≈ constant).
- **Principles applied:** gravity acceleration, anticipation (frame-0 squash), squash & stretch on contact/flight, follow-through (shadow/highlight lag & scale), progressive energy loss (4 bounces: impacts at frames 26/57/76/87), natural settle to rest at frame 90, fully stationary 100–119.
- **Effects/modifiers:** none native; "soft shadow" faked with low-opacity ellipses (documented limitation).

---

## D. Verification (all executed & measured)
- Layer names/order/count confirmed via `list_layers` (7 layers, correct order).
- Ground line present on **every** exported frame (~7,500 px full width).
- Ball x fixed at 0.5; y falls 0.20→0.77, bounces up (0.585 @ f40), settles 0.766.
- Squash/stretch volume preserved (h×w: 13832 @f10 vs 13806 @f100).
- Highlight present all frames; shadows 0 px when high → ~150 px near ground.
- **No ground penetration** on any sampled frame (bottom ≤ 886 vs ground 885.6).
- Final pose identical at f100 and f119 → completely stationary.
- MP4 verified with FFmpeg: 5.00 s, 1920×1080, H.264 High, 24 fps, **single video stream (no audio)**.

## E. Limitations
- No layer transforms/grouping/blending/masks/gradients/particles/curve-editor → squash & stretch, shadows and "soft" looks are baked per-frame approximations.
- No native easing; spacing authored manually from a physics integration.
- MCP is frame-oriented; no object-level transform keyframes — motion is many small drawings.
- Tracking (`track_point`) loses fast/thin features frame-to-frame (single-sample result) — feature works but is unreliable on sparse synthetic art.

## F. Deliverables
- Native project: `C:\Users\kamo1\Documents\CHARONOS\bounce\MCP_BouncingBall_Test.frvm`
- Final MP4: `C:\Users\kamo1\Documents\CHARONOS\bounce\MCP_BouncingBall_Test.mp4`
- Contact sheet: `C:\Users\kamo1\Documents\CHARONOS\bounce\contact_sheet.png`
- Copies: `F:\CHARONOS_Work\Web\` and `C:\Users\kamo1\Videos\CHARONOS Exports\`