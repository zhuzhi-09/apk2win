# Draws the icon: icon.svg, icon-small.svg (for 16 to 24 pixels) and, with a Chromium browser, apk2win.ico for dbt.exe.
#   python make.py [path of msedge.exe or chrome.exe]
# The robot is modified from work created and shared by Google and used according to terms described in the
# Creative Commons 3.0 Attribution License.
import io, os, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
GREEN, MINT, WHITE, BAR = '#006C4C', '#89F8C7', '#FFFFFF', '#4B9E84'

def robot(cx, by, r, key, antenna, eye):  # its flat head on the line `by`, with a gap of `key` to what is behind
    a = f'M{cx - r * .52:.2f} {by - r * .8:.2f}l{-r * .2:.2f} {-r * .36:.2f}M{cx + r * .52:.2f} {by - r * .8:.2f}l{r * .2:.2f} {-r * .36:.2f}'
    d = f'M{cx - r} {by}a{r} {r} 0 0 1 {2 * r} 0z'
    eyes = ''.join(f'<circle cx="{cx + s * r * .45:.2f}" cy="{by - r * .42:.2f}" r="{eye}" fill="{GREEN}"/>' for s in (-1, 1))
    return (f'<path d="{a}" stroke="{GREEN}" stroke-width="{antenna + 2 * key}" stroke-linecap="round"/>'
            f'<path d="{d}" fill="{GREEN}" stroke="{GREEN}" stroke-width="{2 * key}" stroke-linejoin="round"/>'
            f'<path d="{a}" stroke="{MINT}" stroke-width="{antenna}" stroke-linecap="round"/><path d="{d}" fill="{MINT}"/>{eyes}')

def svg(small):
    o = f'<rect width="64" height="64" rx="{13 if small else 15}" fill="{GREEN}"/>'
    if small:  # fewer, bigger parts, on the lines of a grid of 16
        o += f'<path d="M6 13a6 6 0 0 1 6-6h40a6 6 0 0 1 6 6v7H6z" fill="{BAR}"/>'
        o += f'<path d="M6 13a6 6 0 0 1 6-6h14a6 6 0 0 1 6 6v7h26v20a6 6 0 0 1-6 6H12a6 6 0 0 1-6-6z" fill="{WHITE}"/>'
        o += f'<path d="M44 10.500l6 6M50 10.500l-6 6" stroke="{WHITE}" stroke-width="3.400" stroke-linecap="round"/>'
        o += robot(32, 57, 20, 3.4, 4.2, 3)
    else:
        o += f'<path d="M7 15a6 6 0 0 1 6-6h38a6 6 0 0 1 6 6v6H7z" fill="{BAR}"/>'
        o += f'<path d="M7 15a6 6 0 0 1 6-6h12a5 5 0 0 1 5 5v7h27v20a6 6 0 0 1-6 6H13a6 6 0 0 1-6-6z" fill="{WHITE}"/>'
        o += f'<path d="M13.500 15.200h9.500" stroke="{GREEN}" stroke-width="2.800" stroke-linecap="round"/>'
        o += f'<path d="M37.500 15.200h4.600M48 12.900l4.600 4.600M52.600 12.900l-4.600 4.600" stroke="{WHITE}" stroke-width="2.300" stroke-linecap="round"/>'
        o += robot(32, 55, 17.5, 2.6, 2.8, 1.8)
    return f'<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 64 64" fill="none">{o}</svg>\n'

for name, small in ('icon.svg', False), ('icon-small.svg', True):
    with open(os.path.join(HERE, name), 'w', encoding='utf8', newline='\n') as f: f.write(svg(small))

browser = sys.argv[1] if len(sys.argv) > 1 else r'C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe'
if not os.path.exists(browser): sys.exit('no browser: the .ico stays as it is')
from PIL import Image
with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as tmp:
    pictures = {}
    for n in (16, 20, 24, 32, 40, 48, 64, 256):
        page, shot = os.path.join(tmp, f'{n}.html'), os.path.join(tmp, f'{n}.png')
        big = n * 8 if n < 64 else n  # drawn larger than needed and made smaller: the same edges in every browser
        with open(page, 'w', encoding='utf8') as f: f.write(f'<body style="margin:0"><div style="width:{big}px;height:{big}px">{svg(n <= 24).replace("<svg ", f"<svg width={big} height={big} ")}</div>')
        subprocess.run([browser, '--headless=new', '--disable-gpu', '--no-first-run', f'--user-data-dir={tmp}\\profile', '--default-background-color=00000000', '--force-device-scale-factor=1',
                        f'--window-size={max(big, 600)},{max(big, 600)}', f'--screenshot={shot}', 'file:///' + page.replace('\\', '/')], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        pictures[n] = Image.open(shot).convert('RGBA').crop((0, 0, big, big)).resize((n, n), Image.LANCZOS)
    first = pictures[256]
    first.save(os.path.join(HERE, 'apk2win.ico'), sizes=[(n, n) for n in pictures], append_images=[p for n, p in pictures.items() if n != 256])
print('icon.svg, icon-small.svg, apk2win.ico')
