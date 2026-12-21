package dev.nightshot.throughputbench

import android.content.Context
import org.json.JSONObject

/**
 * 0.9.7 local leaderboard. The reference devices live in
 * assets/leaderboard.json (bundled, no network). Each entry carries the
 * overall Single-Core and Multi-Core scores plus the four on-screen category
 * scores, all on the scoring scale named by "scoreVersion". Only results on
 * that same scale are placed next to them.
 */
object Leaderboard {
    /** Category order and labels, identical to the results screen. */
    val SECTIONS: List<Pair<String, String>> = listOf(
        "integer" to "Integer",
        "fp" to "Floating Point",
        "crypto" to "Crypto",
        "media" to "Video / Media"
    )

    data class Scores(val overall: Double, val sections: List<Double?>)

    data class Device(val name: String, val soc: String, val single: Scores?, val multi: Scores?)

    data class Board(val scoreVersion: String, val devices: List<Device>)

    @Volatile private var cached: Board? = null

    fun load(context: Context): Board {
        cached?.let { return it }
        val board = try {
            val text = context.assets.open("leaderboard.json").bufferedReader().use { it.readText() }
            parse(JSONObject(text))
        } catch (_: Exception) {
            Board(Baseline.VERSION, emptyList())
        }
        cached = board
        return board
    }

    private fun parse(root: JSONObject): Board {
        val array = root.optJSONArray("devices")
        val devices = mutableListOf<Device>()
        if (array != null) {
            for (i in 0 until array.length()) {
                val item = array.optJSONObject(i) ?: continue
                val name = item.optString("name").trim()
                if (name.isEmpty()) continue
                val single = parseScores(item.optJSONObject("single"))
                val multi = parseScores(item.optJSONObject("multi"))
                if (single == null && multi == null) continue
                devices += Device(name, item.optString("soc").trim(), single, multi)
            }
        }
        return Board(root.optString("scoreVersion", Baseline.VERSION), devices)
    }

    private fun parseScores(obj: JSONObject?): Scores? {
        if (obj == null) return null
        val overall = obj.optDouble("overall", Double.NaN)
        if (!overall.isFinite() || overall <= 0.0) return null
        val sections = SECTIONS.map { (key, _) ->
            obj.optDouble(key, Double.NaN).takeIf { it.isFinite() && it > 0.0 }
        }
        return Scores(overall, sections)
    }
}
