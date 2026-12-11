// sitemap.xml: the one page, dated by the build.
import type { APIRoute } from 'astro';
import { site } from '../release';

export const GET: APIRoute = () => {
  const today = new Date().toISOString().slice(0, 10);
  return new Response(`<?xml version="1.0" encoding="UTF-8"?>
<urlset xmlns="http://www.sitemaps.org/schemas/sitemap/0.9">
  <url><loc>${site}/</loc><lastmod>${today}</lastmod></url>
</urlset>
`, { headers: { 'Content-Type': 'application/xml' } });
};
