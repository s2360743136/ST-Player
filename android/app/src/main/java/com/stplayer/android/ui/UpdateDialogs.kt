package com.stplayer.android.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.stplayer.android.App
import com.stplayer.android.BuildConfig
import com.stplayer.android.data.AppUpdater.State

// 更新提示：发现新版本 → 下载进度 → 下好了（交给系统安装）。放在主界面最外层，哪个页面都能弹
@Composable
fun UpdateDialogs() {
    val updater = App.instance.updater
    val state by updater.state.collectAsStateWithLifecycle()
    when (val s = state) {
        is State.Available -> AlertDialog(
            onDismissRequest = updater::dismiss,
            title = { Text("发现新版本 ${s.update.version}") },
            text = {
                Column(Modifier.heightIn(max = 320.dp).verticalScroll(rememberScrollState()), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Text("现在用的是 ${BuildConfig.VERSION_NAME}，安装包 ${"%.1f".format(s.update.size / 1048576.0)} MB。", style = MaterialTheme.typography.bodySmall)
                    if (s.update.notes.isNotEmpty()) Text(s.update.notes)
                }
            },
            confirmButton = { TextButton(onClick = { updater.download(s.update) }) { Text("立即更新") } },
            dismissButton = {
                if (s.manual) TextButton(onClick = updater::dismiss) { Text("以后再说") }
                else TextButton(onClick = { updater.skip(s.update) }) { Text("跳过这个版本") }
            },
        )
        is State.Downloading -> AlertDialog(
            onDismissRequest = {},
            title = { Text("正在下载 ${s.update.version}") },
            text = {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    LinearProgressIndicator(progress = { (s.received.toFloat() / s.update.size).coerceIn(0f, 1f) }, modifier = Modifier.fillMaxWidth())
                    Text("%.1f / %.1f MB".format(s.received / 1048576.0, s.update.size / 1048576.0), style = MaterialTheme.typography.bodySmall)
                }
            },
            confirmButton = {},
            dismissButton = { TextButton(onClick = updater::dismiss) { Text("取消") } },
        )
        is State.Ready -> AlertDialog(
            onDismissRequest = updater::dismiss,
            title = { Text("新版本 ${s.update.version} 下载好了") },
            text = {
                Text(if (updater.canInstall()) "点「安装」后在系统的安装界面里确认，装好以后视频源、观看历史、账号都还在。"
                else "第一次更新要先允许 ST-Player 安装应用：点「去允许」，在系统设置里打开开关，再回来点「安装」。")
            },
            confirmButton = {
                if (updater.canInstall()) TextButton(onClick = { updater.install(s.file) }) { Text("安装") }
                else TextButton(onClick = updater::openInstallPermissionSettings) { Text("去允许") }
            },
            dismissButton = { TextButton(onClick = updater::dismiss) { Text("以后再说") } },
        )
        is State.Message -> AlertDialog(
            onDismissRequest = updater::dismiss,
            title = { Text("检查更新") },
            text = { Text(s.text) },
            confirmButton = { TextButton(onClick = updater::dismiss) { Text("好") } },
        )
        State.Checking, State.Idle -> Unit
    }
}
