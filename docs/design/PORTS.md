# Audio and event ports (AI slop with minimum changes)

This document describes how AAP organizes plugin inputs and outputs as
**ports**, and how port layouts are configured and changed at run time.

## Concepts

A **port** is one logical connection. An audio port carries one or more
channels; one channel used to be one "port".

| property | values | notes |
|---|---|---|
| `id` | uint32 | Stable across plugin versions. Hosts persist it for routing. It is not the position. |
| `kind` | `AAP_PORT_KIND_AUDIO`, `AAP_PORT_KIND_EVENT` | |
| `direction` | `AAP_PORT_DIRECTION_INPUT`, `AAP_PORT_DIRECTION_OUTPUT` | |
| `role` | `AAP_PORT_ROLE_MAIN`, `AAP_PORT_ROLE_AUX` | At most one main port per (kind, direction), always at index 0. Aux covers sidechains and extra outputs. |
| `name` | string | |
| `channel_count` | int | Audio only. |
| `layout` | string tag | Audio only: `mono`, `stereo`, `lcr`, `quad`, `5.1`, `7.1`, `7.1.4`, `ambisonic(order)` or `discrete(n)`. |
| `flags` | bitset | `AAP_PORT_FLAG_OPTIONAL`, `AAP_PORT_FLAG_ENABLED_BY_DEFAULT`, `AAP_PORT_FLAG_NOTES`. |
| `enabled` | bool | A disabled port has no buffers. |

**Index spaces.** Ports are indexed per (kind, direction), with the main port
at index 0, as in VST3, CLAP and JUCE.

**Event ports.** Every plugin has a main event input and a main event output,
whether it is an instrument or an effect. The framework creates them, and
plugins do not report them. Their IDs are reserved:
`AAP_PORT_ID_MAIN_EVENT_INPUT` and `AAP_PORT_ID_MAIN_EVENT_OUTPUT`. They carry
UMP: notes, parameter changes and notifications, and AAPXS SysEx8. Aux event
ports are reserved for the future; use UMP groups meanwhile.

**Audio buffers.** Each audio port has `channel_count` planar float buffers.
Channels are never interleaved.

## Where ports come from

Port information is **not** in `aap_metadata.xml`. There is no `<port>` element,
and `<port>` is no longer authored. The instance is the source of truth.

- **Plugins that implement the ports extension** report their audio ports and
  declare `urn://androidaudioplugin.org/extensions/ports/v1` in their
  metadata. `<extensions bom="0.12.1" />` declares it as well. BOM 0.12.1 is
  0.12.0 plus the ports extension.
- **Other plugins** get the category defaults from the framework:
  - an `Effect` has a stereo main input and a stereo main output;
  - an `Instrument` has a stereo main output;
  - both have the main event ports.

## Plugin API

### Reporting ports

A plugin returns an `aap_ports_extension_t` (`aap/ext/ports.h`) from
`get_extension()`:

- `get_port_count(kind, direction)` and `get_port(kind, direction, index)`
  report the **audio** ports only.
- `apply_layout(request)` is optional (may be NULL). The host calls it only
  when the plugin is not active. It accepts or rejects the whole layout
  atomically, and must leave the layout unchanged when it returns false.

`samples/aappluginsample/src/main/cpp/effect/aap-effect-sample.cpp` is an
example that switches between mono and stereo.

### Accessing buffers

`aap_buffer_t` has port accessors. They exist only when
`host->get_extension(host, AAP_PORTS_EXTENSION_URI)` returns non-NULL:

- `get_port_count(self, kind, direction)`;
- `get_audio_channel_count(self, direction, port)`: the channels actually
  allocated, which is 0 for a disabled port;
- `get_audio_channels(self, direction, port)`: the channel buffers, or NULL;
- `get_event_buffer(self, direction, port)`: starts with `AAPMidiBufferHeader`;
- `get_event_buffer_capacity(self, direction, port)`.

Always take the channel count from the buffer, not from what the plugin
reported or accepted: until the host prepares again, the buffers keep the
previous layout. `prepare()` may be called again on an instance that was
prepared before (see "Re-prepare"), and plugins must re-read their buffers
then.

`num_ports()` and `get_buffer(index)` remain as a flattened view until 1.0:
audio input channels, audio output channels, event input, event output.

### Changing ports

To change its own ports (a patch or a preset with another layout), the plugin
calls `notify_ports_changed()` on the host extension
`aap_ports_host_extension_t`:

- `AAP_PORTS_CHANGED_NAMES`: only names changed. Allowed at any time.
- `AAP_PORTS_CHANGED_LAYOUT`: anything that affects buffers (port count,
  channel counts, enabled ports).

It is realtime-safe. The plugin keeps processing with its current buffers
until the host prepares it again, which may never happen.

## Host API

C++ (`aap::RemotePluginInstance`):

- `getNumPorts(kind, direction)`, `getPort(kind, direction, index)`, and
  `getMainEventPortIndex(direction)`. `PortInformation::getPortIndex(channel)`
  maps a channel to its flattened port index.
- `applyPortLayout(request)`: requests a layout from the plugin when not
  active. On success the instance becomes UNPREPARED, and the host calls
  `prepare()` again.
- `setPortsChangedHandler(handler)`: receives `AAP_PORTS_CHANGED_*`. To follow a
  layout change, the host deactivates the instance if needed, then calls
  `refreshPortLayout()` and `prepare()` again.
  - Changes notified while no handler is set are delivered to the next handler
    as soon as it is set.
  - Clearing or replacing the handler waits for running calls to the previous
    one, so its owner can be destroyed right after clearing it.

Kotlin (`NativeRemotePluginInstance` and `AudioPluginInstance`): `getPortCount()`,
`getPort()`, `applyPortLayout(List<PortLayoutRequest>)`, `refreshPortLayout()` and
`setPortsChangedListener(IntConsumer?)`. `NativeRemotePluginInstance` also has
`getAudioPortIndices()` and `getMainEventPortIndex()`.

`androidaudioplugin-manager` already follows plugin-initiated layout changes,
keeping the event buffer size it prepared with.

## Wire protocol

No AIDL signature changes. Everything goes through the ports AAPXS.

### Port mode and legacy mode

| host runtime | plugin | mode |
|---|---|---|
| new | declares the ports extension | port mode |
| new | does not declare it (including older APKs) | legacy mode |
| old | any | legacy mode |

- **Client:** port mode if the plugin declares the extension in its metadata.
  An older service is never sent a ports request.
- **Service:** port mode once the client has asked for the layout. An older
  client never asks.
- **Legacy mode** is the previous behavior: both sides compute the same port
  list, from `<port>` or the category defaults, and register one buffer per
  port.

### Opcodes

| opcode | direction | handled by |
|---|---|---|
| `GET_LAYOUT` (1) | host → plugin | Framework. Returns all ports, including the event ports, with the layout generation. |
| `COMMIT_BUFFER_LAYOUT` (2) | host → plugin | Framework. Commits where each port's buffer is in the pool. |
| `APPLY_LAYOUT` (3) | host → plugin | The plugin's `apply_layout`. |
| `NOTIFY_PORT_NAMES_CHANGED` (-1) | plugin → host | Coalesced, payload-free. |
| `NOTIFY_PORT_LAYOUT_CHANGED` (-2) | plugin → host | Coalesced, payload-free. |

### Buffer pool

In port mode, each instance has **one shared memory pool**:

1. The client reads the layout (`GET_LAYOUT`) and computes a buffer layout.
   It has one entry per flattened port, each with an offset and a size, and
   offsets are 64-byte aligned.
2. The client commits it (`COMMIT_BUFFER_LAYOUT`) with the generation it was
   based on. The service rejects it if the generation is stale or the
   instance is active.
3. `beginPrepare`, then `prepareMemory(instance, 0, poolFD)` with the only FD,
   then `endPrepare`. The service validates the layout against the actual
   pool: in bounds, no overlaps, large enough.

If the commit fails on the first prepare, the client falls back to per-port
buffers.

### Generation

The service increments the layout generation when `apply_layout` succeeds and
when the plugin notifies a layout change, but not on a name change. A buffer
layout based on an older generation is rejected, so a host that raced with a
plugin change simply reads the layout again.

### Re-prepare

An INACTIVE instance with a pool can be prepared again, with a **new pool**,
for a new layout or for a new frame count. The previous pool stays mapped
until the next swap. Legacy mode never re-prepares.

```
host                                 service
 |  deactivate (if ACTIVE)  ---------> plugin->deactivate()
 |  [host request] APPLY_LAYOUT -----> plugin->apply_layout(); generation++
 |  GET_LAYOUT ----------------------> {generation, ports}
 |  allocate the pool, compute the buffer layout
 |  COMMIT_BUFFER_LAYOUT ------------> generation and state checked
 |  beginPrepare / prepareMemory / endPrepare --> map the new pool, plugin->prepare()
 |  activate
```

## Format wrappers and hosts

| project | role | mapping |
|---|---|---|
| aap-juce plugin wrapper | plugin | Every JUCE port is an AAP port. `apply_layout` maps to `checkPortsLayoutSupported()` and `setPortsLayout()`. |
| aap-juce host format | host | Every AAP audio port is a JUCE port. A host layout change is requested from `canApplyPortsLayout()`. A plugin-initiated change is handled like VST3 `restartComponent(kIoChanged)`: on the message thread the instance is released, its JUCE ports follow the new layout, and it is prepared again. |
| aap-lv2 | plugin | LV2 port groups (`pg:mainInput`, `pg:mainOutput`, `pg:sideChainOf`) become ports; ungrouped ports become the main ports. No `apply_layout`. |
| aap-clap-hosting-helper | plugin | CLAP audio ports per port. A plugin-initiated change is applied on the main thread: `requestRestart()` while active, then `audio-ports` rescan. |
| aap-cmajor | plugin | The loaded patch's ports. A patch with another layout notifies `LAYOUT`. |

## Until 1.0

These stay only for compatibility, and are removed at 1.0 together with the
`<parameters>` list:

- legacy mode and per-port buffer registration;
- the `<port>` reader;
- the flattened `num_ports()` / `get_buffer()` view.
