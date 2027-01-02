# Language packs and slots: a design (2027-01-02). Nothing of this is built yet.

## Language packs

What there is: about 1,300 different English texts in the system and its apps (22 KB), written in the C code. Arabic letters already
join and run from the right (core/arabic.c), in their own font in the image.

- **A pack is a file**: a header (language code, name, version), a sorted table of 32-bit hashes of the English text, and the
  translations as UTF-8. Arabic, all texts: about 1,300 x 8 + 45 KB, so 55 KB or so on flash and in RAM, only while that language
  is on. English needs nothing.
- **Where it is looked up**: one place, where text is measured and laid out (core/text.c: `fig_text_layer`, `fig_text_width`,
  `fig_text_draw`), by the hash. No app is rewritten, and a text with no translation stays English.
- **Texts with numbers in them** ("%d steps to go this hour") are made before they get there: these (about 150) go through a
  `fig_tr("...")` at their `snprintf`. Done app by app.
- **Installing**: as an app is (the store, the phone app, `app install`), kept in the apps' store under its own name. Settings >
  Language picks one; off is English.
- **Limits**: layouts stay left to right (icons on the left) in the first version. A font for a script the image doesn't have
  (Japanese, Hindi ...) needs 100 KB and more, so those come later, if at all. `figos check` must run once with a pack on: longer
  words are cut.

Order: 1. the file and the lookup, with Arabic for Settings and quick settings; 2. the texts with numbers; 3. the store and the phone app.

## Slots

Today apps and faces share 32 places (`FIG_WASM_MAX`); their files may take 512 KB. Each place costs about 1.3 KB of RAM, used or not.
Two readings of "slots for everything":

- **A. Places by kind**, shown in Settings > Storage and the phone app: apps 20, faces 10, languages 2, each with what it holds and
  how much; a full kind doesn't block another. Little work, no RAM.
- **B. Sets the user switches between** (a face with its colours and its slots kept as "Work", "Sport"): more places of the same
  face, each with its own settings. About 200 bytes a set on flash, and a change to the face picker.
