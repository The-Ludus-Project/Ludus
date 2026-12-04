"""Read and resolve the local links and anchors in one rendered wiki page."""

from dataclasses import dataclass
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import SplitResult, urljoin, urlsplit


@dataclass
class Page:
    anchors: set[str]
    links: list[tuple[str, SplitResult]]


class PageParser(HTMLParser):
    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.anchors = set()
        self.links = []

    def handle_starttag(self, tag, attrs):
        for key, value in attrs:
            if value is None:
                continue
            if key == "id" or (tag == "a" and key == "name"):
                self.anchors.add(value)
            if key == "href" or (key == "src" and tag in {"img", "script", "iframe", "source"}):
                self.links.append(value)


def link_parts(origin_url: str, value: str) -> SplitResult | None:
    if not value or value.startswith(("mailto:", "tel:", "data:")):
        return None
    return urlsplit(urljoin(origin_url, value))


def read_page(path: Path, url: str) -> Page:
    parser = PageParser()
    parser.feed(path.read_text(encoding="utf-8"))
    links = [(value, parts) for value in parser.links if (parts := link_parts(url, value)) is not None]
    return Page(parser.anchors, links)
