package com.stplayer.android.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.Key
import androidx.compose.material.icons.filled.Person
import androidx.compose.material.icons.filled.Sync
import androidx.compose.material3.Icon
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.sp
import com.stplayer.android.data.Account
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Checkbox
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.input.KeyboardCapitalization
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.stplayer.android.App
import kotlinx.coroutines.launch

// "我的"里的账号：登录、输入密钥、同步状态、退出。账号和电脑版是同一个（注册、生成密钥在电脑版里做）
@Composable
fun AccountSection() {
    val app = App.instance
    val state by app.account.state.collectAsStateWithLifecycle()
    val status by app.sync.status.collectAsStateWithLifecycle()
    val scope = rememberCoroutineScope()
    var login by remember { mutableStateOf(false) }
    var enterKey by remember { mutableStateOf(false) }
    var logout by remember { mutableStateOf(false) }

    AccountCard(
        state = state,
        status = status,
        onLogin = { login = true },
        onEnterKey = { enterKey = true },
        onSyncNow = { scope.launch { app.sync.syncNow() } },
        onLogout = { logout = true },
    )

    if (login) {
        LoginDialog(onDismiss = { login = false }, onDone = {
            login = false
            if (!app.account.state.value.hasKey && app.account.state.value.keyCheck.isNotEmpty()) enterKey = true
            app.sync.syncLater(500)
        })
    }
    if (enterKey) KeyDialog(onDismiss = { enterKey = false }, onDone = { enterKey = false; app.sync.syncLater(500) })
    if (logout) LogoutDialog(onDismiss = { logout = false }, onConfirm = { forget ->
        logout = false
        scope.launch {
            app.account.logout(forget)
            app.sync.syncLater(500)  // 只是刷新一下状态文字
        }
    })
}

@Composable
private fun LoginDialog(onDismiss: () -> Unit, onDone: () -> Unit) {
    val scope = rememberCoroutineScope()
    var email by remember { mutableStateOf("") }
    var password by remember { mutableStateOf("") }
    var error by remember { mutableStateOf("") }
    var busy by remember { mutableStateOf(false) }
    AlertDialog(
        onDismissRequest = { if (!busy) onDismiss() },
        title = { Text("登录 ST-Player 账号") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedTextField(email, { email = it }, label = { Text("邮箱") }, singleLine = true,
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Email))
                OutlinedTextField(password, { password = it }, label = { Text("密码") }, singleLine = true,
                    visualTransformation = PasswordVisualTransformation(),
                    keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password))
                if (error.isNotEmpty()) Text(error, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
                Text("还没有账号、忘了密码：在电脑版的「账号」里注册、找回。", style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        },
        confirmButton = {
            TextButton(enabled = !busy && email.isNotBlank() && password.isNotEmpty(), onClick = {
                busy = true
                error = ""
                scope.launch {
                    try {
                        App.instance.account.login(email, password)
                        onDone()
                    } catch (e: Exception) {
                        error = e.message ?: "登录失败"
                    }
                    busy = false
                }
            }) { Text(if (busy) "正在登录…" else "登录") }
        },
        dismissButton = { TextButton(enabled = !busy, onClick = onDismiss) { Text("取消") } },
    )
}

@Composable
private fun KeyDialog(onDismiss: () -> Unit, onDone: () -> Unit) {
    val scope = rememberCoroutineScope()
    var text by remember { mutableStateOf("") }
    var error by remember { mutableStateOf("") }
    var busy by remember { mutableStateOf(false) }
    AlertDialog(
        onDismissRequest = { if (!busy) onDismiss() },
        title = { Text("输入用户密钥") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text("就是在电脑版生成、让你保存好的那一把（55 个字符，11 组）。大小写、横线、空格都无所谓。" +
                    "同步的内容用它加密，服务器看不懂；它只存在你自己的设备上。", style = MaterialTheme.typography.bodySmall)
                OutlinedTextField(text, { text = it }, modifier = Modifier.fillMaxWidth().heightIn(min = 96.dp),
                    placeholder = { Text("XXXXX-XXXXX-XXXXX-…") },
                    keyboardOptions = KeyboardOptions(capitalization = KeyboardCapitalization.Characters, autoCorrectEnabled = false, keyboardType = KeyboardType.Ascii))
                if (error.isNotEmpty()) Text(error, color = MaterialTheme.colorScheme.error, style = MaterialTheme.typography.bodySmall)
            }
        },
        confirmButton = {
            TextButton(enabled = !busy && text.isNotBlank(), onClick = {
                busy = true
                error = ""
                scope.launch {
                    try {
                        App.instance.account.enterKey(text)
                        onDone()
                    } catch (e: Exception) {
                        error = e.message ?: "密钥不对"
                    }
                    busy = false
                }
            }) { Text("确定") }
        },
        dismissButton = { TextButton(enabled = !busy, onClick = onDismiss) { Text("取消") } },
    )
}

@Composable
private fun LogoutDialog(onDismiss: () -> Unit, onConfirm: (Boolean) -> Unit) {
    var forget by remember { mutableStateOf(false) }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("退出登录") },
        text = {
            Column {
                Text("退出后视频源和观看记录还留在这台手机上，只是不再同步。")
                Row(verticalAlignment = Alignment.CenterVertically, modifier = Modifier.padding(top = 8.dp)) {
                    Checkbox(forget, { forget = it })
                    Text("同时忘掉这台手机上的用户密钥（下次登录要重新输入）", style = MaterialTheme.typography.bodySmall)
                }
            }
        },
        confirmButton = { TextButton(onClick = { onConfirm(forget) }) { Text("退出") } },
        dismissButton = { TextButton(onClick = onDismiss) { Text("取消") } },
    )
}

// 账号卡片的样子（只管显示，截图测试也用它）：渐变圆形头像（邮箱首字母），账号、密钥状态，下面一排按钮
@Composable
fun AccountCard(
    state: Account.State,
    status: String,
    onLogin: () -> Unit,
    onEnterKey: () -> Unit,
    onSyncNow: () -> Unit,
    onLogout: () -> Unit,
) {
    SectionCard {
        Row(Modifier.padding(horizontal = 16.dp, vertical = 8.dp), verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.size(52.dp).clip(CircleShape).background(Brand.Gradient), contentAlignment = Alignment.Center) {
                if (state.loggedIn && state.email.isNotEmpty()) {
                    Text(state.email.take(1).uppercase(), color = Color.White, fontSize = 22.sp, fontWeight = FontWeight.Bold)
                } else {
                    Icon(Icons.Filled.Person, null, tint = Color.White, modifier = Modifier.size(28.dp))
                }
            }
            Column(Modifier.weight(1f).padding(start = 14.dp)) {
                Text(if (state.loggedIn) state.email else "未登录", style = MaterialTheme.typography.titleMedium,
                    maxLines = 1, overflow = TextOverflow.Ellipsis)
                Text(
                    when {
                        !state.loggedIn -> "登录电脑版用的同一个账号，再输入那把用户密钥，视频源和观看历史就会和电脑同步"
                        state.hasKey -> "密钥已保存在这台手机上，视频源和观看历史自动同步"
                        state.keyCheck.isEmpty() -> "这个账号还没设置过密钥（先在电脑版「账号」里生成）"
                        else -> "还没输入密钥（输入电脑上保存的那一把）"
                    },
                    style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant,
                    modifier = Modifier.padding(top = 2.dp),
                )
            }
        }
        if (state.loggedIn && status.isNotEmpty()) {
            Text(status, fontSize = 12.sp, color = Brand.Faint, modifier = Modifier.padding(horizontal = 16.dp))
        }
        Row(Modifier.padding(start = 16.dp, end = 16.dp, top = 10.dp, bottom = 8.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            if (!state.loggedIn) {
                GradientButton("登录", onLogin, Modifier.fillMaxWidth())
            } else {
                if (!state.hasKey) SoftButton("输入密钥", onEnterKey, icon = Icons.Filled.Key)
                if (state.canSync) SoftButton("立即同步", onSyncNow, icon = Icons.Filled.Sync)
                SoftButton("退出登录", onLogout)
            }
        }
    }
}
