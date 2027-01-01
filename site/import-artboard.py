"""Run with the Artideck pages directory to refresh the bundled screens."""
from pathlib import Path
import re
import sys

pages = Path(sys.argv[1])
out = Path(__file__).parent / 'public'
screens = out / 'screens'
screens.mkdir(exist_ok=True)
css = dict.fromkeys([(pages / 'smartisan.css').read_text().split('\n',1)[1]])
(out / 'tokens.css').write_bytes((pages / 'tokens.css').read_bytes())
for name in """home calculator world-clock stopwatch timer recorder player notes calendar
compass weather forecast camera gallery files contacts phone messages sidebar bang pill
network list search talk month chosen""".split() + ['set','clk','left']:
    base = name if name in ('set','clk','left') else f'sy-{name}-outer'
    for mode in ('day','night'):
        html = (pages / 'screens' / f'{base}-{mode}.html').read_text()
        body = html.split('<body>')[1].split('</body>')[0]
        def extract(match):
            css[match[1]] = None
            return ''
        body = re.sub(r'<style>(.*?)</style>',extract,body,flags=re.S)
        body = re.sub(r'<script.*?</script>', '', body, flags=re.S)
        assert not re.search(r'<script|/home/|https?://(?!www.w3.org)',body)
        (screens / f'{name}-{mode}.html').write_text(body)
(out / 'artboard.css').write_text('\n'.join(css))
