package com.idk.companion.protocol

/**
 * The watch's faces as it told them (R1B, sys/face.c): each with its style, its colour and its slots, and what a slot can
 * show. The messages may come in any order; a list begun again takes the place of the old one once it is whole.
 */
class Faces {
    data class Slot(val label: String, val types: Int, val shows: String)
    data class Face(
        val code: String, val name: String, val worn: Boolean, val app: Boolean, val hidden: Boolean,
        val style: Int, val styles: List<String>, val color: Int, val colors: List<Int>, val slots: List<Slot>
    )
    /** What a slot can show: "sys.battery", "Battery". */
    data class Provider(val id: String, val name: String, val types: Int)
    data class State(val faces: List<Face> = emptyList(), val providers: List<Provider> = emptyList())

    private val faces = HashMap<Int, Face>()
    private val slots = HashMap<Pair<Int, Int>, Slot>()
    private val slotCount = HashMap<Int, Int>()
    private val providers = HashMap<Int, Provider>()
    private var total = -1

    /** One of its messages; the whole state when this one completes it, else null. */
    fun add(m: ByteArray): State? {
        if (m.size < 8 || m[0] != 'R'.code.toByte() || m[1] != '1'.code.toByte() || m[2] != 'B'.code.toByte()) return null
        fun u(i: Int) = m[i].toInt() and 0xFF
        when (u(3)) {
            0x10 -> {
                if (m.size < 12) return null
                val i = u(4)
                if (i == 0) { faces.clear(); slots.clear(); slotCount.clear(); providers.clear() }
                total = u(5)
                val np = u(10)
                val at = 12 + 3 * np
                if (m.size < at) return null
                val said = String(m, at, m.size - at, Charsets.UTF_8).split('|')
                if (said.size < 3) return null
                slotCount[i] = u(11)
                faces[i] = Face(
                    code = said[0], name = said[1], worn = u(6) and 1 != 0, app = u(6) and 2 != 0, hidden = u(6) and 4 != 0,
                    style = u(7), styles = said[2].split(',').filter { it.isNotEmpty() }.take(u(8)), color = u(9),
                    colors = List(np) { 0xFF000000.toInt() or (u(12 + 3 * it) shl 16) or (u(13 + 3 * it) shl 8) or u(14 + 3 * it) },
                    slots = emptyList()
                )
            }
            0x11 -> {
                val said = String(m, 7, m.size - 7, Charsets.UTF_8).split('|')
                slots[u(4) to u(5)] = Slot(said[0], u(6), said.getOrElse(1) { "" })
            }
            0x12 -> {
                val said = String(m, 7, m.size - 7, Charsets.UTF_8).split('|')
                providers[u(4)] = Provider(said[0], said.getOrElse(1) { said[0] }, u(6))
                if (u(4) == u(5) - 1 && providers.size == u(5) && faces.size == total) return whole()
            }
        }
        return null
    }

    private fun whole() = State(
        (0 until total).mapNotNull { i -> faces[i]?.let { f -> f.copy(slots = (0 until (slotCount[i] ?: 0)).mapNotNull { slots[i to it] }) } },
        providers.toSortedMap().values.toList()
    )

    companion object {
        private fun message(cmd: Int, i: Int, said: String) =
            byteArrayOf('R'.code.toByte(), '1'.code.toByte(), 'B'.code.toByte(), cmd.toByte(), i.toByte()) + said.toByteArray(Charsets.UTF_8)

        fun ask(): ByteArray = message(1, 0, "").copyOf(4)
        fun wear(code: String) = message(2, 0, code)
        fun style(code: String, i: Int) = message(3, i, code)
        fun color(code: String, i: Int) = message(4, i, code)
        fun hide(code: String, off: Boolean) = message(5, if (off) 1 else 0, code)

        /** provider "": the slot shows nothing. */
        fun slot(code: String, i: Int, provider: String) = message(6, i, "$code|$provider")
    }
}
