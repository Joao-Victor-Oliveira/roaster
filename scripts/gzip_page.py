# Comprime a página (src/web_page.h) em gzip na compilação e gera web_page_gz.h na pasta do build.
# A página continua sendo editada em src/web_page.h; o firmware só leva a versão comprimida
# (~3x menor), que o navegador descompacta sozinho. O ETag (hash) deixa o navegador reaproveitar
# a página já baixada: com o firmware igual, o ESP só responde "304 - não mudou".
Import("env")
import gzip, hashlib, os, re

src = os.path.join(env.subst("$PROJECT_SRC_DIR"), "web_page.h")
out_dir = os.path.join(env.subst("$BUILD_DIR"), "generated")
out = os.path.join(out_dir, "web_page_gz.h")

text = open(src, encoding="utf-8").read()
m = re.search(r'R"HTML\((.*)\)HTML"', text, re.S)
if not m:
    raise SystemExit("[gzip_page] não achei o R\"HTML(...)HTML\" em src/web_page.h")
html = m.group(1).encode("utf-8")
gz = gzip.compress(html, compresslevel=9, mtime=0)
etag = '"%s"' % hashlib.sha1(gz).hexdigest()[:16]

lines = ["#pragma once", "// Gerado por scripts/gzip_page.py a partir de src/web_page.h. Não editar.",
         "#include <Arduino.h>",
         "#define INDEX_HTML_ETAG \"%s\"" % etag.replace('"', '\\"'),
         "const size_t INDEX_HTML_GZ_LEN = %d;" % len(gz),
         "const uint8_t INDEX_HTML_GZ[] PROGMEM = {"]
for i in range(0, len(gz), 24):
    lines.append("  " + ",".join(str(b) for b in gz[i:i + 24]) + ",")
lines.append("};")
content = "\n".join(lines) + "\n"

os.makedirs(out_dir, exist_ok=True)
if not os.path.isfile(out) or open(out).read() != content:   # só regrava se mudou (evita recompilar)
    with open(out, "w") as f:
        f.write(content)
print("[gzip_page] página: %d -> %d bytes (gzip)" % (len(html), len(gz)))
env.Append(CPPPATH=[out_dir])
