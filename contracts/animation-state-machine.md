# Animation state-machine wire and evaluation contract

The public runtime in
[jce_anim_sm.h](../engine/include/jce/middleware/animation/jce_anim_sm.h)
loads an .anim_sm.json graph and evaluates parameters, state time and transition
blend. [jce_anim_sm_binding.h](../engine/include/jce/middleware/animation/jce_anim_sm_binding.h)
owns one runtime per binding and forwards its parameters and ticks. Include
these through `<jce/api_animation.h>` in an installed-SDK consumer.

The raw state machine does not load, sample or measure clips. A state stores a
clip string; the caller resolves that string and performs playback. Graph time
and clip playback time have distinct contracts.

## Authored JSON

The root is an object containing the following arrays and default-state index.
There is currently no schema/version field in this wire format.

| Root field | Meaning |
| --- | --- |
| `default` | Zero-based index into `states`. Supply an existing state index. If omitted or negative, a nonempty graph selects state 0. |
| `params` | Ordered parameter definitions. Conditions refer to their array indices. |
| `states` | Ordered state definitions. The graph must contain an active state. |
| `transitions` | Ordered transition definitions. Array order determines priority. |

Parameter entries:

| Field | Type and default | Meaning |
| --- | --- | --- |
| `name` | String, `"param"` | Case-sensitive setter/lookup name. Author unique names; lookup uses the first duplicate. |
| `type` | Integer, `0` | Parameter type ID from the table below. |
| `defF` | Number, `0` | Initial FLOAT value. |
| `defI` | Integer, `0` | Initial INT value. |
| `defB` | Boolean, `false` | Initial BOOL value. JSON numeric 0/1 is also accepted and emitted by the editor. |

All three default-value fields may be present. The selected type determines
which value is used. For editor load/save compatibility, author `defB` as
numeric `0` or `1`: the runtime accepts literal booleans too, but the
current editor reads this field as an integer and does not retain a literal
`true` default. A TRIGGER always starts clear; it has no authored pending
default. Setting an unknown name or using a setter of the wrong type is a no-op.

State entries:

| Field | Type and default | Meaning |
| --- | --- | --- |
| `name` | String, `"State"` | State name returned by introspection/evaluation. |
| `clip` | String, `""` | Clip identifier/path returned to the caller. |
| `speed` | Number, `1` | Playback-speed output and multiplier used by the exit gate below. |
| `loop` | Boolean, `true` | Playback-loop output; it does not wrap or stop the raw graph clock. |

The editor also writes state `x`/`y` positions for its graph layout.
They do not affect runtime evaluation.

Transition entries:

| Field | Type and default | Meaning |
| --- | --- | --- |
| `from` | Integer, `-1` | Source-state index; must equal the active state to be eligible. Author a valid index. |
| `to` | Integer, `-1` | Destination-state index. Author a valid index. |
| `duration` | Number, `0.25` | Blend duration in seconds. |
| `hasExit` | Boolean, `false` | Enables the graph-clock exit gate. The key is `hasExit`. |
| `exitTime` | Number, `1` | Threshold for the exit gate; it is not a normalized clip fraction. |
| `conds` | Array, empty | Conditions that must all succeed. A missing array has no conditions. |

Condition entries:

| Field | Type and default | Meaning |
| --- | --- | --- |
| `param` | Integer, `0` | Index into `params`. |
| `op` | Integer, `0` | Operator ID from the following table. |
| `thr` | Number, `0` | FLOAT threshold or threshold converted to INT. |

Supply valid parameter/state indices and finite numeric values. Pass finite,
nonnegative seconds to `update`. INT thresholds must be representable after
conversion to C `int`. Successful loading does not certify graph validity:
the current loader does not comprehensively reject invalid state/transition
indices or invalid time values. Consumers must validate authored inputs.

## Parameter types and operators

| Parameter type ID | Type | Supported condition operators |
| --- | --- | --- |
| `0` | FLOAT | `0` GT, `1` LT, `2` EQ, `3` NEQ |
| `1` | INT | `0` GT, `1` LT, `2` EQ, `3` NEQ |
| `2` | BOOL | `4` TRUE, `5` FALSE |
| `3` | TRIGGER | Tests the pending latch; `op` and `thr` are ignored. |

GT/LT are strict comparisons. FLOAT EQ/NEQ use exact floating-point equality,
without an epsilon. INT comparisons first convert `thr` to `int`, truncating
a representable fractional threshold toward zero. Other operators for FLOAT,
INT or BOOL fail; an invalid parameter index or unknown parameter type fails.

Conditions within one transition combine with AND and short-circuit. Express
OR as separate transitions. An exit gate, when enabled, must also succeed.
An empty condition array alone never creates an unconditional transition:
with `hasExit=false` it does not fire; with `hasExit=true` it fires when the
exit gate is reached.

## Selection and time

`JceAnimSmEval.state_time` is elapsed graph-state time in seconds.
It advances by the supplied dt, including while blending out of that state.
It is not normalized to a clip duration and is not multiplied by state speed
when stored. Entering a destination resets its graph-state time to zero.

The exit gate computes:

```text
effective_speed = state.speed > 0.0001 ? state.speed : 1
gate_time = state_time * effective_speed
gate passes when gate_time >= transition.exitTime
```

Thus `exitTime=1` is reached after one graph second at speed 1 and after half
a graph second at speed 2. The gate uses no clip duration. `loop` does not
change it, and zero/negative speed uses the fallback multiplier above. This is
a speed-scaled seconds threshold, not normalized clip-end detection.

When no blend is active, transitions are scanned in array order. The first
transition whose source, exit gate and conditions all match is selected.
There is no independent numeric priority field.

A transition with `duration <= 0.0001` switches immediately in the selecting
update, including an update with dt=0. A longer transition starts with blend 0;
the dt of that selecting update does not advance the new blend. Later updates
advance elapsed blend time and report a clamped blend fraction from 0 to 1.
During the blend the active state index remains the source state.

An active nonzero blend is not searched for replacement transitions. Changing
parameters or requesting cancellation cannot preempt it. When it completes,
the destination becomes active and a transition from that destination may be
selected in that same update. Selection is not an unbounded immediate-chain
walk: selecting an immediate transition does not repeatedly traverse further
edges within the same update.

`jce_anim_sm_poll_state_change` observes active-state changes between caller
polls; it is not an event queue of intermediate states. Seed its caller-owned
cursor with the documented sentinel before the initial poll.

## Trigger lifetime and reset

`set_trigger` latches a pending value. An unmatched source, failed condition,
failed exit gate or active blend leaves that trigger pending. It can therefore
fire a later eligible transition. Setting an already-pending trigger does not
queue a second occurrence.

Only after a transition is selected are all trigger parameters referenced by
its conditions cleared. A failed candidate does not consume its triggers.
There is no public operation to clear one trigger independently.

`reset` returns to the default state, zeroes state/blend time, clears the
active transition and clears every trigger. It preserves the current FLOAT,
INT and BOOL values; it does not restore their authored defaults.

## Graph example

The following is a graph-only example with inert clip strings. It illustrates
an AND condition and a timed graph return; it does not supply a model or playable
clip assets and makes no rendering or real clip-end claim.

```json
{
  "default": 0,
  "params": [
    {"name": "amount", "type": 0, "defF": 0},
    {"name": "ready", "type": 2, "defB": 1}
  ],
  "states": [
    {"name": "A", "clip": "graph/a.anim", "speed": 1, "loop": true},
    {"name": "B", "clip": "graph/b.anim", "speed": 1, "loop": false}
  ],
  "transitions": [
    {
      "from": 0, "to": 1, "duration": 0.2,
      "conds": [
        {"param": 0, "op": 0, "thr": 0.5},
        {"param": 1, "op": 4}
      ]
    },
    {
      "from": 1, "to": 0, "duration": 0,
      "hasExit": true, "exitTime": 0.75, "conds": []
    }
  ]
}
```

## Current capability boundary

This is a flat graph. There is no AnyState source: `from=-1` has no wildcard
meaning. There is no nested-state-machine traversal, normalized clip-end gate,
or in-flight blend-preemption mode in this wire contract. Clip-finished
behavior requires the playback owner's actual clip information and a separately
supported integration; `loop=false` alone does not generate a graph exit.

The public [state-machine conformance fixture](../tests/middleware/animation/test_jce_anim_sm.c)
and [installed-SDK CPU observer](../tests/consumers/animation_action_lab/README.md)
are reproducible verification entry points. Their graph observations do not
replace actual skeletal playback, Editor interaction or application validation.
