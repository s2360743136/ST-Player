package com.stplayer.android.ui

import android.content.Context
import android.content.Intent
import com.stplayer.android.App
import com.stplayer.android.data.CmsVideo
import com.stplayer.android.player.PlayQueue
import com.stplayer.android.player.PlayRequest
import com.stplayer.android.player.PlayerActivity
import com.stplayer.android.player.openRequest

// 打开播放页放 request（选集列表可能很长，不塞进 Intent，见 PlayQueue）
fun startEpisode(context: Context, request: PlayRequest) {
    PlayQueue.pending = request
    context.startActivity(Intent(context, PlayerActivity::class.java))
}

// 点了一部片子（首页、搜索）：进播放页，上面小窗开始放（看过的接着上次），下面是简介和选集。
// 列表里没带播放地址的，播放页里先显示简介、再取一次详情
fun openVideo(context: Context, video: CmsVideo) {
    val source = App.instance.sources.find(video.sourceId) ?: return
    startEpisode(context, openRequest(source, video) ?: PlayRequest.Episode(source, video, 0, 0))
}
