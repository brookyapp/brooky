// What the page says about the version on offer. The Makefile passes these
// in (make site, make dist); without them, as in `npm run dev`, the page shows
// placeholders, and a build refuses to run.

const env = process.env;
const building = process.argv.includes('build');

function setting(name: string, placeholder: string): string {
  const value = env[name];
  if (value) return value;
  if (building) throw new Error(`${name} is not set: build the site with make site or make dist.`);
  return placeholder;
}

export const release = {
  version: setting('BROOKY_VERSION', '0.0.0'),
  minMacOS: setting('BROOKY_MIN_MACOS', '14.0'),
  dmgUrl: setting('BROOKY_DMG_URL', '#install'),
};

export const site = 'https://brookyapp.github.io';
export const repo = 'https://github.com/brookyapp/brooky';
// Counts visits and downloads (Distribution/counter).
export const counter = 'https://brooky-api.pages.dev/hit';
export const installCommand = `curl -fsSL ${site}/install.sh | bash`;
export const brewCommand = 'brew install --cask brookyapp/tap/brooky';
