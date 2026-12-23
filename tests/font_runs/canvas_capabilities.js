// Observations only. Segmentation indices cannot substitute for Canvas glyph runs.
'use strict';
const context = document.createElement('canvas').getContext('2d');
context.font = "32px 'Segoe UI',sans-serif";
context.textAlign = 'left';
const output = { userAgent: navigator.userAgent, samples: [] };
for (const text of ['e\u0301X', 'ABC אבג 123', 'ABC سعر 123', '👨‍💻']) {
  for (const direction of ['ltr', 'rtl']) {
    context.direction = direction;
    const metrics = context.measureText(text);
    const row = { text, direction: context.direction, width: metrics.width };
    if (typeof Intl.Segmenter === 'function') {
      const segments = new Intl.Segmenter('en', { granularity: 'grapheme' }).segment(text);
      row.graphemes = Array.from(segments, s => [s.index, s.segment.length]);
    }
    const rect = r => [r.x, r.y, r.width, r.height];
    const probes = {
      getIndexFromOffset: () => Array.from({length: 21}, (_, i) => metrics.getIndexFromOffset(metrics.width * i / 20)),
      getSelectionRects: () => Array.from(metrics.getSelectionRects(0, text.length), rect),
      getTextClusters: () => Array.from(metrics.getTextClusters(0, text.length), c => [c.start, c.end, c.x, c.y]),
      getActualBoundingBox: () => rect(metrics.getActualBoundingBox(0, text.length)),
    };
    for (const [name, call] of Object.entries(probes)) {
      try {
        row[name] = typeof metrics[name] === 'function' ? call() : 'absent';
      } catch (error) {
        row[name] = 'rejected ' + error.name;
      }
    }
    output.samples.push(row);
  }
}

// A second, independent layout engine is only an oracle for its own caret
// and selection behavior. Never attach its offsets to a Canvas atlas entry.
function observeLine(text, direction, font) {
  const host = document.createElement('span');
  host.style.cssText = 'position:fixed;left:20px;top:20px;display:block;white-space:pre;width:max-content;unicode-bidi:isolate';
  host.style.font = font;
  host.style.direction = direction;
  host.style.lineHeight = '64px';
  host.textContent = text;
  document.body.append(host);
  try {
    context.font = font;
    context.direction = direction;
    const metrics = context.measureText(text);
    const node = host.firstChild;
    const box = host.getBoundingClientRect();
    const utf8 = new TextEncoder();
    const segments = new Intl.Segmenter(undefined, {granularity:'grapheme'}).segment(text);
    const spans = [];
    const range = document.createRange();
    let byte = 0;
    for (const {index, segment} of segments) {
      const end = index + segment.length;
      const next = byte + utf8.encode(segment).length;
      range.setStart(node, index);
      range.setEnd(node, end);
      const rects = Array.from(range.getClientRects(), r => [r.left - box.left, r.right - box.left]);
      spans.push({units:[index, end], bytes:[byte, next], rects});
      byte = next;
    }
    const stops = new Set(spans.map(s => s.units[0]).concat(text.length));
    const hits = [];
    for (let x = 0; x < box.width; x += 0.5) {
      const caret = document.caretPositionFromPoint(box.left + x, box.top + box.height / 2);
      const offset = caret && caret.offsetNode === node ? caret.offset : -1;
      if (!hits.length || hits[hits.length-1][1] !== offset) hits.push([x, offset]);
    }
    host.style.fontVariantLigatures = 'none';
    return {text, direction, font, spans, hits, invalidHits:hits.filter(h => !stops.has(h[1])),
      domWidth:box.width, domWithoutLigatures:host.getBoundingClientRect().width,
      canvasWidth:metrics.width, isolatedWidth:Array.from(text).reduce((n,c) => n+context.measureText(c).width,0),
      wholeInk:[-metrics.actualBoundingBoxLeft, metrics.actualBoundingBoxRight,
        -metrics.actualBoundingBoxAscent, metrics.actualBoundingBoxDescent]};
  } finally {
    host.remove();
  }
}

if (typeof Intl.Segmenter === 'function' && typeof document.caretPositionFromPoint === 'function') {
  output.dom = [];
  for (const text of ['e\u0301X','A👨‍💻B','✈️!','क्षिX','กี่A','字A🧑🏽‍💻','a\u0302\u0323B',
                      'ABC سعر 123','ABC אבג 123','abc\u2067سعر\u2069 123','لا','office']) {
    const font = text === 'office' ? "32px Calibri,sans-serif" : "32px 'Segoe UI',sans-serif";
    for (const dir of ['ltr','rtl']) output.dom.push(observeLine(text,dir,font));
  }
} else {
  output.dom = null;
}
document.getElementById('result').textContent = JSON.stringify(output);
