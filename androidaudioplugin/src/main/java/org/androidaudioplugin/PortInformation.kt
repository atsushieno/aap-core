package org.androidaudioplugin

// Port information of a configured plugin instance. `getPortIndex()` resolves the backing port buffer.
class PortInformation(val id: Int, val kind: Int, val direction: Int, val role: Int,
                     val name: String, val layout: String, val portIndices: IntArray) {
    companion object {
        const val PORT_DIRECTION_INPUT = 0
        const val PORT_DIRECTION_OUTPUT = 1

        // Open-end list of content characteristics i.e. it can be extended in the future (reserved)
        const val PORT_CONTENT_TYPE_GENERAL = 0
        const val PORT_CONTENT_TYPE_AUDIO = 1
        const val PORT_CONTENT_TYPE_MIDI = 2
        const val PORT_CONTENT_TYPE_MIDI2 = 3

        const val PORT_KIND_AUDIO = 1
        const val PORT_KIND_EVENT = 2

        const val PORT_ROLE_MAIN = 0
        const val PORT_ROLE_AUX = 1

        // flags for the buses changed listener
        const val PORTS_CHANGED_NAMES = 1
        const val PORTS_CHANGED_LAYOUT = 2
    }

    // The number of audio channels. It is 0 for event buses.
    val channelCount: Int
        get() = if (kind == PORT_KIND_AUDIO) portIndices.size else 0

    // The port index of the audio channel, or the event buffer (channel 0). -1 if out of range.
    fun getPortIndex(channel: Int = 0) = portIndices.getOrElse(channel) { -1 }
}
