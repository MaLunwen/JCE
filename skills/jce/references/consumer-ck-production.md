# Caged Kingdom consumer boundary (historical local project)

Use this reference only when working on a separate Caged Kingdom (CK)
checkout. The former JCE catalog scaffold is retired. For current examples
see `examples/README.md`. Locate the user-selected CK checkout, then read
its README, docs/COUNTRYSIDE_DEMO.md, docs/CONTINUE_HERE.md, applicable AGENTS
and asset terms. The last recorded source project was
projects/countryside/CK_COUNTRYSIDE_INTEGRATED_v0.17/ in that checkout.

Scenes, game rules, balance, assets, UI, dedicated generators and tests stay in
CK. Reusable engine/editor/storage/build mechanisms stay in JCE and take
explicit inputs. Application authors use public SDK APIs and supported tools;
a missing capability becomes a separately scoped engine requirement, not a
private-implementation dependency in the project. Do not edit upstream source.

## Product direction and authorities

Countryside is canonical under frozen v1.1. The protagonist temporarily stays
in a borrowed valley house; the family remains in Home City. Preserve the
HOME_RETURN compatibility identity. Priorities are exploration, daily life,
combat and restrained story. Genshin-like original/licensed presentation and
30-60 minute pacing plus free exploration are final targets, not certification
of a current build. Source/model licences do not imply font or asset rights.

The selected CK continuation owns current scene counts, artifact hashes, raw
receipts, failed attempts and remaining work. Do not accumulate contradictory
historical cohorts in this reference or promote an old run to current proof.
Update byte inventories only for reviewed paths and preserve historical data.

## Build and actual acceptance

Use a matching installed SDK and the same compatible target/variant cache.
Public app --asset-closure selects/authenticates authored native Release assets
without --cook-assets; it does not select GUI Dist, prove minimal stock assets,
or qualify runtime output. Bundle --single-file --target auto is portable
metadata, not proof of another OS. Verify selected archive bytes and actual
relocation, then separately exercise source-project Editor Play, the ordinary
platform executable and the exact reopened single-file Bundle. An observer
executable is independently identified and cannot replace the product entry.

Retain normal exit, input, resource and Play/Stop evidence for each entry.
Hashes, CPU mocks and a successful pack are not native acceptance. Capture
before/after world feedback and inventory, including rejected/duplicate actions.
Parse explicit interaction_result status/success/code; intent/focus/visit is
not success. A requested screenshot name/time is not an achieved state or an
actual submitted frame. Retain submission/completion events and report unknown
frame IDs. Isolate asynchronous readback from later actions in QA input only.

Fixed callback dt, accepted simulation time and wall time are distinct clocks.
A replay duration is not human playtime or FPS. Keep editor/runtime and backend
performance cohorts separate, prove relevant assets resident, and exclude
compilation/capture overhead before steady-frame comparisons.

Single executable means embedded required payload and no companion dependency;
record any runtime-generated configuration separately. Release is console+GUI;
GUI-only Dist requires its matching SDK/build. Do not relabel Release as Dist.
Keep generated files and raw evidence in the selected checkout's build tree.

## Game-state and visual ownership

Use one pure Session for progression/resources/time and one public-API Director
for input/focus/dispatch; do not reactivate old competing input owners. Dedicated
visual owners restore only fields they changed and still own. Native transform
values are C float: normalize their written identity precisely; never mask real
external edits with a broad epsilon. Validate failed/partial writes and repeated
start/Stop alongside actual component state and pixels.

Session export/restore is not durable saving. Scene save_game alone does not
automatically capture arbitrary Lua tables, and signed integer stats are not a
full JSON store. Use a verified public persistence service, version/config
validation and two-process write/read proof; submit a generic SDK gap when
needed rather than smuggling state through scene text or private filesystems.
