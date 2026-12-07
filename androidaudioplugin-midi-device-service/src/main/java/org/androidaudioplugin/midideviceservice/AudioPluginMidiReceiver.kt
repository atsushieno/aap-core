package org.androidaudioplugin.midideviceservice

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.media.midi.MidiReceiver
import android.os.Build
import androidx.core.content.ContextCompat
import kotlinx.coroutines.runBlocking
import org.androidaudioplugin.hosting.MidiDevicePlaybackService

// LAMESPEC: This is a failure point in Android MIDI API.
//  onGetInputPortReceivers() should be called no earlier than onCreate() because onCreate() is
//  the method that is supposed to set up the entire Service itself, using fully supplied
//  Application context. Without Application context, you have no access to assets, package
//  manager including Application meta-data (via ServiceInfo).
//
//  However, Android MidiDeviceService invokes that method **at its constructor**! This means,
//  you cannot use any information above to determine how many ports this service has.
//  This includes access to `midi_device_info.xml` ! Of course we cannot do that either.
//
//  Solution? We have to ask you to give explicit number of input and output ports.
//  This violates the basic design guideline that an abstract member should not be referenced
//  at constructor, but it is inevitable due to this Android MIDI API design flaw.
//
// Since it is instantiated at MidiDeviceService initializer, we cannot run any code that
// depends on Application context until MidiDeviceService.onCreate() is invoked, so
// (1) we have a dedicated `initialize()` method to do that job, so (2) do not anything
// before that happens!
open class AudioPluginMidiReceiver(
    private val owner: AudioPluginMidiDevice,
    private val portIndex: Int,
    private val midiTransport: Int) : MidiReceiver() {
    companion object {
        init {
            System.loadLibrary("aapmidideviceservice")
        }
    }

    private var instance: AudioPluginMidiDeviceInstance? = null
    private val playbackRequestKey = "${owner.deviceInfo.id}:$portIndex"
    private var refreshAudioOnNextMessage = false

    private val playbackEnabledReceiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            synchronized(this@AudioPluginMidiReceiver) {
                refreshAudioOnNextMessage = instance != null
            }
        }
    }

    @Synchronized
    fun onDeviceOpened() {
        assert(instance == null)
        runBlocking {
            instance = AudioPluginMidiDeviceInstance.create(owner.getPluginId(portIndex), owner,
                midiTransport, MidiOutputReceiverProvider { owner.getOutputPortReceiver(portIndex) })
        }
        if (Build.VERSION.SDK_INT >= 37) {
            val context = owner.applicationContext
            ContextCompat.registerReceiver(
                context, playbackEnabledReceiver, IntentFilter(MidiDevicePlaybackService.ACTION_PLAYBACK_ENABLED),
                ContextCompat.RECEIVER_NOT_EXPORTED
            )
            MidiDevicePlaybackService.requestStartForPort(context, playbackRequestKey)
        }
    }

    @Synchronized
    fun onDeviceClosed() {
        val opened = instance ?: return
        if (Build.VERSION.SDK_INT >= 37) {
            val context = owner.applicationContext
            context.unregisterReceiver(playbackEnabledReceiver)
            MidiDevicePlaybackService.cancelStartRequest(context, playbackRequestKey)
        }
        opened.onDeviceClosed()
        instance = null
        refreshAudioOnNextMessage = false
    }

    @Synchronized
    override fun onSend(msg: ByteArray?, offset: Int, count: Int, timestamp: Long) {
        val opened = instance ?: return
        if (refreshAudioOnNextMessage) {
            // Android assesses audio playback when the stream starts. Reopen it after permission
            // changes and before forwarding the next event, while keeping the MIDI port open.
            refreshAudioOnNextMessage = false
            opened.restartPlayback()
        }
        opened.onSend(msg, offset, count, timestamp)
    }
}
