"""Offline policy for changed tracked Markdown; no URL fetching or anchor checks."""

import posixpath
import re
from collections.abc import Callable
from urllib.parse import unquote, urlsplit

# Simple inline links (including images) and reference definitions. These do not
# attempt to validate the full Markdown grammar or links inside code examples.
DESTINATION = r'(?:<([^>\n]+)>|([^\s()<>]+))'
INLINE = re.compile(r'(?<!\\)\[[^\]\n]+\]\(\s*' + DESTINATION + r'(?:\s+["\'][^"\'\n]*["\'])?\s*\)')
REFERENCE = re.compile(r'^ {0,3}\[[^\]\n]+\]:\s*' + DESTINATION)
CODE = re.compile(r'(`+).*?\1')
FENCE = re.compile(r'^ {0,3}(`{3,}|~{3,})(.*)$')
CONFLICT = re.compile(r'^(?:<{7}|>{7})(?:\s|$)')


def check_markdown(path: str, data: bytes, tracked: Callable[[str], bool]) -> None:
    """Reject malformed text and broken simple repository-relative links."""
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as errors:
        raise ValueError(f"{path}: Markdown is not UTF-8") from errors
    if "\0" in text:
        raise ValueError(f"{path}: Markdown contains a NUL byte")
    if text and not text.endswith("\n"):
        raise ValueError(f"{path}: Markdown ends without a newline")
    fence = ""
    for line_number, line in enumerate(text.splitlines(), 1):
        marker = FENCE.match(line)
        if fence:
            if marker and marker[1].startswith(fence) and not marker[2].strip():
                fence = ""
            continue
        if marker:
            fence = marker[1]
            continue
        if CONFLICT.match(line):
            raise ValueError(f"{path}:{line_number}: unresolved merge conflict marker")
        # Ignore Markdown-looking examples inside inline code spans.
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
                raise ValueError(f"{path}:{line_number}: invalid Markdown link {destination!r}") from errors
            # URLs, site-root links and fragment-only links are outside this offline check.
            if uri.scheme or uri.netloc or not uri.path or uri.path.startswith("/"):
                continue
            target = posixpath.normpath(posixpath.join(posixpath.dirname(path), unquote(uri.path)))
            if target.startswith(("/", "../")) or target == ".." or "\0" in target or "\\" in target:
                raise ValueError(f"{path}:{line_number}: Markdown link escapes repository: {destination!r}")
            if target != "." and not tracked(target):
                raise ValueError(f"{path}:{line_number}: missing tracked link target {destination!r}")
