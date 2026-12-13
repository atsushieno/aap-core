
# AAP Developers Guide

## What this documentation is for

The most important and difficult mission for an audio plugin framework like AAP is to get more plugins (hopefully more "quality" plugins, but that is next). Therefore AAP is designed to make existing things reusable. We have [aap-juce](https://github.com/atsushieno/aap-juce/) to import JUCE plugins and [aap-lv2](https://github.com/atsushieno/aap-lv2) to import LV2 plugins to AAP world, to achieve this goal.

Ideally, as long as you have your plugin in either of those plugin structures, you could just import it, as long as the code is designed to work on Android (i.e. not resorting to desktop specifics such as files, or avoid "sync" API such as those in JUCE FileChooser). If you got things working along with these ways, you would't have to understand the AAP architecture described below.

## AAP package bundle

An AAP (plugin) is packaged as an apk or aab. The plugin is implemented in native code, built as a set of shared libraries.

There is some complexity on how those files are packaged. At the "AAP package helpers" section we describe how things are packaged for each migration pattern.

### Queryable service manifest for plugin lookup

Unlike Apple Audio Units, AAP plugins are not managed by Android system. Instead, AAP hosts can query AAPs using PackageManager which can look for specific services by intent filter `org.androidaudioplugin.AudioPluginService.V4` and AAP "metadata". Here we follow what Android MIDI API does - AAP developers implement `org.androidaudioplugin.AudioPluginService` class and specify it as a `<service>` in `AndroidManifest.xml`. Here is an example:

```
<manifest xmlns:android="http://schemas.android.com/apk/res/android"
          package="org.androidaudioplugin.samples.aapbarebonesample">

  <application ...>
    ...
    <service android:name="org.androidaudioplugin.AudioPluginService"
       android:exported="true" android:label="AAPBareBoneSamplePlugin">
      <intent-filter>
        <action android:name="org.androidaudioplugin.AudioPluginService.V4" />
      </intent-filter>
      <meta-data 
	      android:name="org.androidaudioplugin.AudioPluginService.V4#Plugins"
	      android:resource="@xml/aap_metadata"
        />
    </service>
  </application>
</manifest>
```

The `<service>` element comes up with two `<meta-data>` elements.

You can also specify "extensions" by a `meta-data`, whose `android:name` attribute specifies `org.androidaudioplugin.AudioPluginService.V4#Extensions` , and whose `android:value` indicates a ',' (comma)-separated list of "extension" classes. They are loaded via `Class.forName()` and initialized at host startup time with an `android.content.Context` argument.

The `meta-data` whose `android:name` is `org.androidaudioplugin.AudioPluginService.V4#Plugins` should specify `@xml/aap_metadata` in `android:resource` attribute, and there should be `res/xml/aap_metadata.xml` in the project. The file content looks like this:

```
<plugins xmlns="urn:org.androidaudioplugin.core"
         xmlns:pp="urn:org.androidaudioplugin.port">
  <plugin developer="AAP Developers"
          name="BareBoneSamplePlugin">
    <parameters xmlns="urn://androidaudioplugin.org/extensions/parameters">
      <parameter id="0" name="Output Volume L" default="0.5" minimum="0" maximum="1" />
      <parameter id="1" name="Output Volume R" default="0.5" minimum="0" maximum="1" />
      <parameter id="2" name="Delay L" default="0" minimum="0" maximum="2048" type="integer" />
      <parameter id="3" name="Delay R" default="256" minimum="0" maximum="2048" type="integer" />
    </parameters>
  </plugin>
  
  (more <plugin>s, if any...)
</plugins>
```

In `AndroidManifest.xml`, only one `<service>` and an `aap_metadata.xml` file is required. A plugin application package can contain more than one plugins (like an LV2 bundle can contain more than one plugins e.g. [aap-lv2-mda](https://github.com/atsushieno/aap-lv2-mda) does), and they have to be listed on the AAP metadata.

The `aap_metadata.xml` metadata format is somewhat hacky for now and subject to change. The metadata content is similar to what LV2 metadata `*.ttl` provides. AAP hosts can query AAP metadata resources from all the installed app packages, without instantiating those AAP services (XML is the only viable format for that; it is impossible to choose JSON for example).

Here is the XML content details:

- `<plugin>` element
  - `developer` attribute: name of the plugin developer (person, team, company, etc.).
  - `name` attribute: the display name of the plugin.
  - `icon` is an optional image filename at the root of the plugin's assets, such as `instrument.png`. The Android plugin list uses the package icon when it cannot load an image.
  - `unique-id` attribute: unique ID like `urn:org.androidaudioplugin/samples/aapbarebonepluginsample/TestFilter` .
  - `version` attribute: version ID of the plugin like `1.0`.
  - `category` attribute: category of the plugin. (Currently we expect `Instrument` or `Effect` but maybe this is going to be unnecessary.)
  - `library` attribute: native library file name that contains the plugin entrypoint
  - `entrypoint` attribute: name of the entrypoint function name in the library. If it is not specified, then `GetAndroidAudioPluginFactory` is used.
- `<extensions>` element - lists the extensions that the plugin implements.
  - `<extension>` element
    - `uri` attribute: the extension URI e.g. `urn://androidaudioplugin.org/extensions/ports/v1`.

Audio and event ports are not described in this metadata. Every plugin gets the main event (MIDI 2.0) input and output ports. The audio ports default to stereo input and output for an `Effect`, and stereo output for an `Instrument`. A plugin that needs other audio ports (mono, sidechains, multiple outputs, etc.) implements the ports extension (`aap/ext/ports.h`) and declares `urn://androidaudioplugin.org/extensions/ports/v1` in `<extensions>`, either with an `<extension>` element or with `<extensions bom="0.12.1" />`. (A `bom` attribute is an alias for a set of extensions: `0.12.0` covers parameters, state, presets, midi2 and gui, `0.12.1` adds ports, and `0.12.2` adds offline-rendering, tail and latency.) (`<ports>` was used for that purpose in older versions; hosts still read it only for compatibility with older plugins, until 1.0.) See [design/PORTS.md](design/PORTS.md) for how ports work. Note that the `ports` extension used to be `buses` extension until 0.12.3, so old release materials should be read as such.
- `<parameters>` element - defines a parameter group (can be nested). Note that it resides in its own namespace (since it works as an extension)
  - `name`: attribute: parameter group name.
  - `<parameter>` element
    - `id` attribute: the parameter id integer from `0` to `65535`. It is supposed to not change as long as parameter compatibility is kept. It does not have to be sorted in order, and can have skipped numbers.
    - `name` attribute: the display name.
    - `minimum`, `maximum` attributes: specifies plain value ranges. They are also used to normalize parameter values when they are transported over MIDI 2.0 UMP payloads.
    - `default` attribute: specifies the plain default value.
    - `<enumeration>` element: specifies a candidate value. TODO: currently not implemented.
      - `label` attribute: value label that is shown to user.
      - `value` attribute: the actual value.

`unique-id` is used by AAP hosts to identify the plugin and expect compatibility e.g. state data and versions, across various environments. We end up using some URI like `urn:(http-ish plugin-name)`. For example, LV2 identifies each plugin via URI. Therefore we use `lv2:{LV2 URI}` when importing from the LV2 metadata.

`library` is to specify the native shared library name. It is mandatory; if it is skipped, then it points to `androidaudioplugin` which is our internal library which you have no control.

`entrypoint` is an optional attribute to sprcify custom entrypoint function. `GetAndroidAudioPluginFactory()` is the default value. It is useful if your library has more than one plugin factory entrypoints (like our `libandroidaudioplugin.so` does).

In the current specification, parameter values at the AAP API surface are plain values. When they are transported over MIDI 2.0 controller payloads or AAP parameter SysEx8 messages, they are normalized to 0.0-1.0 using their `minimum` and `maximum` values and encoded as 32-bit unsigned integers. `enumeration` will restrict the value options to the child `<enumeration>` element items. (TODO: not implemented yet)

## AAP Plugin API and implementation

### API references

[Native and Kotlin API references](https://atsushieno.github.io/aap-core/) are generated by GitHub Actions task.

They are by no means stable and are subject to any changes. For stable development, we recommend to rather depend on LV2 API and use aap-lv2, or JUCE API and use aap-juce.

There is also an AIDL within the repo. For better backward compatibility we try to minimize changes to it, but it is meant to be totally for internal use only.

### plugin API

From each audio plugin's point of view, it is locally instantiated by each service application. Here is a brief workflow for a plugin from the beginning, through processing audio and MIDI inputs (or any kind of controls), to the end:

- get plugin factory
- instantiate plugin (pass plugin ID, sampleRate, and extensions)
- prepare (pass initial buffer pointers)
- activate (DAW enabled it, playback is active or preview is active)
- process audio blocks and/or MIDI2 events (pass buffer pointers)
- deactivate (DAW disabled it, playback is inactive and preview is inactive)
- terminate and destroy the plugin instance

This is mixture of what LV2 does and what VST3 plugin factory does.

Here is an example:

```
void sample_plugin_delete(
	AndroidAudioPluginFactory *pluginFactory,
	AndroidAudioPlugin *instance)
{
	delete instance;
}

void sample_plugin_prepare(AndroidAudioPlugin *plugin, AndroidAudioPluginBuffer* buffer)
{
	/* do something */
}

void sample_plugin_activate(AndroidAudioPlugin *plugin) {}

void sample_plugin_process(AndroidAudioPlugin *plugin,
	AndroidAudioPluginBuffer* buffer,
	long timeoutInNanoseconds)
{
	/* do something */
}

void sample_plugin_deactivate(AndroidAudioPlugin *plugin) {}

AndroidAudioPluginState state;
void sample_plugin_get_state(AndroidAudioPlugin *plugin, AndroidAudioPluginState* result)
{
	/* fill state data into result */
}

void sample_plugin_set_state(AndroidAudioPlugin *plugin, AndroidAudioPluginState *input)
{
	/* apply argument input state to the plugin */
}

typedef struct {
    /* any kind of extension information, which will be passed as void* */
} SamplePluginSpecific;

AndroidAudioPlugin* sample_plugin_new(
	AndroidAudioPluginFactory *pluginFactory,
	const char* pluginUniqueId,
	int sampleRate,
	AndroidAudioPluginHost *host)
{
	return new AndroidAudioPlugin {
		new SamplePluginSpecific {},
		sample_plugin_prepare,
		sample_plugin_activate,
		sample_plugin_process,
		sample_plugin_deactivate,
		sample_plugin_get_extension
		};
}

AndroidAudioPluginFactory* GetAndroidAudioPluginFactory ()
{
	return new AndroidAudioPluginFactory { sample_plugin_new, sample_plugin_delete, nullptr };
}
```

`GetAndroidAudioPluginFactory` function is the entrypoint. You can customizible it per plugin (if you do so, specify it on `aap_metadata.xml`), to make it possible to put multiple factories in one shared library. We don't have any example that needed it though (as the `instantiate` function member takes `pluginUniqueId` argument to identify one from multiple plugins).


## Hosting AAP

We have an AAP proof-of-concept host in `samples/aaphostsample` directory. Note that it is a static audio geenrator for now, not a live audio processing client.

AAP plugins are queried via `AudioPluginHostHelper.queryAudioPluginServices()` which subsequently issues `PackageManager.queryIntentServices()`, connected using binder. `aaphostsample` issues queries and lists only remote AAPs.

### Important new requirement for Android 11 or later

Android 11 brought in a new restriction on querying information on other applications on the local system. To make service query based on Android intent, we now have to add [`queries` element](https://developer.android.com/guide/topics/manifest/queries-element) to `AndroidManifest.xml` in any AAP host application within `<manifest>` element:

```
    <queries>
        <intent>
            <action android:name="org.androidaudioplugin.AudioPluginService.V4" />
        </intent>
    </queries>
```

### AAP Kotlin hosting API

AAP hosting API is exposed to Kotlin to some extent, but it is for limited feature. Kotlin is not designed to be realtime safe. Android Binder for applications is not RT-safe either, but that's another story. We'd keep trying to make native implementation closer to RT-safe.

On the other hand, even with the native API, we still have to resort to Kotlin (JVM) API, as there is no NDK API to query and bind Android Service. Therefore, in some AAP native API, we dynamically query and bind AudioPluginServices. We actually manage client's bound AudioPluginServices using `org.androidaudioplugin.hosting.AudioPluginServiceConnector` and `org.androidaudioplugin.hosting.PluginServiceConnection`.

### AAP native hosting API

It is similar to LV2. Ports are connected only by id (an index-like integer) and no port instance structure for runtime buffers. (We know it is [ugly](https://drobilla.net/2019/11/11/lv2-the-good-bad-and-ugly.html), but Android Binder API does not provide any way to pass multiple shared memory pointers at once anyways.)

Unlike LV2, hosting API is actually used by plugins too, because it has to serve requests from remote host, process audio stream locally, and return the results to the remote host. But plugin developers shouldn't have to worry about it. It should be as easy as implementing plugin API and package in AAP format.

Currently, the Hosting API is provided only in C++. They are in `aap` namespace.

- Types
  - `class PluginHost`
    - `class PluginService` for service implementation (not really intended for public use)
    - `class PluginClient` for hosting implementation
  - `class PluginClientSystem`
    - `class AndroidPluginClientSystem`
    - `class DesktopPluginClientSystem` (it does not exist yet)
  - `class PluginInformation`
  - `class PortInformation`
  - `class PluginInstance`
    - `class LocalPluginInstance` for service's plugin instances
    - `class RemotePluginInstance` for client's plugin instances
  - `enum aap::ContentType`
  - `enum aap::PortDirection`
  - `enum aap::PluginInstantiationState`

The API is still not really well-thought at this state and subject to any changes.

### Accessing Remote plugin

Plugin developers don't really have to deal with hosting. The only connected point would be extensions, which is explained in [`EXTENSIONS.md`](./EXTENSIONS.md).

Host developers would use `PluginClient` class to instantiate plugins from various (one or more) AudioPluginServices. It requires live connection list instance (`PluginClientConnectionList*`) and a snapshot of plugin list (`PluginListSnapshot*`), which require some JNI interaction on Android.

`PluginListSnapshot` is easy to acquire - there is `PluginListSnapshot::queryServices()` that dispatches query to Intent Service via Android (Java) API and get results. `PluginClientConnectionList` is a little bit more complicated - you can create new `PluginClientConnection` object with NdkBinder, which can be acquired only through `android.content.Context.bindService()` i.e. via Android (Java) API (again).

Plugins that have the bound service in `PluginClientConnectionList` can be instantiated in synchronous API `PluginClient::createInstance()`. For others, asynchronous `PluginClient::createInstanceAsync()` has to be used. It dispatches instantiation process to `PluginClientSystem` to dynamically bind service. For Android it is `AndroidPluginClientSystem`which simply runs `Context.bindService()`. (There could be desktop version of the API feature parity, which is not implemented yet.)

Those create~ methods only returns the instance ID, but you can easily get the actual `aap::RemotePluginInstance` instance via `getInstance()`. This instance lets you do the rest of the plugin processing (prepare/activate/process/deactivate).

There may be further changes to the API around there, but so far that's how things would work.

### native PluginClient instancing internals

(TODO: this section should probably go into HACKING.md)

This section describes some internals about `aap::PluginClient::createInstanceAsync()`. Plugin host developers can just use this function.

Remote plugins can be accessed through AAP "client bridge" which is publicly just an AAP plugin (so that general AAP Hosts can instantiate locally), while it implements the API as a Service client, using NdkBinder API.

Each AAP resides in an application, and it works as an Android Service, named ` org.androidaudioplugin.AudioPluginService`. There is an AIDL which somewhat similar to the AAP plugin API (but with an instance ID, and has more callable methods):

```
package org.androidaudioplugin;

interface AudioPluginInterface {

	int beginCreate(String pluginId, int sampleRate);
	void addExtension(int instanceID, String uri, in ParcelFileDescriptor sharedMemoryFD, int size);
	void endCreate(int instanceID);

	boolean isPluginAlive(int instanceID);

	void prepare(int instanceID, int frameCount, int portCount);
	void prepareMemory(int instanceID, int shmFDIndex, in ParcelFileDescriptor sharedMemoryFD);
	void activate(int instanceID);
	void process(int instanceID, int timeoutInNanoseconds);
	void deactivate(int instanceID);
	
	void destroy(int instanceID);
}

```

Due to [AIDL tool limitation or framework limitation](https://issuetracker.google.com/issues/144204660), we cannot use `List<ParcelFileDescriptor>`, therefore `prepareMemory()` is added apart from `prepare()` to workaround this issue.

## Testing

AAP involves multiple repositories to test various features. To test things practically, we have set up [aap-integration-tests](https://github.com/atsushieno/aap-integration-tests) as an isolated repository so that we can download multiple packages and push into Gradle Managed Device and perform usage-scenario-based tests.

## Development Tips

### Running host sample app and plugin sample app

AAP is kind of client-server model, and to fully test AAP framework there should be two apps (for a client and a server). There are `aaphostsample` and `aapbarebonesample` within this repository, but `aap_lv2_mda` in [aap-lv2](https://github.com/atsushieno/aap-lv2) contains more complete plugin examples. Both host and plugins have to be installed to try out.

On Android Studio, you can switch apps within this repository, and decide which to launch.

There is also `AudioPluginHost` example in [aap-juce](https://github.com/atsushieno/aap-juce) which has more comprehensive plugin hosting features. It likely expose more buggy behaviors in the current souce code in either of the repositories.

### Fundamentals

The diagram below illustrates how remote plugins are instantiated. (NOTE: this diagram is partly outdated, and it gives wrong impression that we depend on JUCE. We don't; it is an example use case that shows how we imported JUCE AudioPluginHost in AAP world.)

![Instantiating remote plugins](images/aap-components.drawio.svg)

### Debugging Audio Plugins (Services)

It usually does not matter, but sometimes it does - when you would like to debug your AudioPluginServices *without launching MainActivity*, an important thing to note is that services (plugins) are not debuggable until you invoke `android.os.Debug.waitForDebugger()`, and you cannot invoke this method when you are NOT debugging (it will wait forever!) as long as the host and client are different apps. This also applies to native debugging via lldb (to my understanding).

### Profiling audio processing

AAP offers simple profiling results using [ATrace](https://developer.android.com/ndk/reference/group/tracing) API.

![AAP tracing results on Perfetto](./images/systrace.png)

For general information on audio profiling, [read this blog post](https://medium.com/@donturner/debugging-audio-glitches-on-android-ed10782f9c64). Although note that it is an old article from 2018 that only mentions legacy profiler. The traces are much more readable if you record and export the trace results as `.trace` file on Android Studio and open it on [Perfetto](https://perfetto.dev).

You can use Android Studio Profiler: launch your plugin or host application with "profile {yourapp} with complete data" (or maybe low overhead; we are measuring on realtime audio threads so it *should* not matter), select "CPU" and then "System Trace", then "Record" and continue on your app UI to perform audio processing.

The traces record processing time in nanoseconds, for both plugin services (for the plugin's `process()`) and plugin client (for the roundtrip for the Binder's `process()`).

There are couple of notes @atsushieno figured out:

- You likely have to use devices; @atsushieno could not get Android emulators recording traces that happened on AAudio, which is what we want.
- You will have to explicitly enable AAudio tracing. In your device "Settings" > "Developer options" > "System Tracing" > "Categories", enable "audio: Audio" as a trace target.
