package com.idk.companion.protocol

import java.util.Locale

/**
 * Which of the phone's notifications a reply from the watch is for. The watch got the message through the maker's app,
 * which cuts it and changes its emoji and spaces, so its words are compared by their letters and digits only.
 */
object NoteMatch {
    private const val ENOUGH = 24

    fun letters(s: String): String = buildString(s.length) {
        for (c in s) if (c.isLetterOrDigit()) append(c)
    }.lowercase(Locale.ROOT)

    /** 2: the same message; 1: the same chat, another message of it; 0: neither. */
    fun score(watchTitle: String, watchText: String, title: String, text: String): Int {
        val chat = letters(title)
        val watchChat = letters(watchTitle)
        val all = watchChat + letters(watchText)
        if (chat.isEmpty() || all.isEmpty()) return 0
        // (the title was cut by the watch, or it stands inside its words: "WhatsApp" over "Omar: hello")
        val sameChat = all.contains(chat) || (watchChat.length >= 3 && chat.startsWith(watchChat))
        if (!sameChat) return 0
        val words = letters(text)
        val watchWords = letters(watchText)
        val sameWords = words.isNotEmpty() && watchWords.isNotEmpty() &&
            (watchWords.contains(words.take(ENOUGH)) || words.contains(watchWords.take(ENOUGH)))
        return if (sameWords) 2 else 1
    }
}
