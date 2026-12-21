---
title: "Smart Mode: the Routing Card"
description: How to read the routing card Smart Mode shows before each routed turn.
nav_section: Advanced
nav_order: 63
slug: smart-mode-orchestration
---

With Smart Mode on, each main turn runs on the role its complexity calls for: Trivial and Simple turns on Utility, Standard on Implementation, Complex on Strategic. A 🧠 routing card in the transcript shows each decision, just before the reply. For the overview, see [Smart Mode](smart-mode.md).

```
🧠 Smart Mode                                    14:32
   → claude-opus-4-5  · effort high  · complex   medium → high · session +1
   ● orchestrate
```

| Part | Meaning |
|------|---------|
| `→ claude-opus-4-5` | the model the turn was sent to |
| `effort high` | the reasoning effort it was given |
| `complex` | the [complexity tier](smart-mode-routing.md#complexity-scaled-effort) |
| `medium → high` | effort moved from your baseline to this value (shown only when it moved) |
| `correction` / `continuation` / `payload` | why the tier was raised above the prompt text's own score |
| `session +1` | the [session correction](smart-mode-routing.md#the-cascade-correction) currently applied |
| `● orchestrate` | the main turn follows its tier's role |

The card is display-only: it is never sent to the model and never saved to the thread. Each turn's header also names the model that actually served it.

:::note
Earlier versions also handed mechanical work to cheaper `task` subagents. jibe no longer has subagents; Smart Mode routes the main turn and jibe's internal calls only. `JIBE_SMART_NO_ORCHESTRATE=1` keeps the main turn on the model you selected.
:::
