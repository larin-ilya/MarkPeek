// AUTO-GENERATED from src/main.cpp by tools/gen_shared_assets.py — do not edit.
// Shared WYSIWYG editor JS (runs inside the rendered page in both builds).
// Keep in sync with the kEditorJs string in src/main.cpp.
#pragma once

static const char* kEditorJs = R"JS(
var __mpDirty = false;
var __mpResult = "";
var __mpBase = "";   // "file:///.../<dir>/" of the current file (forward slashes), "" for welcome

function __mpEscapeInline(text, inCell) {
    var esc = "";
    for (var i = 0; i < text.length; i++) {
        var ch = text.charAt(i);
        if (ch === "\\" || ch === "`" || ch === "<" || ch === ">") esc += "\\" + ch;
        else if (inCell && ch === "|") esc += "\\|";
        else esc += ch;
    }
    return esc;
}

// Escape only characters that would start a block construct at line start.
function __mpSafeLineStart(s) {
    if (/^#{1,6}(?=\s|$)/.test(s) || /^>(?=\s|$)/.test(s) ||
        /^[-+*](?=\s|$)/.test(s) || /^\d+[.)](?=\s|$)/.test(s)) return "\\" + s;
    return s;
}

// A plain text node that stands alone as a block (escaped + line-start-safe).
function __mpPlainTextBlock(v) {
    var s = v.replace(/\s+/g, " ").replace(/^ | $/g, "");
    if (s === "") return "";
    s = __mpEscapeInline(s, false);
    return __mpSafeLineStart(s);
}

function __mpCodeSpan(text) {
    var s = text;
    if (s.indexOf("`") < 0) return "`" + s + "`";
    if (s.indexOf("``") < 0) return "`` " + s + " ``";
    if (s.indexOf("```") < 0) return "``` " + s + " ```";
    return "<code>" + s + "</code>";
}

function __mpSupText(el) {
    var a = el.getElementsByTagName("a");
    if (a && a.length > 0) {
        var href = a[0].getAttribute("href") || "";
        var m = /^#fn-(\d+)$/.exec(href);
        if (m) return "[^" + m[1] + "]";
    }
    return "[" + el.textContent + "]";
}

function __mpImgText(el) {
    var src = el.getAttribute("data-mp-src") || el.getAttribute("src") || "";
    var alt = el.getAttribute("alt") || "";
    var title = el.getAttribute("title") || "";
    if (__mpBase !== "" && src.indexOf("file:///") === 0) {
        var dec = src.split("%20").join(" ");
        if (dec.indexOf(__mpBase) === 0) src = dec.substring(__mpBase.length);
    }
    src = src.split("%20").join(" ").split("(").join("%28").split(")").join("%29");
    var out = "![" + alt + "](" + src;
    if (title !== "") out += " \"" + title.split("\"").join("\\\"") + "\"";
    out += ")";
    return out;
}

// Serialize a single inline node (a text node or an inline element treated as
// a child) to Markdown, applying the node's own emphasis/tag formatting.
function __mpInlineNode(n, inCell, afterBr) {
    if (n.nodeType === 3) {
        var v = n.nodeValue;
        if (afterBr) v = v.replace(/^[ \t]*\r?\n[ \t]*/, "");
        return __mpEscapeInline(v, inCell);
    }
    if (n.nodeType !== 1) return "";
    var tag = (n.tagName || "").toLowerCase();
    if (tag === "br") return "  \n";
    if (tag === "strong" || tag === "b") return "**" + __mpInline(n, inCell) + "**";
    if (tag === "em" || tag === "i") return "*" + __mpInline(n, inCell) + "*";
    if (tag === "del" || tag === "s" || tag === "strike") return "~~" + __mpInline(n, inCell) + "~~";
    if (tag === "code") return __mpCodeSpan(n.textContent || "");
    if (tag === "sup") return __mpSupText(n);
    if (tag === "img") return __mpImgText(n);
    if (tag === "a") {
        var cls = n.className ? (" " + n.className + " ") : "";
        if (cls.indexOf(" footnote-backref ") >= 0) return "";   // skip
        var href = n.getAttribute("data-mp-href") || n.getAttribute("href") || "";
        var title = n.getAttribute("title") || "";
        var txt = __mpInline(n, inCell);
        if (txt === "") return "";
        var mid = "(" + href;
        if (title !== "") mid += " \"" + title.split("\"").join("\\\"") + "\"";
        mid += ")";
        return "[" + txt + "]" + mid;
    }
    // span / font / u / unknown: unwrap, keep inner formatting
    return __mpInline(n, inCell);
}

function __mpInline(el, inCell) {
    var out = "";
    var nodes = el.childNodes;
    for (var i = 0; i < nodes.length; i++) {
        var prevBr = i > 0 && nodes[i - 1].nodeType === 1 &&
                     (nodes[i - 1].tagName || "").toLowerCase() === "br";
        out += __mpInlineNode(nodes[i], inCell, prevBr);
    }
    return out;
}

function __mpParaText(n) {
    var s = __mpInline(n, false);
    var lines = s.split("\n");
    for (var i = 0; i < lines.length; i++) lines[i] = __mpSafeLineStart(lines[i]);
    s = lines.join("\n");
    s = s.replace(/\s+$/g, "");
    return s;
}

function __mpIndent(depth) {
    var s = "";
    for (var i = 0; i < depth; i++) s += "  ";
    return s;
}

function __mpCodeBlock(n, depth) {
    var code = n;
    var cs = n.getElementsByTagName("code");
    if (cs && cs.length > 0) code = cs[0];
    var lang = "";
    var cls = code.getAttribute ? (code.getAttribute("class") || "") : "";
    cls = cls.replace(/^\s+|\s+$/g, "");
    if (cls.indexOf("language-") === 0) lang = cls.substring(9); else lang = cls;
    var txt = code.textContent || "";
    txt = txt.replace(/\r\n/g, "\n").replace(/\r/g, "\n");
    if (txt.charAt(0) === "\n") txt = txt.substring(1);
    if (txt.charAt(txt.length - 1) === "\n") txt = txt.substring(0, txt.length - 1);
    if (txt === "") return "```" + lang + "\n```";
    if (txt.indexOf("```") < 0) return "```" + lang + "\n" + txt + "\n```";
    var lines = txt.split("\n");
    for (var i = 0; i < lines.length; i++) lines[i] = "    " + lines[i];
    return lines.join("\n");
}

function __mpQuote(n, depth) {
    var inner = [];
    var kids = n.childNodes;
    for (var i = 0; i < kids.length; i++) {
        var k = kids[i];
        if (k.nodeType === 3) {
            var s = __mpPlainTextBlock(k.nodeValue);
            if (s) inner.push(s);
            continue;
        }
        if (k.nodeType !== 1) continue;
        var b = __mpBlock(k, depth, true);
        if (b !== null && b !== "") inner.push(b);
    }
    var res = [];
    for (var j = 0; j < inner.length; j++) {
        var lines = inner[j].split("\n");
        for (var L = 0; L < lines.length; L++) res.push("> " + lines[L]);
        if (j < inner.length - 1) res.push(">");
    }
    return res.join("\n");
}

function __mpList(n, depth) {
    var ordered = (n.tagName || "").toLowerCase() === "ol";
    var start = 1;
    if (ordered) {
        var st = n.getAttribute("start");
        if (st !== null && st !== "") { var sv = parseInt(st, 10); if (!isNaN(sv)) start = sv; }
    }
    var lis = [];
    var ch = n.childNodes;
    for (var i = 0; i < ch.length; i++)
        if (ch[i].nodeType === 1 && (ch[i].tagName || "").toLowerCase() === "li") lis.push(ch[i]);
    var out = [];
    for (var j = 0; j < lis.length; j++) {
        var marker;
        if (ordered) { marker = __mpIndent(depth) + start + ". "; start++; }
        else marker = __mpIndent(depth) + "- ";
        out.push(__mpLi(lis[j], depth, marker));
    }
    return out.join("\n");
}

function __mpIsBlockTag(tag) {
    if (tag === "p" || tag === "div" || tag === "ul" || tag === "ol" ||
        tag === "blockquote" || tag === "pre" || tag === "table" ||
        tag === "hr") return true;
    return /^h[1-6]$/.test(tag);
}

function __mpLi(li, depth, marker) {
    var task = "";
    if (li.className && ((" " + li.className + " ").indexOf(" task-list-item ") >= 0)) {
        var inp = li.getElementsByTagName("input");
        if (inp && inp.length > 0 && (inp[0].type || "checkbox") === "checkbox")
            task = inp[0].checked ? "[x] " : "[ ] ";
    }
    var ind = __mpIndent(depth + 1);
    var cur = "";       // current inline run (tight item paragraph)
    var cont = [];      // continuation lines, in order {i, t}
    var head = [];      // first lines from inline runs, in order (usually one)
    var seen = false;

    function flush() {
        if (cur === "") return;
        var lines = cur.split("\n");
        head.push(lines[0]);
        for (var q = 1; q < lines.length; q++) cont.push({ i: ind, t: lines[q] });
        cur = "";
    }

    var kids = li.childNodes;
    for (var j = 0; j < kids.length; j++) {
        var k = kids[j];
        if (k.nodeType === 3) {
            // Skip structural newlines md4c leaves between block children.
            if (/^[ \t]*\r?\n[ \t]*$/.test(k.nodeValue)) continue;
            cur += __mpEscapeInline(k.nodeValue, false);
            seen = true;
            continue;
        }
        if (k.nodeType !== 1) continue;
        var tag = (k.tagName || "").toLowerCase();
        if (tag === "input") continue;
        if (tag === "br") { cur += "  \n"; seen = true; continue; }
        if (!__mpIsBlockTag(tag)) { cur += __mpInlineNode(k, false, false); seen = true; continue; }
        flush();                        // genuine block child below the item text
        if (tag === "ul" || tag === "ol") {
            var nested = __mpList(k, depth + 1);
            if (nested !== "") cont.push({ i: ind, t: nested });
        } else {
            var b = __mpBlock(k, depth + 1, false);
            if (b !== null && b !== "") {
                var bl = b.split("\n");
                cont.push({ i: ind, t: bl[0] });
                for (var x = 1; x < bl.length; x++) cont.push({ i: ind, t: bl[x] });
            }
        }
        seen = true;
    }
    flush();

    var firstLine = marker + task;
    if (head.length) firstLine += head[0];
    for (var h = 1; h < head.length; h++) cont.push({ i: ind, t: head[h] });
    if (!seen) return firstLine;
    if (cont.length === 0) return firstLine;
    var out = firstLine;
    for (var r = 0; r < cont.length; r++) {
        var tl = cont[r].t.split("\n");
        out += "\n" + cont[r].i + tl[0];
        for (var u = 1; u < tl.length; u++) out += "\n" + (tl[u] === "" ? "" : cont[r].i + tl[u]);
    }
    return out;
}

function __mpTable(n) {
    var trs = n.getElementsByTagName("tr");
    var rows = [];
    for (var i = 0; i < trs.length; i++) {
        var tr = trs[i];
        var ths = tr.getElementsByTagName("th");
        var tds = tr.getElementsByTagName("td");
        var cells = [];
        if (ths.length) for (var a = 0; a < ths.length; a++)
            cells.push({ v: __mpInline(ths[a], true), al: ths[a].getAttribute("align") || "" });
        else if (tds.length) for (var b = 0; b < tds.length; b++)
            cells.push({ v: __mpInline(tds[b], true), al: tds[b].getAttribute("align") || "" });
        if (cells.length) rows.push(cells);
    }
    if (!rows.length) return "";
    var out = [];
    var header = rows[0];
    var hd = [], sep = [];
    for (var h = 0; h < header.length; h++) {
        hd.push(" " + header[h].v + " ");
        var al = header[h].al;
        if (al === "center") sep.push(" :---: ");
        else if (al === "right") sep.push(" ---: ");
        else sep.push(" --- ");
    }
    out.push("|" + hd.join("|") + "|");
    out.push("|" + sep.join("|") + "|");
    for (var r = 1; r < rows.length; r++) {
        var c2 = [];
        for (var c3 = 0; c3 < rows[r].length; c3++) c2.push(" " + rows[r][c3].v + " ");
        out.push("|" + c2.join("|") + "|");
    }
    return out.join("\n");
}

function __mpFootnotes(n) {
    var out = [];
    var lis = n.getElementsByTagName("li");
    for (var i = 0; i < lis.length; i++) {
        var li = lis[i];
        var idattr = li.getAttribute("id") || "";
        var m = /^fn-(\d+)$/.exec(idattr);
        if (!m) continue;
        var lines = [];
        var kids = li.childNodes;
        for (var j = 0; j < kids.length; j++) {
            var k = kids[j];
            if (k.nodeType === 3) {
                var s = __mpPlainTextBlock(k.nodeValue);
                if (s) lines.push(s);
                continue;
            }
            if (k.nodeType !== 1) continue;
            var tag = (k.tagName || "").toLowerCase();
            if (tag === "a") continue;             // footnote backref link
            if (tag === "p" || tag === "div") {
                var inner = __mpInline(k, false).replace(/\s+$/g, "");
                if (inner) lines.push(inner);
            } else {
                var b = __mpBlock(k, 0, false);
                if (b) lines.push(b);
            }
        }
        var one = "[^" + m[1] + "]: ";
        if (lines.length) one += lines[0];
        out.push(one);
        for (var z = 1; z < lines.length; z++) {
            var sub = lines[z].split("\n");
            out.push("    " + sub[0]);
            for (var zz = 1; zz < sub.length; zz++) out.push(sub[zz] === "" ? "" : "    " + sub[zz]);
        }
    }
    return out.join("\n");
}

function __mpBlock(n, depth, quote) {
    if (n.nodeType === 3) {
        return __mpPlainTextBlock(n.nodeValue);
    }
    if (n.nodeType !== 1) return "";
    var tag = (n.tagName || "").toLowerCase();
    if (tag === "br" || tag === "input") return "";
    var h = /^h([1-6])$/.exec(tag);
    if (h) {
        var hs = "";
        for (var k = 0; k < parseInt(h[1], 10); k++) hs += "#";
        return hs + " " + __mpInline(n, false);
    }
    if (tag === "p" || tag === "div") return __mpParaText(n);
    if (tag === "ul" || tag === "ol") return __mpList(n, depth);
    if (tag === "blockquote") return __mpQuote(n, depth);
    if (tag === "pre") return __mpCodeBlock(n, depth);
    if (tag === "table") return __mpTable(n);
    if (tag === "hr") return "---";
    return __mpInline(n, false);
}

function __mpSetDirtyFlag() {
    try { document.body.setAttribute("data-markpeek-dirty", "1"); } catch (e) {}
    __mpDirty = true;
}

function __mpClearDirty() {
    __mpDirty = false;
    try { document.body.removeAttribute("data-markpeek-dirty"); } catch (e) {}
}

// Page offset of an element: offsetTop is relative to its offset parent.
function __mpPageTop(el) {
    var top = 0, n = el;
    while (n) { top += n.offsetTop || 0; n = n.offsetParent; }
    return top;
}

// Puts the caret into the first block that is visible at the given scroll
// offset. Without this, typing right after Ctrl+E inserts at the top of the
// document (where focus() left the caret) and the view jumps there.
function __mpPlaceCaretAt(c, y) {
    var kids = c.childNodes, el = null;
    for (var i = 0; i < kids.length; i++) {
        var n = kids[i];
        if (n.nodeType !== 1) continue;
        var top = __mpPageTop(n);
        if (top + (n.offsetHeight || 0) < y) continue;      // scrolled past it
        el = n;
        break;
    }
    if (!el) return false;
    try {
        var r = document.body.createTextRange();
        r.moveToElementText(el);
        r.collapse(true);
        r.select();
        return true;
    } catch (e) {
        return false;
    }
}

// ---- block formatting (Ctrl+P) --------------------------------------------
// Turns the block under the caret into a heading or a list according to the
// markdown marker it starts with. This is an explicit action rather than a
// typing rule: a rule that fires while the user is still typing moved the
// caret under their hands, and "### " behaved differently from "## " because
// the block IE had just created with Enter was not always a <p>.
// The element the caret sits in. document.selection is the legacy IE API;
// window.getSelection().getRangeAt(0).startContainer is the DOM one and is
// used when the legacy call is missing or reports the content div itself.
function __mpSelNode() {
    try {
        if (document.selection) {
            var r = document.selection.createRange();
            if (r && r.parentElement) {
                var p = r.parentElement();
                if (p) return p;
            }
        }
    } catch (e) {}
    try {
        var s = window.getSelection ? window.getSelection() : null;
        if (s && s.rangeCount > 0) {
            var n = s.getRangeAt(0).startContainer;
            if (n) return (n.nodeType === 3) ? n.parentNode : n;
        }
    } catch (e2) {}
    return null;
}

// "div>div>p" for the caret, so the -d log shows where the selection really is.
function __mpSelChain() {
    var el = __mpSelNode(), out = "", guard = 0;
    if (!el) return "none";
    while (el && guard++ < 12) {
        out = (el.tagName ? el.tagName.toLowerCase() : "?") + (out ? ">" + out : "");
        if (!el.tagName || el.tagName.toLowerCase() === "html") break;
        el = el.parentNode;
    }
    return out;
}

function __mpCaretBlock(c) {
    var el = __mpSelNode(), guard = 0;
    while (el && el !== c && el.parentNode !== c && guard++ < 100) el = el.parentNode;
    return (el && el !== c) ? el : null;
}

// Drops the first n characters of the block's text (the markdown marker).
function __mpDropPrefix(el, n) {
    while (n > 0 && el.firstChild && el.firstChild.nodeType === 3) {
        var v = el.firstChild.nodeValue || "";
        if (v.length <= n) { n -= v.length; el.removeChild(el.firstChild); continue; }
        el.firstChild.nodeValue = v.substring(n);
        return;
    }
}

function __mpCaretInto(el) {
    try {
        var r = document.body.createTextRange();
        r.moveToElementText(el);
        r.collapse(true);
        r.select();
    } catch (e) {}
}

function __mpReplaceBlock(c, el, fresh, caretIn) {
    c.replaceChild(fresh, el);
    __mpCaretInto(caretIn || fresh);
    try { document.body.setAttribute("data-markpeek-dirty", "1"); } catch (e) {}
    __mpDirty = true;
}

function __mpFormatBlock() {
    var c = document.getElementById("markpeek-content");
    var trace = function (s) { try { document.body.setAttribute("data-mp-rule", s); } catch (e) {} };
    if (!c) { trace("no content"); return false; }
    var el = __mpCaretBlock(c);
    var how = "sel";
    if (!el) {
        // No usable caret: take the last block that actually starts with a
        // marker - in practice the line the user just typed.
        var chain = __mpSelChain();
        for (var i = c.childNodes.length - 1; i >= 0; i--) {
            var k = c.childNodes[i];
            if (!k || k.nodeType !== 1 || !k.tagName) continue;
            var kt = k.textContent || k.innerText || "";
            if (/^(#{1,6}[ \t]|[-*+]|\d{1,9}[.)])/.test(kt)) { el = k; break; }
        }
        if (!el) { trace("no block, sel=" + chain); return false; }
        how = "scan";
    }
    var t = el.textContent || el.innerText || "";
    var m = /^(#{1,6})([ \t]+|$)/.exec(t);
    if (m) {
        var h = document.createElement("h" + m[1].length);
        __mpDropPrefix(el, m[0].length);
        while (el.firstChild) h.appendChild(el.firstChild);
        __mpReplaceBlock(c, el, h);
        trace("hit h" + m[1].length + " (" + how + ")");
        return true;
    }
    m = /^([-*+])[ \t]*/.exec(t);
    if (m) {
        __mpDropPrefix(el, m[0].length);
        var li = document.createElement("li");
        while (el.firstChild) li.appendChild(el.firstChild);
        var ul = document.createElement("ul");
        ul.appendChild(li);
        __mpReplaceBlock(c, el, ul, li);
        trace("hit ul (" + how + ")");
        return true;
    }
    m = /^(\d{1,9})[.)][ \t]*/.exec(t);
    if (m) {
        __mpDropPrefix(el, m[0].length);
        var li2 = document.createElement("li");
        while (el.firstChild) li2.appendChild(el.firstChild);
        var ol = document.createElement("ol");
        ol.appendChild(li2);
        __mpReplaceBlock(c, el, ol, li2);
        trace("hit ol (" + how + ")");
        return true;
    }
    trace("no marker (" + how + "): " + t.substring(0, 40));
    return false;
}

function __mpSetMode(on) {
    var c = document.getElementById("markpeek-content");
    if (!c) return;
    var y = 0;
    try { y = document.documentElement.scrollTop || document.body.scrollTop || 0; } catch (e0) {}
    document.body.className = on ? "mp-editing" : "";
    c.contentEditable = on ? "true" : "false";
    c.oninput = on ? __mpSetDirtyFlag : null;
    __mpDirty = false;
    try { document.body.removeAttribute("data-markpeek-dirty"); } catch (e) {}
    try { c.focus(); } catch (e) {}
    // focus() scrolls the whole content block into view, i.e. to the very top:
    // put the view back where the reader was, now and after the deferred scroll.
    if (on && y > 0) {
        __mpPlaceCaretAt(c, y);                    // the caret, not the document top
        var back = function () { try { window.scrollTo(0, y); } catch (e1) {} };
        back();
        setTimeout(back, 0);
        setTimeout(back, 60);
    }
}

// Runs the DOM -> Markdown conversion and hands the result to the host.
// document.title collapses newlines, so the result is stored in a BODY
// ATTRIBUTE (newlines are preserved there) and read back via getAttribute:
//   success -> data-markpeek-result = "<markdown>"   (data-markpeek-error removed)
//   error   -> data-markpeek-error = "<message>"     (data-markpeek-result removed)
function __mpExport() {
    try {
        var md = __mpToMd();
        __mpResult = md;
        document.body.setAttribute("data-markpeek-result", md);
        document.body.removeAttribute("data-markpeek-error");
        return md;
    } catch (e) {
        var msg = (e && e.message) ? String(e.message) : String(e);
        document.body.setAttribute("data-markpeek-error", msg);
        document.body.removeAttribute("data-markpeek-result");
        return "";
    }
}

function __mpToMd() {
    var c = document.getElementById("markpeek-content");
    var out = "";
    if (c) {
        var main = [], defs = [];
        var kids = c.childNodes;
        for (var i = 0; i < kids.length; i++) {
            var k = kids[i];
            if (k.nodeType === 3) {
                var s = __mpPlainTextBlock(k.nodeValue);
                if (s) main.push(s);
                continue;
            }
            if (k.nodeType !== 1) continue;
            var tag = (k.tagName || "").toLowerCase();
            if (tag === "section" && k.className && ((" " + k.className + " ").indexOf(" footnotes ") >= 0)) {
                var d = __mpFootnotes(k);
                if (d !== "") defs.push(d);
                continue;
            }
            var b = __mpBlock(k, 0, false);
            if (b !== null && b !== "") main.push(b);
        }
        var parts = [];
        for (var m = 0; m < main.length; m++) if (main[m] !== "") parts.push(main[m]);
        for (var f = 0; f < defs.length; f++) if (defs[f] !== "") parts.push(defs[f]);
        out = parts.join("\n\n");
        if (out !== "" && out.charAt(out.length - 1) !== "\n") out += "\n";
    }
    __mpResult = out;
    return out;
}

// Scrolls to the element with the given id (footnotes, anchor links). Called
// from the host when a "#..." link is clicked: with <base> in place IE would
// otherwise resolve the fragment against the file's directory.
function __mpScrollToFragment(id) {
    if (!id) return false;
    var tries = 0;
    function go() {
        var el = null;
        try { el = document.getElementById(id); } catch (e) { el = null; }
        if (el) { try { el.scrollIntoView(true); } catch (e2) {} }
        // The host calls this from DocumentComplete, but IE restores the
        // previous scroll position after the load finishes and can also
        // assign heading ids in the load handler: repeat a couple of times.
        if (tries < 2) { tries++; setTimeout(go, tries === 1 ? 60 : 200); }
        return el !== null;
    }
    return go();
}

// Restores the scroll offset after the host re-rendered the document (leaving
// edit mode). Repeated for the same reason as __mpScrollToFragment: IE resets
// the scroll once the load finishes.
function __mpScrollToY(y) {
    if (!y || y < 0) return false;
    var tries = 0;
    function go() {
        try { window.scrollTo(0, y); } catch (e) {}
        if (tries < 2) { tries++; setTimeout(go, tries === 1 ? 60 : 200); }
    }
    go();
    return true;
}

// GitHub-style heading slug: lower case, keep [a-z0-9_-] and Cyrillic, turn
// whitespace into '-', collapse and trim '-', fall back to "section".
function __mpSlugify(text) {
    var s = (text === null || text === undefined) ? "" : String(text);
    s = s.toLowerCase();
    var out = "";
    for (var i = 0; i < s.length; i++) {
        var ch = s.charAt(i);
        var code = s.charCodeAt(i);
        if ((code >= 0x61 && code <= 0x7a) ||          // a-z
            (code >= 0x30 && code <= 0x39) ||          // 0-9
            code === 0x5f || code === 0x2d ||          // _ -
            (code >= 0x0400 && code <= 0x04ff)) {      // Cyrillic
            out += ch;
        } else if (/\s/.test(ch)) {
            out += "-";
        }
    }
    out = out.replace(/-+/g, "-").replace(/^-+/, "").replace(/-+$/, "");
    return out === "" ? "section" : out;
}

// Gives every heading in the content an id so that "#section" links resolve.
// Existing ids (footnote targets, hand-written HTML) are never overwritten, and
// collisions get -1, -2, ... which also keeps slugs away from fn-* / fnref-*.
function __mpInitAnchors() {
    var content = document.getElementById("markpeek-content");
    if (!content) return;
    var headings = [];
    var all = content.getElementsByTagName("*");
    for (var i = 0; i < all.length; i++) {
        var tag = (all[i].tagName || "").toLowerCase();
        if (/^h[1-6]$/.test(tag)) headings.push(all[i]);
    }
    for (var j = 0; j < headings.length; j++) {
        var h = headings[j];
        if (h.getAttribute("id")) continue;
        var base = __mpSlugify(h.textContent || h.innerText || "");
        var id = base;
        var n = 1;
        while (document.getElementById(id)) {
            id = base + "-" + n;
            n++;
        }
        h.setAttribute("id", id);
    }
}

// Delegated click handler: a "#..." link scrolls inside the page instead of
// navigating to the base directory (which <base> turns into a file listing).
// Does nothing while editing, so links stay inert there.
function __mpOnDocClick(e) {
    e = e || window.event;
    if (!e) return;
    var body = document.body;
    if (body && ((" " + (body.className || "") + " ").indexOf(" mp-editing ") >= 0)) return;
    var node = e.target || e.srcElement;
    var a = null;
    while (node && node !== document) {
        if (node.nodeType === 1 && (node.tagName || "").toLowerCase() === "a") {
            a = node;
            break;
        }
        node = node.parentNode;
    }
    if (!a) return;
    var href = a.getAttribute("href") || "";
    if (href.charAt(0) !== "#") return;
    var id = href.substring(1);
    try { id = decodeURIComponent(id); } catch (err) {}
    __mpScrollToFragment(id);
    if (e.preventDefault) e.preventDefault();
    else e.returnValue = false;
}

// Anchor support in one place: heading ids on load, "#..." clicks delegated on
// the document. addEventListener everywhere IE9+/WebKit, legacy fallback kept
// for old Trident modes.
if (window.addEventListener) {
    window.addEventListener("load", __mpInitAnchors, false);
} else {
    window.onload = __mpInitAnchors;
}
if (document.addEventListener) {
    document.addEventListener("click", __mpOnDocClick, false);
} else if (document.attachEvent) {
    document.attachEvent("onclick", __mpOnDocClick);
}
)JS";
