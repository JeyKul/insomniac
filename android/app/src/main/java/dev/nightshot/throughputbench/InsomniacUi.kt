package dev.nightshot.throughputbench

import androidx.compose.animation.AnimatedVisibility
import androidx.compose.animation.animateContentSize
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.widthIn
import androidx.compose.foundation.layout.safeDrawingPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.DropdownMenu
import androidx.compose.material3.DropdownMenuItem
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Slider
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

private val InsomniacRed = Color(0xFFD52B3F)
private val InsomniacRedDark = Color(0xFFB91F33)
private val InsomniacOrange = Color(0xFFB05E00)
private val InsomniacBackgroundLight = Color(0xFFF7F5F5)
private val InsomniacSurfaceLight = Color(0xFFFFFFFF)
private val InsomniacBackgroundDark = Color(0xFF151315)
private val InsomniacSurfaceDark = Color(0xFF211D20)

@Composable
fun InsomniacTheme(content: @Composable () -> Unit) {
    val dark = androidx.compose.foundation.isSystemInDarkTheme()
    val context = androidx.compose.ui.platform.LocalContext.current
    // Material 3 supplies consistent components on every supported Android version.
    // Android 12+ contributes its tonal surface palette; Insomniac keeps its red/orange identity.
    val colorScheme = when {
        android.os.Build.VERSION.SDK_INT >= 31 && dark ->
            androidx.compose.material3.dynamicDarkColorScheme(context).copy(
                primary = Color(0xFFFF7184),
                onPrimary = Color(0xFF3B0711),
                secondary = Color(0xFFFFB45C),
                onSecondary = Color(0xFF3B1A00),
                background = InsomniacBackgroundDark,
                surface = InsomniacSurfaceDark,
                surfaceVariant = Color(0xFF332B30)
            )
        android.os.Build.VERSION.SDK_INT >= 31 ->
            androidx.compose.material3.dynamicLightColorScheme(context).copy(
                primary = InsomniacRed,
                onPrimary = Color.White,
                secondary = InsomniacOrange,
                onSecondary = Color.White,
                background = InsomniacBackgroundLight,
                surface = InsomniacSurfaceLight,
                surfaceVariant = Color(0xFFF0E8EA)
            )
        dark -> androidx.compose.material3.darkColorScheme(
            primary = Color(0xFFFF7184), onPrimary = Color(0xFF3B0711),
            secondary = Color(0xFFFFB45C), onSecondary = Color(0xFF3B1A00), background = InsomniacBackgroundDark,
            surface = InsomniacSurfaceDark, surfaceVariant = Color(0xFF332B30),
            onSurface = Color(0xFFF4EEF0), onSurfaceVariant = Color(0xFFC9BBC1)
        )
        else -> androidx.compose.material3.lightColorScheme(
            primary = InsomniacRed, onPrimary = Color.White,
            secondary = InsomniacOrange, onSecondary = Color.White, background = InsomniacBackgroundLight,
            surface = InsomniacSurfaceLight, surfaceVariant = Color(0xFFF0E8EA),
            onSurface = Color(0xFF241D20), onSurfaceVariant = Color(0xFF6D6267)
        )
    }
    MaterialTheme(colorScheme = colorScheme, content = content)
}

sealed interface UiElement {
    data class Text(
        val text: String,
        val size: Float = 16f,
        val color: Int? = null,
        val warning: Boolean = false,
        val success: Boolean = false
    ) : UiElement
    data class Info(val label: String, val value: String) : UiElement
    data class Action(val label: String, val onClick: () -> Unit, val primary: Boolean = false) : UiElement
    data class Choice(
        val label: String,
        val options: List<String>,
        val selected: Int,
        val onSelected: (Int) -> Unit
    ) : UiElement
    data class SliderSetting(
        val label: String,
        val value: Int,
        val minimum: Int,
        val maximum: Int,
        val suffix: String,
        val onChange: (Int) -> Unit
    ) : UiElement
    data class Tabs(val selected: String, val onSelect: (String) -> Unit) : UiElement
    data class HistoryEntry(val title: String, val subtitle: String, val details: String, val onClick: () -> Unit) : UiElement
    data class CpuResults(val lanes: List<UiScoreLane>, val scoreBuilder: Boolean, val developerOverride: Boolean, val notice: String?) : UiElement
    data class ScoreBuilder(val data: UiScoreBuilder) : UiElement
    data class Progress(val label: String, val detail: String, val fraction: Float, val onCancel: (() -> Unit)?) : UiElement
    data class ConfirmDialog(
        val title: String,
        val message: String,
        val dismissLabel: String,
        val confirmLabel: String,
        val onDismiss: () -> Unit,
        val onConfirm: () -> Unit
    ) : UiElement
    data class ResultsWithLeaderboard(
        val results: CpuResults,
        val single: UiLeaderboard,
        val multi: UiLeaderboard,
        val initialTab: Int,
        val onTabChanged: (Int) -> Unit
    ) : UiElement
    data class Compare(val data: UiCompare) : UiElement
    data object Divider : UiElement
}

data class UiLeaderboardEntry(
    val name: String,
    val subtitle: String,
    val score: Double,
    val scoreText: String,
    val sections: List<Pair<String, String>>,
    val isOwn: Boolean,
    val onCompare: (() -> Unit)?
)

data class UiLeaderboard(
    val isMulti: Boolean,
    val entries: List<UiLeaderboardEntry>,
    val notice: String?
)

data class UiCompareRow(
    val label: String,
    val own: Double?,
    val ownText: String,
    val target: Double?,
    val targetText: String,
    val percentText: String,
    val advantage: Boolean?,
    val headline: Boolean = false
)

data class UiCompare(
    val ownName: String,
    val ownSubtitle: String,
    val targetName: String,
    val targetSubtitle: String,
    val modeLabel: String,
    val isMulti: Boolean,
    val rows: List<UiCompareRow>,
    val footnote: String
)

data class UiScoreLane(
    val label: String,
    val isMulti: Boolean,
    val score: String,
    val categories: List<UiScoreCategory>,
    val subtitle: String = ""
)

data class UiScoreCategory(
    val name: String,
    val score: String,
    val workloads: List<UiWorkloadResult>
)

data class UiWorkloadResult(
    val name: String,
    val score: String,
    val throughput: String,
    val valid: Boolean
)

data class UiScoreBuilderEntry(
    val id: Int,
    val name: String,
    val singleScore: String?,
    val singleThroughput: String?,
    val multiScore: String?,
    val multiThroughput: String?,
    val onRunSingle: () -> Unit,
    val onRunMulti: () -> Unit,
    val singleRunning: Boolean = false,
    val multiRunning: Boolean = false
)

data class UiScoreBuilder(
    val cpuOptions: List<String>,
    val selectedCpu: Int,
    val onCpuSelected: (Int) -> Unit,
    val delaySeconds: Int,
    val onDelayChanged: (Int) -> Unit,
    val entries: List<UiScoreBuilderEntry>,
    val completedCount: Int,
    val totalCount: Int,
    val busy: Boolean,
    // The queue that is running: what it does now, how far along, and how to stop it.
    val status: String? = null,
    val statusProgress: Float = 0f,
    val onCancel: () -> Unit = {},
    val onRunAllSingle: () -> Unit = {},
    val onRunAllMulti: () -> Unit = {},
    val onRunAll: () -> Unit = {}
)

@Composable
fun InsomniacScreen(
    title: String,
    showSettings: Boolean,
    onSettings: () -> Unit,
    elements: List<UiElement>
) {
    Surface(modifier = Modifier.fillMaxSize(), color = MaterialTheme.colorScheme.background) {
        Column(
            modifier = Modifier.fillMaxSize().safeDrawingPadding(),
            horizontalAlignment = Alignment.CenterHorizontally
        ) {
            Row(
                modifier = Modifier.widthIn(max = 720.dp).fillMaxWidth().padding(horizontal = 20.dp, vertical = 14.dp),
                verticalAlignment = Alignment.CenterVertically
            ) {
                Column(modifier = Modifier.weight(1f)) {
                    Text(title, style = MaterialTheme.typography.headlineSmall, fontWeight = FontWeight.Bold)
                    Text("INSOMNIAC", style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.primary, fontWeight = FontWeight.Bold, letterSpacing = 2.sp)
                }
                if (showSettings) {
                    TextButton(onClick = onSettings) {
                        Icon(
                        painter = painterResource(R.drawable.ic_settings_24),
                        contentDescription = "Settings",
                        tint = MaterialTheme.colorScheme.primary,
                        modifier = Modifier.size(24.dp)
                    )
                    }
                }
            }
            Box(modifier = Modifier.fillMaxWidth().weight(1f), contentAlignment = Alignment.TopCenter) {
                Column(
                    modifier = Modifier.widthIn(max = 720.dp).fillMaxSize().verticalScroll(rememberScrollState()).padding(horizontal = 18.dp, vertical = 8.dp),
                    verticalArrangement = Arrangement.spacedBy(12.dp)
                ) {
                    elements.forEach { element -> UiElementView(element) }
                    Spacer(Modifier.height(20.dp))
                }
            }
        }
    }
}

@Composable
private fun UiElementView(element: UiElement) {
    when (element) {
        is UiElement.Text -> {
            val color = element.color?.let { Color(it) } ?: when {
                element.warning -> MaterialTheme.colorScheme.error
                element.success -> MaterialTheme.colorScheme.primary
                element.size <= 13f -> MaterialTheme.colorScheme.onSurfaceVariant
                else -> MaterialTheme.colorScheme.onSurface
            }
            Text(
                element.text,
                color = color,
                fontSize = when {
                    element.size >= 20f -> 22.sp
                    element.size >= 17f -> 18.sp
                    element.size <= 11f -> 12.sp
                    element.size <= 13f -> 13.sp
                    else -> 15.sp
                },
                fontWeight = if (element.size >= 18f) FontWeight.SemiBold else FontWeight.Normal,
                lineHeight = 21.sp
            )
        }
        is UiElement.Info -> Row(
            modifier = Modifier.fillMaxWidth().padding(vertical = 3.dp),
            horizontalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            Text(element.label, modifier = Modifier.weight(0.9f), color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodyMedium)
            Text(element.value, modifier = Modifier.weight(1.1f), color = MaterialTheme.colorScheme.onSurface, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium)
        }
        is UiElement.Action -> {
            if (element.primary) {
                Button(onClick = element.onClick, modifier = Modifier.fillMaxWidth().height(54.dp), shape = RoundedCornerShape(18.dp)) {
                    Text(element.label, fontWeight = FontWeight.SemiBold)
                }
            } else {
                OutlinedButton(onClick = element.onClick, modifier = Modifier.fillMaxWidth().height(50.dp), shape = RoundedCornerShape(16.dp)) {
                    Text(element.label, fontWeight = FontWeight.Medium)
                }
            }
        }
        is UiElement.Choice -> ChoiceControl(element)
        is UiElement.SliderSetting -> SliderControl(element)
        is UiElement.Tabs -> Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            listOf("CPU" to "CPU", "GPU" to "GPU", "MEMORY" to "Memory").forEach { (tab, label) ->
                val selected = element.selected == tab
                if (selected) Button(onClick = { element.onSelect(tab) }, modifier = Modifier.weight(1f), shape = RoundedCornerShape(14.dp)) { Text(label) }
                else OutlinedButton(onClick = { element.onSelect(tab) }, modifier = Modifier.weight(1f), shape = RoundedCornerShape(14.dp)) { Text(label) }
            }
        }
        is UiElement.HistoryEntry -> Card(
            onClick = element.onClick,
            modifier = Modifier.fillMaxWidth(),
            shape = RoundedCornerShape(18.dp),
            colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surface)
        ) {
            Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text(element.title, style = MaterialTheme.typography.titleMedium, fontWeight = FontWeight.SemiBold)
                Text(element.subtitle, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
                Text(element.details, style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            }
        }
        is UiElement.CpuResults -> CpuResultsView(element)
        is UiElement.ResultsWithLeaderboard -> ResultsWithLeaderboardView(element)
        is UiElement.Compare -> CompareView(element.data)
        is UiElement.ScoreBuilder -> ScoreBuilderView(element.data)
        is UiElement.Progress -> ProgressView(element)
        is UiElement.ConfirmDialog -> AlertDialog(
            onDismissRequest = element.onDismiss,
            title = { Text(element.title) },
            text = { Text(element.message) },
            dismissButton = { TextButton(onClick = element.onDismiss) { Text(element.dismissLabel) } },
            confirmButton = { TextButton(onClick = element.onConfirm) { Text(element.confirmLabel) } }
        )
        UiElement.Divider -> Spacer(Modifier.fillMaxWidth().height(1.dp).background(MaterialTheme.colorScheme.outlineVariant))
    }
}

@Composable
private fun ChoiceControl(item: UiElement.Choice) {
    var expanded by remember(item.label) { mutableStateOf(false) }
    var selectedIndex by remember(item.label, item.options, item.selected) { mutableIntStateOf(item.selected) }
    val selected = item.options.getOrNull(selectedIndex) ?: item.options.firstOrNull().orEmpty()
    Column(verticalArrangement = Arrangement.spacedBy(5.dp)) {
        Text(item.label, style = MaterialTheme.typography.labelLarge, color = MaterialTheme.colorScheme.onSurfaceVariant)
        Box {
            OutlinedButton(onClick = { expanded = true }, modifier = Modifier.fillMaxWidth(), shape = RoundedCornerShape(14.dp)) {
                Text(selected, modifier = Modifier.weight(1f), maxLines = 1, overflow = TextOverflow.Ellipsis)
                Icon(painterResource(R.drawable.ic_expand_more_24), contentDescription = null, modifier = Modifier.size(20.dp))
            }
            DropdownMenu(expanded = expanded, onDismissRequest = { expanded = false }) {
                item.options.forEachIndexed { index, option ->
                    DropdownMenuItem(text = { Text(option) }, onClick = {
                        expanded = false
                        selectedIndex = index
                        item.onSelected(index)
                    })
                }
            }
        }
    }
}

@Composable
private fun SliderControl(item: UiElement.SliderSetting) {
    var currentValue by remember(item.label, item.minimum, item.maximum, item.value) { mutableIntStateOf(item.value) }
    Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(item.label, modifier = Modifier.weight(1f), style = MaterialTheme.typography.titleSmall)
            Text("${currentValue}${item.suffix}", color = MaterialTheme.colorScheme.primary, fontWeight = FontWeight.Bold)
        }
        Slider(
            value = currentValue.toFloat().coerceIn(item.minimum.toFloat(), item.maximum.toFloat()),
            onValueChange = {
                currentValue = it.toInt().coerceIn(item.minimum, item.maximum)
                item.onChange(currentValue)
            },
            valueRange = item.minimum.toFloat()..item.maximum.toFloat(),
            steps = (item.maximum - item.minimum - 1).coerceAtLeast(0)
        )
        Row(horizontalArrangement = Arrangement.SpaceBetween, modifier = Modifier.fillMaxWidth()) {
            Text("${item.minimum}${item.suffix}", style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
            Text("${item.maximum}${item.suffix}", style = MaterialTheme.typography.labelSmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
        }
    }
}

@Composable
private fun ProgressView(item: UiElement.Progress) {
    Card(modifier = Modifier.fillMaxWidth(), shape = RoundedCornerShape(22.dp)) {
        Column(Modifier.padding(20.dp), verticalArrangement = Arrangement.spacedBy(12.dp)) {
            Text(item.label, style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.SemiBold)
            Text(item.detail, style = MaterialTheme.typography.bodyMedium, color = MaterialTheme.colorScheme.onSurfaceVariant)
            LinearProgressIndicator(progress = { item.fraction.coerceIn(0f, 1f) }, modifier = Modifier.fillMaxWidth().height(8.dp))
            Text("${(item.fraction.coerceIn(0f, 1f) * 100).toInt()}%", style = MaterialTheme.typography.labelLarge, color = MaterialTheme.colorScheme.primary)
            item.onCancel?.let { OutlinedButton(onClick = it, modifier = Modifier.fillMaxWidth()) { Text("Cancel") } }
        }
    }
}

@Composable
private fun CpuResultsView(item: UiElement.CpuResults) {
    if (item.scoreBuilder) {
        Card(shape = RoundedCornerShape(18.dp), colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.secondaryContainer)) {
            Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                    Box(
                        modifier = Modifier.size(34.dp).clip(CircleShape).background(MaterialTheme.colorScheme.primary),
                        contentAlignment = Alignment.Center
                    ) {
                        Text("I", color = MaterialTheme.colorScheme.onPrimary, fontWeight = FontWeight.Black, style = MaterialTheme.typography.titleLarge)
                    }
                    Column(verticalArrangement = Arrangement.spacedBy(1.dp)) {
                        Text("INSOMNIAC", color = MaterialTheme.colorScheme.onSecondaryContainer, fontWeight = FontWeight.Black, letterSpacing = 1.5.sp)
                        Text("Score Builder", style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Bold, color = MaterialTheme.colorScheme.onSecondaryContainer)
                    }
                }
                Text("This test has been optimized by the user for peak performance. It should not be compared to the results of the regular benchmark.", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSecondaryContainer)
            }
        }
    } else if (item.developerOverride) {
        Text("Developer single-core override", color = MaterialTheme.colorScheme.tertiary, style = MaterialTheme.typography.labelLarge, fontWeight = FontWeight.SemiBold)
    }
    item.notice?.let {
        Text(it, color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodySmall)
    }
    item.lanes.sortedBy { if (it.isMulti) 1 else 0 }.forEach { lane -> ScoreLaneCard(lane) }
}

@Composable
private fun ScoreLaneCard(lane: UiScoreLane) {
    var expanded by remember(lane.label) { mutableStateOf(false) }
    val laneColor = if (lane.isMulti) InsomniacRed else InsomniacOrange
    Card(
        onClick = { expanded = !expanded },
        modifier = Modifier.fillMaxWidth().animateContentSize(),
        shape = RoundedCornerShape(22.dp),
        colors = CardDefaults.cardColors(containerColor = laneColor)
    ) {
        Column(Modifier.padding(18.dp), verticalArrangement = Arrangement.spacedBy(7.dp)) {
            Text(lane.score, color = Color.White, style = MaterialTheme.typography.displaySmall, fontWeight = FontWeight.Black)
            Text(lane.label, color = Color.White, style = MaterialTheme.typography.titleSmall, fontWeight = FontWeight.SemiBold)
            if (lane.subtitle.isNotBlank()) Text(lane.subtitle, color = Color.White.copy(alpha = 0.85f), style = MaterialTheme.typography.labelSmall)
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(if (expanded) "Hide breakdown" else "View breakdown", color = Color.White.copy(alpha = 0.9f), style = MaterialTheme.typography.labelMedium)
                Icon(
                    painterResource(if (expanded) R.drawable.ic_expand_less_24 else R.drawable.ic_expand_more_24),
                    contentDescription = null, tint = Color.White.copy(alpha = 0.9f), modifier = Modifier.size(18.dp)
                )
            }
            AnimatedVisibility(expanded) {
                Column(verticalArrangement = Arrangement.spacedBy(9.dp)) {
                    lane.categories.forEach { category -> ScoreCategoryCard(category) }
                }
            }
        }
    }
}

@Composable
private fun ScoreCategoryCard(category: UiScoreCategory) {
    var expanded by remember(category.name) { mutableStateOf(false) }
    Card(
        onClick = { expanded = !expanded },
        modifier = Modifier.fillMaxWidth().animateContentSize(),
        shape = RoundedCornerShape(16.dp),
        colors = CardDefaults.cardColors(containerColor = MaterialTheme.colorScheme.surfaceContainerHigh)
    ) {
        Column(Modifier.padding(13.dp), verticalArrangement = Arrangement.spacedBy(7.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Text(category.name, modifier = Modifier.weight(1f), color = MaterialTheme.colorScheme.onSurface, fontWeight = FontWeight.SemiBold)
                Text(category.score, color = MaterialTheme.colorScheme.onSurface, fontWeight = FontWeight.Bold)
                Spacer(Modifier.width(6.dp))
                Text(if (expanded) "−" else "+", color = MaterialTheme.colorScheme.onSurfaceVariant, fontWeight = FontWeight.Bold)
            }
            AnimatedVisibility(expanded) {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    category.workloads.forEach { workload ->
                        Column(Modifier.fillMaxWidth().background(MaterialTheme.colorScheme.surfaceVariant, RoundedCornerShape(12.dp)).padding(11.dp), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                            Row(verticalAlignment = Alignment.CenterVertically) {
                                Text(workload.name, modifier = Modifier.weight(1f), color = MaterialTheme.colorScheme.onSurface, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.Medium)
                                Text(workload.score, color = if (workload.valid) MaterialTheme.colorScheme.primary else MaterialTheme.colorScheme.error, style = MaterialTheme.typography.labelLarge, fontWeight = FontWeight.Bold)
                            }
                            Text(workload.throughput, color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodySmall)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun ScoreBuilderView(data: UiScoreBuilder) {
    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Card(shape = RoundedCornerShape(20.dp)) {
            Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Text("Build an optimized result", style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Bold)
                Text("Run workloads one by one or a whole column at once. Re-running a workload keeps its best valid throughput.", style = MaterialTheme.typography.bodySmall, color = MaterialTheme.colorScheme.onSurfaceVariant)
                Text("${data.completedCount} / ${data.totalCount} workload-mode results collected", style = MaterialTheme.typography.labelLarge, color = MaterialTheme.colorScheme.primary)
                LinearProgressIndicator(
                    progress = { if (data.totalCount == 0) 0f else data.completedCount.toFloat() / data.totalCount },
                    modifier = Modifier.fillMaxWidth().height(7.dp)
                )
            }
        }
        Card(shape = RoundedCornerShape(18.dp)) {
            Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                ChoiceControl(UiElement.Choice("Single-core CPU", data.cpuOptions, data.selectedCpu, data.onCpuSelected))
                SliderControl(UiElement.SliderSetting("Rest between runs", data.delaySeconds, 0, 600, " s", data.onDelayChanged))
                if (data.status != null) {
                    // Same height as the button below, so nothing moves when a run starts or ends.
                    Row(Modifier.fillMaxWidth().heightIn(min = 48.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(5.dp)) {
                            Text(data.status, style = MaterialTheme.typography.bodySmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            LinearProgressIndicator(progress = { data.statusProgress }, modifier = Modifier.fillMaxWidth().height(5.dp))
                        }
                        OutlinedButton(onClick = data.onCancel, shape = RoundedCornerShape(12.dp)) { Text("Stop", fontSize = 12.sp) }
                    }
                } else {
                    Button(onClick = data.onRunAll, enabled = !data.busy, modifier = Modifier.fillMaxWidth().heightIn(min = 48.dp), shape = RoundedCornerShape(12.dp)) {
                        Text("Run all ${data.totalCount}: single core, then multi core")
                    }
                }
            }
        }
        ScoreBuilderHeader("SINGLE CORE", MaterialTheme.colorScheme.secondary, "Run all single", data.busy, data.onRunAllSingle)
        data.entries.forEach { entry ->
            ScoreBuilderRow(entry.name, entry.singleScore, entry.singleThroughput, "Run single", data.busy, entry.singleRunning, entry.onRunSingle)
        }
        ScoreBuilderHeader("MULTI CORE", MaterialTheme.colorScheme.primary, "Run all multi", data.busy, data.onRunAllMulti)
        data.entries.forEach { entry ->
            ScoreBuilderRow(entry.name, entry.multiScore, entry.multiThroughput, "Run multi", data.busy, entry.multiRunning, entry.onRunMulti)
        }
    }
}

@Composable
private fun ScoreBuilderHeader(title: String, color: Color, action: String, busy: Boolean, onRun: () -> Unit) {
    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
        Text(title, Modifier.weight(1f), color = color, style = MaterialTheme.typography.labelLarge, fontWeight = FontWeight.Bold, letterSpacing = 1.sp)
        OutlinedButton(onClick = onRun, enabled = !busy, shape = RoundedCornerShape(12.dp)) { Text(action, fontSize = 12.sp) }
    }
}

@Composable
private fun ScoreBuilderRow(name: String, score: String?, throughput: String?, action: String, busy: Boolean, running: Boolean, onRun: () -> Unit) {
    Card(shape = RoundedCornerShape(16.dp)) {
        Row(Modifier.fillMaxWidth().padding(13.dp), verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(10.dp)) {
            Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(3.dp)) {
                Text(name, style = MaterialTheme.typography.bodyMedium, fontWeight = FontWeight.SemiBold)
                Text(
                    when {
                        score == null -> "Not run yet"
                        throughput != null -> "$score pts · $throughput"
                        else -> "$score pts"
                    },
                    style = MaterialTheme.typography.bodySmall,
                    color = MaterialTheme.colorScheme.onSurfaceVariant
                )
            }
            Button(onClick = onRun, enabled = !busy, shape = RoundedCornerShape(12.dp), contentPadding = ButtonDefaults.ContentPadding) {
                Text(if (running) "Running…" else action, fontSize = 12.sp)
            }
        }
    }
}

private val ResultTabs = listOf("Results", "Single Core", "Multi Core")

@Composable
private fun ResultsWithLeaderboardView(item: UiElement.ResultsWithLeaderboard) {
    var tab by remember(item.results, item.initialTab) { mutableIntStateOf(item.initialTab.coerceIn(0, ResultTabs.lastIndex)) }
    Column(verticalArrangement = Arrangement.spacedBy(12.dp)) {
        Row(modifier = Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
            ResultTabs.forEachIndexed { index, label ->
                val onClick = {
                    tab = index
                    item.onTabChanged(index)
                }
                if (tab == index) {
                    Button(onClick = onClick, modifier = Modifier.weight(1f), shape = RoundedCornerShape(14.dp)) {
                        Text(label, maxLines = 1, overflow = TextOverflow.Ellipsis, fontSize = 13.sp)
                    }
                } else {
                    OutlinedButton(onClick = onClick, modifier = Modifier.weight(1f), shape = RoundedCornerShape(14.dp)) {
                        Text(label, maxLines = 1, overflow = TextOverflow.Ellipsis, fontSize = 13.sp)
                    }
                }
            }
        }
        when (tab) {
            1 -> LeaderboardView(item.single)
            2 -> LeaderboardView(item.multi)
            else -> CpuResultsView(item.results)
        }
    }
}

@Composable
private fun LeaderboardView(board: UiLeaderboard) {
    Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
        board.notice?.let {
            Text(it, color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodySmall)
        }
        val maxScore = board.entries.maxOfOrNull { it.score }?.takeIf { it > 0.0 } ?: 1.0
        board.entries.forEach { entry -> LeaderboardBar(entry, board.isMulti, maxScore) }
    }
}

@Composable
private fun LeaderboardBar(entry: UiLeaderboardEntry, isMulti: Boolean, maxScore: Double) {
    var expanded by remember(entry.name, entry.isOwn, isMulti) { mutableStateOf(false) }
    val accent = if (isMulti) InsomniacRed else InsomniacOrange
    val container = if (entry.isOwn) accent else MaterialTheme.colorScheme.surface
    val onContainer = if (entry.isOwn) Color.White else MaterialTheme.colorScheme.onSurface
    val muted = if (entry.isOwn) Color.White.copy(alpha = 0.85f) else MaterialTheme.colorScheme.onSurfaceVariant
    val track = if (entry.isOwn) Color.White.copy(alpha = 0.25f) else MaterialTheme.colorScheme.surfaceVariant
    val fill = if (entry.isOwn) Color.White else accent.copy(alpha = 0.75f)
    val fraction = (entry.score / maxScore).toFloat().coerceIn(0.02f, 1f)
    Card(
        onClick = { expanded = !expanded },
        modifier = Modifier.fillMaxWidth().animateContentSize(),
        shape = RoundedCornerShape(16.dp),
        colors = CardDefaults.cardColors(containerColor = container)
    ) {
        Column(Modifier.padding(horizontal = 14.dp, vertical = 11.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            Row(verticalAlignment = Alignment.CenterVertically) {
                Column(Modifier.weight(1f)) {
                    Text(entry.name, color = onContainer, fontWeight = if (entry.isOwn) FontWeight.Bold else FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    if (entry.subtitle.isNotBlank()) {
                        Text(entry.subtitle, color = muted, style = MaterialTheme.typography.labelSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                }
                Spacer(Modifier.width(10.dp))
                Text(entry.scoreText, color = onContainer, fontWeight = FontWeight.Black, style = MaterialTheme.typography.titleMedium)
            }
            Box(Modifier.fillMaxWidth().height(10.dp).clip(RoundedCornerShape(5.dp)).background(track)) {
                Box(Modifier.fillMaxWidth(fraction).fillMaxHeight().clip(RoundedCornerShape(5.dp)).background(fill))
            }
            AnimatedVisibility(expanded) {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp), modifier = Modifier.padding(top = 4.dp)) {
                    Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                        entry.sections.forEach { (label, value) ->
                            Column(
                                Modifier.weight(1f)
                                    .background(if (entry.isOwn) Color.White.copy(alpha = 0.16f) else MaterialTheme.colorScheme.surfaceContainerHigh, RoundedCornerShape(10.dp))
                                    .padding(horizontal = 6.dp, vertical = 7.dp),
                                horizontalAlignment = Alignment.CenterHorizontally
                            ) {
                                Text(value, color = onContainer, fontWeight = FontWeight.Bold, style = MaterialTheme.typography.labelLarge, maxLines = 1)
                                Text(label, color = muted, style = MaterialTheme.typography.labelSmall, maxLines = 1, overflow = TextOverflow.Ellipsis)
                            }
                        }
                    }
                    entry.onCompare?.let { onCompare ->
                        OutlinedButton(onClick = onCompare, shape = RoundedCornerShape(12.dp), modifier = Modifier.align(Alignment.End)) {
                            Text("Compare", fontWeight = FontWeight.SemiBold)
                        }
                    }
                }
            }
        }
    }
}

@Composable
private fun CompareView(data: UiCompare) {
    val accent = if (data.isMulti) InsomniacRed else InsomniacOrange
    val dark = isSystemInDarkTheme()
    val better = if (dark) Color(0xFF7BD88F) else Color(0xFF1E7A34)
    val worse = if (dark) Color(0xFFFF8A80) else Color(0xFFC62828)
    Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
        Card(shape = RoundedCornerShape(22.dp), colors = CardDefaults.cardColors(containerColor = accent)) {
            Column(Modifier.fillMaxWidth().padding(18.dp), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                Text(data.modeLabel.uppercase(), color = Color.White.copy(alpha = 0.85f), style = MaterialTheme.typography.labelMedium, fontWeight = FontWeight.Bold, letterSpacing = 1.5.sp)
                Text(data.ownName, color = Color.White, style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Bold)
                if (data.ownSubtitle.isNotBlank()) Text(data.ownSubtitle, color = Color.White.copy(alpha = 0.85f), style = MaterialTheme.typography.labelSmall)
                Text("vs", color = Color.White.copy(alpha = 0.85f), style = MaterialTheme.typography.labelLarge)
                Text(data.targetName, color = Color.White, style = MaterialTheme.typography.titleLarge, fontWeight = FontWeight.Bold)
                if (data.targetSubtitle.isNotBlank()) Text(data.targetSubtitle, color = Color.White.copy(alpha = 0.85f), style = MaterialTheme.typography.labelSmall)
            }
        }
        data.rows.forEach { row ->
            val maxValue = maxOf(row.own ?: 0.0, row.target ?: 0.0).takeIf { it > 0.0 } ?: 1.0
            Card(
                modifier = Modifier.fillMaxWidth(),
                shape = RoundedCornerShape(16.dp),
                colors = CardDefaults.cardColors(containerColor = if (row.headline) MaterialTheme.colorScheme.surfaceContainerHigh else MaterialTheme.colorScheme.surface)
            ) {
                Column(Modifier.padding(14.dp), verticalArrangement = Arrangement.spacedBy(7.dp)) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        Text(row.label, modifier = Modifier.weight(1f), fontWeight = if (row.headline) FontWeight.Bold else FontWeight.SemiBold, style = if (row.headline) MaterialTheme.typography.titleMedium else MaterialTheme.typography.bodyLarge)
                        val chipColor = when (row.advantage) {
                            true -> better
                            false -> worse
                            null -> MaterialTheme.colorScheme.onSurfaceVariant
                        }
                        Text(
                            row.percentText,
                            color = chipColor,
                            fontWeight = FontWeight.Black,
                            modifier = Modifier.background(chipColor.copy(alpha = 0.12f), RoundedCornerShape(10.dp)).padding(horizontal = 9.dp, vertical = 3.dp)
                        )
                    }
                    CompareBar(data.ownName, row.ownText, row.own, maxValue, accent)
                    CompareBar(data.targetName, row.targetText, row.target, maxValue, MaterialTheme.colorScheme.outline)
                }
            }
        }
        Text(data.footnote, color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.bodySmall)
    }
}

@Composable
private fun CompareBar(name: String, valueText: String, value: Double?, maxValue: Double, color: Color) {
    Column(verticalArrangement = Arrangement.spacedBy(3.dp)) {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text(name, modifier = Modifier.weight(1f), color = MaterialTheme.colorScheme.onSurfaceVariant, style = MaterialTheme.typography.labelMedium, maxLines = 1, overflow = TextOverflow.Ellipsis)
            Text(valueText, fontWeight = FontWeight.Bold, style = MaterialTheme.typography.labelLarge)
        }
        Box(Modifier.fillMaxWidth().height(8.dp).clip(RoundedCornerShape(4.dp)).background(MaterialTheme.colorScheme.surfaceVariant)) {
            if (value != null && value > 0.0) {
                Box(Modifier.fillMaxWidth((value / maxValue).toFloat().coerceIn(0.02f, 1f)).fillMaxHeight().clip(RoundedCornerShape(4.dp)).background(color))
            }
        }
    }
}
