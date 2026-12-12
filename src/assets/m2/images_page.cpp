#include "assets/m2/images_page.h"

#include <algorithm>
#include <cstddef>

namespace hailstone::assets {

namespace {

constexpr std::string_view kHead = R"(<!doctype html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>@TITLE@</title>
<style>
:root { color-scheme: light dark; --bg: #f4f4f2; --fg: #1d1d1b; --muted: #6b6b66; --card: #ffffff; --line: #d9d9d4; }
@media (prefers-color-scheme: dark) {
  :root { --bg: #1b1c1e; --fg: #e8e8e4; --muted: #9a9a94; --card: #26272a; --line: #3a3b3f; }
}
* { box-sizing: border-box; }
body { margin: 0; padding: 16px; background: var(--bg); color: var(--fg); font: 14px/1.4 system-ui, sans-serif; }
header { position: sticky; top: 0; background: var(--bg); padding: 8px 0 12px; z-index: 1; }
h1 { font-size: 20px; margin: 0 0 8px; }
input { width: 100%; max-width: 480px; padding: 8px 10px; font: inherit; color: inherit; background: var(--card);
        border: 1px solid var(--line); border-radius: 6px; }
#count { color: var(--muted); margin-left: 8px; }
section { margin: 20px 0; }
h2 { font-size: 14px; font-weight: 600; margin: 0 0 8px; overflow-wrap: anywhere; }
.grid { display: grid; grid-template-columns: repeat(auto-fill, minmax(200px, 1fr)); gap: 12px; }
figure { margin: 0; background: var(--card); border: 1px solid var(--line); border-radius: 8px; overflow: hidden; }
figure img { display: block; width: 100%; aspect-ratio: 1; object-fit: contain; background: #4a4d52; cursor: zoom-in; }
figure.missing img { display: none; }
figure.missing::before { content: "not drawn yet"; display: flex; aspect-ratio: 1; align-items: center;
                         justify-content: center; color: var(--muted); }
figcaption { padding: 8px 10px; font-size: 12px; overflow-wrap: anywhere; }
figcaption b { font-size: 13px; }
figcaption span { display: block; color: var(--muted); }
.hidden { display: none; }
#kinds { display: flex; flex-wrap: wrap; align-items: center; gap: 4px 14px; margin-top: 10px; font-size: 13px; }
#kinds label { display: inline-flex; align-items: center; gap: 5px; cursor: pointer; white-space: nowrap; }
#kinds label span { color: var(--muted); }
#kinds button { padding: 2px 10px; font: inherit; color: inherit; background: var(--card);
                border: 1px solid var(--line); border-radius: 6px; cursor: pointer; }
#zoom { position: fixed; inset: 0; z-index: 2; display: none; flex-direction: column; align-items: center;
        justify-content: center; gap: 10px; padding: 16px; background: rgba(0, 0, 0, 0.85); color: #e8e8e4;
        cursor: zoom-out; }
#zoom.open { display: flex; }
#zoom .row { display: flex; align-items: center; gap: 12px; max-width: 100%; }
#zoom .nav { flex: none; width: 48px; height: 96px; padding: 0; border: none; border-radius: 8px; font-size: 44px;
             line-height: 1; color: #e8e8e4; background: rgba(255, 255, 255, 0.12); cursor: pointer; }
#zoom .nav:hover, #zoom .nav:focus-visible { background: rgba(255, 255, 255, 0.28); outline: none; }
#zoom img { width: min(1024px, calc(100vw - 152px), calc(100vh - 120px)); height: auto; aspect-ratio: 1; object-fit: contain;
            background: #4a4d52; border-radius: 6px; image-rendering: auto; }
#zoom p { margin: 0; text-align: center; font-size: 13px; overflow-wrap: anywhere; max-width: 900px; }
#zoom p span { display: block; color: #b0b0aa; }
#zoom .hint { font-size: 12px; color: #8a8a84; }
#zoom.undrawn img { visibility: hidden; }
#zoom.undrawn #zoom-text::before { content: "not drawn yet"; display: block; font-weight: 600; }
figure { position: relative; }
figure video.hover { position: absolute; left: 0; top: 0; width: 100%; aspect-ratio: 1; object-fit: contain;
                     background: #4a4d52; cursor: zoom-in; }
#zoom video { width: min(1024px, calc(100vw - 152px), calc(100vh - 120px)); height: auto; aspect-ratio: 1;
              object-fit: contain; background: #4a4d52; border-radius: 6px; }
#zoom video[hidden] { display: none; }
@WIDE@</style>
</head>
<body>
<header>
<h1>@TITLE@</h1>
<input id="find" type="search" placeholder="@PLACEHOLDER@" autocomplete="off">
<span id="count"></span>
@KINDS@</header>
<main>
)";

constexpr std::string_view kTail = R"(</main>
<div id="zoom" role="dialog" aria-modal="true" aria-label="Picture">
<div class="row"><button class="nav" id="zoom-prev" type="button" aria-label="Previous picture">&#8249;</button><img alt=""><video muted loop playsinline hidden></video><button class="nav" id="zoom-next" type="button" aria-label="Next picture">&#8250;</button></div>
<p id="zoom-text"></p>
<p class="hint">click or Esc to close; the arrows (or the arrow keys) for the previous and next picture</p>
</div>
<script>
const find = document.getElementById('find');
const count = document.getElementById('count');
const cards = Array.from(document.querySelectorAll('figure'));
const sections = Array.from(document.querySelectorAll('section'));
// The kinds' boxes (a page with them): a section whose box is cleared is hidden, the search finding in the rest. The
// boxes are remembered in this browser, when it lets the page keep anything.
const kinds = Array.from(document.querySelectorAll('#kinds input'));
const kindsKey = 'hailstone-images-kinds:' + document.title;
try {
  const off = JSON.parse(localStorage.getItem(kindsKey) || '[]');
  for (const k of kinds) k.checked = !off.includes(k.value);
} catch (e) {}
function filter() {
  const words = find.value.toLowerCase().split(/\s+/).filter(Boolean);
  const off = new Set(kinds.filter(k => !k.checked).map(k => k.value));
  try { localStorage.setItem(kindsKey, JSON.stringify([...off])); } catch (e) {}
  let shown = 0;
  for (const card of cards) {
    const text = card.dataset.find;
    const on = !off.has(card.closest('section').dataset.kind) && words.every(w => text.includes(w));
    card.classList.toggle('hidden', !on);
    if (on) shown++;
  }
  for (const s of sections) s.classList.toggle('hidden', !s.querySelector('figure:not(.hidden)'));
  count.textContent = shown + ' of ' + cards.length;
}
find.addEventListener('input', filter);
for (const k of kinds) k.addEventListener('change', filter);
for (const [id, on] of [['kinds-all', true], ['kinds-none', false]]) {
  const button = document.getElementById(id);
  if (button) button.addEventListener('click', () => { for (const k of kinds) k.checked = on; filter(); });
}
filter();

// Click a picture to see it twice its size (1024 pixels), as far as the window allows; the arrows step through the pictures the search shows.
const zoom = document.getElementById('zoom');
const zoomImage = zoom.querySelector('img');
const zoomVideo = zoom.querySelector('video');
const zoomText = document.getElementById('zoom-text');
let current = null;
function show(card) {
  current = card;
  const img = card.querySelector('img');
  zoom.classList.remove('undrawn');
  zoomImage.onerror = () => zoom.classList.add('undrawn'); // a picture not drawn yet (or not scrolled to before)
  zoomImage.src = img.src;
  zoomImage.alt = img.alt;
  // A card with a video (a spell look's) plays it here, its picture shown instead when it is not there.
  zoomVideo.pause();
  zoomVideo.hidden = true;
  zoomImage.hidden = false;
  if (card.dataset.video) {
    zoomVideo.onerror = () => { zoomVideo.hidden = true; zoomImage.hidden = false; };
    zoomVideo.src = card.dataset.video;
    zoomVideo.hidden = false;
    zoomImage.hidden = true;
    zoomVideo.play().catch(() => {});
  }
  const model = card.closest('section').querySelector('h2').textContent;
  zoomText.innerHTML = card.querySelector('figcaption').innerHTML + '<span>' + model.replace(/[&<>]/g,
    c => ({'&': '&amp;', '<': '&lt;', '>': '&gt;'}[c])) + '</span>';
  zoom.classList.add('open');
}
function close() {
  zoom.classList.remove('open');
  zoomVideo.pause();
  current = null;
}
function step(by) {
  if (!current) return;
  const shown = cards.filter(c => !c.classList.contains('hidden') && !c.classList.contains('missing'));
  const at = shown.indexOf(current);
  if (at < 0 || !shown.length) return;
  show(shown[(at + by + shown.length) % shown.length]);
}
for (const card of cards) {
  card.querySelector('img').addEventListener('click', () => show(card));
  // A video plays over the picture while the pointer is on it, loaded only then (thousands on a page would not
  // play at once).
  const src = card.dataset.video;
  if (!src) continue;
  card.addEventListener('mouseenter', () => {
    if (card.querySelector('video')) return;
    const v = document.createElement('video');
    Object.assign(v, {src, muted: true, loop: true, playsInline: true, autoplay: true, className: 'hover'});
    v.onerror = () => v.remove();
    v.addEventListener('click', () => show(card));
    card.querySelector('img').after(v);
  });
  card.addEventListener('mouseleave', () => {
    const v = card.querySelector('video');
    if (v) v.remove();
  });
}
// The buttons step without closing (a click anywhere else closes).
for (const [id, by] of [['zoom-prev', -1], ['zoom-next', 1]])
  document.getElementById(id).addEventListener('click', e => { e.stopPropagation(); step(by); });
zoom.addEventListener('click', close);
document.addEventListener('keydown', e => {
  if (!current) return;
  if (e.key === 'Escape') close();
  else if (e.key === 'ArrowRight') { step(1); e.preventDefault(); }
  else if (e.key === 'ArrowLeft') { step(-1); e.preventDefault(); }
});
</script>
</body>
</html>
)";

// `text` with each "@NAME@" of `name` replaced by `value`.
std::string replaced(std::string_view text, std::string_view name, const std::string& value) {
    std::string out;
    for (std::size_t at = 0;;) {
        const std::size_t hit = text.find(name, at);
        out += text.substr(at, hit == std::string_view::npos ? std::string_view::npos : hit - at);
        if (hit == std::string_view::npos) return out;
        out += value;
        at = hit + name.size();
    }
}

} // namespace

std::string html_escaped(std::string_view text) {
    std::string out;
    for (const char c : text) {
        switch (c) {
        case '&': out += "&amp;"; break;
        case '<': out += "&lt;"; break;
        case '>': out += "&gt;"; break;
        case '"': out += "&quot;"; break;
        case '\'': out += "&#39;"; break;
        default: out += c;
        }
    }
    return out;
}

std::string images_page(std::string_view title, std::string_view placeholder, const std::vector<ImageSection>& sections,
                        bool kind_boxes, int aspect) {
    // A box a section heading (the sections of one heading share it), with its count of pictures.
    std::vector<std::string> kinds;
    std::vector<std::size_t> counts;
    std::vector<std::size_t> kind_of(sections.size());
    for (std::size_t i = 0; i < sections.size(); ++i) {
        const auto it = std::find(kinds.begin(), kinds.end(), sections[i].heading);
        kind_of[i] = static_cast<std::size_t>(it - kinds.begin());
        if (it == kinds.end()) {
            kinds.push_back(sections[i].heading);
            counts.push_back(0);
        }
        counts[kind_of[i]] += sections[i].cards.size();
    }
    std::string boxes;
    if (kind_boxes) {
        boxes = "<div id=\"kinds\"><button id=\"kinds-all\" type=\"button\">All</button>"
                "<button id=\"kinds-none\" type=\"button\">None</button>\n";
        for (std::size_t k = 0; k < kinds.size(); ++k)
            if (counts[k])
                boxes += "<label><input type=\"checkbox\" value=\"" + std::to_string(k) + "\" checked>" +
                         html_escaped(kinds[k]) + " <span>" + std::to_string(counts[k]) + "</span></label>\n";
        boxes += "</div>\n";
    }
    std::string out = replaced(replaced(replaced(kHead, "@TITLE@", html_escaped(title)), "@PLACEHOLDER@",
                                        html_escaped(placeholder)),
                               "@KINDS@", boxes);
    // Pictures `aspect` times as wide as tall: wider cards, and the zoom as wide as the window allows.
    std::string wide;
    if (aspect > 1) {
        const std::string a = std::to_string(aspect);
        wide = ".grid { grid-template-columns: repeat(auto-fill, minmax(" + std::to_string(200 * std::min(aspect, 2)) +
               "px, 1fr)); }\nfigure img, figure video.hover, figure.missing::before { aspect-ratio: " + a +
               "; }\n#zoom img, #zoom video { width: min(" + std::to_string(1024 * aspect) +
               "px, calc(100vw - 152px), calc((100vh - 120px) * " + a + ")); aspect-ratio: " + a + "; }\n";
    }
    out = replaced(out, "@WIDE@", wide);
    for (std::size_t i = 0; i < sections.size(); ++i) {
        const ImageSection& section = sections[i];
        if (section.cards.empty()) continue;
        out += "<section data-kind=\"" + std::to_string(kind_of[i]) + "\">\n<h2>" + html_escaped(section.heading) + "</h2>\n<div class=\"grid\">\n";
        for (const ImageCard& card : section.cards) {
            out += "<figure data-find=\"" + html_escaped(card.find) + "\"" +
                   (card.video.empty() ? std::string() : " data-video=\"" + html_escaped(card.video) + "\"") +
                   "><img loading=\"lazy\" src=\"" +
                   html_escaped(card.file) + "\" alt=\"" + html_escaped(card.title) +
                   "\" onerror=\"this.parentNode.classList.add('missing')\">";
            out += "<figcaption><b>" + html_escaped(card.title) + "</b>";
            for (const std::string& line : card.lines) out += "<span>" + html_escaped(line) + "</span>";
            out += "</figcaption></figure>\n";
        }
        out += "</div>\n</section>\n";
    }
    out += kTail;
    return out;
}

} // namespace hailstone::assets
