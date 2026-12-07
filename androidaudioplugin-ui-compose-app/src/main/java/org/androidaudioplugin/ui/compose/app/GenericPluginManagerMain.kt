package org.androidaudioplugin.ui.compose.app

import android.app.Activity
import android.net.Uri
import android.util.Log
import android.widget.Toast
import androidx.activity.compose.BackHandler
import androidx.activity.compose.LocalActivity
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.padding
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.runtime.toMutableStateList
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.navigation.NavType
import androidx.navigation.compose.NavHost
import androidx.navigation.compose.composable
import androidx.navigation.compose.rememberNavController
import androidx.navigation.navArgument
import kotlinx.coroutines.GlobalScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.currentCoroutineContext
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import org.androidaudioplugin.AudioPluginServiceHelper
import org.androidaudioplugin.PluginInformation
import org.androidaudioplugin.hosting.AudioPluginHostHelper
import org.androidaudioplugin.hosting.MidiDevicePlaybackService
import kotlin.system.exitProcess

@Composable
fun SystemPluginManagerMain() {
    val context = LocalContext.current
    val scope = remember { PluginManagerScope(context,
        AudioPluginHostHelper.queryAudioPluginServices(context).toList().toMutableStateList())
    }
    GenericPluginManagerMain(scope, listTitleBarText = "Plugins on this system")
}

@Composable
fun LocalPluginManagerMain() {
    val context = LocalContext.current
    val scope = remember { PluginManagerScope(context,
        listOf(AudioPluginServiceHelper.getLocalAudioPluginService(context)).toMutableStateList())
    }
    GenericPluginManagerMain(scope, listTitleBarText = "Plugins in this application")
}

// The quit handler's delayed exitProcess(0) outlives the Activity; tracked here so a relaunch within the delay can cancel it instead of killing the fresh process.
private var pendingQuitJob: Job? = null

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun GenericPluginManagerMain(scope: PluginManagerScope, listTitleBarText: String) {
    var lastBackPressed by remember { mutableStateOf(System.currentTimeMillis()) }

    val navController = rememberNavController()
    val activity = LocalActivity.current

    // A relaunch re-enters composition: abort any quit scheduled by a previous session.
    DisposableEffect(Unit) {
        pendingQuitJob?.cancel()
        pendingQuitJob = null
        onDispose { }
    }

    NavHost(navController, startDestination = "plugin_list") {
        composable("plugin_list") {
            Scaffold(
                topBar = { TopAppBar(title = { Text(text = listTitleBarText) }) },
                content = {
                    Column(Modifier.padding(it)) {
                        if (activity != null)
                            MidiDevicePlaybackControls(activity, scope)
                        PluginList(scope, onSelectItem = { pluginId ->
                            navController.navigate("plugin_details/${Uri.encode(pluginId)}")
                        })
                    }
                }
            )
        }

        composable("plugin_details/{pluginId}",
            arguments = listOf(navArgument("pluginId") { type = NavType.StringType })
        ) { entry ->
            Scaffold(
                topBar = { TopAppBar(title = { Text(text = "Plugins") }) },
                content = {
                    Box(
                        Modifier
                            .padding(it)
                            .fillMaxSize()) {
                        val pluginId = Uri.decode(entry.arguments!!.getString("pluginId"))
                        val pluginInfo = scope.pluginServices.flatMap { it.plugins }.first { it.pluginId == pluginId }
                        PluginDetails(pluginInfo, scope)
                    }
                }
            )
        }
    }
    val context = LocalContext.current
    BackHandler {
        if (navController.currentBackStackEntry?.destination?.route == "plugin_list") {
            if (System.currentTimeMillis() - lastBackPressed < 2000) {
                (context as Activity).finish()
                // FIXME: this should ensure that foreground services all stopped, instead of hacky delays.
                pendingQuitJob?.cancel()
                pendingQuitJob = GlobalScope.launch {
                    delay(5000)
                    exitProcess(0)
                }
            }
            else
                Toast.makeText(context, "Tap once more to quit", Toast.LENGTH_SHORT).show()
            lastBackPressed = System.currentTimeMillis()
        }
        else
            navController.popBackStack()
    }
}

@Composable
private fun MidiDevicePlaybackControls(activity: Activity, scope: PluginManagerScope) {
    val available = remember(activity) { MidiDevicePlaybackService.isAvailable(activity) }
    if (!available)
        return

    val hasLocalInstrument = scope.pluginServices.any { service ->
        service.packageName == activity.packageName && service.plugins.any(PluginInformation::isInstrument)
    }
    if (!hasLocalInstrument)
        return

    fun setPlaybackEnabled(enabled: Boolean) {
        try {
            if (enabled)
                MidiDevicePlaybackService.start(activity)
            else
                MidiDevicePlaybackService.stop(activity)
        } catch (ex: IllegalStateException) {
            Log.w("AAP.Midi", "Unable to change foreground MIDI playback", ex)
            Toast.makeText(activity, R.string.midi_device_playback_error, Toast.LENGTH_SHORT).show()
        }
    }

    Row(Modifier.padding(horizontal = 8.dp)) {
        TextButton(onClick = { setPlaybackEnabled(true) }) {
            Text(stringResource(org.androidaudioplugin.R.string.midi_device_playback_enable))
        }
        TextButton(onClick = { setPlaybackEnabled(false) }) {
            Text(stringResource(org.androidaudioplugin.R.string.midi_device_playback_disable))
        }
    }
}
