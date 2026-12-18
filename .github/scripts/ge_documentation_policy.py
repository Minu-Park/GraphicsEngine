"""Offline checks for simple Markdown links/anchors, not a full GFM renderer."""

import html
import posixpath
import re
import unicodedata
from collections.abc import Callable, Iterator
from html.parser import HTMLParser
from urllib.parse import unquote, urlsplit

DESTINATION = r'(?:<([^>\n]+)>|([^\s()<>]+))'
INLINE = re.compile(r'(?<!\\)\[[^\]\n]+\]\(\s*' + DESTINATION + r'(?:\s+["\'][^"\'\n]*["\'])?\s*\)')
REFERENCE = re.compile(r'^ {0,3}\[[^\]\n]+\]:\s*' + DESTINATION)
CODE = re.compile(r'(`+).*?\1')
FENCE = re.compile(r'^ {0,3}(`{3,}|~{3,})(.*)$')
CONFLICT = re.compile(r'^(?:<{7}|>{7})(?:\s|$)')
ATX = re.compile(r'^ {0,3}#{1,6}[ \t]+(.+?)\s*$')
SETEXT = re.compile(r'^ {0,3}(?:=+|-+)[ \t]*$')
HEADING_LINK = re.compile(r'!?\[([^\]]+)\](?:\([^)]*\)|\[[^\]]*\])')
TAG = re.compile(r'</?[A-Za-z][^>]*>')
EMPHASIS = re.compile(r'(?<!\w)(_{1,3})(?=\S)(.+?)(?<=\S)\1(?!\w)')


def mask_html_comments(line: str, active: bool) -> tuple[str, bool]:
    """Mask comment text without interpreting inline code as an opener."""
    out = []
    position = 0
    while position < len(line):
        if active:
            end = line.find("-->", position)
            limit = len(line) if end < 0 else end + 3
            out.append(" " * (limit - position))
            position = limit
            active = end < 0
        else:
            opener = line.find("<!--", position)
            if opener < 0:
                out.append(line[position:])
                break
            for code in CODE.finditer(line, position):
                if opener < code.start():
                    break
                if opener < code.end():
                    opener = line.find("<!--", code.end())
                    if opener < 0:
                        return "".join(out) + line[position:], False
            out.append(line[position:opener])
            position = opener
            active = True
    return "".join(out), active


def prose(text: str) -> Iterator[tuple[int, str]]:
    """Keep line numbers while omitting fenced/indented code and HTML comments."""
    fence = ""
    comment = False
    for number, line in enumerate(text.splitlines(), 1):
        marker = FENCE.match(line)
        if fence:
            if marker and marker[1].startswith(fence) and not marker[2].strip(" \t"):
                fence = ""
            yield number, ""
        # CommonMark §4.5: a backtick opener's info string cannot itself
        # contain a backtick, so a leading inline code span stays prose.
        elif not comment and marker and (marker[1][0] == "~" or "`" not in marker[2]):
            fence = marker[1]
            yield number, ""
        elif not comment and line.startswith(("    ", "\t")):
            yield number, ""
        else:
            visible, comment = mask_html_comments(line, comment)
            yield number, visible


def slug(title: str) -> str:
    title = HEADING_LINK.sub(r"\1", title)
    title = TAG.sub("", title)
    title = EMPHASIS.sub(r"\2", title)
    title = html.unescape(title).strip().lower()
    return "".join(
        "-" if c == " " else c
        for c in title
        if c in " _-" or unicodedata.category(c)[0] in "LMN"
    )


class ExplicitAnchors(HTMLParser):
    def __init__(self) -> None:
        super().__init__()
        self.names: set[str] = set()

    def handle_starttag(self, tag, attrs) -> None:
        if tag == "a":
            self.names.update(value for key, value in attrs if key in {"id", "name"} and value)


def markdown_anchors(data: bytes) -> set[str]:
    explicit = ExplicitAnchors()
    generated: set[str] = set()
    next_suffix: dict[str, int] = {}
    previous = ""
    for _, line in prose(data.decode("utf-8")):
        explicit.feed(CODE.sub("", line) + "\n")
        title = ""
        if heading := ATX.match(line):
            title = re.sub(r"[ \t]+#+$", "", heading[1])
        elif SETEXT.fullmatch(line) and previous and previous[0] not in "#>|*+-":
            title = previous
        if title:
            base = slug(title)
            if base:
                anchor = base
                index = next_suffix.get(base, 1)
                while anchor in generated:
                    anchor = f"{base}-{index}"
                    index += 1
                generated.add(anchor)
                next_suffix[base] = index
        previous = "" if title else line.strip()
    explicit.close()
    return explicit.names | generated


def is_markdown(path: str) -> bool:
    return path.casefold().endswith(".md")


def check_markdown(
    path: str,
    data: bytes,
    tracked: Callable[[str], bool],
    anchors_for: Callable[[str], set[str]],
    only_targets: set[str] | None = None,
) -> None:
    """Check changed docs entirely, or only inbound links to changed Markdown."""
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as errors:
        raise ValueError(f"{path!r}: Markdown is not UTF-8") from errors
    if only_targets is None:
        if "\0" in text:
            raise ValueError(f"{path!r}: Markdown contains a NUL byte")
        if text and not text.endswith("\n"):
            raise ValueError(f"{path!r}: Markdown ends without a newline")
    for line_number, line in prose(text):
        location = f"{path!r}:{line_number}"
        if only_targets is None and CONFLICT.match(line):
            raise ValueError(f"{location}: unresolved merge conflict marker")
        intervals = [m.span() for m in CODE.finditer(line)]
        links = list(INLINE.finditer(line))
        if definition := REFERENCE.match(line):
            links.append(definition)
        for link in links:
            if any(start <= link.start() < end for start, end in intervals):
                continue
            destination = link[1] or link[2]
            try:
                uri = urlsplit(destination)
            except ValueError as errors:
                if only_targets is not None:
                    continue
                raise ValueError(f"{location}: invalid Markdown link {destination!r}") from errors
            # No external URI, GitHub-rendered source line fragments or site-root checks.
            if uri.scheme or uri.netloc or uri.path.startswith("/"):
                continue
            target = posixpath.normpath(posixpath.join(posixpath.dirname(path), unquote(uri.path))) if uri.path else path
            if only_targets is not None and target not in only_targets:
                continue
            if target.startswith(("/", "../")) or target == ".." or "\0" in target or "\\" in target:
                raise ValueError(f"{location}: Markdown link escapes repository: {destination!r}")
            if target != "." and not tracked(target):
                raise ValueError(f"{location}: missing tracked link target {destination!r}")
            if uri.fragment and is_markdown(target) and unquote(uri.fragment) not in anchors_for(target):
                raise ValueError(f"{location}: missing Markdown anchor {destination!r}")
