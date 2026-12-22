# Local Astra xhigh source review returns

Review inputs at production2b420380. Current effective Astra/xhigh routing verified by main; older unavailable-routing statements below are superseded. Only source-review terminal results are reproduced, no operational telemetry. Intermediate counts are historical.

**scope_done:** AUDIO-001–011 and NET-027 reviewed: **9 S, 2 M, 1 Q**. No unreviewed IDs. One additional confirmed delivery omission is listed separately.

Current paths below are relative to `Quake/`. **P** = primary `51b452c018273647dcf94f4628a370267ff8fa91`; **D** = vkQuake `4bc898f29073e8aa41069f0e79e3cb5a9eb73afa`. S means source-present, final qualification pending.

| ID | Class | Current consumer evidence / disposition |
|---|---|---|
| AUDIO-001 | S | `voice.c:233,1053,1299` captures/encodes into the bounded native queue; `cl_input.c:952,1166,1263` appends after gameplay; `sv_main.c:308,745` admits/rate-limits/relays. Actual receive callback reaches decoding/playback. |
| AUDIO-002 | S | `voice_settings.c:126,174` implements fresh VR-on, desktop-off and saved opt-out; `voice.c:501,519,1040,1073,1615` consumes profiles, retires transitions, gates physical PTT/transmission and applies VR opt-out. |
| AUDIO-003 | S | `voice.c:384,519` selects SDL2 NULL/SDL3 default recording; explicit names require uniqueness. `:488,762,787` implements failure cooldown, manual retry and `none` revocation. Headset-name matching is superseded. |
| AUDIO-004 | S | `voice_jitter.c:134,202` retains bounded adaptive playout/PLC; `voice.c:1559` rejects retired generations and resets receive continuity. `:933,952,1387` owns mute/gain/session defaults; `cl_main.c:295,351` supplies reset callers. |
| AUDIO-005 | S | `host.c:1277`, `snd_dma.c:916` update once per host frame. `voice.c:1072,1111,1599` publishes HUD state and retires detected capture discontinuities; `sbar.c:1332,1401` consumes it for desktop/VR. |
| AUDIO-006 | S | `snd_dma.c:224,264,388` owns startup, callback shutdown and ranked channel allocation. `snd_spatial.c:428,635` publishes stable cache/source/listener state; `snd_sdl.c:45`, `snd_sdl3.c:43` consume HRTF playback or native fallback. Delivery omission below. |
| AUDIO-007 | S | `snd_spatial.c:680` consumes shared calibrated muzzle; `voice.c:1434` projects distance/radio/positional-only settings; `snd_steamaudio.c:421` implements their blend and invalid-position behavior. |
| AUDIO-008 | S | `snd_spatial.c:138,179` projects controls and bounded static-world occlusion; `snd_steamaudio.c:99,438` consumes filter/compression/drive and smooths obstruction/radio. |
| AUDIO-009 | **M** | Worker/result handoff and detach-before-join exist at `snd_room.c:63,223`, `snd_spatial.c:957,981`. **Inherited reduced reverb send for looping SFX is missing** at `snd_spatial.c:679`. |
| AUDIO-010 | **Q** | Independent permission/capture and wet-only output are present at `voice.c:549,618,1065,1429`, `snd_steamaudio.c:289,484`. Exact unresolved contract: current default self-send **1.0** versus primary **0.6**. |
| AUDIO-011 | **M** | Native codec/music/ambience and format-stop repair exist at `bgmusic.c:345,375`, `snd_dma.c:752`, `snd_spatial.c:776,872`. **Spatial playback bypasses native looping-sound pause behavior.** |
| NET-027 | S | `cl_parse.c:200,263,711`, `sv_user.c:1811,1848` implement capability/framing/full-body consumption. `sv_main.c:258,745,3644,4866` supplies generations, bounded relay, capacity-gated offers and gameplay-first sending; successful-send-only queue retirement is present. |

The actionable production findings, in priority order:

1. **M / AUDIO-011 — P2: restore loop-pause behavior in spatial playback.** Native [snd_mix.c:444](../Quake/snd_mix.c:444) computes `snd_pauselooping` with explicit pause and single-player menu/console conditions; `:469` skips looping samples. D has the same behavior at `snd_mix.c:442,467`. Spatial dispatch bypasses that mixer at `snd_dma.c:1013`, while [snd_spatial.c:674](../Quake/snd_spatial.c:674) activates sources unconditionally and `snd_steamaudio.c:396` continues advancing loops. Smallest adapter: project the existing pause predicate into looping sources’ existing active state, preserving sample, generation and cursor. The callback’s inactive branch already skips advancement. Qualify pause/resume without restarting loops or suppressing unrelated voice/music.

2. **M / AUDIO-009 — P3: restore reduced looping-SFX room send.** [snd_spatial.c:679](../Quake/snd_spatial.c:679) assigns eligible world/weapon sounds a full room send, consumed at `snd_steamaudio.c:446`. P `snd_spatial.c:359` multiplies looping sources’ send by **0.35**; P `SPATIAL_AUDIO.md:213` explicitly documents this behavior. No superseding decision was found. Smallest adapter: restore that multiplier immediately after existing room-send assignment. Keep dry gain, leaf ambience, UI exclusions and the room worker unchanged.

3. **Q / AUDIO-010 — P3: disposition the local-reflection default.** [voice.c:83](../Quake/voice.c:83) initializes the adjustable wet level to **1**, consumed at `:1429`. P `voice.c:52` and `SPATIAL_AUDIO.md:241` specify **0.6**. The before-code options plan preserves the reference range but supplies no explicit default-change rationale. Exact question for lead disposition: is 1.0 an accepted tuning change, or must the inherited 0.6 default survive? If inheritance governs, change the initializer only; preserve saved values and independent permission. The wet-only feature itself is source-present.

For AUDIO-004, mute/gain remain **slot controls**: generation replacement retires speech continuity; map/session reset restores controls. P `voice.c:633,796` establishes that distinction. No new person-identity mute system is justified. Likewise, positional-only is a spatial-renderer control in both references; native fallback’s existing panning does not establish a newly missing implementation.

**Final delivery/software obligations, separate from those production findings:**

- **Confirmed delivery omission, AUDIO-006:** current [flake.nix:25](../flake.nix:25) and `:49` include/install only `LICENSE.txt`. P `SPATIAL_AUDIO.md:50` and `.github/workflows/linux-build.yml:104` explicitly carry `LICENSE-GPL-3.0.txt` for Steam Audio-enabled distributions. Carry forward that inherited notice through the existing source closure/install owner. Portable SDK packages also need the applicable component/third-party notices described by P `SPATIAL_AUDIO.md:42`.
- After **all implementation**, qualify complete Linux x86-64 and isolated **native Linux ARM64 clients**, with matching required Steam Audio/Opus/codec libraries and installed dependency closure. `flake.nix:8,29` and `nix/steamaudio.nix:4,24` provide source recipes, not successful package evidence. No-SDK fallback is additional coverage.
- Exercise actual negotiation/public-private transport through jitter/decode/playback; blocked sends, saturation, malformed/over-limit framing, loss/reorder/wrap/END, generation replacement, mute/gain and real serverinfo reset/resumption.
- Qualify SDL2/3 capture/default/exact-device failure and retry, saved permissions/profile transitions, VAD/PTT/HUD and independent wet-only reset; spatial cache rollover/static emitters, room teardown/result handoff, clocks, music format transitions/EOF/pause/restart and the two missing loop behaviors.
- Windows builds remain deferred. User headset, listening, gaze, live multiplayer and performance trials remain outside this goal.

**verification_performed:** source-only reads and pinned source comparisons; jitter/VAD and native codec comparisons support reuse. No writes, branch checks/switches, execution qualification, telemetry or nested agents.

**assumptions/openrisks/followup:** accepted the supplied production snapshot identity without rechecking branches. Upstream VR listener/muzzle correctness remains with main’s assigned audit. Lead/main must disposition Q, integrate the confirmed findings and delivery omission, and verify effective reviewer routing; this report claims no model-routing or executable certification.

---

**scope_done: AV-002–008 — 3 M, 4 S; unreviewed IDs: none.** Confirmed omissions concern tracked root orientation/eligibility and QBJ3 presentation. Existing package admission, retargeting and Vulkan resource owners remain reusable.

**P** = primary `51b452c018273647dcf94f4628a370267ff8fa91`; **D** = vkQuake `4bc898f29073e8aa41069f0e79e3cb5a9eb73afa`. Unlinked source anchors below are relative to `Quake/`.

| ID | Class | Actual source evidence, reference and smallest seam |
|---|---|---|
| AV-002 | **M** | Current [r_alias.c:687](../Quake/r_alias.c:687) interpolates `body_yaw`; root construction at `:578/:1028` never consumes it. `r_vrik_render.c:826/:1101` applies accepted tracking without the inherited viewer enable gate. P `r_alias.c:5961`, `vr.c:3229`. Adapt the existing prepared-pose/root and eligibility boundaries. Rig validation, palm/barrel solving and muzzle-light publication are present. |
| AV-003 | **M** | [r_vrik_render.c:465](../Quake/r_vrik_render.c:465) admits scoreboard player entities only; `:476` requires `progs/player.mdl`, and `:1250` prepares only player slots. P `r_alias.c:5735/:5749/:5836` preserves selected QBJ3 death frames and attributable queued corpses without live tracking. Extend selection/enumeration within the existing frame owner. Builtin desktop/animal repairs are present at `r_avatar.c:1927`. |
| AV-004 | **S** | [cl_parse.c:350](../Quake/cl_parse.c:350) resolves descriptors through key **and** digest; `custom_avatar.c:732/:752` checks identity and admission snapshots. `player_avatar.[ch]` and `custom_avatar.[ch]` are byte-identical to P. Native admission at `gl_model.c:7749` consumes them. Keep these owners; transport framing remains lead-owned. |
| AV-005 | **S** | [custom_avatar.c:421](../Quake/custom_avatar.c:421), `:501/:657` retain strict manifests, fixed bounded files and startup/root precedence. `gl_model.c:6875/:7049/:7179/:7278/:7798` supplies native skin/glow, rig/mesh validation and failure cleanup. References: P same package module; D native MD5/texture ownership. No new importer is required. |
| AV-006 | **M** | [r_vrik_render.c:475](../Quake/r_vrik_render.c:475) rejects QBJ3’s player model; `:472` clears Ranger selection. Equipment at `:709` and `gl_model.c:6957` supports rerelease Gun/Axe, not QBJ3 shotgun/back-wrench. P `r_alias.c:5262/:5280/:5570/:5772`. Add bounded QBJ3 selection and verified equipment adapters to existing model/frame/prop owners. |
| AV-007 | **S** | [gl_model.c:132](../Quake/gl_model.c:132) validates retained skeleton views; `r_vrik_render.c:1323` publishes independent palettes; `r_alias.c:411`, `gl_mesh.c:1817`, `r_brush.c:81/:3188` consume matching body/prop data. References: D `gl_mesh.c:902`; P `r_alias.c:5378`. Native task dependencies, admission reset and deferred retirement exist. AV-002’s yaw correction affects these consumers too. |
| AV-008 | **S** | [r_vrik_render.c:490](../Quake/r_vrik_render.c:490) gates calibrated modes on custom packages; `:905/:1116` consumes raw tracked goals and calibrated retargeting. `r_avatar.c:747/:786/:897` implements complete-rig calibration, authored offsets and clamped limb solving. References: P `r_avatar.c:583/:622/:693`, `docs/humanoid-retargeting.md:26`. QBJ3 corpse reachability remains the shared AV-003/006 omission. |

The actionable missing behavior is:

1. **P1 — AV-002: restore sampled body yaw at the rendered root.** P `r_alias.c:5963` explicitly uses the accepted, interpolated pose yaw for the outer transform. Current `r_alias.c:1028` instead uses ordinary entity angles; the palette solver does not compensate. When pose and entity updates differ, body, equipment and muzzle can agree internally while facing incorrectly. Carry/apply that yaw through the existing successful tracked-frame decision and shared root helper, including muzzle preparation. Preserve the completed immutable pitch repair.

2. **P2 — AV-002: restore renderer eligibility behavior.** Current `vr_input.c:3449` uses `vr_vrik` only to disable sending; neither candidate path checks viewer-side disabling. P `r_alias.c:5961` gates pose application, while P `r_alias.c:5809` consumes `VR_VRIKAllowedForGame`, whose surviving Enyo exclusion is at P `vr.c:3229`. Reuse one eligibility policy at preparation; disabling tracked posing must still allow ordinary selected-avatar animation. No waiver of these behavioral gates was found.

3. **P1 — AV-006: restore QBJ3 live selection.** Admit the exact supported `progs/player_qbj.mdl`/143-frame contract. Explicit resolved alternates must take precedence; native Ranger selection may enhance an eligible tracked player using the installed QBJ3 rig. Missing/mismatched descriptors must retain the original mod player. Current `r_vrik_render.c:472/:476` cannot reach those branches; P `r_alias.c:5735/:5772/:5840` supplies the policy. Adapt admission and matching raster/BLAS eligibility together.

4. **P2 — AV-003: restore QBJ3 death/corpse selection.** Preserve explicit alternates on known player-slot death frames, suppress live tracking there, and resolve eligible dynamic queued corpses through the current valid scoreboard-colormap owner. Retain native art for unresolved/default Ranger or unsupported entities. P `r_alias.c:5749/:5836` intentionally uses current identity, including later selection/descriptor changes. Extend existing frame records/enumeration with independent corpse palettes; do not reuse the living owner’s palette or introduce historical identity storage.

5. **P1 — AV-006: restore QBJ3 equipment and its distinct fallback.** P `r_alias.c:5262` pins the equipment package digest; `:5280` attaches shotgun to the dominant hand and wrench to upper spine, preserving skin/glow and dimensions across weapon changes. Missing equipment leaves the selected body visible without substitute Ranger equipment. Current `r_vrik_render.c:743` chooses one Ranger Gun/Axe and rejects incomplete attachment. Reuse model-owned prop resources, attachment transforms and raster/overlay/bounds/TLAS consumers for the two QBJ3 props; retain their optional-equipment policy.

**verification_performed: source only.** Read the checkpoint and requested plans, followed current consumers, compared the four reused identity/package files with P, and inspected pinned behavioral/donor owners. No writes or executable checks occurred.

**Assumptions/open risks:** accepted pose/descriptor inputs come from lead-owned transport. The explicit retargeting disposition at `docs/avatar-vulkan-implementation-review.md:68` retains the existing per-player palette path; manual clips and a general VRM importer are not additional requirements. Source presence establishes neither rendered correctness nor performance.

**Follow-up/software obligations:** main integrates these findings without double-counting shared root/corpse dependencies. After all implementation, qualify complete Linux x86-64 and isolated native Linux ARM64 clients with required Steam Audio libraries, including asset rejection/reload, independent poses, equipment and shadow agreement. Windows builds remain deferred; user headset/live-multiplayer/performance trials remain outside this goal.

---

**scope_done:** MOD-001,002,004,005,006,008,009,010,012,013. **Nine S; one M; no Q.** No other confirmed missing production behavior emerged in this bounded review.

**MOD-010.a — P2: large classic-particle pools render incorrect quads.** Current [r_part.c:238](../Quake/r_part.c:238) accepts `-particles 32768`, but [r_part.c:204](../Quake/r_part.c:204) generates `uint16_t` indices using `i*4`, and [r_part.c:1021](../Quake/r_part.c:1021) submits the entire population with `VK_INDEX_TYPE_UINT16`. At particle index 16,384, indices wrap to zero: later particles redraw earlier vertices instead of their own. Quad mode defaults on.

Primary **P** (`51b452c018273647dcf94f4628a370267ff8fa91`) supports 32,768 by default and up to 65,536, with direct quad emission: `Quake/r_part.c:26,153,797`. Donor **D** (`4bc898f29073e8aa41069f0e79e3cb5a9eb73afa`) contains the same index defect as current. **Smallest adapter:** change the existing index-buffer sizing, staging element type and binding to 32-bit indices; retain particle allocation, simulation, tasks and draw ownership. The native 16,384 default itself is not classified missing, given the accepted native-graphics baseline.

All paths below are within `Quake/`. **S means source present, final software qualification pending.**

| ID | Class | Actual current evidence | Reference / disposition |
|---|---|---|---|
| MOD-001 | S | [pr_ext.c:6494](../Quake/pr_ext.c:6494), `6790,6811,6860,7002`; `pr_edict.c:2072,2296`: assigned-slot lookup, discovery, capability checks, VM-specific lazy dispatch, exact declaration remaps and loader invocation. | P `pr_cmds.c:2710,2733,6427`; D `pr_ext.c:6038,6168`. Collision adapters and unsupported-debug failures preserve native ownership. |
| MOD-002 | S | [cl_main.c:2734](../Quake/cl_main.c:2734); `sbar.c:895,903`; `gl_screen.c:2326,2646,2670`: per-command filtering, HUD clock, one GUI execution and error restoration. | P `cl_main.c:2656`, `sbar.c:1415,1423`. Committed-preview disposition retained; raw QSS-M InputEvent remains unselected. |
| MOD-004 | S | [pr_ext.c:3286](../Quake/pr_ext.c:3286), `3433,3608,3677,3806,4039,4077,4110,6916`; `common.c:2806`: owned search/file/buffer consumers, repaired seek/line/sort/replacement lifetimes and checked loading. | P `pr_cmds.c:5393,5806,5832`. Native filesystem precedence, bounded strings/tokenization and immediate write-error policy retained. |
| MOD-005 | S | [pr_ext.c:4145](../Quake/pr_ext.c:4145), `1988,2291,4352,4374,4417`; `pr_edict.c:1301,1917`; `pr_cmds.c:1413,1774`: payload copying, surfaces, reflection/relinking, named invocation and inherited search predicates. | P `pr_cmds.c:1296,1935,3472,5851,5997,6077`. Existing VM/math/search owners reused; repaired field-table and string lifetimes verified. |
| MOD-006 | S | [pr_cmds.c:2153](../Quake/pr_cmds.c:2153); `pr_edict.c:2054`; `common.c:2446,4929,5154,5213,5393`; `pr_cmds.c:149,2004`: EX semantics and localization reach actual text consumers. | P `pr_cmds.c:2608`, `common.c:2455,4131,4283`. EXFlags/path zero fallbacks match reference; FGD, rerelease English and message fallbacks use native localization. |
| MOD-008 | S | [pr_cmds.c:2215](../Quake/pr_cmds.c:2215); `sv_main.c:2586`; `cl_parse.c:1285`; `r_alias.c:1220`; `cl_main.c:2371,2479,2499`: fresh statics, alpha and merged trail/light flags reach rendering. | `mod-entity-consumers-2.0-plan.md` / repair `05e881cc`. No demonstrated primary drawflags renderer requires another implementation. |
| MOD-009 | S | [r_part_fte.c:937](../Quake/r_part_fte.c:937), `1142,3609,3636,6693`; `gl_rmain.c:2963,2984,3010`: namespace/effectinfo loading, preserved names, growth repair, setup and reader ordering. | P `r_part_fte.c:932,3454`; native task architecture retained. Dynamic/static emission guards exist at `cl_main.c:2521`, `gl_refrag.c:243`. |
| MOD-010 | **M** | [r_part.c:204](../Quake/r_part.c:204), `215,238,1021`: confirmed large-pool index wrap. Weather/palette/beam consumers remain present at `pr_ext.c:2969,3015,3081`, `cl_tent.c:267,283,414`. | **MOD-010.a above.** P `r_part.c:26,153,797`. Beam/temp limits match P: 32/256. Primary bloodstain consumers are under `#if UNSUPPORTED`. |
| MOD-012 | S | [pr_edict.c:1411](../Quake/pr_edict.c:1411), `80,1835`; `host_cmd.c:3044,3052,3072,3196,3579`; `sv_phys.c:11565`: saved references preserve free state, admission detaches FIFO entries, load rebuilds and VM teardown releases resources. | P `pr_edict.c:204,996`, `host_cmd.c:2425`; D `host_cmd.c:2309,2686`. Repair `7485407a` reuses native lifecycle. |
| MOD-013 | S | [cl_input.c:382](../Quake/cl_input.c:382), `628,1115`; `sv_user.c:1330`; `menu.c:4454,4569`; `vr_input.c:3971,3991`; `common.c:3477,3545`: deliberate impulses, bindlist/defaults and switching have active owners. | P `menu.c:1535`, `cl_input.c:264`; D `menu.c:2829`. Exact reciprocal loopback query, pre-CSQC projection and native game/config reload retained. |

**verification_performed:** source only—current consumers, indexed plans/dispositions and pinned primary/donor comparisons. No writes, execution checks, telemetry or agents. Unreviewed assigned IDs: none. MOD-003/011/014 and completed audio/avatar findings were not reopened.

**Assumptions/open risks:** Established workspace/pins accepted without branch checks. Registry metadata is not certification that all 512 entries execute correctly. Authored HUD output, VM errors/reloads, file/buffer behavior, saved-reference reuse, mod switching and dense effects still require final software qualification.

**Follow-up:** Main should spot-check and integrate MOD-010.a. After all implementation, perform consolidated Linux x86-64 and isolated native Linux ARM64 client qualification, including required matching Steam Audio libraries. Windows builds remain deferred; user headset/performance trials remain outside this goal.

---

**scope_done:** all ten assigned rows. **9 S, 1 M, no unresolved Q.** MOD-010’s M is limited to classic-particle capacity/index handling.

P = primary `51b452c018273647dcf94f4628a370267ff8fa91`; D = vkQuake `4bc898f29073e8aa41069f0e79e3cb5a9eb73afa`. Current paths below are under `Quake/`. **S = source present; final software qualification pending.**

| ID | Class | Actual current evidence | Reference / retained seam |
|---|---|---|---|
| MOD-001 | S | [pr_ext.c:6494](../Quake/pr_ext.c:6494), `6790,6811,6860,7002`; `pr_edict.c:2072,2296`: assigned numbers, discovery, VM-specific dispatch, declaration remapping and loader invocation. | P `pr_cmds.c:2710,2733,6427`; D `pr_ext.c:6038,6168`. Preserve native lazy binding, permissions and explicit unsupported fallbacks. |
| MOD-002 | S | [cl_main.c:2734](../Quake/cl_main.c:2734); `sbar.c:895,903`; `gl_screen.c:2326,2646,2670`: each outgoing command filtered; HUD clock, once-frame GUI and error cleanup wired. | P `cl_main.c:2656`, `sbar.c:1415,1423`. Retain accepted committed-preview policy. Raw QSS-M InputEvent remains unselected. |
| MOD-004 | S | [pr_ext.c:3286](../Quake/pr_ext.c:3286), `3433,3608,3677,3806,4039,4077,4110,6916`; `common.c:2806`: owned resources, search, seek, sparse-sort cleanup, buffer loading/writing and shutdown. | P `pr_cmds.c:5393,5806,5832`. String/token/file receipts match current consumers; native filesystem precedence and write-error policy retained. |
| MOD-005 | S | [pr_ext.c:4145](../Quake/pr_ext.c:4145), `1988,2291,4352,4374,4417`; `pr_edict.c:1301,1917`; `pr_cmds.c:1413,1774`: payload copy, surfaces, reflection, named calls and inherited search predicates. | P `pr_cmds.c:1296,1935,3472,5851,5997,6077`. Existing VM/math/entity owners reused; field-table and replacement-string lifetime repairs present. |
| MOD-006 | S | [pr_cmds.c:2153](../Quake/pr_cmds.c:2153); `pr_edict.c:2054`; `common.c:2446,4929,5154,5213,5393`; `pr_cmds.c:149,2004`: EX bindings and localization reach text consumers. | P `pr_cmds.c:2608`, `common.c:2455,4131,4283`. EXFlags/path zero results match reference; FGD, English rerelease source and fallbacks reuse native localization. |
| MOD-008 | S | [pr_cmds.c:2215](../Quake/pr_cmds.c:2215); `sv_main.c:2586`; `cl_parse.c:1285`; `r_alias.c:1220`; `cl_main.c:2371,2479,2499`: fresh static transforms, alpha and merged trail/light flags consumed. | `mod-entity-consumers-2.0-plan.md`, repair `05e881cc`. No demonstrated primary drawflags renderer requires a new implementation. |
| MOD-009 | S | [r_part_fte.c:937](../Quake/r_part_fte.c:937), `1142,3609,3636,6693`; `gl_rmain.c:2963,2984,3010`: growth/name lifetime repairs, namespace/effectinfo loading, setup and reader ordering. | P `r_part_fte.c:932,3454`; native task architecture retained. Dynamic/static emission guards at `cl_main.c:2521`, `gl_refrag.c:243`. |
| MOD-010 | **M** | [r_part.c:238](../Quake/r_part.c:238) accepts larger pools; `163,204,215,1021` use wrapping 16-bit quad indices. Weather, palette and beam consumers remain present at `pr_ext.c:2969,3015,3081`, `cl_tent.c:267,283,414`. | P `r_part.c:26,30,153,797`: 32,768 default, 65,536 maximum and full quad emission. **Capacity/index adapter below only.** Beam/temp limits already match P’s 32/256. |
| MOD-012 | S | [pr_edict.c:1411](../Quake/pr_edict.c:1411), `80,1835`; `host_cmd.c:3044,3052,3072,3196,3579`; `sv_phys.c:11565`: saved-reference liveness, FIFO detachment/rebuild, admission and teardown. | P `pr_edict.c:204,996`, `host_cmd.c:2425`; D `host_cmd.c:2309,2686`. Repair `7485407a` preserves native entity lifecycle. |
| MOD-013 | S | [cl_input.c:382](../Quake/cl_input.c:382), `628,1115`; `sv_user.c:1330`; `menu.c:4454,4569`; `vr_input.c:3971,3991`; `common.c:3477,3545`: deliberate impulses, bindlist/defaults and switching. | P `menu.c:1535`, `cl_input.c:264`; D `menu.c:2829`. Exact-loopback suspension query, pre-CSQC projection, eligible recording and native config reload retained. |

**Confirmed missing item — MOD-010.a, P2:** With more than 16,384 active classic particles in quad mode, `i*4` exceeds the 16-bit index range. Later particles consequently reference earlier vertices. This is a source-demonstrated defect, also inherited from D.

The smallest adapter is the agreed bounded initialization plus **32-bit existing static quad indices**:

- Validate the supplied count before conversion/allocation; retain the 512 minimum and primary 65,536 maximum.
- Use the primary 32,768 default as the restoration lean.
- Update existing index-buffer sizing, staging elements and Vulkan binding together.
- Keep native particle ownership, quad/triangle appearance and rendering paths. This creates no FTE-pool item.

The lower default alone was not the basis for M. The confirmed defect is incorrect rendering of an accepted larger population; restoring inherited capacity belongs in the same narrow adapter.

**verification_performed:** source only—current consumers, relevant indexed plans/dispositions and pinned P/D comparisons. No writes, tests, builds, probes, telemetry or nested agents. No outstanding assigned IDs requiring the missing-evidence failure path.

**Qualification limit:** the **512-name inventory establishes literal candidates only**. This review does not certify every builtin’s signature, slot, VM permissions or execution. S classifications reflect the verified owners and bounded contracts above; loaded SSQC/CSQC behavior, errors/reloads, authored HUDs, resource lifetimes, save restoration, switching and dense effects remain final software obligations.

**Follow-up:** Main integrates MOD-010.a into the final checklist. After all implementation, complete consolidated Linux x86-64 and isolated native Linux ARM64 client qualification, including required matching Steam Audio libraries. Windows builds remain deferred; user headset/performance trials remain outside goal.