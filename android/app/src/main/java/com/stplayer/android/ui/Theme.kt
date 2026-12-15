package com.stplayer.android.ui

import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

// 应用的样子：深色（看视频的应用，和电脑版一样），底色是近黑带一点蓝紫，主色是和电脑版一致的蓝，
// 主按钮、选中态用一道蓝到紫的渐变。几层底色从深到浅：页面 → 卡片 → 卡片里的按钮、标签
object Brand {
    val Blue = Color(0xFF4F8BFF)
    val Violet = Color(0xFF8B5CF6)
    val Gradient = Brush.horizontalGradient(listOf(Color(0xFF3B82F6), Color(0xFF8B5CF6)))  // 主按钮、选中的标签
    val Page = Color(0xFF0B0B10)          // 页面底色
    val Card = Color(0xFF15151C)          // 卡片、底部导航
    val Raised = Color(0xFF1E1E27)        // 卡片里的按钮、没选中的标签、海报占位
    val Muted = Color(0xFF9A9AA8)         // 次要文字
    val Faint = Color(0xFF6B6B78)         // 更淡的文字（页脚、说明）
}

val AppColors = darkColorScheme(
    primary = Brand.Blue,
    onPrimary = Color.White,
    primaryContainer = Color(0xFF1C2A4D),
    onPrimaryContainer = Color(0xFFD8E3FF),
    secondary = Brand.Violet,
    onSecondary = Color.White,
    background = Brand.Page,
    onBackground = Color(0xFFF1F1F5),
    surface = Brand.Page,
    onSurface = Color(0xFFF1F1F5),
    surfaceVariant = Brand.Raised,
    onSurfaceVariant = Brand.Muted,
    // Material 组件按这几层取底色：菜单、底部导航用 container，对话框用 containerHigh
    surfaceContainerLowest = Color(0xFF07070A),
    surfaceContainerLow = Color(0xFF111117),
    surfaceContainer = Brand.Card,
    surfaceContainerHigh = Color(0xFF1A1A22),
    surfaceContainerHighest = Brand.Raised,
    outline = Color(0xFF3A3A46),
    outlineVariant = Color(0xFF26262F),
    error = Color(0xFFFF6B6B),
)

// 字：标题加粗、页面大标题更大更醒目；正文沿用 Material 的大小
private val base = Typography()
val AppTypography = base.copy(
    headlineSmall = base.headlineSmall.copy(fontSize = 26.sp, fontWeight = FontWeight.Bold, letterSpacing = 0.sp),
    titleLarge = base.titleLarge.copy(fontSize = 21.sp, fontWeight = FontWeight.Bold),
    titleMedium = base.titleMedium.copy(fontSize = 17.sp, fontWeight = FontWeight.SemiBold),
    titleSmall = base.titleSmall.copy(fontSize = 15.sp, fontWeight = FontWeight.SemiBold),
    labelLarge = base.labelLarge.copy(fontWeight = FontWeight.SemiBold),
)

// 圆角：都比 Material 默认的圆一些（海报 12、卡片 18、对话框 24）
val AppShapes = Shapes(
    extraSmall = RoundedCornerShape(6.dp),
    small = RoundedCornerShape(10.dp),
    medium = RoundedCornerShape(14.dp),
    large = RoundedCornerShape(18.dp),
    extraLarge = RoundedCornerShape(24.dp),
)

// 海报上压的小字（"更新至第12集"）、标签之类的小号字
val BadgeText = TextStyle(fontSize = 11.sp, fontWeight = FontWeight.SemiBold, lineHeight = 14.sp)

@Composable
fun AppTheme(content: @Composable () -> Unit) =
    MaterialTheme(colorScheme = AppColors, typography = AppTypography, shapes = AppShapes, content = content)
