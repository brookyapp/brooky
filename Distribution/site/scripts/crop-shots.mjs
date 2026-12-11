// Turns the window snapshots from scripts/site-shots.sh into the pictures the
// site shows, in src/assets/shots:
//
//   node scripts/crop-shots.mjs SNAPSHOT_DIR
//
// Each snapshot is the whole window at 2x. The main window is kept whole and
// its Mixes panel is cut out as well; the menu bar mixer and the input
// picker are cut from the window they are shown in, by where they differ
// from its background.

import sharp from 'sharp';
import { mkdir } from 'node:fs/promises';
import { join } from 'node:path';

const from = process.argv[2];
if (!from) {
  console.error('usage: node scripts/crop-shots.mjs SNAPSHOT_DIR');
  process.exit(1);
}
const to = new URL('../src/assets/shots/', import.meta.url).pathname;
await mkdir(to, { recursive: true });

// The box around everything below the title bar that is not the window's
// background, which is taken from the bottom left corner.
async function content(file) {
  const { data, info } = await sharp(file).raw().toBuffer({ resolveWithObject: true });
  const { width, height, channels } = info;
  const at = (x, y) => (y * width + x) * channels;
  const bg = at(20, height - 20);
  let left = width, top = height, right = 0, bottom = 0;
  for (let y = 80; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const i = at(x, y);
      const d = Math.abs(data[i] - data[bg]) + Math.abs(data[i + 1] - data[bg + 1]) + Math.abs(data[i + 2] - data[bg + 2]);
      if (d > 12) {
        left = Math.min(left, x); right = Math.max(right, x);
        top = Math.min(top, y); bottom = Math.max(bottom, y);
      }
    }
  }
  return { left, top, width: right - left + 1, height: bottom - top + 1 };
}

const save = (image, name) => image.png({ compressionLevel: 9 }).toFile(join(to, name));

for (const theme of ['dark', 'light']) {
  const main = join(from, `main-${theme}.png`);
  await save(sharp(main), `main-${theme}.png`);

  // The Mixes panel: the right part of the window, under the title bar.
  const { width, height } = await sharp(main).metadata();
  const mixesLeft = Math.round(width * 0.6455);
  await save(sharp(main).extract({ left: mixesLeft, top: 104, width: width - mixesLeft, height: height - 104 }),
             `mixes-${theme}.png`);

  await save(sharp(join(from, `menubar-${theme}.png`)).extract(await content(join(from, `menubar-${theme}.png`))),
             `menubar-${theme}.png`);

  // The picker down to its first few apps: the rest of the list is whatever
  // happens to be running on the Mac that took the snapshot.
  const picker = await content(join(from, `picker-${theme}.png`));
  picker.height = Math.round(picker.height * 0.66);
  await save(sharp(join(from, `picker-${theme}.png`)).extract(picker), `picker-${theme}.png`);
}
// The picture links show when the site is shared: the dark window on the
// dark background, 1200x630.
const card = await sharp(join(to, 'main-dark.png')).resize({ height: 560 }).toBuffer();
const { width: cardWidth } = await sharp(card).metadata();
await sharp({ create: { width: 1200, height: 630, channels: 3, background: '#0E1013' } })
  .composite([{ input: card, left: Math.round((1200 - cardWidth) / 2), top: 35 }])
  .png({ compressionLevel: 9 })
  .toFile(new URL('../src/assets/og.png', import.meta.url).pathname);

console.log(`Pictures written to ${to}`);
