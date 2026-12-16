// MarkPeek — a minimal Typora-style Markdown viewer/editor for Windows.
// Win32 + embedded IE (MSHTML) + md4c renderer. MIT License.
// Works on Windows 7 SP1 and Windows 10. Portable, 32-bit, no dependencies.
//
// Editing is WYSIWYG: the same rendered document becomes contenteditable,
// so you edit exactly what you see (Typora style). Saving serializes the DOM
// back to Markdown inside the page. Editing hotkeys (Ctrl+A/C/V/X/Z ...) are
// handled natively by the browser engine, so they work in any keyboard layout.

#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
// Emit GUID definitions (IID_IHTMLDocument2 etc.) into this translation unit
// for MinGW, which does not export the MSHTML interface IIDs from a library.
#define INITGUID

#include <windows.h>
#include <ole2.h>
#include <exdisp.h>
#if defined(__has_include)
#  if __has_include(<exdispid.h>)
#    include <exdispid.h>
#  endif
#endif
#include <oleidl.h>
#include <ocidl.h>
#include <oleauto.h>
#include <mshtml.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include <fstream>
#include <iterator>

#include "md4c/md4c.h"
#include "md4c/md4c-html.h"
#include "resource.h"

#define APP_NAME L"MarkPeek"
#define APP_VERSION L"1.4.0"

static HWND g_hwnd = NULL;
static HWND g_hwndBrowser = NULL;
static HWND g_hwndStatus = NULL;
static IWebBrowser2* g_wb = NULL;
static IOleInPlaceActiveObject* g_pioipa = NULL;
static std::wstring g_currentPath;
static std::wstring g_tempHtmlPath;
static std::wstring g_tempUrl;                    // file: URL of g_tempHtmlPath
static std::wstring g_baseUrl;                    // <base href> of the shown document
static std::wstring g_pendingFragment;            // anchor to scroll to after the next load
static long g_restoreScrollY = -1;                // scroll offset to restore after a re-read
static std::vector<std::wstring> g_tempFiles;     // every temp file created this session
static int g_tempSeq = 0;
static bool g_editing = false;
static bool g_dirty = false;
static UINT_PTR g_dirtyTimer = 0;

enum { IDM_OPEN = 1001, IDM_RELOAD, IDM_ASSOC, IDM_UNASSOC, IDM_EXIT, IDM_ABOUT,
       IDM_EDIT, IDM_SAVE, IDM_BACK, IDM_FORWARD };
enum { IDC_STATUS = 2001 };

#define DIRTY_TIMER_ID 1
#define DIRTY_POLL_MS  250

// ---------------------------------------------------------------------------
// String / file helpers

static std::string WideToUtf8(const wchar_t* s, int len = -1) {
    if (len < 0) len = (int)wcslen(s);
    if (len <= 0) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, s, len, NULL, 0, NULL, NULL);
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, len, &out[0], n, NULL, NULL);
    return out;
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), NULL, 0);
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &out[0], n);
    return out;
}

static bool FileExists(const std::wstring& p) {
    DWORD attr = GetFileAttributesW(p.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY);
}

static std::wstring DirOf(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    return (p == std::wstring::npos) ? L"" : path.substr(0, p + 1);
}

static std::wstring BaseName(const std::wstring& path) {
    size_t p = path.find_last_of(L"\\/");
    return (p == std::wstring::npos) ? path : path.substr(p + 1);
}

// ---------------------------------------------------------------------------
// URL helpers (base URL of the rendered document, file: URL decoding)

// Percent-encodes a UTF-8 path for use inside a file: URL. Keeps
// A-Z a-z 0-9 - _ . ~ / : and escapes every other byte (including '%',
// spaces and all UTF-8 bytes >= 0x80) as %XX in upper case.
static std::string PercentEncodeUrlPath(const std::string& utf8) {
    static const char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(utf8.size() + 8);
    for (size_t i = 0; i < utf8.size(); i++) {
        unsigned char c = (unsigned char)utf8[i];
        bool keep = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                    (c >= '0' && c <= '9') ||
                    c == '-' || c == '_' || c == '.' || c == '~' || c == '/' || c == ':';
        if (keep) {
            out += (char)c;
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 0x0F];
        }
    }
    return out;
}

static int HexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// %XX -> raw bytes; a broken escape sequence is copied through as-is.
static std::string PercentDecodeBytes(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '%' && i + 2 < s.size()) {
            int hi = HexDigit(s[i + 1]);
            int lo = HexDigit(s[i + 2]);
            if (hi >= 0 && lo >= 0) {
                out += (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        out += s[i];
    }
    return out;
}

// "file:///" + percent-encoded UTF-8 directory (forward slashes, trailing '/').
// Returns an empty string when the directory is empty (welcome page): then no
// <base> element is emitted and relative URLs keep the temp directory.
static std::string BaseUrlFor(const std::wstring& dirW) {
    if (dirW.empty()) return std::string();
    std::wstring dir = dirW;
    wchar_t last = dir[dir.size() - 1];
    if (last != L'/' && last != L'\\') dir += L'/';
    for (wchar_t& c : dir) if (c == L'\\') c = L'/';
    std::string utf8 = WideToUtf8(dir.c_str(), (int)dir.size());
    return "file:///" + PercentEncodeUrlPath(utf8);
}

static bool StartsWithI(const std::wstring& s, const std::wstring& prefix) {
    if (s.size() < prefix.size()) return false;
    return _wcsnicmp(s.c_str(), prefix.c_str(), prefix.size()) == 0;
}

// Defined next to IsOurTempPage; used earlier by the anchor and load handlers.
static bool IsOwnDocumentUrl(const std::wstring& url);

// Escapes a string so it can be pasted into a double-quoted JS literal.
static std::wstring JsStringLiteral(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    out += L'"';
    for (size_t i = 0; i < s.size(); i++) {
        wchar_t c = s[i];
        if (c == L'"' || c == L'\\') {
            out += L'\\';
            out += c;
        } else if (c == L'<') {
            out += L"\\x3C";
        } else if (c == L'>') {
            out += L"\\x3E";
        } else if (c < 32) {
            wchar_t buf[8];
            swprintf(buf, 8, L"\\u%04X", (unsigned)c);
            out += buf;
        } else {
            out += c;
        }
    }
    out += L'"';
    return out;
}

// TEMP diagnostics: one line per navigation in %TEMP%\MarkPeek.log (UTF-8).
// Kept until the Windows matrix passes; removed before the release commit.
static std::wstring g_logPath;

#define MP_BUILD_TAG L"linknav-27"

// Off unless -d was given: a released viewer must not write files behind the
// user's back, and the trace is only ever needed when something is reported.
static bool g_logEnabled = false;

static void MpLog(const std::wstring& line) {
    if (!g_logEnabled) return;
    if (g_logPath.empty()) {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        g_logPath = std::wstring(tmp) + L"MarkPeek.log";
    }
    static bool first = true;                 // one log per run, not an endless append
    std::ofstream f(g_logPath.c_str(), std::ios::binary |
                    (first ? std::ios::trunc : std::ios::app));
    first = false;
    if (!f) return;
    std::string s = WideToUtf8(line.c_str(), (int)line.size());
    s += "\r\n";
    f.write(s.data(), (std::streamsize)s.size());
}

// Reads a file as UTF-8 (handles UTF-8 / UTF-16LE / UTF-16BE BOMs).
static std::string ReadFileUtf8(const std::wstring& path) {
    std::ifstream f(path.c_str(), std::ios::binary);
    if (!f) return std::string();
    std::string bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (bytes.size() >= 2) {
        unsigned char b0 = (unsigned char)bytes[0], b1 = (unsigned char)bytes[1];
        if (b0 == 0xFF && b1 == 0xFE) {  // UTF-16 LE
            size_t n = (bytes.size() - 2) / 2;
            return WideToUtf8((const wchar_t*)(bytes.data() + 2), (int)n);
        }
        if (b0 == 0xFE && b1 == 0xFF) {  // UTF-16 BE
            size_t n = (bytes.size() - 2) / 2;
            std::vector<wchar_t> w(n);
            for (size_t i = 0; i < n; i++) {
                unsigned char hi = (unsigned char)bytes[2 + i * 2];
                unsigned char lo = (unsigned char)bytes[2 + i * 2 + 1];
                w[i] = (wchar_t)((lo << 8) | hi);
            }
            return WideToUtf8(w.data(), (int)n);
        }
    }
    if (bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF &&
        (unsigned char)bytes[1] == 0xBB && (unsigned char)bytes[2] == 0xBF)
        bytes.erase(0, 3);
    return bytes;  // UTF-8
}

// ---------------------------------------------------------------------------
// Markdown -> HTML (md4c)

static void MdRenderCb(const MD_CHAR* text, MD_SIZE size, void* userdata) {
    std::string* out = (std::string*)userdata;
    out->append(text, size);
}

static bool MdToHtml(const std::string& md, std::string& outBody) {
    std::string body;
    int rc = md_html(md.data(), (MD_SIZE)md.size(), MdRenderCb, &body,
                     MD_DIALECT_GITHUB, MD_HTML_FLAG_SKIP_UTF8_BOM);
    if (rc != 0) return false;
    outBody = body;
    return true;
}

static std::string EscapeHtml(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c;
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Typora-like default theme CSS (IE9-compatible).

static const char* kCss = R"CSS(
* { box-sizing: border-box; }
html, body { margin: 0; padding: 0; background: #ffffff; }
body { font-family: "Segoe UI", "Helvetica Neue", "Microsoft YaHei", Arial, sans-serif; font-size: 16px; line-height: 1.65; color: #333333; }
#markpeek-content { max-width: 860px; margin: 0 auto; padding: 28px 48px 96px; }
h1, h2, h3, h4, h5, h6 { font-weight: 600; color: #111111; line-height: 1.3; margin: 1.5em 0 0.6em; }
h1 { font-size: 1.9em; padding-bottom: 0.3em; border-bottom: 1px solid #eaecef; }
h2 { font-size: 1.5em; padding-bottom: 0.3em; border-bottom: 1px solid #eaecef; }
h3 { font-size: 1.25em; }
h4 { font-size: 1.05em; }
h5 { font-size: 0.95em; }
h6 { font-size: 0.9em; color: #666666; }
p { margin: 0.8em 0; }
a { color: #0366d6; text-decoration: none; }
a:hover { text-decoration: underline; }
code { font-family: Consolas, "Courier New", monospace; background: #f6f8fa; color: #d73a49; font-size: 0.9em; padding: 0.15em 0.4em; border-radius: 3px; }
pre { background: #f6f8fa; border: 1px solid #e1e4e8; border-radius: 6px; padding: 14px 16px; overflow: auto; line-height: 1.45; }
pre code { background: transparent; color: #24292e; padding: 0; font-size: 0.92em; }
blockquote { margin: 0.8em 0; padding: 0.3em 1.1em; border-left: 4px solid #dfe2e5; color: #6a737d; background: #f8f8f8; }
blockquote p { margin: 0.4em 0; }
ul, ol { padding-left: 2em; margin: 0.8em 0; }
li { margin: 0.25em 0; }
li > ul, li > ol { margin: 0; }
hr { border: none; border-top: 2px solid #eaecef; margin: 1.6em 0; }
img { max-width: 100%; border-radius: 4px; }
table { border-collapse: collapse; margin: 1em 0; }
th, td { border: 1px solid #dfe2e5; padding: 6px 13px; }
th { background: #f6f8fa; font-weight: 600; }
tr:nth-child(2n) { background: #f6f8fa; }
input[type="checkbox"] { margin-right: 0.4em; }
del { color: #6a737d; }
sup { font-size: 0.75em; }
/* ---- WYSIWYG editing ---- */
body.mp-editing #markpeek-content { cursor: text; }
body.mp-editing a, body.mp-editing img { pointer-events: none; }
#markpeek-content[contenteditable="true"] { outline: none; }
)CSS";

// ---------------------------------------------------------------------------
// In-page JS: WYSIWYG helpers + HTML->Markdown serializer (runs in Trident).
// IE11-compatible only (no arrow functions / let / includes).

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

static std::string BuildHtml(const std::string& bodyHtml, const std::wstring& titleW,
                             const std::wstring& baseDirW, const std::string& baseUrlUtf8) {
    std::string title = EscapeHtml(WideToUtf8(titleW.c_str()));
    std::string jsBase;
    if (!baseDirW.empty()) {
        jsBase = WideToUtf8((L"file:///" + baseDirW).c_str());
        for (char& c : jsBase) if (c == '\\') c = '/';
        jsBase = EscapeHtml(jsBase);
    }
    std::string html;
    html.reserve(bodyHtml.size() + 8192);
    html += "<!DOCTYPE html>\n<html>\n<head>\n<meta charset=\"utf-8\">\n";
    // The base is the source file's directory: relative links and images
    // resolve against the .md file, not against the %TEMP% copy of the HTML.
    if (!baseUrlUtf8.empty())
        html += "<base href=\"" + EscapeHtml(baseUrlUtf8) + "\">\n";
    html += "<meta http-equiv=\"X-UA-Compatible\" content=\"IE=edge\">\n";
    html += "<title>" + title + "</title>\n<style>\n";
    html += kCss;
    html += "\n</style>\n<script>\n";
    html += kEditorJs;
    html += "\nvar __mpBase = \"";
    html += jsBase;
    html += "\";\n</script>\n</head>\n<body>\n<div id=\"markpeek-content\">\n";
    html += bodyHtml;
    html += "\n</div>\n</body>\n</html>\n";
    return html;
}

// ---------------------------------------------------------------------------
// WebBrowser control + JS bridge

// file: URL for a local path (percent-encoded UTF-8, forward slashes).
static std::wstring FileUrlFor(const std::wstring& path) {
    std::wstring s = L"file:///" + path;
    for (wchar_t& c : s) if (c == L'\\') c = L'/';
    std::string utf8 = WideToUtf8(s.c_str(), (int)s.size());
    return Utf8ToWide(PercentEncodeUrlPath(utf8));
}

static void ShowHtml(const std::string& html) {
    if (!g_wb) return;
    // One fresh file per render: a reused name lets IE serve its cached copy
    // or keeps the previous file locked while it is rewritten. Old files are
    // removed on DocumentComplete, not here.
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    wchar_t buf[64];
    swprintf(buf, 64, L"MarkPeek_%lu_%d.html", GetCurrentProcessId(), ++g_tempSeq);
    g_tempHtmlPath = std::wstring(tmp) + buf;
    std::ofstream out(g_tempHtmlPath.c_str(), std::ios::binary);
    out.write(html.data(), (std::streamsize)html.size());
    out.close();
    g_tempFiles.push_back(g_tempHtmlPath);

    g_tempUrl = FileUrlFor(g_tempHtmlPath);

    // Navigate with the raw path, as 1.3.0 did: a percent-encoded file: URL is
    // decoded with the ANSI code page on some Russian systems and would not
    // load. g_tempUrl stays encoded and is compared through SameUrl().
    std::wstring navUrl = L"file:///" + g_tempHtmlPath;
    for (wchar_t& c : navUrl) if (c == L'\\') c = L'/';

    VARIANT vUrl;
    VariantInit(&vUrl);
    vUrl.vt = VT_BSTR;
    MpLog(L"ShowHtml temp=" + g_tempHtmlPath + L" | nav=" + navUrl);
    vUrl.bstrVal = SysAllocString(navUrl.c_str());
    g_wb->Navigate2(&vUrl, NULL, NULL, NULL, NULL);
    VariantClear(&vUrl);
}

static IHTMLDocument2* GetDoc() {
    if (!g_wb) return NULL;
    IDispatch* disp = NULL;
    if (FAILED(g_wb->get_Document(&disp)) || !disp) return NULL;
    IHTMLDocument2* d2 = NULL;
    disp->QueryInterface(IID_IHTMLDocument2, (void**)&d2);
    disp->Release();
    return d2;
}

static IHTMLWindow2* GetWin() {
    IHTMLDocument2* d = GetDoc();
    if (!d) return NULL;
    IHTMLWindow2* w = NULL;
    d->get_parentWindow(&w);
    d->Release();
    return w;
}

// Run a snippet of JavaScript in the page. Returns false if the page isn't ready.
static bool JsEval(const wchar_t* code) {
    IHTMLWindow2* w = GetWin();
    if (!w) return false;
    BSTR b = SysAllocString(code);
    BSTR lang = SysAllocString(L"javascript");
    VARIANT ret;
    VariantInit(&ret);
    HRESULT hr = w->execScript(b, lang, &ret);
    SysFreeString(b);
    SysFreeString(lang);
    VariantClear(&ret);
    w->Release();
    return SUCCEEDED(hr);
}

// Read a string attribute from the page's <body> element (plain COM
// getAttribute, reliable in Trident). Attribute values preserve newlines.
static bool GetBodyAttribute(const wchar_t* aname, std::wstring& out) {
    out.clear();
    IHTMLDocument2* d = GetDoc();
    if (!d) return false;
    IHTMLElement* body = NULL;
    d->get_body(&body);
    d->Release();
    if (!body) return false;
    VARIANT v;
    VariantInit(&v);
    BSTR n = SysAllocString(aname);
    bool ok = false;
    HRESULT hr = n ? body->getAttribute(n, 0, &v) : E_FAIL;
    if (SUCCEEDED(hr) && v.vt == VT_BSTR && v.bstrVal) {
        out = v.bstrVal;
        ok = true;
    }
    if (n) SysFreeString(n);
    VariantClear(&v);
    body->Release();
    return ok;
}

// Vertical scroll offset of the page on screen (0 when there is none yet).
// The value travels through a <body> attribute: the return value of execScript
// is not reliable in this control, while the export path already proves that
// getAttribute works.
static long CurrentScrollY() {
    JsEval(L"document.body.setAttribute('data-mp-y', String("
           L"document.documentElement.scrollTop || document.body.scrollTop || 0));");
    std::wstring s;
    if (!GetBodyAttribute(L"data-mp-y", s) || s.empty()) return 0;
    long y = wcstol(s.c_str(), NULL, 10);
    return y > 0 ? y : 0;
}

// Calls __mpExport() and returns the resulting Markdown.
// The JS stores the full text (with newlines) in a <body> attribute
// data-markpeek-result on success, or data-markpeek-error on failure.
// Returns false (and fills errMsg if known) when the export failed.
static bool JsExportMarkdown(std::wstring& outMd, std::wstring& errMsg) {
    outMd.clear();
    errMsg.clear();

    IHTMLWindow2* w = GetWin();
    if (!w) { errMsg = L"document not ready (no window)"; return false; }
    BSTR code = SysAllocString(L"__mpExport();");
    BSTR lang = SysAllocString(L"javascript");
    VARIANT ret;
    VariantInit(&ret);
    HRESULT hr = w->execScript(code, lang, &ret);
    SysFreeString(code);
    SysFreeString(lang);

    // 1) If execScript returned the text directly, use it (newlines intact).
    if (SUCCEEDED(hr) && ret.vt == VT_BSTR && ret.bstrVal && SysStringLen(ret.bstrVal) > 0) {
        outMd = ret.bstrVal;
        VariantClear(&ret);
        w->Release();
        return true;
    }
    VariantClear(&ret);
    w->Release();

    // 2) error reported by the page?
    std::wstring ea;
    if (GetBodyAttribute(L"data-markpeek-error", ea) && !ea.empty()) {
        errMsg = ea;
        return false;
    }

    // 3) success: read the result (newline-preserving) from the body attribute
    std::wstring val;
    if (GetBodyAttribute(L"data-markpeek-result", val)) { outMd = val; return true; }

    errMsg = L"document not ready (no script result)";
    return false;
}

// Dirty state is flagged by the page on the <body> element's
// data-markpeek-dirty attribute.
static bool JsGetDirty() {
    std::wstring v;
    if (!GetBodyAttribute(L"data-markpeek-dirty", v)) return false;
    return !v.empty() && v != L"0";
}

static void SetStatus(const std::wstring& text) {
    if (g_hwndStatus)
        SendMessageW(g_hwndStatus, SB_SETTEXT, 0, (LPARAM)text.c_str());
}

static void UpdateTitle() {
    if (g_currentPath.empty()) return;
    std::wstring t = BaseName(g_currentPath);
    if (g_dirty) t += L" *";
    t += L" - " APP_NAME;
    SetWindowTextW(g_hwnd, t.c_str());
}

// ---------------------------------------------------------------------------
// Link navigation: DWebBrowserEvents2 sink, URL classification, deferred open.
//
// The control must never navigate away from the temp document: every
// navigation is either allowed (our own temp URL, about:) or cancelled and
// handled here. Opening a file never happens inside Invoke() - the path is
// posted to the window and opened from the message loop (WM_APP_OPEN_FILE),
// otherwise navigation re-enters itself and hangs.

#define WM_APP_OPEN_FILE (WM_APP + 1)
#define WM_APP_SCROLL_FRAGMENT (WM_APP + 2)
#define WM_APP_SHELL (WM_APP + 3)
#define WM_APP_SCROLL_Y (WM_APP + 4)

// DISPIDs from exdispid.h; defined here when an old MinGW lacks the header.
#ifndef DISPID_BEFORENAVIGATE2
#define DISPID_BEFORENAVIGATE2 250
#endif
#ifndef DISPID_NEWWINDOW2
#define DISPID_NEWWINDOW2 251
#endif
#ifndef DISPID_DOCUMENTCOMPLETE
#define DISPID_DOCUMENTCOMPLETE 259
#endif
#ifndef DISPID_NEWWINDOW3
#define DISPID_NEWWINDOW3 273
#endif

class BrowserEvents;

static BrowserEvents* g_events = NULL;
static DWORD g_sinkCookie = 0;
static IConnectionPoint* g_cp = NULL;

// MSHTML hands file: URLs to BeforeNavigate2 as a bare path
// ("C:\dir\a.md"), not as "file:///C:/dir/a.md". Everything downstream
// (own-document check, fragment check, classification) expects a scheme.
static std::wstring NormalizeUrl(const std::wstring& url) {
    if (url.empty()) return url;
    if (url.find(L"://") != std::wstring::npos) return url;      // has a scheme
    if (url.size() > 2 && url[1] == L':' &&
        ((url[0] >= L'A' && url[0] <= L'Z') || (url[0] >= L'a' && url[0] <= L'z'))) {
        std::wstring p = url;                                    // C:\dir\a.md
        for (wchar_t& c : p) if (c == L'\\') c = L'/';
        return L"file:///" + p;
    }
    if (url[0] == L'\\' || url[0] == L'/') {                    // \\server\share
        std::wstring p = url;
        for (wchar_t& c : p) if (c == L'\\') c = L'/';
        return L"file:" + p;
    }
    return url;                                                  // about:, mailto:, ...
}

// MSHTML turns a file: URL into a path by mapping every byte of the UTF-8 name
// to the character with the same code ("тест" = D1 82 D0 B5 ... arrives as
// "Ñ\x82Ðµ..."), sometimes more than once. Undo one such layer.
static bool UndoLatin1Layer(const std::wstring& in, std::wstring& out) {
    if (in.empty()) return false;
    std::string bytes;
    bytes.reserve(in.size());
    for (wchar_t c : in) {
        if (c > 0xFF) return false;              // not a byte-per-character string
        bytes.push_back((char)(unsigned char)c);
    }
    out = Utf8ToWide(bytes);
    return !out.empty() && out != in;
}

// MSHTML decodes the %XX escapes of a file: URL with CP1252 (Latin-1), not
// with the ANSI code page: "п" (D0 BF) becomes "Ð¿" and, because the URL is
// converted to a path a second time, "ÃÂ¿". Undo one such layer. The round trip
// through the code page must be exact, so a normal name is never mangled.
static bool UndoAnsiLayer(const std::wstring& in, UINT cp, std::wstring& out) {
    if (in.empty()) return false;
    int n = WideCharToMultiByte(cp, 0, in.c_str(), (int)in.size(), NULL, 0, NULL, NULL);
    if (n <= 0) return false;
    std::string bytes((size_t)n, '\0');
    WideCharToMultiByte(cp, 0, in.c_str(), (int)in.size(), &bytes[0], n, NULL, NULL);
    std::wstring back((size_t)n, L'\0');
    int w = MultiByteToWideChar(cp, 0, bytes.data(), n, &back[0], n);
    if (w != (int)in.size()) return false;
    back.resize((size_t)w);
    if (back != in) return false;
    out = Utf8ToWide(bytes);
    return !out.empty() && out != in;
}

static bool ResolvePathFromFileUrl(const std::wstring& url, std::wstring& outPath) {
    outPath.clear();
    std::wstring u = url;
    size_t hash = u.find(L'#');                 // drop #fragment first, then ?query
    if (hash != std::wstring::npos) u = u.substr(0, hash);
    size_t query = u.find(L'?');
    if (query != std::wstring::npos) u = u.substr(0, query);
    if (u.empty()) return false;

    // 1) SHLWAPI handles the URLs IE produces on most systems.
    {
        wchar_t buf[2048];
        DWORD cch = (DWORD)(sizeof(buf) / sizeof(buf[0]));
        if (SUCCEEDED(PathCreateFromUrlW(u.c_str(), buf, &cch, 0)) && FileExists(buf)) {
            outPath = buf;
            return true;
        }
    }

    // 2) Manual: strip the scheme, percent-decode the bytes, read them as UTF-8.
    std::wstring rest = u;
    if (StartsWithI(rest, L"file://")) rest = rest.substr(7);
    else if (StartsWithI(rest, L"file:")) rest = rest.substr(5);
    size_t start = 0;
    while (start < rest.size() && (rest[start] == L'/' || rest[start] == L'\\')) start++;
    rest = rest.substr(start);
    std::string bytes = PercentDecodeBytes(WideToUtf8(rest.c_str(), (int)rest.size()));
    if (bytes.empty()) return false;

    {
        std::wstring p = Utf8ToWide(bytes);
        for (wchar_t& c : p) if (c == L'/') c = L'\\';
        if (!p.empty() && FileExists(p)) {
            outPath = p;
            return true;
        }
    }

    // 3) The same bytes read with the ANSI code page: on a Russian Windows IE
    //    may percent-encode file: URLs in CP1251 instead of UTF-8.
    {
        int n = MultiByteToWideChar(CP_ACP, 0, bytes.data(), (int)bytes.size(), NULL, 0);
        if (n > 0) {
            std::wstring p((size_t)n, L'\0');
            MultiByteToWideChar(CP_ACP, 0, bytes.data(), (int)bytes.size(), &p[0], n);
            for (wchar_t& c : p) if (c == L'/') c = L'\\';
            if (FileExists(p)) {
                outPath = p;
                return true;
            }
        }
    }
    // 4) IE decodes the %XX escapes of a UTF-8 path with the ANSI code page and
    //    may do it more than once ("п" -> "Ð¿" -> "ÃÂ¿"), so the name we get
    //    back is mojibake of unknown depth. Walk up to three layers in both
    //    directions and take the first candidate that exists on disk; every
    //    step must be a lossless round trip, so ordinary names never change.
    {
        std::wstring base = Utf8ToWide(bytes);
        for (wchar_t& c : base) if (c == L'/') c = L'\\';
        static const UINT kCps[2] = { 1252, CP_ACP };
        std::vector<std::wstring> cur(1, base), seen(1, base), next;
        for (int layer = 1; layer <= 3 && !cur.empty(); layer++) {
            next.clear();
            for (size_t i = 0; i < cur.size(); i++) {
                for (int k = 0; k < 3; k++) {
                    std::wstring cand;
                    bool ok = k == 0 ? UndoLatin1Layer(cur[i], cand)
                                     : UndoAnsiLayer(cur[i], kCps[k - 1], cand);
                    if (!ok) continue;
                    for (wchar_t& c : cand) if (c == L'/') c = L'\\';
                    bool dup = false;
                    for (size_t j = 0; j < seen.size() && !dup; j++) dup = seen[j] == cand;
                    if (dup) continue;
                    seen.push_back(cand);
                    if (FileExists(cand)) {
                        MpLog(L"repair L" + std::to_wstring(layer) + L" -> " + cand +
                              L"  FOUND");
                        outPath = cand;
                        return true;
                    }
                    next.push_back(cand);
                }
            }
            cur.swap(next);
            if (cur.size() > 12) cur.resize(12);
        }
        MpLog(L"repair: no candidate exists for " + base);
    }
    return false;
}

static std::wstring PercentDecodeW(const std::wstring& s) {
    std::string utf8 = WideToUtf8(s.c_str(), (int)s.size());
    return Utf8ToWide(PercentDecodeBytes(utf8));
}

// Comparison key for a URL: percent-decoded, forward slashes, no trailing '/'.
// IE may hand back the same file URL with a different encoding than the one we
// navigated to, so a raw string compare is not enough.
static std::wstring UrlKey(const std::wstring& url) {
    std::wstring s = PercentDecodeW(url);
    for (wchar_t& c : s) if (c == L'\\') c = L'/';
    while (s.size() > 1 && s[s.size() - 1] == L'/') s.erase(s.size() - 1);
    return s;
}

static bool SameUrl(const std::wstring& a, const std::wstring& b) {
    if (a.empty() || b.empty()) return false;
    if (_wcsicmp(a.c_str(), b.c_str()) == 0) return true;
    std::wstring ka = UrlKey(a), kb = UrlKey(b);
    return _wcsicmp(ka.c_str(), kb.c_str()) == 0;
}

// Splits "…#fragment"; returns false when there is no fragment. The url of a
// fragment link resolved against <base> is the base directory itself, so an
// empty part before '#' also counts as the current document.
static bool IsFragmentOfCurrent(const std::wstring& url, std::wstring& fragment) {
    size_t hash = url.find(L'#');
    if (hash == std::wstring::npos) return false;
    fragment = url.substr(hash + 1);
    std::wstring before = url.substr(0, hash);
    if (before.empty()) return true;
    if (IsOwnDocumentUrl(before)) return true;
    if (!g_baseUrl.empty() && SameUrl(before, g_baseUrl)) return true;
    if (!g_tempHtmlPath.empty() &&                 // "#x" resolved against the temp file
        SameUrl(before, FileUrlFor(DirOf(g_tempHtmlPath)))) return true;
    return false;
}

static bool ExtInList(const std::wstring& path, const wchar_t* const* list, size_t count) {
    const wchar_t* ext = PathFindExtensionW(path.c_str());
    if (!ext || !*ext) return false;
    for (size_t i = 0; i < count; i++)
        if (_wcsicmp(ext, list[i]) == 0) return true;
    return false;
}

static bool IsMarkdownFile(const std::wstring& path) {
    static const wchar_t* const kMd[] = {
        L".md", L".markdown", L".mdown", L".mkd", L".mdx", L".txt"
    };
    return ExtInList(path, kMd, sizeof(kMd) / sizeof(kMd[0]));
}

static bool IsDangerousFile(const std::wstring& path) {
    static const wchar_t* const kBad[] = {
        L".exe", L".com", L".bat", L".cmd", L".ps1", L".psm1", L".vbs", L".vbe",
        L".js", L".jse", L".wsf", L".wsh", L".msi", L".msp", L".scr", L".pif",
        L".lnk", L".url", L".reg", L".hta", L".cpl", L".jar", L".application"
    };
    return ExtInList(path, kBad, sizeof(kBad) / sizeof(kBad[0]));
}

// Deferred actions: nothing that can block or re-enter the document may run
// inside Invoke() (execScript and ShellExecute both do). Each request is posted
// to the window, which takes ownership of the string.
static void PostStringMessage(UINT msg, const std::wstring& payload) {
    std::wstring* p = new std::wstring(payload);
    if (!PostMessageW(g_hwnd, msg, 0, (LPARAM)p)) delete p;
}

// A link may name an anchor of the target file: the fragment has to survive
// until the new document is loaded, so it travels with the request.
struct OpenRequest {
    std::wstring path;
    std::wstring fragment;
};

// Best-effort readable path for a URL that points at no existing file: the same
// decoding as ResolvePathFromFileUrl, minus the existence test, so the message
// names the file the way the user sees it instead of echoing the Latin-1
// mojibake MSHTML hands back ("Ð¿Ñ€Ð¾Ð´Ð¾Ð»Ð¶Ð°ÐµÐ¼" instead of "продолжаем").
static std::wstring BestEffortPathFromUrl(const std::wstring& url) {
    std::wstring u = url;
    size_t cut = u.find_first_of(L"#?");
    if (cut != std::wstring::npos) u = u.substr(0, cut);
    if (StartsWithI(u, L"file://")) u = u.substr(7);
    else if (StartsWithI(u, L"file:")) u = u.substr(5);
    size_t start = 0;
    while (start < u.size() && (u[start] == L'/' || u[start] == L'\\')) start++;
    u = u.substr(start);
    std::string bytes = PercentDecodeBytes(WideToUtf8(u.c_str(), (int)u.size()));
    std::wstring p = Utf8ToWide(bytes);
    std::wstring fixed;
    if (UndoLatin1Layer(p, fixed)) p = fixed;
    for (wchar_t& c : p) if (c == L'/') c = L'\\';
    return p;
}

static void PostOpen(const std::wstring& path, const std::wstring& fragment = std::wstring()) {
    OpenRequest* req = new OpenRequest();
    req->path = path;
    req->fragment = fragment;
    if (!PostMessageW(g_hwnd, WM_APP_OPEN_FILE, 0, (LPARAM)req)) delete req;
}

static void PostScrollToFragment(const std::wstring& fragment) {
    if (fragment.empty()) return;
    PostStringMessage(WM_APP_SCROLL_FRAGMENT, fragment);
}

static void PostShell(const std::wstring& target) {
    PostStringMessage(WM_APP_SHELL, target);
}

static void OpenWithShell(const std::wstring& target) {
    INT_PTR r = (INT_PTR)ShellExecuteW(NULL, L"open", target.c_str(), NULL, NULL, SW_SHOWNORMAL);
    if (r <= 32) SetStatus(L"Blocked: " + target);
    else SetStatus(L"Opened externally: " + target);
}

// Runs in the window procedure, never inside the sink.
static void ScrollToFragment(const std::wstring& fragment) {
    if (fragment.empty()) return;
    // md4c percent-encodes non-ASCII in href, the id is raw text: decode first.
    std::wstring id = PercentDecodeW(fragment);
    std::wstring js = L"__mpScrollToFragment(" + JsStringLiteral(id) + L");";
    JsEval(js.c_str());
}

// Classifies a link target and starts the resulting action. The navigation is
// always cancelled by the caller; `allowFile` is false for new windows, where
// only external URLs are of interest.
static bool EndsWithI(const std::wstring& s, const std::wstring& suffix) {
    if (s.size() < suffix.size()) return false;
    return _wcsicmp(s.c_str() + (s.size() - suffix.size()), suffix.c_str()) == 0;
}

static std::wstring FileNameOf(const std::wstring& path) {
    size_t cut = path.find_last_of(L"\\/");
    return (cut == std::wstring::npos) ? path : path.substr(cut + 1);
}

// Is this URL one of our own rendered pages? The URL itself is not a reliable
// key - IE reports a local document as a bare path, may hand back a short 8.3
// name, a different case or a different percent-encoding - but the file name is
// ours: every render is MarkPeek_<pid>_<n>.html in the process temp directory.
// Without this, a page we failed to recognise was treated as a user file and
// opened in the default browser instead of the window (Windows Server 2019).
static bool IsOurTempPage(const std::wstring& url) {
    if (!StartsWithI(url, L"file:")) return false;
    wchar_t prefix[48];
    swprintf(prefix, 48, L"MarkPeek_%lu_", GetCurrentProcessId());
    std::wstring path;
    if (ResolvePathFromFileUrl(url, path)) {
        std::wstring name = FileNameOf(path);
        return StartsWithI(name, prefix) && EndsWithI(name, L".html");
    }
    // The URL could not be turned into a path (IE can hand back something
    // unusual); our pages are the only files named MarkPeek_<pid>_*.html.
    return url.find(prefix) != std::wstring::npos && EndsWithI(url, L".html");
}

// Our own rendered document? Comparing URLs alone is not enough: GetTempPathW
// can hand back a short 8.3 name (C:\Users\USER~1\AppData\Local\Temp\2)
// while IE reports the long path for the very same file, so the strings differ
// and everything keyed on them - anchor scrolling, scroll restore - was skipped
// in silence (Windows Server 2019, rc17).
static bool IsOwnDocumentUrl(const std::wstring& url) {
    if (url.empty()) return true;
    return SameUrl(url, g_tempUrl) || IsOurTempPage(url);
}

static void HandleLinkUrl(const std::wstring& rawUrl, bool allowFile) {
    std::wstring url = NormalizeUrl(rawUrl);
    if (url.empty()) return;
    if (StartsWithI(url, L"javascript:") || StartsWithI(url, L"data:")) return;

    if (allowFile && StartsWithI(url, L"file:")) {
        std::wstring path;
        if (!ResolvePathFromFileUrl(url, path)) {
            // Either the file is gone or the URL is a name we cannot decode;
            // say so with the readable name, not with the raw URL.
            std::wstring shown = BestEffortPathFromUrl(url);
            if (shown.empty()) shown = url;
            MpLog(L"missing: " + shown);
            SetStatus(L"Not found: " + shown);       // readable name, not the raw URL
            return;
        }
        if (SameUrl(FileUrlFor(path), g_tempUrl) || IsOurTempPage(url)) return;   // our own page
        if (IsMarkdownFile(path)) {
            std::wstring fragment;
            size_t hash = url.find(L'#');
            if (hash != std::wstring::npos) fragment = url.substr(hash + 1);
            PostOpen(path, fragment);
            return;
        }
        if (IsDangerousFile(path)) {
            SetStatus(L"Refused to run executable: " + path);
            return;
        }
        PostShell(path);
        return;
    }
    if (StartsWithI(url, L"http:") || StartsWithI(url, L"https:") ||
        StartsWithI(url, L"mailto:") || StartsWithI(url, L"ftp:")) {
        PostShell(url);
        return;
    }
    SetStatus(L"Blocked: " + url);
}

// Removes every temp render except the one on screen; failures stay on the
// list and are retried on the next DocumentComplete (IE may still hold them).
static void CleanupTempFiles() {
    std::vector<std::wstring> keep;
    keep.reserve(g_tempFiles.size());
    for (size_t i = 0; i < g_tempFiles.size(); i++) {
        const std::wstring& f = g_tempFiles[i];
        if (!g_tempHtmlPath.empty() && _wcsicmp(f.c_str(), g_tempHtmlPath.c_str()) == 0) {
            keep.push_back(f);
            continue;
        }
        if (!DeleteFileW(f.c_str())) keep.push_back(f);
    }
    g_tempFiles.swap(keep);
}

static void SetVariantBool(VARIANT* v, BOOL value) {
    if (!v) return;
    if (v->vt == (VT_BOOL | VT_BYREF) && v->pboolVal) {
        *v->pboolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    } else if (v->vt == VT_BOOL) {
        v->boolVal = value ? VARIANT_TRUE : VARIANT_FALSE;
    }
}

// DWebBrowserEvents2 declares URL/Headers/PostData/TargetFrameName as VARIANT*,
// so IDispatch::Invoke hands them over wrapped in VT_BYREF|VT_VARIANT. Without
// unwrapping, BeforeNavigate2 sees an empty URL and every navigation looks
// foreign (that is a blank window, not a missing feature).
static std::wstring VariantToWStr(const VARIANT& v) {
    if (v.vt == (VT_VARIANT | VT_BYREF) && v.pvarVal) return VariantToWStr(*v.pvarVal);
    if (v.vt == VT_BSTR && v.bstrVal) return std::wstring(v.bstrVal, SysStringLen(v.bstrVal));
    if (v.vt == (VT_BSTR | VT_BYREF) && v.pbstrVal && *v.pbstrVal) {
        BSTR b = *v.pbstrVal;
        return std::wstring(b, SysStringLen(b));
    }
    return std::wstring();
}

static IDispatch* VariantToDisp(const VARIANT& v) {
    if (v.vt == (VT_VARIANT | VT_BYREF) && v.pvarVal) return VariantToDisp(*v.pvarVal);
    if (v.vt == VT_DISPATCH) return v.pdispVal;
    if (v.vt == (VT_DISPATCH | VT_BYREF) && v.ppdispVal) return *v.ppdispVal;
    return NULL;
}

// Our own control, or a subframe / foreign browser object? Only a positively
// identified *other* IWebBrowser2 counts as foreign: treating an unknown
// dispatch as "not ours" would cancel our own document and leave the window
// empty, which is the worse failure.
static bool IsOwnBrowser(IDispatch* pDisp) {
    if (!pDisp || !g_wb) return true;
    if ((IDispatch*)g_wb == pDisp) return true;
    IWebBrowser2* wb = NULL;
    if (FAILED(pDisp->QueryInterface(IID_IWebBrowser2, (void**)&wb)) || !wb) return true;
    bool same = (wb == g_wb);
    wb->Release();
    return same;
}

// DWebBrowserEvents2 sink. Everything interesting happens in Invoke().
class BrowserEvents : public IDispatch {
public:
    BrowserEvents() : m_ref(1) {}
    virtual ~BrowserEvents() {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) {
        if (!ppv) return E_POINTER;
        *ppv = NULL;
        if (riid == IID_IUnknown || riid == IID_IDispatch) {
            *ppv = (IDispatch*)this;
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() { return ++m_ref; }
    STDMETHODIMP_(ULONG) Release() {
        ULONG r = --m_ref;
        if (r == 0) delete this;
        return r;
    }
    STDMETHODIMP GetTypeInfoCount(UINT* pctinfo) {
        if (pctinfo) *pctinfo = 0;
        return S_OK;
    }
    STDMETHODIMP GetTypeInfo(UINT, LCID, ITypeInfo** pp) {
        if (pp) *pp = NULL;
        return E_NOTIMPL;
    }
    STDMETHODIMP GetIDsOfNames(REFIID, LPOLESTR*, UINT, LCID, DISPID*) { return E_NOTIMPL; }
    STDMETHODIMP Invoke(DISPID dispIdMember, REFIID riid, LCID lcid, WORD wFlags,
                        DISPPARAMS* pDispParams, VARIANT* pVarResult,
                        EXCEPINFO* pExcepInfo, UINT* puArgErr);
private:
    ULONG m_ref;
};

static void AdviseBrowserEvents() {
    if (!g_wb || !g_events || g_cp) return;
    IConnectionPointContainer* cpc = NULL;
    if (FAILED(g_wb->QueryInterface(IID_IConnectionPointContainer, (void**)&cpc)) || !cpc) return;
    if (SUCCEEDED(cpc->FindConnectionPoint(DIID_DWebBrowserEvents2, &g_cp)) && g_cp)
        g_cp->Advise((IDispatch*)g_events, &g_sinkCookie);
    cpc->Release();
}

static void UnadviseBrowserEvents() {
    if (!g_cp) return;
    if (g_sinkCookie) g_cp->Unadvise(g_sinkCookie);
    g_cp->Release();
    g_cp = NULL;
    g_sinkCookie = 0;
}

STDMETHODIMP BrowserEvents::Invoke(DISPID dispIdMember, REFIID, LCID, WORD,
                                   DISPPARAMS* pDispParams, VARIANT*, EXCEPINFO*, UINT*) {
    if (!pDispParams || !pDispParams->rgvarg) return S_OK;
    VARIANT* a = pDispParams->rgvarg;      // arguments arrive in reverse order
    UINT n = pDispParams->cArgs;

    switch (dispIdMember) {
    case DISPID_BEFORENAVIGATE2: {
        if (n < 7) return S_OK;
        if (!IsOwnBrowser(VariantToDisp(a[6]))) {    // subframe: never let it run
            SetVariantBool(&a[0], TRUE);
            return S_OK;
        }
        std::wstring rawUrl = VariantToWStr(a[5]);
        std::wstring url = NormalizeUrl(rawUrl);
        std::wstring fragment;
        bool cancel = true;
        { wchar_t vt[16]; swprintf(vt, 16, L"%d", (int)a[5].vt);
          MpLog(std::wstring(L"BeforeNavigate2 vt=") + vt + L" url=" + rawUrl +
                (url == rawUrl ? L"" : L" -> " + url)); }
        bool own = SameUrl(url, g_tempUrl) || StartsWithI(url, L"about:") ||
                   IsOurTempPage(url);
        if (!own && StartsWithI(url, L"file:") &&         // belt and braces; our temp
            url.find(L"MarkPeek_") != std::wstring::npos) {  // name is always in it
            std::wstring p;
            if (ResolvePathFromFileUrl(url, p) && !g_tempHtmlPath.empty() &&
                _wcsicmp(p.c_str(), g_tempHtmlPath.c_str()) == 0) own = true;
        }
        if (own) {
            cancel = false;                          // our own document
        } else if (StartsWithI(url, L"javascript:") || StartsWithI(url, L"data:")) {
            cancel = true;
        } else if (IsFragmentOfCurrent(url, fragment)) {
            cancel = true;
            PostScrollToFragment(fragment);
        } else {
            HandleLinkUrl(url, true);
            cancel = true;
        }
        MpLog(std::wstring(L"nav: own=") + (own ? L"1" : L"0") +
              L" cancel=" + (cancel ? L"1" : L"0") + L" temp=" + g_tempUrl);
        if (cancel) SetVariantBool(&a[0], TRUE);
        return S_OK;
    }
    case DISPID_NEWWINDOW2: {
        if (n >= 1) {
            SetVariantBool(&a[0], TRUE);
            if (n >= 2 && a[1].vt == (VT_DISPATCH | VT_BYREF) && a[1].ppdispVal)
                *a[1].ppdispVal = NULL;
        }
        return S_OK;
    }
    case DISPID_NEWWINDOW3: {
        if (n >= 1) SetVariantBool(&a[0], TRUE);
        if (n >= 5 && a[4].vt == (VT_DISPATCH | VT_BYREF) && a[4].ppdispVal)
            *a[4].ppdispVal = NULL;
        if (n >= 3) HandleLinkUrl(VariantToWStr(a[2]), false);  // _blank: external only
        return S_OK;
    }
    case DISPID_DOCUMENTCOMPLETE:
        if (n >= 1) MpLog(L"DocumentComplete url=" + VariantToWStr(a[0]));
        if (n < 2 || IsOwnBrowser(VariantToDisp(a[1]))) {
            // Same as BeforeNavigate2: IE reports a local document as a bare
            // path, so normalise before comparing with g_tempUrl - otherwise
            // the pending anchor is silently dropped.
            std::wstring url = n >= 1 ? NormalizeUrl(VariantToWStr(a[0]))
                                      : std::wstring();
            CleanupTempFiles();
            // Scroll to the anchor the link asked for, but only for our own
            // document: a late DocumentComplete of the previous page must not
            // eat the fragment. The scroll itself is posted as well.
            if (!g_pendingFragment.empty() && IsOwnDocumentUrl(url)) {
                std::wstring fragment = g_pendingFragment;
                g_pendingFragment.clear();
                MpLog(L"scroll to #" + fragment);
                PostScrollToFragment(fragment);
            } else if (g_restoreScrollY > 0 && IsOwnDocumentUrl(url)) {
                MpLog(L"restore y=" + std::to_wstring(g_restoreScrollY));
                PostMessageW(g_hwnd, WM_APP_SCROLL_Y, 0, (LPARAM)g_restoreScrollY);
                g_restoreScrollY = -1;
            }
        }
        return S_OK;
    }
    return S_OK;
}

// ---------------------------------------------------------------------------
// Edit mode (WYSIWYG, same rendered document)

static bool PromptSaveIfDirty();
static void EnterEditMode();
static void LeaveEditMode();

static bool SaveCurrentFile() {
    if (!g_editing || g_currentPath.empty()) return false;
    // Last line of defence for "what is on screen is our render of
    // g_currentPath": if the control has navigated somewhere else (a navigation
    // that slipped past the sink), exporting that foreign document would
    // overwrite the user's file with a stranger's content. Refuse instead; F5
    // re-renders the file and makes the two match again.
    std::wstring locUrl;
    if (g_wb) {
        BSTR loc = NULL;
        if (SUCCEEDED(g_wb->get_LocationURL(&loc)) && loc) {
            locUrl.assign(loc, SysStringLen(loc));
            SysFreeString(loc);
        }
    }
    if (locUrl.empty() || !IsOwnDocumentUrl(locUrl)) {
        MessageBoxW(g_hwnd, L"The viewer shows a different document. Press F5 and try again.",
                    APP_NAME, MB_OK | MB_ICONWARNING);
        return false;
    }
    std::wstring mdW, errMsg;
    if (!JsExportMarkdown(mdW, errMsg)) {
        std::wstring msg = L"Could not convert the edited document back to Markdown.";
        if (!errMsg.empty()) msg += L"\n\nDetails: " + errMsg;
        MessageBoxW(g_hwnd, msg.c_str(), APP_NAME, MB_OK | MB_ICONERROR);
        return false;
    }
    std::string utf8 = WideToUtf8(mdW.c_str(), (int)mdW.size());
    std::ofstream out(g_currentPath.c_str(), std::ios::binary | std::ios::trunc);
    if (!out) {
        MessageBoxW(g_hwnd, (L"Could not write file:\n" + g_currentPath).c_str(),
                    APP_NAME, MB_OK | MB_ICONERROR);
        return false;
    }
    out.write(utf8.data(), (std::streamsize)utf8.size());
    out.close();
    g_dirty = false;
    UpdateTitle();
    SetStatus(L"Saved");
    return true;
}

static bool PromptSaveIfDirty() {
    if (!g_editing || !g_dirty) return true;
    int r = MessageBoxW(g_hwnd, L"Save changes to the document?", APP_NAME,
                        MB_YESNOCANCEL | MB_ICONQUESTION);
    if (r == IDYES) return SaveCurrentFile();
    return r == IDNO;
}

static void EnterEditMode() {
    if (g_editing) return;
    if (g_currentPath.empty()) {
        SendMessageW(g_hwnd, WM_COMMAND, IDM_OPEN, 0);
        if (g_currentPath.empty()) return;
    }
    if (!JsEval(L"__mpSetMode(true);")) {
        SetStatus(L"Document not ready yet - try again in a moment");
        return;
    }
    g_editing = true;
    g_dirty = false;
    if (!g_dirtyTimer) g_dirtyTimer = SetTimer(g_hwnd, DIRTY_TIMER_ID, DIRTY_POLL_MS, NULL);
    UpdateTitle();
    SetStatus(L"Editing - Ctrl+S to save, Ctrl+E to preview (WYSIWYG)");
}

static void LeaveEditMode() {
    if (!g_editing) return;
    JsEval(L"__mpSetMode(false);");
    g_editing = false;
    if (g_dirtyTimer) {
        KillTimer(g_hwnd, g_dirtyTimer);
        g_dirtyTimer = 0;
    }
    UpdateTitle();
    SetStatus(L"Preview - Ctrl+E to edit, Ctrl+S to save");
}

// IE on the target build ignores <base href> for relative links: they resolve
// against the temp copy in %TEMP% instead of the directory of the source file.
// Make every relative href/src absolute and keep the original value in
// data-mp-href / data-mp-src, so Ctrl+E -> Ctrl+S still writes relative paths
// back into the .md source.
static void AbsolutizeRefs(std::string& html, const std::wstring& dir) {
    if (dir.empty()) return;
    static const char* const kAttr[2] = { "href=\"", "src=\"" };
    static const char* const kData[2] = { " data-mp-href=\"", " data-mp-src=\"" };
    for (int a = 0; a < 2; a++) {
        std::string needle = kAttr[a];
        size_t pos = 0;
        while ((pos = html.find(needle, pos)) != std::string::npos) {
            size_t start = pos + needle.size();
            size_t end = html.find('"', start);
            if (end == std::string::npos) break;
            std::string val = html.substr(start, end - start);
            if (val.empty() || val[0] == '#' || val[0] == '/' ||
                val.rfind("//", 0) == 0 || val.find(':') != std::string::npos) {
                pos = end + 1;                 // fragment, absolute or scheme
                continue;
            }
            std::wstring rel = Utf8ToWide(PercentDecodeBytes(val));
            std::wstring full = dir + rel;
            wchar_t canon[2048];
            std::wstring abs = PathCanonicalizeW(canon, full.c_str()) ? canon : full;
            std::string repl = needle + WideToUtf8(FileUrlFor(abs).c_str()) + "\"" +
                               kData[a] + val + "\"";
            html.replace(pos, end - pos + 1, repl);
            pos += repl.size();
        }
    }
}

static std::wstring AbsolutePath(const std::wstring& path) {
    wchar_t buf[1024];
    DWORD n = GetFullPathNameW(path.c_str(), 1024, buf, NULL);
    if (n == 0 || n >= 1024) return path;
    return std::wstring(buf, (size_t)n);
}

static bool OpenFile(const std::wstring& pathIn) {
    // A relative path (command line, shortcut) makes DirOf() empty, which drops
    // the <base> and silently resolves every link against %TEMP%.
    std::wstring path = AbsolutePath(pathIn);
    if (_wcsicmp(path.c_str(), g_currentPath.c_str()) != 0)
        g_restoreScrollY = -1;            // only a re-read of the same file restores
    if (g_editing) LeaveEditMode();       // keep the document; we navigate anyway
    if (!FileExists(path)) {
        std::wstring msg = L"File not found:\n" + path;
        MessageBoxW(g_hwnd, msg.c_str(), APP_NAME, MB_OK | MB_ICONWARNING);
        return false;
    }
    std::string md = ReadFileUtf8(path);
    std::string body;
    if (!MdToHtml(md, body)) body = "<p><em>(render error)</em></p>";

    std::wstring dir = DirOf(path);
    AbsolutizeRefs(body, dir);            // <base> is not honoured by this IE
    std::string baseUrl = BaseUrlFor(dir);
    MpLog(L"OpenFile " + path + L" | base=" + Utf8ToWide(baseUrl));
    std::wstring name = BaseName(path);
    std::string html = BuildHtml(body, name, dir, baseUrl);

    g_currentPath = path;
    g_baseUrl = Utf8ToWide(baseUrl);
    g_dirty = false;
    ShowHtml(html);
    UpdateTitle();

    int lines = 0;
    for (char c : md) if (c == '\n') lines++;
    wchar_t st[2600];
    swprintf(st, 2600, L"%s   |   %d lines", path.c_str(), lines);
    SetStatus(st);
    return true;
}

// ---------------------------------------------------------------------------
// History of opened files (Back / Forward)

static std::vector<std::wstring> g_history;
static std::vector<long> g_histScroll;  // scroll offset per entry, same indices
static size_t g_histPos = 0;          // index of the document on screen

// Opens a file and records it in the history. Used by everything that is a
// user-visible transition (link click, Ctrl+O, drag & drop, command line);
// OpenFile() itself only renders and never touches the history, so Reload and
// re-renders after leaving edit mode stay out of it.
static bool NavigateTo(const std::wstring& path) {
    long leaveY = CurrentScrollY();                    // read before the document goes
    if (!OpenFile(path)) return false;
    if (!g_history.empty() && g_histPos < g_history.size() &&
        _wcsicmp(g_history[g_histPos].c_str(), g_currentPath.c_str()) == 0)
        return true;                                   // same file: no duplicate
    if (g_histPos + 1 < g_history.size())              // drop the forward tail
        g_history.erase(g_history.begin() + (g_histPos + 1), g_history.end());
    if (g_histPos + 1 < g_histScroll.size())
        g_histScroll.erase(g_histScroll.begin() + (g_histPos + 1), g_histScroll.end());
    if (!g_history.empty() && g_histPos < g_histScroll.size())
        g_histScroll[g_histPos] = leaveY;              // where the user was
    g_history.push_back(g_currentPath);
    g_histScroll.push_back(0);
    g_histPos = g_history.size() - 1;
    return true;
}

// Back/Forward only move through the recorded history; they never add to it.
// Both directions remember where the user was in the document they leave and
// put the view back where it was in the document they enter.
static void HistoryBack() {
    if (g_history.empty() || g_histPos == 0) return;
    if (g_editing && !PromptSaveIfDirty()) return;         // cancelled: stay here
    if (g_histPos < g_histScroll.size()) g_histScroll[g_histPos] = CurrentScrollY();
    size_t target = g_histPos - 1;
    long restoreY = target < g_histScroll.size() ? g_histScroll[target] : 0;
    MpLog(L"back: from " + std::to_wstring(g_histPos) + L" to " +
          std::to_wstring(target) + L" restore y=" + std::to_wstring(restoreY));
    if (OpenFile(g_history[target])) {
        g_histPos = target;
        if (restoreY > 0) g_restoreScrollY = restoreY;     // applied on load
    }
}

static void HistoryForward() {
    if (g_history.empty() || g_histPos + 1 >= g_history.size()) return;
    if (g_editing && !PromptSaveIfDirty()) return;         // cancelled: stay here
    if (g_histPos < g_histScroll.size()) g_histScroll[g_histPos] = CurrentScrollY();
    size_t target = g_histPos + 1;
    long restoreY = target < g_histScroll.size() ? g_histScroll[target] : 0;
    MpLog(L"forward: from " + std::to_wstring(g_histPos) + L" to " +
          std::to_wstring(target) + L" restore y=" + std::to_wstring(restoreY));
    if (OpenFile(g_history[target])) {
        g_histPos = target;
        if (restoreY > 0) g_restoreScrollY = restoreY;     // applied on load
    }
}

static void ShowWelcome() {
    const wchar_t* welcome =
        L"# Welcome to MarkPeek\n\n"
        L"A minimal, Typora-style Markdown viewer & editor for Windows.\n\n"
        L"## Get started\n\n"
        L"- Press **Ctrl+O** or drag & drop a `.md` file into this window\n"
        L"- Press **Ctrl+E** to edit right in the rendered view (WYSIWYG)\n"
        L"- While editing, **Ctrl+S** saves; **Ctrl+A**, **Ctrl+C/V/X/Z** and other\n"
        L"  shortcuts work in any keyboard layout\n"
        L"- Right-click a `.md` file in Explorer -> **Open with** -> MarkPeek\n\n"
        L"## Features\n\n"
        L"- Clean, Typora-like design\n"
        L"- CommonMark + GitHub tables, task lists, strikethrough\n"
        L"- UTF-8 / UTF-16 files\n"
        L"- Portable: no installation, no dependencies\n\n"
        L"> Tip: use *File -> Set as default viewer for .md* to open `.md` files from Explorer.";
    std::string md = WideToUtf8(welcome);
    std::string body;
    MdToHtml(md, body);
    std::string html = BuildHtml(body, L"Welcome", L"", std::string());
    g_currentPath.clear();
    g_baseUrl.clear();
    g_dirty = false;
    ShowHtml(html);
    SetWindowTextW(g_hwnd, (std::wstring(APP_NAME) + L" - drop or open a Markdown file").c_str());
    SetStatus(L"Ready - open a .md file (Ctrl+O) or drop it here");
}

// ---------------------------------------------------------------------------
// Registry: IE document mode for this exe (best CSS on Win7/10)

static void SetIeEmulation() {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    const wchar_t* name = wcsrchr(exe, L'\\');
    name = name ? name + 1 : exe;
    HKEY key = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Internet Explorer\\Main\\FeatureControl\\FEATURE_BROWSER_EMULATION",
            0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) == ERROR_SUCCESS) {
        DWORD v = 11001;  // IE11 edge mode; clamps down on older IE versions
        RegSetValueExW(key, name, 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
        RegCloseKey(key);
    }
}

// ---------------------------------------------------------------------------
// .md file association (per-user, no admin needed)

static void RegWriteString(HKEY root, const wchar_t* subkey, const wchar_t* name,
                           const std::wstring& value) {
    HKEY key = NULL;
    if (RegCreateKeyExW(root, subkey, 0, NULL, 0, KEY_SET_VALUE, NULL, &key, NULL) == ERROR_SUCCESS) {
        RegSetValueExW(key, name, 0, REG_SZ, (const BYTE*)value.c_str(),
                       (DWORD)((value.size() + 1) * sizeof(wchar_t)));
        RegCloseKey(key);
    }
}

static bool IsOurAssoc() {
    HKEY key = NULL;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\.md", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        wchar_t buf[64] = {0};
        DWORD sz = sizeof(buf);
        LONG r = RegQueryValueExW(key, L"", NULL, NULL, (BYTE*)buf, &sz);
        RegCloseKey(key);
        return r == ERROR_SUCCESS && wcscmp(buf, L"MarkPeek.md") == 0;
    }
    return false;
}

static void SetAssociation(bool on) {
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(NULL, exe, MAX_PATH);
    std::wstring exeStr = exe;
    if (on) {
        RegWriteString(HKEY_CURRENT_USER, L"Software\\Classes\\.md", L"", L"MarkPeek.md");
        RegWriteString(HKEY_CURRENT_USER, L"Software\\Classes\\MarkPeek.md", L"", L"Markdown Document");
        RegWriteString(HKEY_CURRENT_USER, L"Software\\Classes\\MarkPeek.md\\DefaultIcon", L"",
                       exeStr + L",0");
        RegWriteString(HKEY_CURRENT_USER, L"Software\\Classes\\MarkPeek.md\\shell\\open\\command", L"",
                       L"\"" + exeStr + L"\" \"%1\"");
        RegWriteString(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\MarkPeek.exe\\shell\\open\\command", L"",
                       L"\"" + exeStr + L"\" \"%1\"");
        MessageBoxW(g_hwnd, L"MarkPeek is now the default viewer for .md files (current user).",
                    APP_NAME, MB_OK | MB_ICONINFORMATION);
    } else {
        SHDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Classes\\MarkPeek.md");
        if (IsOurAssoc())
            SHDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Classes\\.md");
        SHDeleteKeyW(HKEY_CURRENT_USER, L"Software\\Classes\\Applications\\MarkPeek.exe");
        MessageBoxW(g_hwnd, L".md association removed.", APP_NAME, MB_OK | MB_ICONINFORMATION);
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
}

// ---------------------------------------------------------------------------
// WebBrowser control host (IOleClientSite / IOleInPlaceSite / IOleInPlaceFrame
// / IOleControlSite) — classic EXEBrowser pattern.

class BrowserSite : public IOleClientSite, public IOleInPlaceSite,
                    public IOleInPlaceFrame, public IOleControlSite {
public:
    BrowserSite(HWND hwnd) : m_ref(1), m_hwnd(hwnd) {}

    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) {
        if (!ppv) return E_POINTER;
        *ppv = NULL;
        if (riid == IID_IUnknown || riid == IID_IOleClientSite) *ppv = (IOleClientSite*)this;
        else if (riid == IID_IOleInPlaceSite) *ppv = (IOleInPlaceSite*)this;
        else if (riid == IID_IOleInPlaceFrame || riid == IID_IOleInPlaceUIWindow) *ppv = (IOleInPlaceFrame*)this;
        else if (riid == IID_IOleControlSite) *ppv = (IOleControlSite*)this;
        else return E_NOINTERFACE;
        AddRef();
        return S_OK;
    }
    STDMETHODIMP_(ULONG) AddRef() { return ++m_ref; }
    STDMETHODIMP_(ULONG) Release() {
        ULONG r = --m_ref;
        if (r == 0) delete this;
        return r;
    }

    // IOleClientSite
    STDMETHODIMP SaveObject() { return E_NOTIMPL; }
    STDMETHODIMP GetMoniker(DWORD, DWORD, IMoniker** ppMk) { if (ppMk) *ppMk = NULL; return E_NOTIMPL; }
    STDMETHODIMP GetContainer(IOleContainer** ppC) { if (ppC) *ppC = NULL; return E_NOINTERFACE; }
    STDMETHODIMP ShowObject() { return S_OK; }
    STDMETHODIMP OnShowWindow(BOOL) { return S_OK; }
    STDMETHODIMP RequestNewObjectLayout() { return E_NOTIMPL; }

    // IOleInPlaceSite / IOleWindow
    STDMETHODIMP GetWindow(HWND* phwnd) { if (phwnd) *phwnd = m_hwnd; return S_OK; }
    STDMETHODIMP ContextSensitiveHelp(BOOL) { return E_NOTIMPL; }
    STDMETHODIMP CanInPlaceActivate() { return S_OK; }
    STDMETHODIMP OnInPlaceActivate() { return S_OK; }
    STDMETHODIMP OnUIActivate() { return S_OK; }
    STDMETHODIMP GetWindowContext(IOleInPlaceFrame** ppFrame, IOleInPlaceUIWindow** ppDoc,
                                  LPRECT prcPos, LPRECT prcClip,
                                  LPOLEINPLACEFRAMEINFO pFrameInfo) {
        if (ppFrame) { *ppFrame = (IOleInPlaceFrame*)this; AddRef(); }
        if (ppDoc) *ppDoc = NULL;
        if (prcPos) GetClientRect(m_hwnd, prcPos);
        if (prcClip) GetClientRect(m_hwnd, prcClip);
        if (pFrameInfo) {
            pFrameInfo->cb = sizeof(OLEINPLACEFRAMEINFO);
            pFrameInfo->fMDIApp = FALSE;
            pFrameInfo->hwndFrame = m_hwnd;
            pFrameInfo->haccel = NULL;
            pFrameInfo->cAccelEntries = 0;
        }
        return S_OK;
    }
    STDMETHODIMP Scroll(SIZE) { return E_NOTIMPL; }
    STDMETHODIMP OnUIDeactivate(BOOL) { return S_OK; }
    STDMETHODIMP OnInPlaceDeactivate() { return S_OK; }
    STDMETHODIMP DiscardUndoState() { return E_NOTIMPL; }
    STDMETHODIMP DeactivateAndUndo() { return E_NOTIMPL; }
    STDMETHODIMP OnPosRectChange(LPCRECT) { return S_OK; }

    // IOleInPlaceFrame / IOleInPlaceUIWindow
    STDMETHODIMP GetBorder(LPRECT) { return E_NOTIMPL; }
    STDMETHODIMP RequestBorderSpace(LPCBORDERWIDTHS) { return E_NOTIMPL; }
    STDMETHODIMP SetBorderSpace(LPCBORDERWIDTHS) { return E_NOTIMPL; }
    STDMETHODIMP SetActiveObject(IOleInPlaceActiveObject*, LPCOLESTR) { return S_OK; }
    STDMETHODIMP InsertMenus(HMENU, LPOLEMENUGROUPWIDTHS) { return E_NOTIMPL; }
    STDMETHODIMP SetMenu(HMENU, HOLEMENU, HWND) { return S_OK; }
    STDMETHODIMP RemoveMenus(HMENU) { return E_NOTIMPL; }
    STDMETHODIMP SetStatusText(LPCOLESTR) { return S_OK; }
    STDMETHODIMP EnableModeless(BOOL) { return S_OK; }
    STDMETHODIMP TranslateAccelerator(LPMSG, WORD) { return E_NOTIMPL; }

    // IOleControlSite
    STDMETHODIMP OnControlInfoChanged() { return S_OK; }
    STDMETHODIMP LockInPlaceActive(BOOL) { return S_OK; }
    STDMETHODIMP GetExtendedControl(IDispatch** ppDisp) { if (ppDisp) *ppDisp = NULL; return E_NOTIMPL; }
    STDMETHODIMP TransformCoords(POINTL*, POINTF*, DWORD) { return E_NOTIMPL; }
    STDMETHODIMP TranslateAccelerator(LPMSG, DWORD) { return E_NOTIMPL; }
    STDMETHODIMP OnFocus(BOOL) { return S_OK; }
    STDMETHODIMP ShowPropertyFrame() { return E_NOTIMPL; }

private:
    ULONG m_ref;
    HWND m_hwnd;
};

static BrowserSite* g_site = NULL;

static void CreateBrowser(HWND hwnd) {
    g_site = new BrowserSite(hwnd);
    HRESULT hr = CoCreateInstance(CLSID_WebBrowser, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IWebBrowser2, (void**)&g_wb);
    if (FAILED(hr) || !g_wb) return;
    IOleObject* ole = NULL;
    g_wb->QueryInterface(IID_IOleObject, (void**)&ole);
    if (ole) {
        ole->SetClientSite((IOleClientSite*)g_site);
        RECT rc;
        GetClientRect(hwnd, &rc);
        ole->DoVerb(OLEIVERB_INPLACEACTIVATE, NULL, (IOleClientSite*)g_site, 0, hwnd, &rc);
        ole->Release();
    }
    IOleWindow* ow = NULL;
    g_wb->QueryInterface(IID_IOleWindow, (void**)&ow);
    if (ow) {
        ow->GetWindow(&g_hwndBrowser);
        ow->Release();
    }
    g_wb->put_Left(0);
    g_wb->put_Top(0);
    g_wb->put_Visible(TRUE);
    g_wb->QueryInterface(IID_IOleInPlaceActiveObject, (void**)&g_pioipa);

    // The sink must be in place before the first navigation: it allows our own
    // temp document through and cancels everything else.
    g_events = new BrowserEvents();
    AdviseBrowserEvents();
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE:
        g_hwndStatus = CreateStatusWindowW(WS_CHILD | WS_VISIBLE | SBARS_SIZEGRIP,
                                           L"", hwnd, IDC_STATUS);
        DragAcceptFiles(hwnd, TRUE);
        CreateBrowser(hwnd);
        return 0;

    case WM_SIZE:
        if (g_hwndBrowser) {
            RECT rc;
            GetClientRect(hwnd, &rc);
            if (g_hwndStatus) {
                SendMessageW(g_hwndStatus, WM_SIZE, 0, 0);
                RECT sr;
                GetWindowRect(g_hwndStatus, &sr);
                rc.bottom -= (sr.bottom - sr.top);
            }
            SetWindowPos(g_hwndBrowser, NULL, 0, 0, rc.right, rc.bottom, SWP_NOZORDER);
        }
        return 0;

    case WM_INITMENUPOPUP: {
        HMENU m = (HMENU)wParam;
        if (m) {
            EnableMenuItem(m, IDM_BACK,
                           MF_BYCOMMAND | (g_histPos > 0 ? MF_ENABLED : MF_GRAYED));
            EnableMenuItem(m, IDM_FORWARD,
                           MF_BYCOMMAND | (g_histPos + 1 < g_history.size() ? MF_ENABLED : MF_GRAYED));
        }
        return 0;
    }

    case WM_TIMER:
        if (wParam == DIRTY_TIMER_ID && g_editing) {
            if (JsGetDirty()) {
                g_dirty = true;
                UpdateTitle();
                JsEval(L"__mpClearDirty();");
            }
        }
        return 0;

    case WM_DROPFILES: {
        HDROP hDrop = (HDROP)wParam;
        wchar_t buf[MAX_PATH];
        if (DragQueryFileW(hDrop, 0, buf, MAX_PATH) > 0) {
            if (g_editing && !PromptSaveIfDirty()) break;
            NavigateTo(buf);
        }
        DragFinish(hDrop);
        return 0;
    }

    case WM_APP_OPEN_FILE: {
        // Posted by the sink when a link points at another markdown file. The
        // request is owned by the handler; the document is opened here, from the
        // message loop, never from inside Invoke().
        OpenRequest* req = (OpenRequest*)lParam;
        if (!req) return 0;
        std::wstring path = req->path;
        std::wstring fragment = req->fragment;
        delete req;
        if (g_editing && !PromptSaveIfDirty()) return 0;   // cancelled: stay here
        g_pendingFragment = fragment;                      // applied on load
        if (!NavigateTo(path)) g_pendingFragment.clear();
        return 0;
    }

    case WM_APP_SCROLL_Y: {
        long y = (long)lParam;
        if (y > 0) {
            std::wstring js = L"__mpScrollToY(" + std::to_wstring(y) + L");";
            JsEval(js.c_str());
        }
        return 0;
    }

    case WM_APP_SCROLL_FRAGMENT: {
        // Deferred scroll: execScript must not run inside the sink.
        std::wstring* p = (std::wstring*)lParam;
        if (!p) return 0;
        std::wstring fragment = *p;
        delete p;
        ScrollToFragment(fragment);
        return 0;
    }

    case WM_APP_SHELL: {
        // Deferred ShellExecute: same reason (it can pump messages itself).
        std::wstring* p = (std::wstring*)lParam;
        if (!p) return 0;
        std::wstring target = *p;
        delete p;
        OpenWithShell(target);
        return 0;
    }

    case WM_CLOSE:
        if (g_editing && !PromptSaveIfDirty()) return 0;   // cancelled
        DestroyWindow(hwnd);
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case IDM_OPEN: {
            if (g_editing && !PromptSaveIfDirty()) return 0;
            wchar_t file[MAX_PATH] = {0};
            OPENFILENAMEW ofn;
            ZeroMemory(&ofn, sizeof(ofn));
            ofn.lStructSize = sizeof(ofn);
            ofn.hwndOwner = hwnd;
            ofn.lpstrFilter =
                L"Markdown files (*.md;*.markdown;*.txt)\0*.md;*.markdown;*.txt\0"
                L"All files (*.*)\0*.*\0";
            ofn.lpstrFile = file;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_HIDEREADONLY;
            if (GetOpenFileNameW(&ofn)) {
                LeaveEditMode();
                NavigateTo(file);
            }
            return 0;
        }
        case IDM_RELOAD:
            if (g_editing && !PromptSaveIfDirty()) return 0;
            if (!g_currentPath.empty()) OpenFile(g_currentPath);
            return 0;
        case IDM_BACK:
            HistoryBack();
            return 0;
        case IDM_FORWARD:
            HistoryForward();
            return 0;
        case IDM_EDIT:
            if (g_editing) {
                if (!PromptSaveIfDirty()) return 0;      // cancelled
                long y = CurrentScrollY();               // keep the place: the
                MpLog(L"edit exit: y=" + std::to_wstring(y));
                if (y > 0) g_restoreScrollY = y;         // re-read starts at the top
                LeaveEditMode();
                // Always re-render from the file: after a save the document on
                // disk can differ from the DOM (markdown typed as text only
                // becomes a link/heading when it is parsed again), and if the
                // user chose not to save, the edits are dropped as before.
                if (!g_currentPath.empty()) OpenFile(g_currentPath);
            } else {
                EnterEditMode();
            }
            return 0;
        case IDM_SAVE:
            if (g_editing) SaveCurrentFile();
            else { EnterEditMode(); SaveCurrentFile(); }
            return 0;
        case IDM_ASSOC:
            SetAssociation(true);
            return 0;
        case IDM_UNASSOC:
            SetAssociation(false);
            return 0;
        case IDM_EXIT:
            DestroyWindow(hwnd);
            return 0;
        case IDM_ABOUT:
            MessageBoxW(hwnd,
                L"MarkPeek " APP_VERSION L"\n"
                L"A minimal Typora-style Markdown viewer & editor.\n\n"
                L"Rendered with md4c + embedded IE (MSHTML).\n"
                L"MIT License. Windows 7 / 10, portable.",
                APP_NAME, MB_OK | MB_ICONINFORMATION);
            return 0;
        }
        return 0;

    case WM_DESTROY:
        // Detach the sink before the control goes away: otherwise IE calls
        // back into a freed object while shutting down.
        UnadviseBrowserEvents();
        if (g_events) {
            g_events->Release();
            g_events = NULL;
        }
        if (g_wb) {
            g_wb->Stop();
            g_wb->Release();
            g_wb = NULL;
        }
        if (g_pioipa) {
            g_pioipa->Release();
            g_pioipa = NULL;
        }
        if (g_site) {
            g_site->Release();
            g_site = NULL;
        }
        if (g_dirtyTimer) {
            KillTimer(hwnd, g_dirtyTimer);
            g_dirtyTimer = 0;
        }
        if (!g_tempHtmlPath.empty()) {
            DeleteFileW(g_tempHtmlPath.c_str());
            g_tempHtmlPath.clear();
        }
        for (size_t i = 0; i < g_tempFiles.size(); i++) DeleteFileW(g_tempFiles[i].c_str());
        g_tempFiles.clear();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
    SetIeEmulation();
    OleInitialize(NULL);

    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_BAR_CLASSES;
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc;
    ZeroMemory(&wc, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_ICON1));
    wc.hIconSm = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_ICON1));
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"MarkPeekWindow";
    if (!RegisterClassExW(&wc)) return 1;

    HMENU menu = CreateMenu();
    HMENU fileMenu = CreatePopupMenu();
    AppendMenuW(fileMenu, MF_STRING, IDM_OPEN, L"&Open...\tCtrl+O");
    AppendMenuW(fileMenu, MF_STRING, IDM_RELOAD, L"&Reload\tF5");
    AppendMenuW(fileMenu, MF_STRING, IDM_BACK, L"&Back\tAlt+Left, BkSp");
    AppendMenuW(fileMenu, MF_STRING, IDM_FORWARD, L"&Forward\tAlt+Right");
    AppendMenuW(fileMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(fileMenu, MF_STRING, IDM_EDIT, L"&Edit / Preview\tCtrl+E");
    AppendMenuW(fileMenu, MF_STRING, IDM_SAVE, L"&Save\tCtrl+S");
    AppendMenuW(fileMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(fileMenu, MF_STRING, IDM_ASSOC, L"Set as default viewer for &MD files");
    AppendMenuW(fileMenu, MF_STRING, IDM_UNASSOC, L"&Remove MD association");
    AppendMenuW(fileMenu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(fileMenu, MF_STRING, IDM_EXIT, L"E&xit");
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)fileMenu, L"&File");
    HMENU helpMenu = CreatePopupMenu();
    AppendMenuW(helpMenu, MF_STRING, IDM_ABOUT, L"&About");
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)helpMenu, L"&Help");

    g_hwnd = CreateWindowExW(0, L"MarkPeekWindow", APP_NAME, WS_OVERLAPPEDWINDOW,
                             CW_USEDEFAULT, CW_USEDEFAULT, 960, 720,
                             NULL, menu, hInst, NULL);
    if (!g_hwnd) return 1;

    ACCEL accels[] = {
        { FCONTROL | FVIRTKEY, 'O', IDM_OPEN },
        { FVIRTKEY, VK_F5, IDM_RELOAD },
        { FCONTROL | FVIRTKEY, 'E', IDM_EDIT },
        { FCONTROL | FVIRTKEY, 'S', IDM_SAVE },
        { FALT | FVIRTKEY, VK_LEFT, IDM_BACK },
        { FALT | FVIRTKEY, VK_RIGHT, IDM_FORWARD },
    };
    HACCEL hAccel = CreateAcceleratorTableW(accels, 6);

    int nArgs = 0;
    // -d (undocumented) keeps a trace in %TEMP%\MarkPeek.log; without it the
    // program writes nothing. Any other non-switch argument is the file to open.
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &nArgs);
    std::wstring initial;
    if (argv) {
        for (int i = 1; i < nArgs; i++) {
            std::wstring a = argv[i];
            if (a == L"-d" || a == L"/d" || a == L"--debug") { g_logEnabled = true; continue; }
            if (initial.empty() && !a.empty() && a[0] != L'-') initial = a;
        }
        LocalFree(argv);
    }
    MpLog(L"=== MarkPeek build " MP_BUILD_TAG L" ===");

    ShowWindow(g_hwnd, nCmdShow);
    UpdateWindow(g_hwnd);

    if (!initial.empty() && FileExists(initial))
        NavigateTo(initial);
    else
        ShowWelcome();

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        // Backspace goes back in the preview, the way IE did it. In edit mode
        // the key must reach the contenteditable, and with a modifier held it
        // belongs to someone else (Shift+Backspace is not claimed here).
        if (msg.message == WM_KEYDOWN && msg.wParam == VK_BACK && !g_editing &&
            GetKeyState(VK_CONTROL) >= 0 && GetKeyState(VK_MENU) >= 0 &&
            GetKeyState(VK_SHIFT) >= 0) {
            HistoryBack();
            continue;
        }
        // Ctrl+P formats the block under the caret from its leading marker
        // ("## " -> heading, "* " -> bullet, "1. " -> numbered list). It is an
        // explicit key on purpose: a typing rule fired mid-word and moved the
        // caret. VK_P is layout independent, so this works in RU too.
        if (g_editing && msg.message == WM_KEYDOWN && msg.wParam == 'P' &&
            GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) >= 0 &&
            GetKeyState(VK_SHIFT) >= 0) {
            JsEval(L"__mpFormatBlock();");
            std::wstring fr;
            if (GetBodyAttribute(L"data-mp-rule", fr)) MpLog(L"format: " + fr);
            continue;
        }
        if (!TranslateAcceleratorW(g_hwnd, hAccel, &msg)) {
            // Always offer the message to the control: MSHTML handles its
            // accelerators (Ctrl+C/V/X/Z/A, Shift+Del) in
            // IOleInPlaceActiveObject::TranslateAccelerator, not in its window
            // procedure - skipping it in edit mode is why the clipboard keys
            // did nothing there while plain typing still worked.
            BOOL handled = FALSE;
            if (g_pioipa)
                handled = (g_pioipa->TranslateAccelerator(&msg) == S_OK);
            if (!handled) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
    }

    if (hAccel) DestroyAcceleratorTable(hAccel);
    OleUninitialize();
    return (int)msg.wParam;
}
