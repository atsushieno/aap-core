
# AAP: AOSP Audio Plugins

![](https://github.com/atsushieno/aap-core/workflows/build%20dist/badge.svg)

| | |
|-|-|
| <img alt="uapmd-cmp v0.8-pre sshot" src="docs/images/uapmd-cmp-v0.8-pre.jpg" /> | <img alt="Greenhouse official screenshot" src="https://raw.githubusercontent.com/meteaurestudios/greenhouse/refs/heads/main/docs/images/greenhouse.webp" width="50%" height="50%" /> |
| [![AAP + UAPMD demonstration (2026.5)](https://img.youtube.com/vi/OXSoqKCzbK4/0.jpg)](https://www.youtube.com/watch?v=OXSoqKCzbK4 " AAP + UAPMD demonstration (2026.5) ") | [![mars sfizz android uapmd kmp 202611](https://img.youtube.com/vi/l0U6ImZNq-U/hqdefault.jpg)](https://www.youtube.com/watch?v=l0U6ImZNq-U "mars sfizz android uapmd kmp 202611") |

## What is AAP?

**AAP** (AOSP Audio Plugins) is an open source plugin format and ecosystem designed to bring audio plugins to AOSP platforms, including Android.

AOSP platforms lack commonly used audio plugin format. On Windows and other desktops, VSTs are popular. On Mac and iOS (including iPadOS) there is AudioUnit. On Linux LV2 is used, as well as VST2 (or compatibility) and VST3.

None of them work on Android. The AOSP Audio Plugins (AAP) project is to fill this gap.

(For convenience, we mostly use the term "Android" to represent AOSP platforms here.)

AAP is an **audio plugin ecosystem**, not just a format without implementation. There are multiple OSS hosts that are either built for Android or in cross-platform manner, and many popular **existing** OSS plugins (and potentially commercial plugins) ported from desktop. Therefore -

- **DAW developers** do not have to prepare every instrument and effect that users can use, and can unleash their users' creativity by popular plugins.
- **instrument and effect developers** can expand their target to DAW users and do not have to implement every single trackmaking feature by themselves.
- **user musicians** do not have to be tied to specific instruments on the DAW of their choice, or feel alienated in awkward "Google Android only" world.

With AAP, we can foresee products that "support Windows, Mac, Linux, iOS **and Android**" in this industry.

## How AAP ecosystem is designd and built

AAP aims to provide an inclusive standard for audio plugin, adopted to Android applications ecosystem. The license is permissive (MIT). It is designed to be usable like other specific audio plugin formats like [VST3](https://github.com/steinbergmedia/vst3sdk), [LV2](https://lv2plug.in/), [CLAP](https://github.com/free-audio/clap), and so on, as long as their features are supported in AAP. Note that those desktop formats are not designed to work on AOSP platforms - AAP is more like [AudioUnit v3 on iOS](https://developer.apple.com/documentation/audiotoolbox/audio_unit_v3_plug-ins).

AAP is designed as a generic plugin format so that multi-format audio plugin SDKs can support it. We have [aap-lv2](https://github.com/atsushieno/aap-lv2) and [aap-juce](https://github.com/atsushieno/aap-juce/) repositories that achieve these objectives to some extent.

See our [list of AAP plugins and hosts](https://github.com/atsushieno/aap-core/wiki/List-of-AAP-plugins-and-hosts) to find what are available now.

AAP makes it possible for musicians to use the plugins they use on desktop, on Android (as long as the ports exist). Note that sharing their state binary data bytes are incompatible between plugin formats (including AAP) each other.

## Trying it out on Android devices

AAP is an audio plugin ecosystem, which makes most sense by having both audio plugins and DAWs / audio plugin hosts. Some of the plugins are published to [Google Play Store](https://play.google.com/store/apps/developer?id=atsushieno) (with some delays, due to [some Google Play Store problem](https://atsushieno.github.io/2026/11/27/aap-project-and-google-play-store-releases.html)), but the latest and greatest set of APKs are always on the GitHub Releases.

You can use [Obtainium](https://obtainium.imranr.dev/) or [ObtainX](https://bikram-agarwal.github.io/obtainx/) to install those apps from GitHub Releases, which are automatically built and released by their GitHub Actions workflows.

@atsushieno personally use ObtainX and batch import the list of relevant GitHub repos: https://gist.github.com/atsushieno/82423599808d685b215a4db233979f63

Note that they are not trusted application for your Android system. You can always let some AI agents or other entities verify the code behavior by yourself, instead of blindly trust anyone else (including those bots behind Google Play Store).

## AAP features, characteristics, unique points

**Android is supported, and it is the first citizen** : no other audio plugin formats achieve that (except for the [AudioRoute SDK](https://github.com/AudioRoute/AudioRoute-SDK) which existed until around 2021). Hosts and plugins are distributed as different apps and therefore live in different process spaces.

**Out-process model, between host activities and plugin services** : AAP is designed to work for AOSP platforms, which have strict separation on each application process space. Namely, hosts are not supposed to (or simply unable to) load arbitrary shared libraries from plugins that reside in other applications. Thus AAP DAWs (plugin hosts) and AAPs (plugins) have to communicate through IPC mechanism. AAP uses Binder IPC through NdkBinder API which was introduced at Android 10. Also, the framework makes full use of Android shared memory (ashmem) throughout the audio/MIDI buffer processing.

![AAP process model](docs/images/aap-process-model.png)

**Plugin GUI in DAW** : AAP supports GUI implemented by each plugin app (apk), either in native View (Android 11+) or experimental Web view (complicated data access required). AAP DAWs can launch plugin UI within its own app (apk) as our [screenshots](https://github.com/atsushieno/aap-core/wiki/Screenshots) prove (also on this README page). See [GUI design doc](docs/design/GUI.md) for more details.

**Extensibility** : AAP provides extensibility foundation as well as some Standard Extensions such as state and presets (not quite enough to name yet), that are queried by URI. But unlike desktop audio plugin frameworks, a host has to interact with a plugin through MIDI2 event messaging (as they live in separate processes by Android platform nature), and therefore an extension has to also provide the messaging implementation called AAPXS (AAP extensibility service) apart from the API itself. We have [some dedicated documentation for extensibility](docs/EXTENSIONS.md) for more details.

**Fast meta data scanning without instantiating plugins** : like AudioUnit, LV2 or VST >= 3.7 (unlike VST < 3.6, or CLAP), we expect plugin metadata (`res/xml/aap_metadata.xml`) describes its ports, which is essential to faster plugin scanning.

**Permissive license** : It is released under the MIT license. Same as CLAP and VST3 (3.8+), similar to LV2 (ISC). Note that by Android platform ecosystem nature, the built binary APKs most likely contain Apache 2.0-licensed code.

**Works with MIDI 2.0 Standards** : AAP makes extensive use of MIDI 2.0 in a couple of ways.
(1) AAP has ability to turn an instrument plugin into a [Android MidiDeviceService](https://developer.android.com/reference/android/media/midi/package-summary), and [MidiUmpDeviceService](https://developer.android.com/reference/android/media/midi/MidiUmpDeviceService) on Android 15 or later.
(2) AAP supports 32-bit parameters (typically float), and parameter changes are transmitted as MIDI 2.0 UMP System Exclusive 8 messages (via "midi2" input port). LV2 specified Atom, CLAP specified its own events format, and we use UMP.

**C/C++ and Kotlin supported**: public plugin API is provided as the C API. For hosting, some utilized API is implemented for C++ and Kotlin, but officially it is only for reference purpose without stability. We don't really treat our API as stable until AAP 1.0 Stable is released. We recommend to use APIs from audio plugin framework or SDKs, such as JUCE or LV2 API for plugins, JUCE or CLAP API for hosting (we provide [a pseudo CLAP API bridge](https://github.com/atsushieno/aap-clap-hosting-helper)), and port them to AAP.


## How AAPs work: technical background

AAP distribution structure is simple; both hosts (DAWs) and plugins (instruments/effects) can be shipped as Android applications (via Google Play etc.) respectively:

- AAP Host (DAW) developers can use AAP hosting API to query and load the plugins, then deal with audio data processed by them.
- AAP (Plugin) developers works as a service, processes audio and MIDI messages.

From plugin app packagers perspective and users perspective, it can be distributed like a MIDI device service. Like Android Native MIDI (introduced in Android 10.0), AAP processes all the audio stuff in native land (it still performs metadata queries and service queries in Dalvik/ART land).

AAP developers create audio plugin in native code using Android NDK, create plugin "metadata" as an Android XML resource (`aap_metadata.xml`), and optionally implement `org.androidaudioplugin.AudioPluginService` which handles audio plugin connections using Android SDK, then package them together. The metadata provides developer details, port details (as long as they are known), and feature requirement details.


## How to create AAP plugins

[Developers Guide](./docs/DEVELOPERS.md) contains some essential guide and some details on various topics. We have a dedicated plugin development guide for:

1. [building from scratch](./docs/PLUGIN_SCRATCH_GUIDE.md)
2. [importing from LV2 plugins](https://github.com/atsushieno/aap-lv2)
3. [importing from JUCE plugins](https://github.com/atsushieno/aap-juce)

We basically recommend (2) or (3) as our API is not stabilized yet. So if you take the (1) approach, then you are supposed to update source code whenever necessaey as we introduce API/ABI breakage.

(We don't really assure the consistency on how we import LV2 and JUCE bits either, but *their* API would be in general stable.)

## Building

You can open this directory in Android Studio (fairly up-to-date version is required) as the top-level project directory and build it. Or run `./gradlew` there from your terminal.

For more details, see [DEVELOPERS.md](./docs/DEVELOPERS.md) and [HACKING.md](./docs/HACKING.md).


## Resources

### Discord community

We have a community channel at [Android Audio Devs Discord](https://discord.com/invite/EHcdTgTpah): #aap (thanks to @meteaurestudios). Note that it is NOT my server.

### issue reporting and discussions

We use [GitHub issues](https://github.com/atsushieno/aap-core/issues) and [GitHub discussions](https://github.com/atsushieno/aap-core/discussions).

Or whoever avoids GitHub, use Discord community ^, or reach @atsushieno at Bsky, Mastodon, etc. (public posts are preferred)

### wiki pages

- [Screenshots]((https://github.com/atsushieno/aap-core/wiki/Screenshots))
- [List of AAP Plugins and Hosts]((https://github.com/atsushieno/aap-core/wiki/List-of-AAP-plugins-and-hosts))
- [Presentations](https://github.com/atsushieno/aap-core/wiki/Presentations)
- [Are We Audio Plugin Format Yet?](https://github.com/atsushieno/aap-core/wiki/Are-We-Audio-Plugin-Format-Yet%3F)
- [FAQ](https://github.com/atsushieno/aap-core/wiki/FAQ)
- [Participating](https://github.com/atsushieno/aap-core/wiki/Participating)

### static docs

- [DEVELOPERS.md](docs/DEVELOPERS.md) contains more on plugin and host development.
- [PLUGIN_SCRATCH_GUIDE.md](docs/PLUGIN_SCRATCH_GUIDE.md) contains how to get started with plugin development using our own (unstable!) API.
- [HACKING.md](docs/HACKING.md) contains how to build and hack this framework itself.
- [design/OVERVIEW.md](docs/design/OVERVIEW.md) contains some technical background and design decisions that we have made in this framework.


## Licenses

AOSP Audio Plugins sources are released under the MIT License. Binary artifacts most likely contain Apache 2.0-licensed materials.

In `androidaudioplugin-midi-device-service` module, there are some sources copied from [jalv](https://gitlab.com/drobilla/jalv) project, namely those files under `zix` directory, and they are distributed under the ISC license.

aapinstrumentsample also imports [true-grue/ayumi](https://github.com/true-grue/ayumi) which is distributed under the MIT License.

androidaudioplugin-midi-device-service also imports the following code:

- [google/oboe](https://github.com/google/oboe) which is released under Apache V2 License.
- [g200kg/webaudio-controls](https://github.com/g200kg/webaudio-controls/) which is released under Apache V2 License.

androidaudioplugin-manager imports [Tracktion/choc](https://github.com/Tracktion/choc/) which is released unde the ISC license.
