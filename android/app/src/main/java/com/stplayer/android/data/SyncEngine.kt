package com.stplayer.android.data

import android.content.Context
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

// 视频源列表、观看记录跟着账号走（和电脑版 VideoSync 同一套流程）：登录、而且这台手机上有密钥时和服务器同步。
// 先视频源列表（观看记录靠它的编号认是哪个源），再观看记录；都是拉下来 → 和本机的合并 → 有变化才写回去。
// 两台设备同时写时服务器让后到的重来（版本号对不上），重新拉、合并，谁的改动都不丢
class SyncEngine(
    context: Context,
    private val scope: CoroutineScope,
    private val account: Account,
    private val sources: SourceRepository,
    private val lives: LiveRepository,
    private val history: WatchHistory,
) {
    private val prefs = context.getSharedPreferences("sync", Context.MODE_PRIVATE)
    private val mutex = Mutex()
    private val _status = MutableStateFlow("")
    val status: StateFlow<String> = _status
    private var scheduled: Job? = null
    private var scheduledAt = Long.MAX_VALUE

    // 过 delayMs 毫秒再同步；已经约好的时间更早就不往后推（看剧时每记一次进度都会叫，靠它攒成一次）
    fun syncLater(delayMs: Long) {
        val at = System.currentTimeMillis() + delayMs
        if (scheduled?.isActive == true && scheduledAt <= at) return
        scheduled?.cancel()
        scheduledAt = at
        scheduled = scope.launch {
            delay(delayMs)
            scheduledAt = Long.MAX_VALUE
            syncNow()
        }
    }

    suspend fun syncNow() {
        val state = account.state.value
        if (!state.canSync) {
            _status.value = if (state.loggedIn) "这台手机上还没输入密钥：视频源和观看记录先只存在本机"
            else "登录账号（并输入密钥）后，视频源和观看记录会和电脑版同步"
            return
        }
        mutex.withLock {
            _status.value = "正在同步…"
            try {
                syncSources(1)
                syncLives(1)
                syncHistory(1)
                _status.value = "已和账号 ${account.email} 同步（${SimpleDateFormat("HH:mm", Locale.ROOT).format(Date())}）"
            } catch (e: Exception) {
                _status.value = "同步没成功：${e.message}"
            }
        }
    }

    // 同步状态按账号分开记：换个账号登录，就是这个账号在这台手机上的第一次同步
    private fun key(name: String) = "videoSync/${account.syncGroup()}/$name"

    private suspend fun syncSources(attempt: Int) {
        val pulled = account.syncPull(KIND_SOURCES)
        val first = !prefs.contains(key("sourcesRev"))
        val knownRev = prefs.getLong(key("sourcesRev"), 0)
        val base = prefs.getLong(key("sourcesBase"), 0)
        val remote = pulled.data?.let { SyncPayload.parseSources(it) } ?: SourcesState()
        val local = SourcesState(sources.updated, sources.sources.value)
        val now = System.currentTimeMillis() / 1000
        var result = local
        var take = false
        var push = false
        if (pulled.rev == 0L) {
            // 账号里还没有：本机有就传上去
            push = local.sources.isNotEmpty()
            result = local.copy(updated = if (local.updated > 0) local.updated else now)
        } else if (first) {
            // 账号里有、这台手机第一次：账号里的为主，本机多出来的（按地址认）并进去；同一个地址编号不同的，本机观看记录改用账号里的编号
            val merged = remote.sources.toMutableList()
            val remap = mutableMapOf<String, String>()
            for (mine in local.sources) {
                val same = merged.firstOrNull { sameSourceUrl(it.url, mine.url) }
                if (same == null) merged += mine else if (same.id != mine.id) remap[mine.id] = same.id
            }
            if (remap.isNotEmpty()) {
                history.replace(
                    history.records.value.map { it.copy(sourceId = remap[it.sourceId] ?: it.sourceId) },
                    history.removals().map { it.copy(sourceId = remap[it.sourceId] ?: it.sourceId) },
                )
            }
            result = SourcesState(now, merged)
            take = result.sources != local.sources
            push = result.sources != remote.sources
            if (!push) result = result.copy(updated = remote.updated)
        } else {
            val localChanged = local.updated > base
            val remoteChanged = pulled.rev != knownRev
            if (remoteChanged && (!localChanged || remote.updated > local.updated)) {
                result = remote
                take = true
            } else if (localChanged) {
                push = true
            }
        }
        if (take) sources.save(result.sources, userEdit = false, updatedAt = result.updated)
        fun remember(rev: Long) {
            prefs.edit()
                .putLong(key("sourcesRev"), rev)
                .putLong(key("sourcesBase"), maxOf(result.updated, sources.updated))
                .apply()
        }
        if (!push) {
            remember(pulled.rev)
            return
        }
        try {
            remember(account.syncPush(KIND_SOURCES, pulled.rev, SyncPayload.sourcesJson(result)))
        } catch (e: Account.ApiError) {
            if (e.code == "sync_conflict" && attempt < MAX_ATTEMPTS) return syncSources(attempt + 1)  // 重新拉、重新判断
            throw e
        }
    }

    // 直播源列表：和视频源列表一样整份比修改时间，第一次同步时两边按地址并起来（直播没有观看记录，不用换编号）。
    // 服务器还没升级、不认识 lives（回 404 not_found）时跳过：先只存在本机，观看记录照常同步
    private suspend fun syncLives(attempt: Int) {
        val pulled = try {
            account.syncPull(KIND_LIVES)
        } catch (e: Account.ApiError) {
            if (e.code == "not_found") return
            throw e
        }
        val first = !prefs.contains(key("livesRev"))
        val knownRev = prefs.getLong(key("livesRev"), 0)
        val base = prefs.getLong(key("livesBase"), 0)
        val remote = pulled.data?.let { SyncPayload.parseLives(it) } ?: LivesState()
        val local = LivesState(lives.updated, lives.sources.value)
        val now = System.currentTimeMillis() / 1000
        var result = local
        var take = false
        var push = false
        if (pulled.rev == 0L) {
            push = local.lives.isNotEmpty()
            result = local.copy(updated = if (local.updated > 0) local.updated else now)
        } else if (first) {
            val merged = remote.lives.toMutableList()
            for (mine in local.lives) if (merged.none { sameSourceUrl(it.url, mine.url) }) merged += mine
            result = LivesState(now, merged)
            take = result.lives != local.lives
            push = result.lives != remote.lives
            if (!push) result = result.copy(updated = remote.updated)
        } else {
            val localChanged = local.updated > base
            val remoteChanged = pulled.rev != knownRev
            if (remoteChanged && (!localChanged || remote.updated > local.updated)) {
                result = remote
                take = true
            } else if (localChanged) {
                push = true
            }
        }
        if (take) lives.save(result.lives, userEdit = false, updatedAt = result.updated)
        fun remember(rev: Long) {
            prefs.edit().putLong(key("livesRev"), rev).putLong(key("livesBase"), maxOf(result.updated, lives.updated)).apply()
        }
        if (!push) {
            remember(pulled.rev)
            return
        }
        try {
            remember(account.syncPush(KIND_LIVES, pulled.rev, SyncPayload.livesJson(result)))
        } catch (e: Account.ApiError) {
            if (e.code == "sync_conflict" && attempt < MAX_ATTEMPTS) return syncLives(attempt + 1)
            throw e
        }
    }

    private suspend fun syncHistory(attempt: Int) {
        val pulled = account.syncPull(KIND_HISTORY)
        val remote = pulled.data?.let { SyncPayload.parseHistory(it) } ?: HistoryState()
        val local = HistoryState(history.records.value, history.removals())
        val merged = SyncPayload.mergeHistory(local, remote)
        if (merged != local) history.replace(merged.records, merged.removed)
        val empty = merged.records.isEmpty() && merged.removed.isEmpty()
        if (merged == remote || (pulled.rev == 0L && empty)) {
            prefs.edit().putLong(key("historyRev"), pulled.rev).apply()
            return
        }
        try {
            prefs.edit().putLong(key("historyRev"), account.syncPush(KIND_HISTORY, pulled.rev, SyncPayload.historyJson(merged))).apply()
        } catch (e: Account.ApiError) {
            if (e.code == "sync_conflict" && attempt < MAX_ATTEMPTS) return syncHistory(attempt + 1)
            throw e
        }
    }

    private companion object {
        const val KIND_SOURCES = "sources"
        const val KIND_HISTORY = "history"
        const val KIND_LIVES = "lives"
        const val MAX_ATTEMPTS = 3
    }
}
