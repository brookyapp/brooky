# The counter

Daily totals of how Brooky is found and installed: visits to the page with the site they came from, clicks on Download, installs with `install.sh`, update checks by version, and GitHub's download counts. It keeps the day, the kind, the source or version, the country and a number; no IP addresses, identifiers or cookies. If it stops, the page and downloads work as before, but copies newer than 0.1.1 see no updates until it is back: they look for them at `https://brooky-api.pages.dev/appcast.xml`, which sends them on to the site. So that address must stay.

- `public/_worker.js`, on Cloudflare Pages, takes the signals at `/hit` and gives the totals to the dashboard.
- `github/worker.js`, on Cloudflare Workers, adds what GitHub has served since its last look, every ten minutes. GitHub refuses some of the looks; the next one adds what they missed.
- `stats.sql` is their database, on D1.

The address of the totals is not in this repository: it is the secret `STATS_PATH` of the Pages project, a path such as `/stats/something`. Without it the totals cannot be read.

```bash
npx wrangler d1 execute brooky-stats --remote --file stats.sql
npx wrangler pages secret put STATS_PATH --project-name brooky-api
npx wrangler pages deploy --branch main
cd github && npx wrangler deploy
```
