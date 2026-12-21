# Audio and event buses (AI slop with minimum changes)

This document describes how AAP organizes plugin inputs and outputs as
**buses**, and how bus layouts are configured and changed at run time.

## Concepts

A **bus** is one logical connection that groups channels. An audio bus carries
one or more channels; an event bus carries UMP.

A **port** is not an alias for a bus. A port can contain the buffer of one
channel, or the buffers of multiple channels:

- with explicit `<port>` declarations (deprecated), one port is one
  channel; an effect with stereo input and output has four audio ports, and
  the audio ports of each direction form its main bus;
- without them, an effect will have two ports, a main input and a main
  output, with two channels each. With the buses extension, the layout will
  be similar.

How the buffers of the ports are allocated in shared memory and laid out is
not defined by either of these. It is an agreement between the host and the
plugin of each implementation and version, which the framework interprets
(see "Bus mode and legacy mode" and "Buffer pool" for the current ones).

Bus types and functions belong to the buses extension. The bus accessors
that remain in `aap_buffer_t` are optional (see "Accessing buffers").

The bus types are in `aap/ext/buses.h`, a C API: `aap_bus_kind`,
`aap_bus_role`, `aap_bus_info_t` and the layout tags (`AAP_BUS_LAYOUT_MONO`,
`AAP_BUS_LAYOUT_STEREO`, `AAP_BUS_LAYOUT_DISCRETE_PREFIX`).
`aap/android-audio-plugin.h` has no bus types.

| property | values | notes |
|---|---|---|
| `id` | uint32 | Stable across plugin versions. Hosts persist it for routing. It is not the position. |
| `kind` | `AAP_BUS_KIND_AUDIO`, `AAP_BUS_KIND_EVENT` | |
| `direction` | `AAP_PORT_DIRECTION_INPUT`, `AAP_PORT_DIRECTION_OUTPUT` | |
| `role` | `AAP_BUS_ROLE_MAIN`, `AAP_BUS_ROLE_AUX` | At most one main bus per (kind, direction), always at index 0. Aux covers sidechains and extra outputs. |
| `name` | string | |
| `channel_count` | int | Audio only. For a disabled bus, what it has when enabled. |
| `layout` | string tag | Audio only: `mono`, `stereo`, `lcr`, `quad`, `5.1`, `7.1`, `7.1.4`, `ambisonic(order)` or `discrete(n)`. |
| `flags` | bitset | `AAP_BUS_FLAG_OPTIONAL`, `AAP_BUS_FLAG_ENABLED_BY_DEFAULT`, `AAP_BUS_FLAG_NOTES`. |
| `enabled` | bool | A disabled bus has no buffers. |

- `AAP_BUS_FLAG_OPTIONAL`: the host may disable the bus. Other buses are always
  enabled.
- `AAP_BUS_FLAG_ENABLED_BY_DEFAULT`: an optional bus that is enabled unless the
  host disables it.
- `AAP_BUS_FLAG_NOTES`: an event bus that consumes (input) or produces (output)
  note events.

**Index spaces.** Buses are indexed per (kind, direction), with the main bus
at index 0, as in VST3, CLAP and JUCE.

**Event buses.** Every plugin has a main event input and a main event output,
whether it is an instrument or an effect. The framework creates them, and
plugins do not report them. Their IDs are reserved:
`AAP_BUS_ID_MAIN_EVENT_INPUT` and `AAP_BUS_ID_MAIN_EVENT_OUTPUT`. They carry
UMP: notes, parameter changes and notifications, and AAPXS SysEx8. Aux event
buses are reserved for the future; use UMP groups meanwhile.

**Audio buffers.** Each audio bus has `channel_count` planar float buffers.
Channels are never interleaved.

### Channel order

The layout tag defines which speaker each channel of the bus is for. The order
is that of the AAudio channel masks (`AAUDIO_CHANNEL_*` in `aaudio/AAudio.h`):
the channels in the mask, from the lowest bit to the highest.

| tag | channels | order | AAudio mask |
|---|---|---|---|
| `mono` | 1 | M | `MONO` |
| `stereo` | 2 | FL FR | `STEREO` |
| `lcr` | 3 | FL FR FC | `TRI` |
| `quad` | 4 | FL FR BL BR | `QUAD` |
| `5.1` | 6 | FL FR FC LFE BL BR | `5POINT1` |
| `7.1` | 8 | FL FR FC LFE BL BR SL SR | `7POINT1` |
| `7.1.4` | 12 | FL FR FC LFE BL BR SL SR TFL TFR TBL TBR | `7POINT1POINT4` |
| `ambisonic(order)` | (order + 1)² | ACN, with SN3D normalization | none |
| `discrete(n)` | n | no speaker assignment | none |

F is front, B is back, S is side, T is top, and C is center. Note that `lcr` is
**not** in the order of its name.

- `channel_count` must match the tag.
- In `quad` and `5.1`, BL and BR are the only surround pair. A format that calls
  it "surround" or "side" uses the same two channels.
- Plugins and hosts must not guess speakers from the channel count of a
  `discrete(n)` bus.
- A wrapper or a host whose format has another order converts it when it maps
  channels to buffers. Nothing in the framework reorders channels.

In JUCE, `mono` to `5.1` and ambisonics have the same order, but these do not:

| tag | JUCE process block order | JUCE channel index for each AAP channel |
|---|---|---|
| `7.1` | L R C LFE Lss Rss Lrs Rrs | 0 1 2 3 6 7 4 5 |
| `7.1.4` | L R C LFE Lss Rss Tfl Tfr Trl Trr Lrs Rrs | 0 1 2 3 10 11 4 5 6 7 8 9 |

## Where buses come from

Bus information is **not** in `aap_metadata.xml`. There is no `<bus>` element.
The instance is the source of truth.

**The `<port>` element in `aap_metadata.xml` is deprecated.** Do not author it.
Support for it exists only for the transitional versions, and it will be
removed in the stable release.

- **Plugins that implement the buses extension** report their audio buses and
  declare `urn://androidaudioplugin.org/extensions/buses/v2` in their
  metadata. `<extensions bom="0.13.0" />` declares it as well.
- **Other plugins** get the category defaults from the framework:
  - an `Effect` has a stereo main input and a stereo main output;
  - an `Instrument` has a stereo main output;
  - both have the main event buses.
- **Older plugins that declare the deprecated `<port>` elements** and do not
  implement the buses extension keep their ports as declared, one channel
  each, until the stable release. The framework groups them into main buses:
  all the audio ports of a direction form the main audio bus of that
  direction, and the first MIDI2 port of each direction is the main event bus.
  Other MIDI2 ports are reachable only through `get_buffer(index)`.

In the last two cases the main buses exist without the buses extension.

## Plugin API

### Reporting buses

A plugin returns an `aap_buses_extension_t` (`aap/ext/buses.h`) from
`get_extension()`:

- `get_bus_count(kind, direction)` and `get_bus(kind, direction, index)`
  report the **audio** buses only.
- `set_bus_enabled(busId, enabled)` is optional (may be NULL). It enables or
  disables one bus, which keeps its layout. The framework calls it only to
  change the state, and never to disable a bus without `AAP_BUS_FLAG_OPTIONAL`.
- `apply_layout(request)` is optional (may be NULL). It sets the layouts of the
  listed buses, and the others keep theirs. It accepts or rejects the whole
  request atomically. It does not enable or disable buses: a disabled bus has
  the new layout when it is enabled.
- `is_layout_supported(request)` tells whether `apply_layout` would accept the
  same request, without changing anything. A plugin that has `apply_layout`
  should have it too: if it is NULL, hosts are told that no layout is supported.

The host calls the last three only when the plugin is not active. The plugin must
leave its buses unchanged when `set_bus_enabled` or `apply_layout` returns false.

`samples/aappluginsample/src/main/cpp/effect/aap-effect-sample.cpp` is an
example that switches between mono and stereo.

### Accessing buffers

`num_ports()`, `get_buffer(index)` and `get_buffer_size(index)` are a
flattened view of the buffers, in the order that the implementation lays them
out. The current implementation has one buffer per audio channel and one per
MIDI2 port. In bus mode, and for the category defaults, the order is audio
input channels, audio output channels, event input, event output. For
declared `<port>` elements, it is the declaration order, followed by the
MIDI2 input and output that the framework adds when no MIDI2 port of that
direction is declared.

`aap_buffer_t` also has **optional** bus accessors over the same buffers. They
exist only when `host->get_extension(host, AAP_BUSES_EXTENSION_URI)` returns
non-NULL, and the framework is not expected to fill them:

- `get_audio_channel_count(self, direction, busIndex)`: the channels actually
  allocated, which is 0 for a disabled bus;
- `get_audio_channels(self, direction, busIndex)`: the channel buffers, or NULL;
- `get_event_buffer(self, direction, busIndex)`: starts with
  `AAPMidiBufferHeader`;
- `get_event_buffer_capacity(self, direction, busIndex)`.

A plugin that implements the buses extension reports its own audio bus
count; without the extension, there is at most the main bus (index 0) for
each kind and direction.

Always take the channel count from the buffer, not from what the plugin
reported or accepted: until the host prepares again, the buffers keep the
previous layout. `prepare()` may be called again on an instance that was
prepared before (see "Re-prepare"), and plugins must re-read their buffers
then.

### Changing buses

To change its own buses (a patch or a preset with another layout), the plugin
calls `notify_buses_changed()` on the host extension
`aap_buses_host_extension_t`:

- `AAP_BUSES_CHANGED_NAMES`: only names changed. Allowed at any time.
- `AAP_BUSES_CHANGED_LAYOUT`: anything that affects buffers (bus count,
  channel counts, enabled buses).

It is realtime-safe. The plugin keeps processing with its current buffers
until the host prepares it again, which may never happen.

## Host API

C++ (`aap::RemotePluginInstance`, in `aap/core/host/plugin-instance.h`):

- `getNumBuses(kind, direction)`, `getBus(kind, direction, index)`, and
  `getMainEventPortIndex(direction)`, which are on `aap::PluginInstance` (the
  base of both the local and the remote instance). `aap::BusInformation` (also in
  `plugin-instance.h`) describes a bus, and
  `BusInformation::getPortIndex(channel)` maps a channel to its index in the
  flattened view.
- Hosts resolve bus buffers through these and `get_buffer(index)` /
  `get_buffer_size(index)`, not through the optional bus accessors of
  `aap_buffer_t`.
- `setBusEnabled(busId, enabled)` and `applyBusLayout(request)`: change the
  buses when not active. On success the instance becomes UNPREPARED, and the
  host calls `prepare()` again.
- `isBusLayoutSupported(request)`: asks the plugin whether `applyBusLayout()`
  would accept the request, when not active. It changes nothing, and the
  instance stays prepared.
- `setBusesChangedHandler(handler)`: receives `AAP_BUSES_CHANGED_*`. To follow a
  layout change, the host deactivates the instance if needed, then calls
  `refreshBusLayout()` and `prepare()` again.
  - Changes notified while no handler is set are delivered to the next handler
    as soon as it is set.
  - Clearing or replacing the handler waits for running calls to the previous
    one, so its owner can be destroyed right after clearing it.

### Enabling and disabling a bus

```cpp
instance->deactivate(); // if it is active
auto error = instance->setBusEnabled(busId, true); // empty on success
instance->prepare(frameCount, sampleRate);         // allocates the new buffers
instance->activate();
```

- The bus keeps its layout. `BusInformation::getChannelCount()` of a disabled
  bus is 0, as it has no buffers; `getLayoutChannelCount()` is what it has when
  enabled.
- Only a bus with `AAP_BUS_FLAG_OPTIONAL` can be disabled.
- To enable a bus with another layout, call `applyBusLayout()` first. The two
  calls are not atomic.

Kotlin (`NativeRemotePluginInstance` and `AudioPluginInstance`): `getBusCount()`,
`getBus()`, `setBusEnabled(busId, enabled)`,
`applyBusLayout(List<BusLayoutRequest>)`,
`isBusLayoutSupported(List<BusLayoutRequest>)`, `refreshBusLayout()` and
`setBusesChangedListener(IntConsumer?)`. `NativeRemotePluginInstance` also has
`getAudioPortIndices()` and `getMainEventPortIndex()`. `BusInformation` has
`flags`, `enabled` and `layoutChannelCount`, like the C++ one.

`androidaudioplugin-manager` already follows plugin-initiated layout changes,
keeping the event buffer size it prepared with.

## Wire protocol

No AIDL signature changes. Everything goes through the buses AAPXS.

### Bus mode and legacy mode

| host runtime | plugin | mode |
|---|---|---|
| new | declares the buses extension | bus mode |
| new | does not declare it (including older APKs) | legacy mode |
| old | any | legacy mode |

"The buses extension" here is v2. v1 (in aap-core 0.12.x, BOM 0.12.1 to 0.12.3)
had no `set_bus_enabled`, and the layout request had an `enabled` field. They are
not compatible, so a host or a plugin of v1 works with one of v2 in legacy mode.
A plugin has to be rebuilt **and** declare v2 in its metadata.

- **Client:** bus mode if the plugin declares the extension in its metadata.
  An older service is never sent a buses request.
- **Service:** bus mode once the client has asked for the layout. An older
  client never asks.
- **Legacy mode** is the previous behavior: both sides compute the same port
  list, from `<port>` or the category defaults, and register one buffer per
  port.

### Opcodes

| opcode | direction | handled by |
|---|---|---|
| `GET_LAYOUT` (1) | host → plugin | Framework. Returns all buses, including the event buses, with the layout generation. |
| `COMMIT_BUFFER_LAYOUT` (2) | host → plugin | Framework. Commits where each port's buffer is in the pool. |
| `APPLY_LAYOUT` (3) | host → plugin | The plugin's `apply_layout`. |
| `SET_BUS_ENABLED` (4) | host → plugin | The plugin's `set_bus_enabled`. |
| `IS_LAYOUT_SUPPORTED` (5) | host → plugin | The plugin's `is_layout_supported`. |
| `NOTIFY_BUS_NAMES_CHANGED` (-1) | plugin → host | Coalesced, payload-free. |
| `NOTIFY_BUS_LAYOUT_CHANGED` (-2) | plugin → host | Coalesced, payload-free. |

### Buffer pool

In bus mode, each instance has **one shared memory pool**:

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

The service increments the layout generation when `apply_layout` or
`set_bus_enabled` changes the buses, and when the plugin notifies a layout
change, but not on a name change. A buffer layout based on an older generation
is rejected, so a host that raced with a plugin change simply reads the layout
again.

### Re-prepare

An INACTIVE instance with a pool can be prepared again, with a **new pool**,
for a new layout or for a new frame count. The previous pool stays mapped
until the next swap. Legacy mode never re-prepares.

```
host                                 service
 |  deactivate (if ACTIVE)  ---------> plugin->deactivate()
 |  [host request] APPLY_LAYOUT -----> plugin->apply_layout(); generation++
 |  [or] SET_BUS_ENABLED ------------> plugin->set_bus_enabled(); generation++
 |  GET_LAYOUT ----------------------> {generation, buses}
 |  allocate the pool, compute the buffer layout
 |  COMMIT_BUFFER_LAYOUT ------------> generation and state checked
 |  beginPrepare / prepareMemory / endPrepare --> map the new pool, plugin->prepare()
 |  activate
```

## Format wrappers and hosts

| project | role | mapping |
|---|---|---|
| aap-juce plugin wrapper | plugin | Every JUCE bus is an AAP bus. `is_layout_supported` maps to `checkBusesLayoutSupported()`; `apply_layout` and `set_bus_enabled` map to it and `setBusesLayout()`. |
| aap-juce host format | host | Every AAP audio bus is a JUCE bus. `canApplyBusesLayout()` queries `isBusLayoutSupported()`. `prepareToPlay()` applies the layout, and enables and disables the AAP buses to match the JUCE ones, as JUCE does not tell us about `Bus::enable()`. A plugin-initiated change is handled like VST3 `restartComponent(kIoChanged)`: on the message thread the instance is released, its JUCE buses follow the new layout, and it is prepared again. |
| aap-lv2 | plugin | LV2 port groups (`pg:mainInput`, `pg:mainOutput`, `pg:sideChainOf`) become buses; ungrouped ports become the main buses. No `apply_layout`, `is_layout_supported` or `set_bus_enabled`. |
| aap-clap-hosting-helper | plugin | CLAP audio ports per bus. `audio-ports-activation` maps to `setBusEnabled()`, and `configurable-audio-ports` maps to `isBusLayoutSupported()` and `applyBusLayout()`. A plugin-initiated change is applied on the main thread: `requestRestart()` while active, then `audio-ports` rescan. |
| aap-cmajor | plugin | The loaded patch's ports. A patch with another layout notifies `LAYOUT`. |
| uapmd (remidy) | host | Every AAP audio bus is a remidy bus. `process()` gets the audio channel buffers and the main event output buffer through the `PluginInstance` bus lookups and `get_buffer()`. |

## Until 1.0

These stay only for compatibility, and are removed at 1.0 together with the
`<parameters>` list:

- legacy mode and per-port buffer registration;
- the `<port>` reader;
- the flattened `num_ports()` / `get_buffer()` view.
