import fs from 'node:fs';
import path from 'node:path';
import { fileURLToPath } from 'node:url';

const parent = fileURLToPath(new URL('../../.local/tmp', import.meta.url));
export const root = process.env.WVD_CLOSURE_ROOT;
if (!root || !path.isAbsolute(root) || path.dirname(root) !== parent ||
    !fs.statSync(root).isDirectory() || fs.realpathSync.native(root) !== root ||
    fs.realpathSync.native(parent) !== parent) {
  throw new Error('WVD_CLOSURE_ROOT_REQUIRED_UNDER_NEXT_LOCAL_TMP');
}
