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
  then deploy. Their screenshots are `public/shots/ID.webp`. An upload with the same id takes the place of one.

## The API

`GET /api/apps` → `{ apps: [{ id, name, description, author, version, versionCode, sizeBytes, kind: app | game | face,
url, sha256, icon, shot, seed }] }`, `GET /api/firmware` → `{ latest: { build, version, notes, sizeBytes, url, sha256, at }
| null }`. An `url` may be relative to the site. Vercel keeps both answers five minutes. The phone checks every file
against its `sha256` before the watch gets it.

Vercel's free plan gives Blob 1 GB, 10 GB of downloads and 2,000 uploads a month: about 500 firmware downloads. Delete
images nobody needs on `/admin`.

`lib/module.js` and `lib/firmware.js` read the files (in the browser and on the server), `lib/storage.js` is Blob, or a
folder on this computer, `lib/session.js` the admin's cookie. The fonts are Google Sans Flex (`public/fonts/OFL.txt`).
