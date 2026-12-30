# The watch store

The site IDK Companion gets its apps, games, faces and firmware from: a page for people, an admin page to put things in
it, and the API the phones ask. All of it runs on Vercel: `public/` is static, `api/` are its functions, and a Vercel Blob
store keeps what is uploaded. No framework.

```bash
npm install
npm run dev       # http://localhost:3000, uploads go to .data/ (it prints the admin password of that run)
npm test
npm run deploy    # Vercel: signs you in, makes the project and its Blob store, asks for the admin password, deploys
npm run password  # another admin password (12 letters or more), and a deploy so that it counts
```

By hand instead: import the repository on vercel.com with **Root Directory** `store`, add the variable `ADMIN_PASSWORD`
(12 letters or more), then Storage › Create Database › Blob, **public**, connected with a read-write token, and redeploy.

Then write the site's address in IDK Companion (System tab, Store address), or in `StoreSite.DEFAULT_URL` before the APK is
built.

## Putting things in it

- **An app**: `/admin`, its `.wasm` (built with `tools/wasm/build.sh`; id, name and icon come from the file), a sentence
  about it, a version, a 466 × 466 screenshot. The same id again is an update: phones offer it, or install it by
  themselves when "Update apps by itself" is on.
- **Firmware**: `/admin`, `boards/wp2/firmware/target/fw-wp2.bin`. The page and the server both check that it is whole and
  for this watch. Phones offer the highest build number, so build it with a higher `--version-code` than the last one.
- **The apps that come with the site**: `apps.json`, then `npm run bundle` (it takes the `.wasm` files of `../wasm-apps`),
  then deploy. Their screenshots are `public/shots/ID.webp`, `ID-2.webp` and so on (made on the simulator from
  `tools/host/scenarios/p14-*.scn` and the older ones). An upload with the same id takes the place of one.

## Claude Usage

The Claude Usage app shows how much of your Claude session and week is used. Claude Code tells its status line those
numbers (for a Claude subscription, after a session's first answer), `../tools/claude-usage.mjs` sends them here, and
IDK Companion reads them for the watch. The idea comes from the Claude usage app by Egor Kolesnikov; the code here is
written anew.

1. `/admin` › Claude Usage › Copy the code.
2. In IDK Companion: Settings › Claude Usage, paste it.
3. On the computer: `node tools/claude-usage.mjs set "THE CODE"`, then `node tools/claude-usage.mjs test`.
4. In `~/.claude/settings.json`: `"statusLine": { "type": "command", "command": "node F:/path/to/figOS/tools/claude-usage.mjs" }`
   (forward slashes, also on Windows).

Only the two percentages and the times they start again are kept, in one file of the Blob store whose name can't be
guessed. The code comes from the admin password: another password makes another code. It sends at most forty times a day.
Claude Code runs a status line in the terminal.

## The API

`GET /api/apps` → `{ apps: [{ id, name, description, author, version, versionCode, sizeBytes, kind: app | game | face,
url, sha256, icon, shot, shots, about, seed }] }`, `GET /api/firmware` → `{ latest: { build, version, notes, sizeBytes, url, sha256, at }
| null }`. An `url` may be relative to the site. Vercel keeps both answers five minutes. The phone checks every file
against its `sha256` before the watch gets it.

`GET` and `POST /api/usage` (header `Authorization: Bearer KEY`) → `{ five_hour, seven_day: { used_percentage, resets_at } |
null, at }`.

Vercel's free plan gives Blob 1 GB, 10 GB of downloads and 2,000 uploads a month: about 500 firmware downloads. Delete
images nobody needs on `/admin`.

`lib/module.js` and `lib/firmware.js` read the files (in the browser and on the server), `lib/storage.js` is Blob, or a
folder on this computer, `lib/session.js` the admin's cookie. The fonts are Google Sans Flex (`public/fonts/OFL.txt`).
