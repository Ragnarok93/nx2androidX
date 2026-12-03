package com.nx.android.core.ui.theme

import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.LocalContentColor
import androidx.compose.material3.MaterialExpressiveTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.runtime.SideEffect
import androidx.compose.ui.platform.LocalView
import androidx.activity.ComponentActivity
import androidx.core.view.WindowCompat
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

internal val LocalBuilderTheme = staticCompositionLocalOf { false }

private val Light = lightColorScheme(
    primary = Color(0xff1259c6), onPrimary = Color.White,
    primaryContainer = Color(0xffe5efff), onPrimaryContainer = Color(0xff034dae),
    secondary = Color(0xff495f82), onSecondary = Color.White,
    secondaryContainer = Color(0xffd8e7ff), onSecondaryContainer = Color(0xff164378),
    background = Color(0xfff3f3f5), onBackground = Color(0xff161619),
    surface = Color.White, onSurface = Color(0xff161619),
    surfaceVariant = Color(0xffececef), onSurfaceVariant = Color(0xff565660),
    surfaceContainer = Color(0xffececef), surfaceContainerHigh = Color(0xffe4e4e9),
    outline = Color(0xff80808a), outlineVariant = Color(0xffd9d9df),
)
private val Dark = darkColorScheme(
    primary = Color(0xffa9caff), onPrimary = Color(0xff052858),
    primaryContainer = Color(0xff1b4b88), onPrimaryContainer = Color(0xffdfebff),
    secondary = Color(0xffafc6e9), onSecondary = Color(0xff1b3357),
    secondaryContainer = Color(0xff233e66), onSecondaryContainer = Color(0xffcee1ff),
    background = Color(0xff111113), onBackground = Color(0xfff6f6f8),
    surface = Color(0xff212124), onSurface = Color(0xfff6f6f8),
    surfaceVariant = Color(0xff29292e), onSurfaceVariant = Color(0xffbcbcc5),
    surfaceContainer = Color(0xff29292e), surfaceContainerHigh = Color(0xff343439),
    outline = Color(0xff8a8a95), outlineVariant = Color(0xff424249),
)

private val BuilderTypography = Typography(
    displaySmall = TextStyle(fontSize = 36.sp, lineHeight = 44.sp, fontWeight = FontWeight.SemiBold),
    headlineSmall = TextStyle(fontSize = 26.sp, lineHeight = 34.sp, fontWeight = FontWeight.SemiBold),
    titleLarge = TextStyle(fontSize = 22.sp, lineHeight = 28.sp, fontWeight = FontWeight.Medium),
    titleMedium = TextStyle(fontSize = 17.sp, lineHeight = 24.sp, fontWeight = FontWeight.SemiBold),
)

object BuilderSpacing {
    val screen = 16.dp
    val section = 16.dp
    val maxContentWidth = 900.dp
}

enum class BuilderThemeMode {
    SYSTEM, LIGHT, DARK;

    companion object {
        fun fromPreference(value: String): BuilderThemeMode = entries.firstOrNull { it.name == value } ?: SYSTEM
    }
}

@Composable
fun BuilderTheme(mode: BuilderThemeMode, content: @Composable () -> Unit) {
    val dark = when (mode) {
        BuilderThemeMode.SYSTEM -> isSystemInDarkTheme()
        BuilderThemeMode.LIGHT -> false
        BuilderThemeMode.DARK -> true
    }
    val colors = if (dark) Dark else Light
    val view = LocalView.current
    SideEffect {
        (view.context as? ComponentActivity)?.window?.let { window ->
            WindowCompat.getInsetsController(window, view).apply {
                isAppearanceLightStatusBars = !dark
                isAppearanceLightNavigationBars = !dark
            }
        }
    }
    MaterialExpressiveTheme(
        colorScheme = colors,
        typography = BuilderTypography,
        shapes = Shapes(
            medium = RoundedCornerShape(18.dp),
            large = RoundedCornerShape(24.dp),
            extraLarge = RoundedCornerShape(28.dp),
        ),
    ) {
        CompositionLocalProvider(LocalBuilderTheme provides true, LocalContentColor provides colors.onBackground) {
            content()
        }
    }
}
