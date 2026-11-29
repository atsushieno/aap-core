package org.androidaudioplugin.aaphostsample

import android.app.Application
import org.androidaudioplugin.hosting.AudioPluginHostHelper

class AapHostSampleApplication : Application() {
    override fun onCreate() {
        super.onCreate()
        AudioPluginHostHelper.enablePluginLoggingToLogcat()
    }
}
