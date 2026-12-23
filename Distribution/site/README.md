# The site

The page at [brookyapp.github.io](https://brookyapp.github.io): one static page built with [Astro](https://astro.build). Its only JavaScript is a few lines that count visits and clicks on Download ([`Distribution/counter`](../counter)). Next to it are the files that search engines and AI assistants read: `llms.txt`, `robots.txt` and `sitemap.xml`. The page also carries structured data (`SoftwareApplication` and `FAQPage`) and a picture for link previews.

- `src/content.ts` holds the words: the headline, steps, features and questions. The page, its structured data and `llms.txt` all take them from there. Describe only what the released app does.
- `src/release.ts` holds the version, the lowest macOS and the download address. The Makefile passes them in.
- `src/assets/shots/` and `src/assets/og.png` are pictures of the app. `make site-shots` takes them again from the Debug app on the previews' made-up mix, in dark and light. Commit them afterwards.
- `install.sh` is not part of the Astro build: `make dist` fills it in and puts it next to the page, with `appcast.xml`.

```bash
make site                       # build/site: this version's site
cd Distribution/site && npm run dev    # work on it with live reload (placeholder version)
```

`make dist` builds the site into `build/dist/site`, and `make publish` publishes it.
