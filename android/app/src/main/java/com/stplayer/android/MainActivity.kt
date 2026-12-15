package com.stplayer.android

import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.compose.foundation.layout.padding
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.History
import androidx.compose.material.icons.filled.Home
import androidx.compose.material.icons.filled.LiveTv
import androidx.compose.material.icons.outlined.LiveTv
import androidx.compose.material.icons.filled.Person
import androidx.compose.material.icons.filled.Search
import androidx.compose.material.icons.outlined.History
import androidx.compose.material.icons.outlined.Home
import androidx.compose.material.icons.outlined.Person
import androidx.compose.material.icons.outlined.Search
import androidx.compose.material3.Scaffold
import androidx.compose.material3.MaterialTheme
import androidx.compose.runtime.getValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.navigation.NavGraph.Companion.findStartDestination
import androidx.navigation.compose.NavHost
import androidx.navigation.compose.composable
import androidx.navigation.compose.currentBackStackEntryAsState
import androidx.navigation.compose.rememberNavController
import com.stplayer.android.data.CmsVideo
import com.stplayer.android.ui.AppBottomBar
import com.stplayer.android.ui.AppTheme
import com.stplayer.android.ui.BottomTab
import com.stplayer.android.ui.HistoryScreen
import com.stplayer.android.ui.HomeScreen
import com.stplayer.android.ui.LiveScreen
import com.stplayer.android.ui.MineScreen
import com.stplayer.android.ui.SearchScreen
import com.stplayer.android.ui.openVideo
import com.stplayer.android.ui.UpdateDialogs

// 入口：底部五个页面（影视、直播、搜索、历史、我的），点海报、频道进播放页
class MainActivity : ComponentActivity() {
    private val tabs = listOf(
        BottomTab("home", "影视", Icons.Outlined.Home, Icons.Filled.Home),
        BottomTab("live", "直播", Icons.Outlined.LiveTv, Icons.Filled.LiveTv),
        BottomTab("search", "搜索", Icons.Outlined.Search, Icons.Filled.Search),
        BottomTab("history", "历史", Icons.Outlined.History, Icons.Filled.History),
        BottomTab("mine", "我的", Icons.Outlined.Person, Icons.Filled.Person),
    )

    // 回到应用（比如刚在电脑上看过）：同步一下
    override fun onStart() {
        super.onStart()
        App.instance.sync.syncLater(500)
        App.instance.updater.checkIfDue()  // 一天查一次有没有新版本
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        enableEdgeToEdge()
        setContent {
            AppTheme {
                val nav = rememberNavController()
                val entry by nav.currentBackStackEntryAsState()
                val route = entry?.destination?.route
                val context = LocalContext.current
                // 点海报：直接进播放页（竖屏小窗播放，下面简介和选集）
                val openDetail: (CmsVideo) -> Unit = { video -> openVideo(context, video) }
                Scaffold(
                    containerColor = MaterialTheme.colorScheme.background,
                    bottomBar = {
                        AppBottomBar(tabs, route) { tab ->
                            nav.navigate(tab.route) {
                                popUpTo(nav.graph.findStartDestination().id) { saveState = true }
                                launchSingleTop = true
                                restoreState = true
                            }
                        }
                    },
                ) { padding ->
                    UpdateDialogs()
                    NavHost(nav, startDestination = "home", modifier = Modifier.padding(padding)) {
                        composable("home") { HomeScreen(openDetail) }
                        composable("live") { LiveScreen() }
                        composable("search") { SearchScreen(openDetail) }
                        composable("history") { HistoryScreen() }
                        composable("mine") { MineScreen() }
                    }
                }
            }
        }
    }
}
