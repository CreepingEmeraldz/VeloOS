// The browser's leave to send a firmware image straight to Blob (18 MB; a function takes 4.5 at most).
import { handleUpload } from '@vercel/blob/client';
import { UserError } from '../lib/bytes.js';
import { FIRMWARE_MAX } from '../lib/firmware.js';
import { guarded, json } from '../lib/http.js';
import { mustBeIn } from '../lib/session.js';

export default {
  fetch: guarded(async (request) => {
    if (request.method !== 'POST') return json({ error: 'POST only' }, 405);
    mustBeIn(request);
    return json(await handleUpload({
      request,
      body: await request.json(),
      onBeforeGenerateToken: async (pathname) => {
        if (pathname !== 'firmware/fw-wp2.bin') throw new UserError('Only a firmware goes this way.');
        return { allowedContentTypes: ['application/octet-stream'], maximumSizeInBytes: FIRMWARE_MAX, addRandomSuffix: true };
      },
    }));
  }),
};
