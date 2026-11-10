// Screenshot the monitor at intervals: node shot.cjs <url> <outprefix> <seconds...>
const { chromium } = require(process.env.PLAYWRIGHT_MODULE || 'playwright');
(async () => {
  const [url, out, ...times] = process.argv.slice(2);
  const b = await chromium.launch({ headless: true });
  const p = await b.newPage({ viewport: { width: +(process.env.VW || 1440), height: +(process.env.VH || 810) } });
  await p.goto(url);
  let t = 0;
  for (const s of times.map(Number)) {
    await p.waitForTimeout((s - t) * 1000); t = s;
    await p.screenshot({ path: `${out}-${s}s.png` });
  }
  await b.close();
})();
