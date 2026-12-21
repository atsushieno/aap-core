package org.androidaudioplugin.hosting

import android.os.RemoteException
import android.os.Handler
import android.os.Looper
import android.util.Log
import org.androidaudioplugin.ParameterInformation
import org.androidaudioplugin.BusInformation
import org.androidaudioplugin.BusLayoutRequest
import org.androidaudioplugin.PortInformation
import java.nio.ByteBuffer
import java.util.concurrent.Executor


enum class InstanceState {
    UNPREPARED,
    INACTIVE,
    ACTIVE,
    DESTROYED,
    ERROR
}

/* maps to aap::RemotePluginInstance */
// Each plugin service numbers its own instances, so the plugin ID and the instance ID together
// identify an instance in a client that uses more than one service.
class NativeRemotePluginInstance(val pluginId: String,
                                 val instanceId: Int,
                                 val client: Long) {

    // error handling
    @Volatile var state = InstanceState.UNPREPARED
        set(value) {
            field = value
            if (value == InstanceState.DESTROYED || value == InstanceState.ERROR) metadata.invalidate()
        }
    private val metadata = NativeParameterMetadata.get(client, pluginId, instanceId)

    /** Latest complete metadata cache, independent of the discovery catalog. */
    val parameterMetadata: ParameterMetadataSnapshot?
        get() = metadata.publisher.latest

    /**
     * Observe complete metadata publications. Delivery defaults to Main and may coalesce.
     * Closing the registration suppresses queued/future deliveries; an executing callback may finish.
     * A custom executor must dispatch asynchronously to avoid holding up the native worker.
     */
    fun addParameterMetadataChangedListener(
        executor: Executor = mainExecutor,
        replayCurrent: Boolean = true,
        listener: ParameterMetadataChangedListener
    ): AutoCloseable = metadata.publisher.add(executor, replayCurrent, listener)
    private var proxyError: Exception? = null

    private fun runCatchingRemoteException(func: () -> Unit) {
        runCatchingRemoteException(Unit) {
            func()
        }
    }
    private fun <T> runCatchingRemoteException(default: T, func: () -> T) : T {
        if (state == InstanceState.ERROR)
            return default
        return try {
            func()
        } catch (ex: RemoteException) {
            state = InstanceState.ERROR
            proxyError = ex
            Log.e("AAP", "AudioPluginInstance received RemoteException: ${ex.message ?: ""}\n{${ex.stackTraceToString()}")
            default
        }
    }

    private fun markError(ex: RemoteException) {
        state = InstanceState.ERROR
        proxyError = ex
        Log.e("AAP", "AudioPluginInstance received RemoteException: ${ex.message ?: ""}\n{${ex.stackTraceToString()}")
    }

    fun prepare(frameCount: Int, sampleRate: Int, defaultControlBytesPerBlock: Int) = runCatchingRemoteException {
        prepare(client, pluginId, instanceId, frameCount, sampleRate, defaultControlBytesPerBlock)
        state = InstanceState.INACTIVE
    }
    fun activate() = runCatchingRemoteException {
        activate(client, pluginId, instanceId)
        state = InstanceState.ACTIVE
    }
    fun process(frameCount: Int, timeoutInNanoseconds: Long) = runCatchingRemoteException {
        process(client, pluginId, instanceId, frameCount, timeoutInNanoseconds)
    }
    fun deactivate() = runCatchingRemoteException {
        deactivate(client, pluginId, instanceId)
        state = InstanceState.INACTIVE
    }
    fun destroy() {
        if (state == InstanceState.DESTROYED) return
        metadata.invalidate()
        try {
            runCatchingRemoteException { destroy(client, pluginId, instanceId) }
        } finally {
            state = InstanceState.DESTROYED
        }
    }

    // standard extensions
    // state
    fun getStateSize() = runCatchingRemoteException(0) {
        getStateSize(client, pluginId, instanceId)
    }
    fun getState(data: ByteArray) = runCatchingRemoteException {
        getState(client, pluginId, instanceId, data)
    }
    fun setState(data: ByteArray) = runCatchingRemoteException {
        setState(client, pluginId, instanceId, data)
    }
    // offline rendering
    // Only for a plugin that declares the offline-rendering extension, and only while not active.
    // Returns whether the plugin is now in that mode. Do not call it on an audio thread.
    fun setOfflineMode(offline: Boolean) = runCatchingRemoteException(false) {
        setOfflineMode(client, pluginId, instanceId, offline)
    }
    fun isRealtimeProcessingRequired() = runCatchingRemoteException(false) {
        isRealtimeProcessingRequired(client, pluginId, instanceId)
    }
    // tail
    // Only for a plugin that declares the tail extension. Returns 0 on failure.
    // Do not call it on an audio thread; cache it until the plugin notifies a change.
    fun getTailLengthInSeconds() = runCatchingRemoteException(0.0) {
        getTailLengthInSeconds(client, pluginId, instanceId)
    }
    // latency
    // Only for a plugin that declares the latency extension. Returns 0 on failure.
    // Do not call it on an audio thread; cache it until the plugin notifies a change.
    fun getLatencyInSamples() = runCatchingRemoteException(0) {
        getLatencyInSamples(client, pluginId, instanceId)
    }
    // Invoked on a Binder thread when the plugin notifies a latency change; null clears it.
    // Set it before prepare(). Call getLatencyInSamples() afterwards on another thread, not in it.
    fun setLatencyChangedListener(listener: Runnable?) =
        setLatencyChangedListener(client, pluginId, instanceId, listener)
    // presets
    fun getPresetCount() = runCatchingRemoteException(0) {
        getPresetCount(client, pluginId, instanceId)
    }
    fun setCurrentPresetIndex(index: Int) = runCatchingRemoteException {
        setCurrentPresetIndex(client, pluginId, instanceId, index)
    }
    fun getPresetName(index: Int) = runCatchingRemoteException("") {
        getPresetName(client, pluginId, instanceId, index)
    }
    // midi
    fun getMidiMappingPolicy(): Int = runCatchingRemoteException(0) {
        getMidiMappingPolicy(client, pluginId, instanceId)
    }
    // gui
    fun createGui() = runCatchingRemoteException(0) {
        createGui(client, pluginId, instanceId)
    }
    fun showGui(guiInstanceId: Int) = runCatchingRemoteException(0) {
        showGui(client, pluginId, instanceId, guiInstanceId)
    }
    fun hideGui(guiInstanceId: Int) = runCatchingRemoteException(0) {
        hideGui(client, pluginId, instanceId, guiInstanceId)
    }
    fun resizeGui(guiInstanceId: Int, width: Int, height: Int) = runCatchingRemoteException(0) {
        resizeGui(client, pluginId, instanceId, guiInstanceId, width, height)
    }
    fun destroyGui(guiInstanceId: Int) = runCatchingRemoteException(0) {
        destroyGui(client, pluginId, instanceId, guiInstanceId)
    }

    fun addEventUmpInput(data: ByteBuffer, length: Int) = runCatchingRemoteException {
        addEventUmpInput(client, pluginId, instanceId, data, length)
    }

    // plugin instance (dynamic) information retrieval
    fun getParameterCount() = runCatchingRemoteException(0) {
        getParameterCount(client, pluginId, instanceId)
    }
    fun getParameter(index: Int): ParameterInformation =
        try {
            // null if the plugin just shrank its parameter list (see setParameterLayoutChangedListener())
            getParameter(client, pluginId, instanceId, index) ?: ParameterInformation(index, "Unavailable")
        } catch (ex: RemoteException) {
            markError(ex)
            ParameterInformation(index, "Unavailable")
        }
    fun getParameterValue(index: Int) = runCatchingRemoteException(0.0) {
        getParameterValue(client, pluginId, instanceId, index)
    }
    /** Records a value the host has sent to the plugin, so that getParameterValue() reflects it before the plugin processes it. */
    fun setCachedParameterValue(index: Int, value: Double) =
        setCachedParameterValue(client, pluginId, instanceId, index, value)

    /** Invoked on a native worker thread once the plugin's new parameter list is in place; null clears it. */
    fun setParameterLayoutChangedListener(listener: Runnable?) =
        setParameterLayoutChangedListener(client, pluginId, instanceId, listener)
    fun getPortCount() = runCatchingRemoteException(0) {
        getPortCount(client, pluginId, instanceId)
    }
    fun getPort(index: Int): PortInformation =
        try {
            getPort(client, pluginId, instanceId, index)
        } catch (ex: RemoteException) {
            markError(ex)
            PortInformation(index, "Unavailable", PortInformation.PORT_DIRECTION_INPUT, PortInformation.PORT_CONTENT_TYPE_GENERAL)
        }
    fun getBusCount(kind: Int, direction: Int) = runCatchingRemoteException(0) {
        getBusCount(client, pluginId, instanceId, kind, direction)
    }
    fun getBus(kind: Int, direction: Int, index: Int): BusInformation? = runCatchingRemoteException(null) {
        getBus(client, pluginId, instanceId, kind, direction, index)
    }
    fun setBusEnabled(busId: Int, enabled: Boolean) {
        val error = setBusEnabled(client, pluginId, instanceId, busId, enabled)
        if (error != null)
            throw org.androidaudioplugin.AudioPluginException(error)
        state = InstanceState.UNPREPARED
    }
    // Changes the bus layout (when not active). Call `prepare()` again afterwards.
    fun applyBusLayout(buses: List<BusLayoutRequest>) {
        val error = applyBusLayout(client, pluginId, instanceId,
            buses.map { it.id }.toIntArray(),
            buses.map { it.channelCount }.toIntArray(),
            buses.map { it.layout }.toTypedArray())
        if (error != null)
            throw org.androidaudioplugin.AudioPluginException(error)
        state = InstanceState.UNPREPARED
    }

    fun isBusLayoutSupported(buses: List<BusLayoutRequest>): Boolean = runCatchingRemoteException(false) {
        isBusLayoutSupported(client, pluginId, instanceId,
            buses.map { it.id }.toIntArray(),
            buses.map { it.channelCount }.toIntArray(),
            buses.map { it.layout }.toTypedArray())
    }

    // Invoked on a native worker thread with `AAP_BUSES_CHANGED_*` flags when the plugin changed its buses.
    fun setBusesChangedListener(listener: java.util.function.IntConsumer?) =
        setBusesChangedListener(client, pluginId, instanceId, listener)

    // Re-reads the bus layout (when not active); throws `AudioPluginException` on failure.
    // The instance becomes UNPREPARED: call `prepare()` again before `activate()`.
    fun refreshBusLayout() {
        val error = refreshBusLayout(client, pluginId, instanceId)
        if (error != null)
            throw org.androidaudioplugin.AudioPluginException(error)
        state = InstanceState.UNPREPARED
    }

    // Port indices of every audio channel of the given direction, in bus order.
    fun getAudioPortIndices(direction: Int): List<Int> =
        (0 until getBusCount(BusInformation.BUS_KIND_AUDIO, direction)).flatMap { index ->
            getBus(BusInformation.BUS_KIND_AUDIO, direction, index)?.portIndices?.toList() ?: listOf()
        }
    // The port index of the main event bus of the given direction, or -1.
    fun getMainEventPortIndex(direction: Int): Int =
        getBus(BusInformation.BUS_KIND_EVENT, direction, 0)?.getPortIndex() ?: -1
    fun getPortBuffer(portIndex: Int, buffer: ByteBuffer, size: Int) = runCatchingRemoteException {
        getPortBuffer(client, pluginId, instanceId, portIndex, buffer, size)
    }
    fun setPortBuffer(portIndex: Int, buffer: ByteBuffer, size: Int) = runCatchingRemoteException {
        setPortBuffer(client, pluginId, instanceId, portIndex, buffer, size)
    }

    fun sendExtensionRequest(uri: String, opcode: Int, buffer: ByteBuffer, offset: Int, length: Int) = runCatchingRemoteException {
        sendExtensionRequest(client, pluginId, instanceId, uri, opcode, buffer, offset, length)
    }

    companion object {
        private val mainHandler by lazy { Handler(Looper.getMainLooper()) }
        val mainExecutor: Executor by lazy { Executor { mainHandler.post(it) } }

        internal fun readParameterMetadataSnapshot(nativeClient: Long, pluginId: String, instanceId: Int) =
            getParameterMetadataSnapshotNative(nativeClient, pluginId, instanceId)
        internal fun connectMetadataPublisher(nativeClient: Long, pluginId: String, instanceId: Int, publisher: Any) =
            connectParameterMetadataPublisherNative(nativeClient, pluginId, instanceId, publisher)
        @JvmStatic
        private external fun getParameterMetadataSnapshotNative(nativeClient: Long, pluginId: String, instanceId: Int): ParameterMetadataSnapshot?
        @JvmStatic
        private external fun connectParameterMetadataPublisherNative(nativeClient: Long, pluginId: String, instanceId: Int, publisher: Any)

        fun create(pluginId: String, nativeClient: Long): NativeRemotePluginInstance {
            val instanceId = createRemotePluginInstance(pluginId, nativeClient)
            if (instanceId < 0)
                throw org.androidaudioplugin.AudioPluginException("Plugin service disconnected or instance creation failed: $pluginId")
            return NativeRemotePluginInstance(pluginId, instanceId, nativeClient)
        }

        // invoked from AAPJniFacade
        @JvmStatic
        fun fromNative(pluginId: String, instanceId: Int, nativeClient: Long) = NativeRemotePluginInstance(pluginId, instanceId, nativeClient)

        // Returns the instance ID that the plugin's service assigned, not a pointer to the instance.
        // It identifies the instance only together with the plugin ID.
        @JvmStatic
        private external fun createRemotePluginInstance(pluginId: String, nativeClient: Long) : Int
        @JvmStatic
        external fun prepare(nativeClient: Long, pluginId: String, instanceId: Int, frameCount: Int, sampleRate: Int, defaultControlBytesPerBlock: Int)
        @JvmStatic
        external fun activate(nativeClient: Long, pluginId: String, instanceId: Int)
        @JvmStatic
        external fun process(nativeClient: Long, pluginId: String, instanceId: Int, frameCount: Int, timeoutInNanoseconds: Long)
        @JvmStatic
        external fun deactivate(nativeClient: Long, pluginId: String, instanceId: Int)
        @JvmStatic
        external fun destroy(nativeClient: Long, pluginId: String, instanceId: Int)

        @JvmStatic
        external fun getParameterCount(nativeClient: Long, pluginId: String, instanceId: Int) : Int

        @JvmStatic
        external fun getParameter(nativeClient: Long, pluginId: String, instanceId: Int, index: Int) : ParameterInformation?

        @JvmStatic
        external fun getParameterValue(nativeClient: Long, pluginId: String, instanceId: Int, index: Int) : Double

        @JvmStatic
        external fun setCachedParameterValue(nativeClient: Long, pluginId: String, instanceId: Int, index: Int, value: Double)

        @JvmStatic
        external fun setParameterLayoutChangedListener(nativeClient: Long, pluginId: String, instanceId: Int, listener: Runnable?)

        @JvmStatic
        external fun getPortCount(nativeClient: Long, pluginId: String, instanceId: Int) : Int

        @JvmStatic
        external fun getPort(nativeClient: Long, pluginId: String, instanceId: Int, index: Int) : PortInformation
        @JvmStatic
        external fun applyBusLayout(nativeClient: Long, pluginId: String, instanceId: Int, ids: IntArray,
                                    channelCounts: IntArray, layouts: Array<String>) : String?

        @JvmStatic
        external fun isBusLayoutSupported(nativeClient: Long, pluginId: String, instanceId: Int, ids: IntArray,
                                          channelCounts: IntArray, layouts: Array<String>) : Boolean

        @JvmStatic
        external fun setBusEnabled(nativeClient: Long, pluginId: String, instanceId: Int, busId: Int, enabled: Boolean) : String?

        @JvmStatic
        external fun setBusesChangedListener(nativeClient: Long, pluginId: String, instanceId: Int, listener: java.util.function.IntConsumer?)

        @JvmStatic
        external fun refreshBusLayout(nativeClient: Long, pluginId: String, instanceId: Int) : String?

        @JvmStatic
        external fun getBusCount(nativeClient: Long, pluginId: String, instanceId: Int, kind: Int, direction: Int) : Int

        @JvmStatic
        external fun getBus(nativeClient: Long, pluginId: String, instanceId: Int, kind: Int, direction: Int, index: Int) : BusInformation?

        @JvmStatic
        external fun getPortBuffer(nativeClient: Long, pluginId: String, instanceId: Int, portIndex: Int, buffer: ByteBuffer, size: Int)

        @JvmStatic
        external fun setPortBuffer(nativeClient: Long, pluginId: String, instanceId: Int, portIndex: Int, buffer: ByteBuffer, size: Int)

        external fun sendExtensionRequest(nativeClient: Long, pluginId: String, instanceId: Int, uri: String, opcode: Int, buffer: ByteBuffer, offset: Int, length: Int)

        // Standard Extensions

        // state
        @JvmStatic
        external fun getStateSize(nativeClient: Long, pluginId: String, instanceId: Int) : Int
        @JvmStatic
        external fun getState(nativeClient: Long, pluginId: String, instanceId: Int, data: ByteArray)
        @JvmStatic
        external fun setState(nativeClient: Long, pluginId: String, instanceId: Int, data: ByteArray)

        // presets
        @JvmStatic
        external fun setOfflineMode(nativeClient: Long, pluginId: String, instanceId: Int, offline: Boolean) : Boolean
        @JvmStatic
        external fun isRealtimeProcessingRequired(nativeClient: Long, pluginId: String, instanceId: Int) : Boolean
        @JvmStatic
        external fun getTailLengthInSeconds(nativeClient: Long, pluginId: String, instanceId: Int) : Double
        @JvmStatic
        external fun getLatencyInSamples(nativeClient: Long, pluginId: String, instanceId: Int) : Int
        @JvmStatic
        external fun setLatencyChangedListener(nativeClient: Long, pluginId: String, instanceId: Int, listener: Runnable?)
        @JvmStatic
        external fun getPresetCount(nativeClient: Long, pluginId: String, instanceId: Int) : Int
        @JvmStatic
        external fun setCurrentPresetIndex(nativeClient: Long, pluginId: String, instanceId: Int, index: Int)
        @JvmStatic
        external fun getPresetName(nativeClient: Long, pluginId: String, instanceId: Int, index: Int) : String

        // midi
        @JvmStatic
        external fun getMidiMappingPolicy(nativeClient: Long, pluginId: String, instanceId: Int) : Int

        // gui
        @JvmStatic
        external fun createGui(nativeClient: Long, pluginId: String, instanceId: Int) : Int
        @JvmStatic
        external fun showGui(nativeClient: Long, pluginId: String, instanceId: Int, guiInstanceId: Int) : Int
        @JvmStatic
        external fun hideGui(nativeClient: Long, pluginId: String, instanceId: Int, guiInstanceId: Int) : Int
        @JvmStatic
        external fun resizeGui(nativeClient: Long, pluginId: String, instanceId: Int, guiInstanceId: Int, width: Int, height: Int) : Int
        @JvmStatic
        external fun destroyGui(nativeClient: Long, pluginId: String, instanceId: Int, guiInstanceId: Int) : Int

        @JvmStatic
        external fun addEventUmpInput(nativeClient: Long, pluginId: String, instanceId: Int, data: ByteBuffer, length: Int)
    }
}
