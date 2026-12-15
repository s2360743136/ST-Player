package com.stplayer.android.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.vector.ImageVector
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// 底部导航的一项：没选中用线条图标，选中用实心图标
data class BottomTab(val route: String, val label: String, val icon: ImageVector, val selectedIcon: ImageVector)

// 底部导航：深底、顶上一道细线；选中的是实心图标 + 主色字，没选中的是线条图标 + 灰字
// （不用 Material 默认的那个胶囊底，矮一些、干净一些）
@Composable
fun AppBottomBar(tabs: List<BottomTab>, selected: String?, onSelect: (BottomTab) -> Unit) {
    Column(Modifier.fillMaxWidth().background(Brand.Card)) {
        HorizontalDivider(thickness = 0.5.dp, color = MaterialTheme.colorScheme.outlineVariant)
        Row(Modifier.fillMaxWidth().navigationBarsPadding().height(58.dp), horizontalArrangement = Arrangement.SpaceEvenly) {
            for (tab in tabs) {
                val on = tab.route == selected
                val color = if (on) MaterialTheme.colorScheme.primary else Brand.Muted
                Column(
                    Modifier.weight(1f).fillMaxHeight()
                        .clickable(interactionSource = remember { MutableInteractionSource() }, indication = null) { onSelect(tab) },
                    verticalArrangement = Arrangement.Center,
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    Icon(if (on) tab.selectedIcon else tab.icon, tab.label, tint = color, modifier = Modifier.size(24.dp))
                    Text(tab.label, fontSize = 11.sp, color = color, fontWeight = if (on) FontWeight.SemiBold else FontWeight.Normal,
                        modifier = Modifier.padding(top = 3.dp))
                }
            }
        }
    }
}
