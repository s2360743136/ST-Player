package com.stplayer.android.player

import android.net.Uri
import androidx.media3.common.C
import androidx.media3.common.util.UnstableApi
import androidx.media3.datasource.DataSource
import androidx.media3.datasource.DataSpec
import androidx.media3.datasource.TransferListener
import java.io.IOException

// 给播放器的数据源（一集一个）：
// - 这一集的 m3u8 → 交出去掉广告的播放列表（HlsSession 第一次被要时才去做）；
// - 播放列表里的分片 → 从多连接预下载的内存里读（加密分片照样给密文，播放器自己解密）；
// - 别的（密钥、去广告没做成时的原列表）→ 照常走网络
@UnstableApi
class EpisodeDataSource(private val session: HlsSession, private val upstream: DataSource) : DataSource {
    private var uri: Uri? = null
    private var bytes: ByteArray? = null        // 正在读的播放列表
    private var segment: SegmentBuffer? = null  // 正在读的预下载分片
    private var position = 0L
    private var remaining = C.LENGTH_UNSET.toLong()  // 还能读几个字节；不知道为 LENGTH_UNSET
    private var upstreamOpen = false

    override fun addTransferListener(transferListener: TransferListener) = upstream.addTransferListener(transferListener)

    override fun open(dataSpec: DataSpec): Long {
        uri = dataSpec.uri
        val url = dataSpec.uri.toString()
        if (url == session.url) {
            val list = session.playlistBytes()
            if (list != null) {
                bytes = list
                position = dataSpec.position
                if (position > list.size) throw IOException("播放列表读过头了")
                remaining = if (dataSpec.length == C.LENGTH_UNSET.toLong()) list.size - position else minOf(dataSpec.length, list.size - position)
                return remaining
            }
        }
        val prefetcher = session.prefetcher
        val index = prefetcher?.indexOf(url)
        if (prefetcher != null && index != null) {
            segment = prefetcher.open(index)
            position = dataSpec.position
            remaining = dataSpec.length
            return C.LENGTH_UNSET.toLong()  // 可能还在下：读到结束为止
        }
        upstreamOpen = true
        return upstream.open(dataSpec)
    }

    override fun read(buffer: ByteArray, offset: Int, length: Int): Int {
        if (length == 0) return 0
        if (upstreamOpen) return upstream.read(buffer, offset, length)
        if (remaining == 0L) return C.RESULT_END_OF_INPUT
        val want = if (remaining == C.LENGTH_UNSET.toLong()) length else minOf(length.toLong(), remaining).toInt()
        val n = bytes?.let { list ->
            val left = list.size - position
            if (left <= 0) -1 else minOf(want.toLong(), left).toInt().also { System.arraycopy(list, position.toInt(), buffer, offset, it) }
        } ?: segment?.read(position, buffer, offset, want) ?: -1
        if (n < 0) return C.RESULT_END_OF_INPUT
        position += n
        if (remaining != C.LENGTH_UNSET.toLong()) remaining -= n
        return n
    }

    override fun getUri(): Uri? = uri

    override fun close() {
        if (upstreamOpen) upstream.close()
        upstreamOpen = false
        bytes = null
        segment = null
        uri = null
    }

    class Factory(private val session: HlsSession, private val upstream: DataSource.Factory) : DataSource.Factory {
        override fun createDataSource(): DataSource = EpisodeDataSource(session, upstream.createDataSource())
    }
}
