// robots.txt: everyone may read the site, AI crawlers included.
import type { APIRoute } from 'astro';
import { site } from '../release';

export const GET: APIRoute = () =>
  new Response(`User-agent: *\nAllow: /\n\nSitemap: ${site}/sitemap.xml\n`);
