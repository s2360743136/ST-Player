package com.stplayer.android.ui

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.widget.Toast
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.size
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.automirrored.filled.KeyboardArrowRight
import androidx.compose.material.icons.automirrored.filled.PlaylistAdd
import androidx.compose.material.icons.filled.Add
import androidx.compose.material.icons.filled.CloudDownload
import androidx.compose.material.icons.filled.IosShare
import androidx.compose.material.icons.filled.SmartDisplay
import androidx.compose.material.icons.outlined.FolderOpen
import androidx.compose.material.icons.outlined.Link
import androidx.compose.material3.Icon
import androidx.compose.material3.SwitchDefaults
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.sp
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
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
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.stplayer.android.App
import com.stplayer.android.BuildConfig
import com.stplayer.android.data.LiveSource
import com.stplayer.android.data.SourceList
import com.stplayer.android.data.TvboxImport
import com.stplayer.android.core.Bili
import com.stplayer.android.data.VideoSource
import com.stplayer.android.data.newSourceId
import com.stplayer.android.data.sameSourceUrl
import com.stplayer.android.player.PlayRequest
import kotlinx.coroutines.launch

// 我的：视频源（添加、批量添加、导出、开关、修改、删除）、直播源（添加、开关、修改、删除）、从 TVBox 配置导入、
// 打开本机视频和网络链接、关于
@Composable
fun MineScreen() {
    val app = App.instance
    val context = LocalContext.current
    val scope = rememberCoroutineScope()
    val sources by app.sources.sources.collectAsStateWithLifecycle()
    val lives by app.lives.sources.collectAsStateWithLifecycle()
    var editing by remember { mutableStateOf<VideoSource?>(null) }   // 正在添加 / 修改的源（id 为空是新加）
    var editingLive by remember { mutableStateOf<LiveSource?>(null) }  // 正在添加 / 修改的直播源（同上）
    var batch by remember { mutableStateOf(false) }
    var link by remember { mutableStateOf(false) }
    var tvbox by remember { mutableStateOf(false) }

    // 加完顺手测一下能不能连上：填错了马上知道
    fun test(source: VideoSource) = scope.launch {
        app.cms.latest(source, 1)
            .onSuccess { Toast.makeText(context, "「${source.name}」连接正常", Toast.LENGTH_SHORT).show() }
            .onFailure { Toast.makeText(context, "「${source.name}」连不上：${it.message}", Toast.LENGTH_LONG).show() }
    }

    fun testLive(source: LiveSource) = scope.launch {
        app.lives.groups(source, force = true)
            .onSuccess { groups -> Toast.makeText(context, "「${source.name}」能用：${groups.size} 个分组、${groups.sumOf { it.channels.size }} 个频道", Toast.LENGTH_SHORT).show() }
            .onFailure { Toast.makeText(context, "「${source.name}」用不了：${it.message}", Toast.LENGTH_LONG).show() }
    }

    val openFile = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
        if (uri != null) startEpisode(context, PlayRequest.Link(uri.toString(), uri.lastPathSegment ?: "本机视频"))
    }
    val importFile = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
        if (uri == null) return@rememberLauncherForActivityResult
        val text = context.contentResolver.openInputStream(uri)?.use { it.readBytes().toString(Charsets.UTF_8) } ?: ""
        addBatch(context, text)
    }

    MineContent(
        sources = sources,
        lives = lives,
        version = BuildConfig.VERSION_NAME,
        account = { AccountSection() },
        onEditSource = { editing = it },
        onToggleSource = { source, on ->
            app.sources.save(sources.map { if (it.id == source.id) it.copy(enabled = on) else it })
            app.sync.syncLater(500)
        },
        onAdd = { editing = VideoSource("", "", "") },
        onAddBili = {
            // 加一个用内置分类的 B 站视频源（地址 "bilibili:"）；已经有了就说一声
            val existing = sources.firstOrNull { sameSourceUrl(it.url, Bili.SOURCE_PREFIX) }
            if (existing != null) {
                Toast.makeText(context, "已经有「${existing.name}」了（就是 B 站视频源）", Toast.LENGTH_SHORT).show()
            } else {
                val added = VideoSource(newSourceId(), "B 站", Bili.SOURCE_PREFIX)
                app.sources.save(sources + added)
                app.sync.syncLater(500)
                test(added)
            }
        },
        onBatch = { batch = true },
        onExport = {
            // 导出：交给系统的分享（存成文件、发到电脑都行）。地址是明文，带令牌的别随便发给别人
            val send = Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_TEXT, SourceList.format(sources))
            context.startActivity(Intent.createChooser(send, "导出视频源"))
        },
        onTvbox = { tvbox = true },
        onEditLive = { editingLive = it },
        onToggleLive = { source, on ->
            app.lives.save(lives.map { if (it.id == source.id) it.copy(enabled = on) else it })
            app.sync.syncLater(500)
        },
        onAddLive = { editingLive = LiveSource("", "", "") },
        onOpenFile = { openFile.launch(arrayOf("video/*", "audio/*")) },
        onOpenLink = { link = true },
        onCheckUpdate = { app.updater.check(manual = true) },
    )

    editing?.let { current ->
        NameUrlDialog(
            title = if (current.id.isEmpty()) "添加视频源" else "修改视频源",
            name = current.name,
            url = current.url,
            namePlaceholder = "如：家里的服务器",
            urlLabel = "接口地址",
            urlPlaceholder = "https://你的服务器/api.php/provide/vod/",
            supporting = "要访问令牌的直接写在地址里（如 …/vod/?token=xxx），会加密保存",
            onDismiss = { editing = null },
            onDelete = if (current.id.isEmpty()) null else {
                { app.sources.save(sources.filterNot { it.id == current.id }); editing = null; app.sync.syncLater(500) }
            },
            acceptBili = true,
            onSave = { name, url ->
                val clean = url.trim()
                val saved = if (current.id.isEmpty()) {
                    // 没起名字用域名（B 站的叫「B 站」）
                    val fallback = if (Bili.isSource(clean)) "B 站" else Uri.parse(clean).host ?: clean
                    VideoSource(newSourceId(), name.trim().ifEmpty { fallback }, clean)
                        .also { app.sources.save(sources + it) }
                } else {
                    current.copy(name = name.trim().ifEmpty { current.name }, url = clean)
                        .also { updated -> app.sources.save(sources.map { if (it.id == updated.id) updated else it }) }
                }
                editing = null
                app.sync.syncLater(500)
                test(saved)
            },
        )
    }
    editingLive?.let { current ->
        NameUrlDialog(
            title = if (current.id.isEmpty()) "添加直播源" else "修改直播源",
            name = current.name,
            url = current.url,
            namePlaceholder = "如：央视卫视",
            urlLabel = "列表地址",
            urlPlaceholder = "https://…/iptv.m3u",
            supporting = "直播列表：m3u（#EXTM3U 开头），或者 TVBox 用的 txt（「分组,#genre#」「频道名,地址」）",
            onDismiss = { editingLive = null },
            onDelete = if (current.id.isEmpty()) null else {
                { app.lives.save(lives.filterNot { it.id == current.id }); editingLive = null; app.sync.syncLater(500) }
            },
            onSave = { name, url ->
                val clean = url.trim()
                val saved = if (current.id.isEmpty()) {
                    LiveSource(newSourceId(), name.trim().ifEmpty { Uri.parse(clean).host ?: clean }, clean)
                        .also { app.lives.save(lives + it) }
                } else {
                    current.copy(name = name.trim().ifEmpty { current.name }, url = clean)
                        .also { updated -> app.lives.save(lives.map { if (it.id == updated.id) updated else it }) }
                }
                editingLive = null
                app.sync.syncLater(500)
                testLive(saved)
            },
        )
    }
    if (batch) {
        BatchDialog(
            onDismiss = { batch = false },
            onFile = { batch = false; importFile.launch(arrayOf("application/json", "text/plain", "*/*")) },
            onAdd = { text -> batch = false; addBatch(context, text) },
        )
    }
    if (tvbox) {
        TvboxDialog(onDismiss = { tvbox = false }, onImported = { result -> tvbox = false; applyTvbox(context, result) })
    }
    if (link) {
        LinkDialog(onDismiss = { link = false }, onOpen = { url ->
            link = false
            startEpisode(context, PlayRequest.Link(url, url.substringAfterLast('/').substringBefore('?').ifEmpty { url }))
        })
    }
}

// 批量添加：去掉已经有的、这一批里重复的地址
private fun addBatch(context: Context, text: String) {
    val app = App.instance
    val parsed = SourceList.parse(text)
    val current = app.sources.sources.value
    val added = mutableListOf<VideoSource>()
    var duplicates = 0
    for (source in parsed.sources) {
        if (current.any { sameSourceUrl(it.url, source.url) } || added.any { sameSourceUrl(it.url, source.url) }) duplicates++
        else added += source
    }
    if (added.isNotEmpty()) {
        app.sources.save(current + added)
        app.sync.syncLater(500)
    }
    val parts = mutableListOf("添加了 ${added.size} 个")
    if (duplicates > 0) parts += "$duplicates 个已经有了，跳过"
    if (parsed.skipped > 0) parts += "${parsed.skipped} 行认不出地址"
    Toast.makeText(context, parts.joinToString("，"), Toast.LENGTH_LONG).show()
}

// TVBox 导入的结果并进来：苹果CMS 站点进视频源、直播列表进直播源，已经有的地址跳过
private fun applyTvbox(context: Context, result: TvboxImport.Result) {
    val app = App.instance
    var duplicates = 0
    val sources = app.sources.sources.value
    val newSources = mutableListOf<VideoSource>()
    for (source in result.sources) {
        if (sources.any { sameSourceUrl(it.url, source.url) } || newSources.any { sameSourceUrl(it.url, source.url) }) duplicates++
        else newSources += source
    }
    val lives = app.lives.sources.value
    val newLives = mutableListOf<LiveSource>()
    for (live in result.lives) {
        if (lives.any { sameSourceUrl(it.url, live.url) } || newLives.any { sameSourceUrl(it.url, live.url) }) duplicates++
        else newLives += live
    }
    if (newSources.isNotEmpty()) app.sources.save(sources + newSources)
    if (newLives.isNotEmpty()) app.lives.save(lives + newLives)
    app.sync.syncLater(500)
    val parts = mutableListOf("视频源加了 ${newSources.size} 个", "直播源加了 ${newLives.size} 个")
    if (result.biliSites > 0) parts += "B 站的 ${result.biliSites} 个站点认成了 B 站视频源，各带各的分类"
    if (duplicates > 0) parts += "$duplicates 个已经有了，跳过"
    val plugins = result.pluginSites + result.pluginLives
    if (plugins > 0) parts += "$plugins 个是插件型的（要在 TVBox 里运行的程序），用不了"
    Toast.makeText(context, parts.joinToString("；"), Toast.LENGTH_LONG).show()
}

// 「我的」的样子（只管显示，截图测试也用它）：大标题，下面一张张分组卡片：账号、视频源、直播源、播放、关于
@Composable
fun MineContent(
    sources: List<VideoSource>,
    version: String,
    account: @Composable () -> Unit,
    onEditSource: (VideoSource) -> Unit,
    onToggleSource: (VideoSource, Boolean) -> Unit,
    onAdd: () -> Unit,
    onBatch: () -> Unit,
    onExport: () -> Unit,
    onOpenFile: () -> Unit,
    onOpenLink: () -> Unit,
    onCheckUpdate: () -> Unit,
    lives: List<LiveSource> = emptyList(),
    onTvbox: () -> Unit = {},
    onEditLive: (LiveSource) -> Unit = {},
    onToggleLive: (LiveSource, Boolean) -> Unit = { _, _ -> },
    onAddLive: () -> Unit = {},
    onAddBili: () -> Unit = {},
) {
    Column(Modifier.fillMaxSize()) {
        PageHeader("我的")
        Column(
            Modifier.fillMaxSize().verticalScroll(rememberScrollState()).padding(top = 8.dp, bottom = 24.dp),
            verticalArrangement = Arrangement.spacedBy(14.dp),
        ) {
            account()
            SectionCard("视频源", trailing = {
                if (sources.isNotEmpty()) {
                    Text("${sources.count { it.enabled }} / ${sources.size} 个启用", fontSize = 12.sp, color = Brand.Faint,
                        modifier = Modifier.padding(end = 8.dp))
                }
            }) {
                if (sources.isEmpty()) {
                    Text("ST-Player 不带任何视频源，只添加你有权观看的内容。填苹果CMS 接口地址（一般以 /api.php/provide/vod/ 结尾，只写到域名也行）；"
                        + "也可以把电脑版「设置 → 视频源 → 导出」的文件导进来，或者从 TVBox 配置导入。",
                        style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.padding(horizontal = 16.dp, vertical = 4.dp))
                }
                for (source in sources) SourceRow(source.name, source.url, source.enabled, { onEditSource(source) }, { on -> onToggleSource(source, on) })
                Row(Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    SoftButton("添加", onAdd, icon = Icons.Filled.Add)
                    SoftButton("批量添加", onBatch, icon = Icons.AutoMirrored.Filled.PlaylistAdd)
                    SoftButton("导出", onExport, icon = Icons.Filled.IosShare, enabled = sources.isNotEmpty())
                }
                Row(Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp, bottom = 8.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    SoftButton("从 TVBox 配置导入", onTvbox, icon = Icons.Filled.CloudDownload)
                    // B 站上公开的视频：纪录片、演唱会、动漫……（每个分类是一个搜索关键词），搜索时也一起搜 B 站；不用登录，一般 720P
                    SoftButton("添加 B 站", onAddBili, icon = Icons.Filled.SmartDisplay)
                }
            }
            SectionCard("直播源", trailing = {
                if (lives.isNotEmpty()) {
                    Text("${lives.count { it.enabled }} / ${lives.size} 个启用", fontSize = 12.sp, color = Brand.Faint,
                        modifier = Modifier.padding(end = 8.dp))
                }
            }) {
                if (lives.isEmpty()) {
                    Text("直播列表（m3u 或 txt）的地址，底下「直播」里就能按分组看频道。也可以从 TVBox 配置导入（配置里的直播列表）。",
                        style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant,
                        modifier = Modifier.padding(horizontal = 16.dp, vertical = 4.dp))
                }
                for (live in lives) SourceRow(live.name, live.url, live.enabled, { onEditLive(live) }, { on -> onToggleLive(live, on) })
                Row(Modifier.padding(start = 16.dp, end = 16.dp, top = 8.dp, bottom = 8.dp), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    SoftButton("添加", onAddLive, icon = Icons.Filled.Add)
                    SoftButton("从 TVBox 导入", onTvbox, icon = Icons.Filled.CloudDownload)
                }
            }
            SectionCard("播放") {
                MenuRow(Icons.Outlined.FolderOpen, "打开本机视频", "手机里的视频、音频文件", onOpenFile)
                MenuRow(Icons.Outlined.Link, "打开网络链接", "m3u8、mp4 地址", onOpenLink)
            }
            SectionCard("关于") {
                Row(Modifier.padding(horizontal = 16.dp, vertical = 6.dp), verticalAlignment = Alignment.CenterVertically) {
                    Column(Modifier.weight(1f)) {
                        Text("ST-Player 安卓版", style = MaterialTheme.typography.bodyLarge)
                        Text("版本 $version", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                    SoftButton("检查更新", onCheckUpdate)
                }
            }
        }
    }
}

// 视频源、直播源的一行：左边名字首字的圆角小方块（按名字取一个颜色，好认），名字、地址，右边开关；点这一行修改
@Composable
private fun SourceRow(name: String, url: String, enabled: Boolean, onClick: () -> Unit, onToggle: (Boolean) -> Unit) {
    Row(
        Modifier.fillMaxWidth().clickable(onClick = onClick).padding(horizontal = 16.dp, vertical = 8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        val hue = (name.hashCode() and 0x7fffffff) % 360
        Box(
            Modifier.size(38.dp).clip(MaterialTheme.shapes.small).background(Color.hsv(hue.toFloat(), 0.45f, 0.42f)),
            contentAlignment = Alignment.Center,
        ) {
            Text(name.take(1).ifEmpty { "?" }, color = Color.White, fontWeight = FontWeight.Bold)
        }
        Column(Modifier.weight(1f).padding(horizontal = 12.dp)) {
            Text(name, style = MaterialTheme.typography.bodyLarge, maxLines = 1, overflow = TextOverflow.Ellipsis)
            // 参数里可能是访问令牌：只显示到路径。B 站视频源的地址（"bilibili:…"）不好懂，说人话
            val shown = when {
                Bili.isSource(url) -> Bili.classListUrl(url).let { if (it.isEmpty()) "B 站（内置分类）" else "B 站（分类清单：$it）" }
                else -> url.substringBefore('?') + if (url.contains('?')) "?…" else ""
            }
            Text(shown,
                style = MaterialTheme.typography.bodySmall, color = Brand.Faint, maxLines = 1, overflow = TextOverflow.Ellipsis)
        }
        Switch(
            checked = enabled,
            onCheckedChange = onToggle,
            colors = SwitchDefaults.colors(
                checkedTrackColor = MaterialTheme.colorScheme.primary,
                uncheckedTrackColor = Brand.Raised,
                uncheckedBorderColor = Color.Transparent,
                uncheckedThumbColor = Brand.Muted,
            ),
        )
    }
}

// 菜单一行：左边图标，标题和一行说明，右边箭头
@Composable
private fun MenuRow(icon: ImageVector, text: String, detail: String, onClick: () -> Unit) {
    Row(
        Modifier.fillMaxWidth().clickable(onClick = onClick).padding(horizontal = 16.dp, vertical = 10.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Box(Modifier.size(38.dp).clip(MaterialTheme.shapes.small).background(Brand.Raised), contentAlignment = Alignment.Center) {
            Icon(icon, null, modifier = Modifier.size(20.dp))
        }
        Column(Modifier.weight(1f).padding(horizontal = 12.dp)) {
            Text(text, style = MaterialTheme.typography.bodyLarge)
            Text(detail, style = MaterialTheme.typography.bodySmall, color = Brand.Faint)
        }
        Icon(Icons.AutoMirrored.Filled.KeyboardArrowRight, null, tint = Brand.Faint)
    }
}

// 添加 / 修改视频源、直播源：名称 + 地址（http(s) 才能点确定），修改时多一个「删除」
@Composable
private fun NameUrlDialog(
    title: String,
    name: String,
    url: String,
    namePlaceholder: String,
    urlLabel: String,
    urlPlaceholder: String,
    supporting: String,
    onDismiss: () -> Unit,
    onDelete: (() -> Unit)?,
    onSave: (String, String) -> Unit,
    acceptBili: Boolean = false,  // 视频源的：B 站视频源的地址（"bilibili:…"）也收
) {
    var nameText by remember { mutableStateOf(name) }
    var urlText by remember { mutableStateOf(url) }
    val valid = urlText.trim().let { it.startsWith("http://", true) || it.startsWith("https://", true) || (acceptBili && Bili.isSource(it)) }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text(title) },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                OutlinedTextField(nameText, { nameText = it }, label = { Text("名称") }, placeholder = { Text(namePlaceholder) }, singleLine = true)
                OutlinedTextField(urlText, { urlText = it }, label = { Text(urlLabel) },
                    placeholder = { Text(urlPlaceholder) }, singleLine = true,
                    isError = urlText.isNotBlank() && !valid,
                    supportingText = { Text(supporting) })
            }
        },
        confirmButton = { TextButton(enabled = valid, onClick = { onSave(nameText, urlText) }) { Text("确定") } },
        dismissButton = {
            Row {
                if (onDelete != null) TextButton(onClick = onDelete) { Text("删除") }
                TextButton(onClick = onDismiss) { Text("取消") }
            }
        },
    )
}

@Composable
private fun BatchDialog(onDismiss: () -> Unit, onFile: () -> Unit, onAdd: (String) -> Unit) {
    var text by remember { mutableStateOf("") }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("批量添加视频源") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text("每行一个「名称 地址」或只写地址；也认电脑版导出的 JSON、冬瓜TV 的 db.json、TVBox 配置。已经有的地址会跳过。",
                    style = MaterialTheme.typography.bodySmall)
                OutlinedTextField(text, { text = it }, modifier = Modifier.fillMaxWidth().heightIn(min = 160.dp),
                    placeholder = { Text("家里的服务器 https://media.example.com/api.php/provide/vod/") })
            }
        },
        confirmButton = { TextButton(enabled = text.isNotBlank(), onClick = { onAdd(text) }) { Text("添加") } },
        dismissButton = {
            Row {
                TextButton(onClick = onFile) { Text("从文件读取") }
                TextButton(onClick = onDismiss) { Text("取消") }
            }
        },
    )
}

// 从 TVBox 配置导入：填配置地址，取下来解析；取不到、认不出、什么都用不了时在框里说原因，成功了交给 onImported
@Composable
private fun TvboxDialog(onDismiss: () -> Unit, onImported: (TvboxImport.Result) -> Unit) {
    val context = LocalContext.current
    val prefs = remember { context.getSharedPreferences("tvbox", Context.MODE_PRIVATE) }
    val scope = rememberCoroutineScope()
    var url by remember { mutableStateOf(prefs.getString("lastUrl", "").orEmpty()) }  // 上次导入的地址（再导一次不用重新贴）
    var busy by remember { mutableStateOf(false) }
    var error by remember { mutableStateOf("") }
    AlertDialog(
        onDismissRequest = { if (!busy) onDismiss() },
        title = { Text("从 TVBox 配置导入") },
        text = {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text("填 TVBox（影视仓、FongMi 等）的配置地址。里面苹果CMS 接口的站点加成视频源，直播列表加成直播源；"
                    + "要在 TVBox 里运行的插件型站点（csp_ 开头）ST-Player 用不了，会跳过。已经有的地址也跳过。",
                    style = MaterialTheme.typography.bodySmall)
                OutlinedTextField(url, { url = it }, placeholder = { Text("http://…（配置地址）") }, singleLine = true, enabled = !busy)
                if (busy) Text("正在取配置…", style = MaterialTheme.typography.bodySmall, color = Brand.Muted)
                if (error.isNotEmpty()) Text(error, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.error)
            }
        },
        confirmButton = {
            TextButton(enabled = url.isNotBlank() && !busy, onClick = {
                busy = true
                error = ""
                scope.launch {
                    val target = TvboxImport.normalizeUrl(url)
                    App.instance.cms.fetchBytes(target, TvboxImport.CONFIG_USER_AGENT).fold(
                        onSuccess = { body ->
                            TvboxImport.parse(body, target).fold(
                                onSuccess = { result ->
                                    when {
                                        result.sources.isNotEmpty() || result.lives.isNotEmpty() -> {
                                            prefs.edit().putString("lastUrl", url.trim()).apply()
                                            onImported(result)
                                        }
                                        result.depots.isNotEmpty() -> error = "这是多仓配置（一个地址里列着 ${result.depots.size} 份配置），自己没有站点。" +
                                            "复制其中一份的地址再导入：\n" + result.depots.take(10).joinToString("\n")
                                        else -> error = "这份配置里没有 ST-Player 能用的：${result.pluginSites} 个站点都是插件型（要在 TVBox 里运行的程序），" +
                                            "也没有能直接用的直播列表"
                                    }
                                },
                                onFailure = { error = it.message ?: "认不出这份配置" },
                            )
                        },
                        onFailure = { error = "取不到配置：${it.message}" },
                    )
                    busy = false
                }
            }) { Text("导入") }
        },
        dismissButton = { TextButton(enabled = !busy, onClick = onDismiss) { Text("取消") } },
    )
}

@Composable
private fun LinkDialog(onDismiss: () -> Unit, onOpen: (String) -> Unit) {
    var url by remember { mutableStateOf("") }
    val valid = url.trim().let { it.startsWith("http://", true) || it.startsWith("https://", true) }
    AlertDialog(
        onDismissRequest = onDismiss,
        title = { Text("打开网络链接") },
        text = { OutlinedTextField(url, { url = it }, placeholder = { Text("https://…/index.m3u8") }, singleLine = true) },
        confirmButton = { TextButton(enabled = valid, onClick = { onOpen(url.trim()) }) { Text("播放") } },
        dismissButton = { TextButton(onClick = onDismiss) { Text("取消") } },
    )
}
