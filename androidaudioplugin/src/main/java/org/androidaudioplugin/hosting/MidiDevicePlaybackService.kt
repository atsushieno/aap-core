package org.androidaudioplugin.hosting

import android.app.Activity
import android.app.ActivityManager
import android.app.ForegroundServiceStartNotAllowedException
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.ComponentName
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.media.midi.MidiDeviceService
import android.media.midi.MidiUmpDeviceService
import android.os.Build
import android.os.IBinder
import android.util.Log
import org.androidaudioplugin.R

/**
 * Keeps the app eligible for audio output while a MIDI host is in the foreground.
 * The MIDI device library declares this service. Android permits starting it from
 * a visible activity or from the user's tap on a MIDI playback notification.
 */
class MidiDevicePlaybackService : Service() {
    companion object {
        private const val CHANNEL_ID = "aap_midi_device_playback"
        private const val NOTIFICATION_ID = 0x4141504D
        private const val REQUEST_ID = 0x41415051
        private const val REQUEST_TAG_PREFIX = "aap-midi-port:"
        private const val ACTION_DISABLE = "org.androidaudioplugin.action.DISABLE_MIDI_BACKGROUND_PLAYBACK"
        const val ACTION_PLAYBACK_ENABLED = "org.androidaudioplugin.action.MIDI_BACKGROUND_PLAYBACK_ENABLED"

        fun isAvailable(context: Context): Boolean {
            if (Build.VERSION.SDK_INT < 37)
                return false
            val packages = context.packageManager
            if (packages.resolveService(Intent(context, MidiDevicePlaybackService::class.java), 0) == null)
                return false
            return listOf(MidiDeviceService.SERVICE_INTERFACE, MidiUmpDeviceService.SERVICE_INTERFACE).any {
                packages.resolveService(Intent(it).setPackage(context.packageName), 0) != null
            }
        }

        fun start(activity: Activity) {
            activity.startForegroundService(Intent(activity, MidiDevicePlaybackService::class.java))
        }

        fun stop(activity: Activity) {
            activity.startService(disableIntent(activity))
        }

        fun requestStartForPort(context: Context, portKey: String) {
            if (Build.VERSION.SDK_INT < 37 || isForeground(context))
                return
            val notifications = context.getSystemService(NotificationManager::class.java)
            if (!notifications.areNotificationsEnabled())
                return

            createChannel(context, notifications)
            val enable = PendingIntent.getForegroundService(
                context, 0, Intent(context, MidiDevicePlaybackService::class.java), PendingIntent.FLAG_IMMUTABLE
            )
            val notification = Notification.Builder(context, CHANNEL_ID)
                .setContentTitle(context.getString(R.string.midi_device_playback_enable))
                .setContentText(context.getString(R.string.midi_device_playback_request))
                .setSmallIcon(android.R.drawable.ic_media_play)
                .setContentIntent(enable)
                .setAutoCancel(true)
                .build()
            notifications.notify(REQUEST_TAG_PREFIX + portKey, REQUEST_ID, notification)
        }

        fun cancelStartRequest(context: Context, portKey: String) {
            context.getSystemService(NotificationManager::class.java)
                .cancel(REQUEST_TAG_PREFIX + portKey, REQUEST_ID)
        }

        @Suppress("DEPRECATION") // Since API 26 this still reports services owned by the calling app.
        private fun isForeground(context: Context): Boolean {
            val component = ComponentName(context, MidiDevicePlaybackService::class.java)
            return context.getSystemService(ActivityManager::class.java).getRunningServices(Int.MAX_VALUE)
                .any { it.service == component && it.foreground }
        }

        private fun createChannel(context: Context, notifications: NotificationManager) {
            notifications.createNotificationChannel(
                NotificationChannel(CHANNEL_ID, context.getString(R.string.midi_device_playback_enable),
                    NotificationManager.IMPORTANCE_LOW)
            )
        }

        private fun disableIntent(context: Context) =
            Intent(context, MidiDevicePlaybackService::class.java).setAction(ACTION_DISABLE)
    }

    private var foregroundStarted = false
    private val notifications by lazy { getSystemService(NotificationManager::class.java) }

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onDestroy() {
        stopForegroundIfStarted()
        notifications.cancel(NOTIFICATION_ID)
        super.onDestroy()
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent == null || intent.action == ACTION_DISABLE) {
            stopForegroundIfStarted()
            notifications.cancel(NOTIFICATION_ID)
            if (intent?.action == ACTION_DISABLE)
                cancelStartRequests()
            stopSelf(startId)
            return START_NOT_STICKY
        }
        if (foregroundStarted)
            return START_NOT_STICKY

        val title = getString(R.string.midi_device_playback_title)
        createChannel(this, notifications)
        val disable = PendingIntent.getService(this, 0, disableIntent(this), PendingIntent.FLAG_IMMUTABLE)
        val notification = Notification.Builder(this, CHANNEL_ID)
            .setContentTitle(title)
            .setContentText(applicationInfo.loadLabel(packageManager))
            .setSmallIcon(android.R.drawable.ic_media_play)
            .setOngoing(true)
            .addAction(Notification.Action.Builder(
                null, getString(R.string.midi_device_playback_disable), disable
            ).build())
            .build()
        try {
            startForeground(NOTIFICATION_ID, notification, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK)
            foregroundStarted = true
            cancelStartRequests()
            sendBroadcast(Intent(ACTION_PLAYBACK_ENABLED).setPackage(packageName))
        } catch (ex: IllegalStateException) {
            if (Build.VERSION.SDK_INT < 31 || ex !is ForegroundServiceStartNotAllowedException)
                throw ex
            Log.w("AAP.Midi", "Android denied background MIDI playback", ex)
            stopSelf(startId)
        }
        return START_NOT_STICKY
    }

    private fun stopForegroundIfStarted() {
        if (!foregroundStarted)
            return

        stopForeground(STOP_FOREGROUND_REMOVE)
        foregroundStarted = false
    }

    private fun cancelStartRequests() {
        notifications.activeNotifications
            .filter { it.id == REQUEST_ID && it.tag?.startsWith(REQUEST_TAG_PREFIX) == true }
            .forEach { notifications.cancel(it.tag, REQUEST_ID) }
    }
}
