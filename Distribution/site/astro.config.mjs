// The site at brookyapp.github.io: one static page, plus the files that
// search engines and AI crawlers read. `make site` builds it into build/site
// with this version's download address; `make dist` into build/dist/site
// next to appcast.xml and install.sh.
import { defineConfig } from 'astro/config';

export default defineConfig({
  site: 'https://brookyapp.github.io',
  trailingSlash: 'ignore',
  build: { format: 'file' },
  vite: {
    // The app icon is read from App/Icon, outside the site's folder.
    server: { fs: { allow: ['../..'] } },
  },
});
