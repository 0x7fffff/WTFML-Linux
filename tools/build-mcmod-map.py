#!/usr/bin/env python3
"""从百科编号或清单生成模组项目映射。用法见 docs/dev/MCMOD_MAPPING.md。"""

import argparse
import base64
import binascii
import gzip
import json
import os
import re
import sys
import tempfile
import time
import zlib
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack, contextmanager, nullcontext
from html.parser import HTMLParser
from http.client import HTTPException
from pathlib import Path
from threading import Event, Lock
from urllib.error import HTTPError, URLError
from urllib.parse import unquote, urlencode, urlsplit
from urllib.request import HTTPRedirectHandler, Request, build_opener
from urllib.robotparser import RobotFileParser
from xml.etree import ElementTree
from zipfile import BadZipFile, ZipFile


MCMOD = "https://www.mcmod.cn"
SITEMAP_URL = f"{MCMOD}/sitemap.xml"
CURSEFORGE_API = "https://api.curseforge.com/v1"
CURSEFORGE_MIRROR = "https://mod.mcimirror.top/curseforge/v1"
MAX_RESPONSE = 8 * 1024 * 1024
SITEMAP_CHUNK = 768 * 1024
USER_AGENT = "WTFML-MCModMap/1.0 (+https://github.com/Hyperlands/WTFML)"
FIELDS = ("name_zh", "name_en", "curseforge_id", "modrinth_id")
MODRINTH_ID = re.compile(r"[A-Za-z0-9]{8}")
SLUG = r"[A-Za-z0-9_-]{1,100}"
WORK_DIR = Path("build/tmp-WTFML-mcmod")
SITEMAP_OUTPUT = WORK_DIR / "mod-map-sitemap.json"
REVERSE_SITEMAP_OUTPUT = WORK_DIR / "mod-map-sitemap-reverse.json"
MERGED_SITEMAP_OUTPUT = WORK_DIR / "mod-map-merged.json"
PLATFORM_AUDIT_OUTPUT = WORK_DIR / "mod-map-platform-audit.json"
SITEMAP_CACHE = Path("build/tmp-WTFML-mcmod-cache")
REVERSE_SITEMAP_CACHE = Path("build/tmp-WTFML-mcmod-cache-reverse")
BATCH_PAUSE_SECONDS = 5
MODRINTH_BATCH_SIZE = 20
REQUEST_INTERVAL_SECONDS = 3
WIKI_INTERVAL_SECONDS = 2
GATEWAY_RETRY_SECONDS = 8
ROBOTS_REFRESH_SECONDS = 15 * 60


class ModPage(HTMLParser):
    def __init__(self, html, mcmod_id):
        super().__init__()
        self.names = {"h3": "", "h4": ""}
        self.projects = {"curseforge": set(), "modrinth": set()}
        self.project_links = {"curseforge": {}, "modrinth": {}}
        self.title_depth = 0
        self.links_depth = 0
        self.heading = None
        if not re.search(rf"\bvar\s+class_id\s*=\s*{mcmod_id}\s*;", html):
            raise ValueError("页面缺少匹配的百科编号")
        self.feed(html)
        self.close()
        if not self.names["h3"].strip():
            raise ValueError("页面缺少模组标题")

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        classes = (attrs.get("class") or "").split()
        if tag == "div" and (self.title_depth or "class-title" in classes):
            self.title_depth += 1
        if tag == "ul" and (self.links_depth or "common-link-icon-frame" in classes):
            self.links_depth += 1
        if self.title_depth and tag in self.names:
            self.heading = tag
        if self.links_depth and tag == "a" and attrs.get("href"):
            self.add_project_link(attrs["href"], attrs.get("data-original-title") or attrs.get("title") or "")

    def handle_endtag(self, tag):
        if tag == "div" and self.title_depth:
            self.title_depth -= 1
        if tag == "ul" and self.links_depth:
            self.links_depth -= 1
        if tag == self.heading or not self.title_depth:
            self.heading = None

    def handle_data(self, data):
        if self.heading:
            self.names[self.heading] += data

    def add_project_link(self, href, label):
        # 百科外链直接带有目标地址。拆出目标后只识别项目路径，省去跳转请求。
        try:
            url = urlsplit(href.strip())
            if url.netloc.lower() == "link.mcmod.cn" and url.path.startswith("/target/"):
                encoded = unquote(url.path.removeprefix("/target/"))
                url = urlsplit(base64.b64decode(encoded, validate=True).decode("utf-8"))
        except (ValueError, binascii.Error):
            return
        if url.scheme not in ("", "https", "http"):
            return
        host = url.netloc.lower()
        path = unquote(url.path)
        if host in ("modrinth.com", "www.modrinth.com"):
            match = re.fullmatch(rf"/(?:mod|project)/({SLUG})(?:/(?:version|versions|gallery|changelog)(?:/[^/]*)?)?/?", path)
            platform = "modrinth"
            root = "https://modrinth.com/mod/"
        elif host in ("curseforge.com", "www.curseforge.com", "legacy.curseforge.com"):
            match = re.fullmatch(rf"/minecraft/mc-mods/({SLUG})(?:/(?:files|download|install|relations|images)(?:/[^/]+)*)?/?", path)
            platform = "curseforge"
            root = "https://www.curseforge.com/minecraft/mc-mods/"
        elif host == "minecraft.curseforge.com":
            match = re.fullmatch(rf"/projects/({SLUG})(?:/(?:files|download|relations|images)(?:/[^/]+)*)?/?", path)
            platform = "curseforge"
            root = "https://www.curseforge.com/minecraft/mc-mods/"
        else:
            return
        if match:
            slug = match[1]
            self.projects[platform].add(slug)
            # 去除版本、下载路径与跟踪参数，保留百科对来源或加载器的标注。
            labels = self.project_links[platform].setdefault(root + slug, set())
            if label:
                labels.add(label.strip())


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, req, fp, code, msg, headers, newurl):
        return None


class SourceCache:
    def __init__(self, args):
        self.directory = args.cache_dir
        self.online = args.online
        self.remaining = args.max_requests
        self.interval = WIKI_INTERVAL_SECONDS
        self.last_request = {}
        self.sent = 0
        self.request_lock = Lock()
        self.cancelled = Event()
        self.stop_reason = ""
        self.deferred = False
        self.gateway_failures = set()
        self.gateway_streak = {}
        self.robots = None
        self.robots_checked_at = None
        self.sitemap_rows = None
        self.opener = build_opener(NoRedirect())
        self.curseforge_opener = build_opener(NoRedirect())

    def start_next_batch(self, budget):
        # 上一轮的查询已经结束，保留站点规则、请求时间和连续失败次数。
        self.remaining = budget
        self.sent = 0
        self.deferred = False
        self.gateway_failures.clear()

    def claim_request(self, reserve=0):
        with self.request_lock:
            if self.stop_reason or self.cancelled.is_set() or self.remaining <= reserve:
                return False
            self.remaining -= 1
            return True

    def request(self, url, api_key="", *, byte_range=None, validator="", claimed=False):
        if not claimed and not self.claim_request():
            self.deferred = True
            return None
        headers = {"User-Agent": USER_AGENT, "Accept-Encoding": "gzip"}
        if api_key:
            headers["x-api-key"] = api_key
        if byte_range:
            offset, end = byte_range
            headers.update({"Accept-Encoding": "identity", "Range": f"bytes={offset}-{end}"})
            if validator:
                headers["If-Range"] = validator
        host = urlsplit(url).netloc
        interval = self.interval if host == urlsplit(MCMOD).netloc else REQUEST_INTERVAL_SECONDS
        opener = self.curseforge_opener if claimed else self.opener
        required = byte_range or url in (f"{MCMOD}/robots.txt", SITEMAP_URL)
        for attempt in range(2):
            if self.cancelled.is_set() or self.stop_reason:
                break
            last = self.last_request.get(host)
            if last is not None:
                delay = max(interval, GATEWAY_RETRY_SECONDS) if attempt else interval
                time.sleep(max(0, delay - (time.monotonic() - last)))
            with self.request_lock:
                if self.cancelled.is_set() or self.stop_reason:
                    break
                self.last_request[host] = time.monotonic()
                self.sent += 1
            try:
                data = self.fetch(opener, Request(url, headers=headers), byte_range, validator)
                with self.request_lock:
                    self.gateway_streak.pop(host, None)
                return data
            except HTTPError as error:
                error.close()
                retry_after = error.headers.get("Retry-After")
                if error.code in (502, 503, 504) and not retry_after:
                    # 给同一轮的 Modrinth 合批保留一次请求，避免 CF 重试耗光额度。
                    if not attempt and self.claim_request(reserve=int(claimed)):
                        print(f"HTTP {error.code} {url}，将重试一次。", file=sys.stderr, flush=True)
                        continue
                    if not required:
                        with self.request_lock:
                            self.gateway_failures.add(url)
                            self.gateway_streak[host] = self.gateway_streak.get(host, 0) + 1
                            if self.gateway_streak[host] >= 3:
                                self.stop_reason = self.stop_reason or f"{host} 连续出现网关错误，稍后可以继续"
                        print(f"HTTP {error.code} {url}，暂留待补查，继续处理其余条目。", file=sys.stderr, flush=True)
                        break
                if error.code in (404, 410) and not required:
                    print(f"HTTP {error.code} {url}", file=sys.stderr)
                    break
                self.stop_reason = self.stop_reason or f"HTTP {error.code} {url}"
                if retry_after:
                    self.stop_reason += f"，Retry-After={retry_after}"
                break
            except (URLError, OSError, ValueError, EOFError, HTTPException, zlib.error) as error:
                self.stop_reason = self.stop_reason or f"{type(error).__name__} {url}"
                break
        return None

    def fetch(self, opener, request, byte_range, validator):
        with opener.open(request, timeout=20) as response:
            if byte_range and response.status == 206:
                return 206, response.headers, response.read(SITEMAP_CHUNK + 1)
            if byte_range and validator and response.status == 200:
                return 200, response.headers, b""
            if byte_range:
                raise ValueError(f"服务器未返回请求的站点地图分段 {request.full_url}")
            if response.headers.get("Content-Encoding") == "gzip":
                with gzip.GzipFile(fileobj=response) as decoded:
                    data = decoded.read(MAX_RESPONSE + 1)
            else:
                data = response.read(MAX_RESPONSE + 1)
            if len(data) > MAX_RESPONSE:
                raise ValueError("响应超过 8 MiB")
            return data.decode("utf-8-sig")

    def allowed_by_robots(self, url):
        if self.robots_checked_at is None or time.monotonic() - self.robots_checked_at >= ROBOTS_REFRESH_SECONDS:
            robots_url = f"{MCMOD}/robots.txt"
            body = self.request(robots_url)
            if body is None or body.lstrip().startswith("<"):
                if self.deferred and not self.stop_reason:
                    return False
                self.stop_reason = self.stop_reason or "无法确认 MC 百科 robots.txt"
                return False
            self.robots = RobotFileParser(robots_url)
            self.robots.parse(body.splitlines())
            rate = self.robots.request_rate(USER_AGENT)
            rate_interval = rate.seconds / rate.requests if rate and rate.requests > 0 else 0
            self.interval = max(WIKI_INTERVAL_SECONDS, rate_interval, self.robots.crawl_delay(USER_AGENT) or 0)
            self.robots_checked_at = time.monotonic()
        if self.robots.can_fetch(USER_AGENT, url):
            return True
        self.stop_reason = "MC 百科 robots.txt 禁止访问该路径"
        return False

    def read(self, name, url, parse, *, api_key="", allow_fetch=True, claimed=False):
        path = self.directory / name
        if path.is_file():
            return parse(path.read_text(encoding="utf-8-sig"))
        if not allow_fetch:
            return None
        if not self.online or self.stop_reason or (not claimed and not self.remaining):
            self.deferred = True
            return None
        if url.startswith(f"{MCMOD}/") and not self.allowed_by_robots(url):
            return None
        if name.startswith("sitemap"):
            print(f"下载站点地图 {name}", file=sys.stderr, flush=True)
        body = self.request(url, api_key, claimed=claimed)
        if body is None:
            return None
        result = parse(body)
        if result is not None:
            write_atomic(path, body)
        return result

    def read_sitemap_part(self, url):
        name = url.rsplit("/", 1)[-1]
        path = self.directory / name
        if path.is_file():
            return sitemap_mod_ids(path.read_text(encoding="utf-8-sig"))
        if not self.online or self.stop_reason or not self.remaining:
            self.deferred = True
            return None
        if not self.allowed_by_robots(url):
            return None
        partial = path.with_suffix(".xml.part")
        metadata = path.with_suffix(".xml.part.json")
        stamp = json.loads(metadata.read_text(encoding="utf-8")) if metadata.is_file() else {}
        offset = partial.stat().st_size if stamp and partial.is_file() else 0
        total = stamp.get("total", 0)
        validator = stamp.get("validator", "")
        if not validator or not 0 < offset <= total <= MAX_RESPONSE:
            offset = total = 0
            validator = ""
        print(f"下载站点地图 {name}（已缓存 {offset} 字节）", file=sys.stderr, flush=True)
        while not total or offset < total:
            packet = self.request(url, byte_range=(offset, offset + SITEMAP_CHUNK - 1), validator=validator)
            if packet is None:
                return None
            status, headers, data = packet
            if status == 200:
                partial.unlink(missing_ok=True)
                metadata.unlink(missing_ok=True)
                self.stop_reason = f"站点地图 {name} 已更新，下次运行会下载新版本"
                return None
            match = re.fullmatch(r"bytes (\d+)-(\d+)/(\d+)", headers.get("Content-Range", ""))
            etag = headers.get("ETag", "")
            version = (etag if not etag.startswith("W/") else "") or headers.get("Last-Modified", "")
            if not match or not version:
                raise ValueError(f"站点地图分段缺少范围或版本信息 {name}")
            start, end, size = map(int, match.groups())
            if (start != offset or not 0 < len(data) <= SITEMAP_CHUNK or end - start + 1 != len(data)
                    or end >= size or size > MAX_RESPONSE or (validator and (validator != version or size != total))):
                raise ValueError(f"站点地图分段不完整或已更新 {name}")
            if not offset:
                # 先清空旧分段再登记新版本，中断后可按实际已落盘的字节数继续。
                partial.parent.mkdir(parents=True, exist_ok=True)
                partial.write_bytes(b"")
                write_atomic(metadata, json.dumps({"total": size, "validator": version}))
                total, validator = size, version
            with partial.open("ab") as target:
                target.write(data)
            offset += len(data)
            print(f"{name} 已缓存 {offset}/{total} 字节", file=sys.stderr, flush=True)
        result = sitemap_mod_ids(partial.read_text(encoding="utf-8-sig"))
        partial.replace(path)
        metadata.unlink(missing_ok=True)
        return result


def write_atomic(path, content):
    path.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.NamedTemporaryFile(mode="w", encoding="utf-8", newline="\n", dir=path.parent,
                                     prefix=f".{path.name}.", delete=False) as output:
        temporary = Path(output.name)
        try:
            output.write(content)
            output.close()
            temporary.replace(path)
        finally:
            output.close()
            temporary.unlink(missing_ok=True)


def parse_modrinth(body, slug):
    project = json.loads(body) or {}
    project_id = project.get("id", "")
    if (project.get("project_type") == "mod" and isinstance(project_id, str)
            and MODRINTH_ID.fullmatch(project_id)
            and slug in (project.get("slug"), project_id)):
        return project_id
    return None


def resolve_modrinth(rows_by_slug, cache):
    slugs = list(rows_by_slug)
    for start in range(0, len(slugs), MODRINTH_BATCH_SIZE):
        if not cache.remaining or cache.stop_reason:
            return False
        batch = slugs[start:start + MODRINTH_BATCH_SIZE]
        query = urlencode({"ids": json.dumps(batch, separators=(",", ":"))})
        url = f"https://api.modrinth.com/v2/projects?{query}"
        body = cache.request(url)
        if body is None:
            if url in cache.gateway_failures and not cache.stop_reason:
                continue
            cache.stop_reason = cache.stop_reason or "Modrinth 批量查询失败"
            return False
        try:
            projects = json.loads(body)
            if not isinstance(projects, list) or any(not isinstance(project, dict) for project in projects):
                raise ValueError("invalid project list")
        except ValueError:
            cache.stop_reason = "Modrinth 批量查询返回了无效的项目列表"
            return False
        by_slug = {project.get("slug"): project for project in projects if isinstance(project.get("slug"), str)}
        by_id = {project.get("id"): project for project in projects if isinstance(project.get("id"), str)}
        for slug in batch:
            project = by_slug.get(slug) or by_id.get(slug)
            metadata = json.dumps(project)
            write_atomic(cache.directory / f"modrinth-{slug}.json", metadata)
            project_id = parse_modrinth(metadata, slug)
            if project_id is None:
                for row in rows_by_slug[slug]:
                    print(f"{row['mcmod_id']}：待核对 modrinth 项目 ID（{slug}）", file=sys.stderr)
                continue
            for row in rows_by_slug[slug]:
                row["modrinth_id"] = project_id
    return True


def parse_curseforge(body, slug):
    matches = {mod["id"] for mod in json.loads(body)["data"]
               if mod.get("slug") == slug and mod.get("gameId") == 432 and mod.get("classId") == 6
               and type(mod.get("id")) is int and mod["id"] > 0}
    return matches.pop() if len(matches) == 1 else None


def sitemap_locations(body, root_tag, item_tag):
    try:
        root = ElementTree.fromstring(body)
    except ElementTree.ParseError as error:
        raise ValueError(f"站点地图 XML 无效（{error}）") from error
    if root.tag.rsplit("}", 1)[-1] != root_tag:
        raise ValueError(f"站点地图需要 {root_tag} 根节点")
    return [node.text.strip() for node in root.findall(f"{{*}}{item_tag}/{{*}}loc") if node.text]


def sitemap_index(body):
    urls = sitemap_locations(body, "sitemapindex", "sitemap")
    return sorted({url for url in urls if re.fullmatch(rf"{re.escape(MCMOD)}/sitemap[0-9]+\.xml", url)})


def sitemap_mod_ids(body):
    return {int(match[1]) for url in sitemap_locations(body, "urlset", "url")
            if (match := re.fullmatch(rf"{re.escape(MCMOD)}/class/([1-9][0-9]*)\.html", url))}


def sitemap_entries(cache):
    if cache.sitemap_rows is not None:
        return cache.sitemap_rows
    sitemap_urls = cache.read("sitemap.xml", SITEMAP_URL, sitemap_index)
    if not sitemap_urls:
        return None
    ids = set()
    for url in sitemap_urls:
        child = cache.read_sitemap_part(url)
        if child is None:
            # 必须拿齐子索引才能保证按数字顺序推进，避免跳过其他索引上的低编号。
            return None
        ids.update(child)
    if ids:
        cache.sitemap_rows = read_entries({"format": 1, "entries": [{"mcmod_id": item} for item in sorted(ids)]})
    return cache.sitemap_rows


def mcmod_url(mcmod_id):
    return f"{MCMOD}/class/{mcmod_id}.html"


def read_entries(manifest):
    if not isinstance(manifest, dict) or manifest.get("format") != 1 or not isinstance(manifest.get("entries"), list):
        raise ValueError("清单需要 format=1 和 entries 数组")
    entries = {}
    for entry in manifest["entries"]:
        if not isinstance(entry, dict):
            raise ValueError("entries 中的记录必须是对象")
        mcmod_id = entry.get("mcmod_id")
        if type(mcmod_id) is not int or mcmod_id <= 0 or mcmod_id in entries:
            raise ValueError(f"无效或重复的百科编号 {mcmod_id}")
        row = {"mcmod_id": mcmod_id}
        if "source_url" in entry and entry["source_url"] != mcmod_url(mcmod_id):
            raise ValueError(f"{mcmod_id} 的 source_url 与百科编号不符")
        for field in FIELDS:
            if entry.get(field) is not None:
                row[field] = entry[field]
        for field in ("name_zh", "name_en"):
            if field in row and (not isinstance(row[field], str) or not row[field].strip()):
                raise ValueError(f"{mcmod_id} 的 {field} 需要非空文字")
        if "curseforge_id" in row and (type(row["curseforge_id"]) is not int or row["curseforge_id"] <= 0):
            raise ValueError(f"{mcmod_id} 的 curseforge_id 需要正整数")
        if "modrinth_id" in row and (not isinstance(row["modrinth_id"], str)
                                     or not MODRINTH_ID.fullmatch(row["modrinth_id"])):
            raise ValueError(f"{mcmod_id} 的 modrinth_id 需要 8 位项目 ID")
        entries[mcmod_id] = row
    return [entries[key] for key in sorted(entries)]


def merge_maps(inputs, output):
    if any(path.resolve() == output.resolve() for path in inputs):
        raise ValueError("合并输出需要与输入文件分开")
    rows = {}
    retry_pages = set()
    for path in inputs:
        document = json.loads(path.read_text(encoding="utf-8-sig"))
        for row in read_entries(document):
            mcmod_id = row["mcmod_id"]
            existing = rows.setdefault(mcmod_id, {})
            for field, value in row.items():
                if existing.setdefault(field, value) != value:
                    raise ValueError(f"编号 {mcmod_id} 的 {field} 在两份输入中不同，请核对后合并")
        retry_pages.update(item for item in document.get("sitemap_retry", []) if type(item) is int and item > 0)
    result = {"format": 1, "entries": [rows[key] for key in sorted(rows)]}
    if retry_pages:
        result["sitemap_retry"] = sorted(retry_pages)
    with exclusive_sitemap_path(output):
        write_atomic(output, json.dumps(result, ensure_ascii=False, indent=2) + "\n")
    print(f"已合并 {len(rows)} 条记录，待重新访问的百科条目 {len(retry_pages)} 个。输出 {output}")


def audit_platform_ids(args):
    path = args.audit_platform_ids
    output = args.output or PLATFORM_AUDIT_OUTPUT
    inputs = {path.resolve(), (args.audit_zip or path).resolve()}
    if output.resolve() in inputs or (args.export_project_urls and args.export_project_urls.resolve() in inputs | {output.resolve()}):
        raise ValueError("核对报告需要与输入文件分开")
    rows = read_entries(json.loads(path.read_text(encoding="utf-8-sig")))
    platforms = ("curseforge", "modrinth")
    sections = {p: {"present": 0, "missing": [], "no_link": [], "no_cached_page": [],
                    "ambiguous_links": {}, "candidates": {}, "duplicates": {}} for p in platforms}
    owners = {p: {} for p in platforms}
    url_rows = []
    with (ZipFile(args.audit_zip) if args.audit_zip else nullcontext()) as archive:
        archived = set(archive.namelist()) if archive else set()
        for index, row in enumerate(rows, 1):
            if index % 5000 == 0:
                print(f"已检查 {index}/{len(rows)} 条百科缓存。", flush=True)
            item = row["mcmod_id"]
            missing = []
            for platform in platforms:
                key = f"{platform}_id"
                section = sections[platform]
                if key in row:
                    section["present"] += 1
                    owners[platform].setdefault(row[key], []).append(item)
                else:
                    section["missing"].append(item)
                    missing.append(platform)
            if not missing and not args.export_project_urls:
                continue
            filename = f"{item}.html"
            pages = [(cache / filename).read_text(encoding="utf-8-sig")
                     for cache in (args.cache_dir, REVERSE_SITEMAP_CACHE) if (cache / filename).is_file()]
            member = f"tmp-WTFML-mcmod-cache-reverse/{filename}"
            if member in archived:
                if archive.getinfo(member).file_size > MAX_RESPONSE:
                    raise ValueError(f"压缩包内的百科页面过大：{member}")
                pages.append(archive.read(member).decode("utf-8-sig"))
            parsed = []
            for html in pages:
                try:
                    parsed.append(ModPage(html, item))
                except ValueError:
                    continue
            if args.export_project_urls:
                url_row = {"mcmod_id": item}
                for platform in platforms:
                    links = {}
                    for page in parsed:
                        for url, labels in page.project_links[platform].items():
                            links.setdefault(url, set()).update(labels)
                    if links:
                        url_row[platform] = [{"url": url, **({"labels": sorted(labels)} if labels else {})}
                                             for url, labels in sorted(links.items())]
                if len(url_row) > 1:
                    url_rows.append(url_row)
            for platform in missing:
                section = sections[platform]
                links = sorted({slug for page in parsed for slug in page.projects[platform]})
                if not parsed:
                    section["no_cached_page"].append(item)
                elif not links:
                    section["no_link"].append(item)
                elif len(links) > 1:
                    section["ambiguous_links"][str(item)] = links
                else:
                    section["candidates"].setdefault(links[0], []).append(item)
    for platform in platforms:
        sections[platform]["duplicates"] = {
            project: items for project, items in owners[platform].items() if len(items) > 1
        }
    with ExitStack() as locks:
        locks.enter_context(exclusive_sitemap_path(output))
        if args.export_project_urls:
            locks.enter_context(exclusive_sitemap_path(args.export_project_urls))
            attribution = {"source": MCMOD, "entry_url_template": mcmod_url("{mcmod_id}"),
                           "description": "MC 百科条目相关链接，已归一化为平台项目页。"}
            export = {"format": 1, "attribution": attribution, "entries": url_rows}
            write_atomic(args.export_project_urls, json.dumps(export, ensure_ascii=False, indent=2) + "\n")
            print(f"已导出 {len(url_rows)} 个条目的平台网址：{args.export_project_urls}", flush=True)
        previous = json.loads(output.read_text(encoding="utf-8-sig")) if output.is_file() else {}
        candidates = sections["modrinth"]["candidates"]
        ambiguous = sections["modrinth"]["ambiguous_links"]
        audit_links = candidates.keys() | {slug for links in ambiguous.values() for slug in links}
        # 只复用仍在候选表中的 slug。每批成功后立即写入，下次可接着查。
        results = {slug: item for slug, item in previous.get("modrinth_online", {}).get("results", {}).items()
                   if slug in audit_links}
        online = {"results": results, "stop_reason": ""}
        report = {"format": 1, "input_rows": len(rows), **sections, "modrinth_online": online}

        def save():
            matches = {}
            for slug, project in results.items():
                if project is None or slug not in candidates:
                    continue
                matches.setdefault(project, set()).update(candidates[slug])
            online["conflicts"] = {
                project: sorted(items | set(owners["modrinth"].get(project, [])))
                for project, items in matches.items()
                if len(items | set(owners["modrinth"].get(project, []))) > 1
            }
            online["ambiguous_matches"] = {item: {slug: results[slug] for slug in links if results.get(slug)}
                                           for item, links in ambiguous.items()}
            write_atomic(output, json.dumps(report, ensure_ascii=False, indent=2) + "\n")

        save()
        for platform, section in sections.items():
            print(f"{platform}: 已有 {section['present']}，缺 {len(section['missing'])}，"
                  f"单一链接 {sum(map(len, section['candidates'].values()))}，"
                  f"多链接 {len(section['ambiguous_links'])}，无链接 {len(section['no_link'])}，"
                  f"缺缓存 {len(section['no_cached_page'])}，重复 ID {len(section['duplicates'])} 组。", flush=True)
        if args.audit_modrinth:
            try:
                online["stop_reason"] = audit_modrinth(audit_links, results, save) or ""
            except KeyboardInterrupt:
                online["stop_reason"] = "已中断"
                save()
                return 130
            save()
            print(f"Modrinth 已核对 {len(results)}/{len(audit_links)} 个链接，"
                  f"精确匹配 {sum(value is not None for value in results.values())} 个。", flush=True)
            if online["stop_reason"]:
                print(online["stop_reason"], file=sys.stderr)
        print(f"核对报告：{output}")
        return int(bool(online["stop_reason"]))


def audit_modrinth(candidates, results, save):
    pending = sorted(candidates - results.keys())
    opener = build_opener(NoRedirect())
    last_request = 0
    for start in range(0, len(pending), 40):
        batch = pending[start:start + 40]
        tokens = sorted(set(batch) | {item.lower() for item in batch})
        query = urlencode({"ids": json.dumps(tokens, separators=(",", ":"))})
        request = Request(f"https://api.modrinth.com/v2/projects?{query}",
                          headers={"User-Agent": USER_AGENT, "Accept": "application/json"})
        for attempt in range(2):
            interval = GATEWAY_RETRY_SECONDS if attempt else 1
            time.sleep(max(0, interval - (time.monotonic() - last_request)))
            last_request = time.monotonic()
            try:
                with opener.open(request, timeout=20) as response:
                    body = response.read(MAX_RESPONSE + 1)
                    if len(body) > MAX_RESPONSE:
                        return "Modrinth 响应过大，已保存先前批次。"
                    projects = json.loads(body)
                    rate_exhausted = response.headers.get("X-Ratelimit-Remaining") == "0"
                if not isinstance(projects, list) or any(not isinstance(project, dict) for project in projects):
                    return "Modrinth 响应格式异常，已保存先前批次。"
                break
            except HTTPError as error:
                error.close()
                retry_after = error.headers.get("Retry-After")
                if attempt or retry_after or error.code not in (502, 503, 504):
                    hint = f"，Retry-After={retry_after}" if retry_after else ""
                    return f"Modrinth HTTP {error.code}{hint}，已保存先前批次。"
            except (URLError, OSError, ValueError, HTTPException) as error:
                if attempt:
                    return f"Modrinth {type(error).__name__}，已保存先前批次。"
        by_id = {project.get("id"): project for project in projects if isinstance(project.get("id"), str)}
        by_slug = {project["slug"].lower(): project for project in projects if isinstance(project.get("slug"), str)}
        for slug in batch:
            project = by_id.get(slug) or by_slug.get(slug.lower())
            if project:
                match_key = project["slug"] if by_slug.get(slug.lower()) is project else slug
                results[slug] = parse_modrinth(json.dumps(project), match_key)
            else:
                results[slug] = None
        save()
        print(f"Modrinth {len(results)}/{len(candidates)}", flush=True)
        if rate_exhausted and start + len(batch) < len(pending):
            return "Modrinth 当前限额用完，稍后运行同一命令可以继续。"
    return ""


def fill_entry(row, cache, api_key, modrinth_rows, curseforge_jobs, pool, notices,
               *, from_cache_only=False, use_mirror=False):
    mcmod_id = row["mcmod_id"]
    if all(field in row for field in FIELDS):
        return
    url = mcmod_url(mcmod_id)
    page = cache.read(f"{mcmod_id}.html", url, lambda body: ModPage(body, mcmod_id),
                      allow_fetch=not from_cache_only)
    if not page:
        if not from_cache_only and url not in cache.gateway_failures:
            print(f"{mcmod_id}：待核对百科条目，可将网页另存为 {mcmod_id}.html", file=sys.stderr)
        return False
    primary = " ".join(page.names["h3"].split())
    original = " ".join(page.names["h4"].split())
    if re.search(r"[\u3400-\u9fff]", primary):
        row.setdefault("name_zh", primary)
    else:
        original = original or primary
    if original:
        row.setdefault("name_en", original)
    for platform in ("modrinth", "curseforge"):
        links = page.projects[platform]
        field = f"{platform}_id"
        if field in row or not links:
            continue
        if len(links) > 1:
            warning = ("multiple_links", mcmod_id, platform)
            if warning not in notices:
                notices.add(warning)
                print(f"{mcmod_id}：{platform} 有多个候选（{', '.join(sorted(links))}），请核对后填写 ID", file=sys.stderr)
            continue
        slug = next(iter(links))
        path = cache.directory / f"{platform}-{slug}.json"
        cached = path.is_file()
        if platform == "modrinth":
            if not cached:
                if cache.online:
                    modrinth_rows.setdefault(slug, []).append(row)
                continue
            project_id = parse_modrinth(path.read_text(encoding="utf-8-sig"), slug)
        else:
            mirror_path = cache.directory / f"curseforge-mirror-{slug}.json"
            if not cached and mirror_path.is_file():
                if not api_key or parse_curseforge(mirror_path.read_text(encoding="utf-8-sig"), slug):
                    path, cached = mirror_path, True
            if not api_key and not use_mirror and not cached:
                if "curseforge_key" not in notices:
                    notices.add("curseforge_key")
                    print("未配置 CURSEFORGE_API_KEY，暂跳过无缓存的 CurseForge 项目。可用 --resolve-pending --curseforge-mirror 补查。",
                          file=sys.stderr)
                continue
            api_base = CURSEFORGE_API if api_key else CURSEFORGE_MIRROR
            query = urlencode({"gameId": 432, "classId": 6, "slug": slug})
            if cached:
                project_id = parse_curseforge(path.read_text(encoding="utf-8-sig"), slug)
            else:
                if not cache.online:
                    continue
                name = path.name if api_key else mirror_path.name
                if name not in curseforge_jobs:
                    if not cache.claim_request():
                        cache.deferred = True
                        return
                    url = f"{api_base}/mods/search?{query}"
                    future = pool.submit(cache.read, name, url, lambda body: parse_curseforge(body, slug) or 0,
                                         api_key=api_key, claimed=True)
                    curseforge_jobs[name] = (future, [])
                curseforge_jobs[name][1].append(row)
                continue
        if not project_id and not cache.deferred and not cached:
            print(f"{mcmod_id}：待核对 {platform} 项目 ID（{slug}）", file=sys.stderr)
        elif project_id:
            row[field] = project_id
    return True


@contextmanager
def exclusive_sitemap_path(path):
    lock_path = path.with_name(f"{path.name}.lock")
    lock_path.parent.mkdir(parents=True, exist_ok=True)
    with lock_path.open("a+b") as handle:
        handle.seek(0)
        try:
            if os.name == "nt":
                import msvcrt
                msvcrt.locking(handle.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl
                fcntl.flock(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as error:
            raise ValueError(f"另一个采集进程正在使用 {path}") from error
        yield


def run_batch(args, cache, notices, backfill_after):
    completed = {}
    retry_pages = set()
    cursor = None if args.reverse else 0
    if args.from_sitemap:
        output = args.output
        if output.is_file():
            previous = json.loads(output.read_text(encoding="utf-8-sig"))
            completed = {row["mcmod_id"]: row for row in read_entries(previous)}
            if previous.get("sitemap_reverse", False) is not args.reverse:
                raise ValueError(f"{output} 的采集方向不同，请用对应方向或指定另一份输出文件")
            cursor = previous.get("sitemap_cursor", cursor)
            if (cursor is not None or not args.reverse) and (type(cursor) is not int or cursor < 0):
                raise ValueError("输出文件中的站点地图进度无效")
            retry_pages.update(item for item in previous.get("sitemap_retry", []) if type(item) is int and item > 0)
        if args.resolve_pending:
            if not output.is_file():
                raise ValueError(f"找不到待补查的映射表 {output}")
            targets = {item: {"mcmod_id": item} for item in retry_pages}
            targets.update(completed)
            entries = [targets[item] for item in sorted(targets) if item > backfill_after]
        else:
            entries = sitemap_entries(cache)
            if entries is None:
                if args.online and not cache.remaining and cache.deferred and not cache.stop_reason:
                    print("已保存站点地图下载进度。", flush=True)
                    return 0, True, backfill_after
                hint = cache.stop_reason or "可启用联网，或将站点地图 XML 放入缓存后重试"
                raise ValueError(f"暂未取得完整站点地图。{hint}")
            if args.reverse:
                entries = [row for row in reversed(entries) if (cursor is None or row["mcmod_id"] < cursor)
                           and (args.stop_at is None or row["mcmod_id"] >= args.stop_at)]
            else:
                entries = [row for row in entries if row["mcmod_id"] > cursor
                           and (args.stop_at is None or row["mcmod_id"] <= args.stop_at)]
            entries = [completed.get(row["mcmod_id"]) or row.copy() for row in entries]
    elif args.ids:
        manifest = {"format": 1, "entries": [{"mcmod_id": item} for item in args.ids]}
        output = args.output or WORK_DIR / "mod-map-by-id.json"
        entries = read_entries(manifest)
    else:
        if not args.input.is_file():
            raise ValueError(f"找不到清单 {args.input}。可以用 --ids 2785 直接指定百科编号。")
        manifest = json.loads(args.input.read_text(encoding="utf-8-sig"))
        output = args.output or WORK_DIR / "mod-map.json"
        entries = read_entries(manifest)
    if not args.from_sitemap:
        completed = {row["mcmod_id"]: row for row in entries}
    api_key = os.environ.get("CURSEFORGE_API_KEY", "").strip() if args.online else ""
    errors = 0
    interrupted = False
    modrinth_rows = {}
    curseforge_jobs = {}
    pool = ThreadPoolExecutor(max_workers=1)
    initial_progress = backfill_after if args.resolve_pending else cursor
    progress = initial_progress
    saved_progress = progress
    try:
        for row in entries:
            mcmod_id = row["mcmod_id"]
            # 本轮已经攒了候选时，尽量给 Modrinth 批量查询保留最后一次请求。
            reserve = 1 if modrinth_rows else 0
            if args.from_sitemap and (cache.stop_reason or (args.online and cache.remaining <= reserve)):
                break
            try:
                filled = fill_entry(row, cache, api_key, modrinth_rows, curseforge_jobs, pool, notices,
                                    from_cache_only=args.resolve_pending and mcmod_id not in retry_pages,
                                    use_mirror=args.curseforge_mirror)
            except (ValueError, OSError, AttributeError, KeyError, TypeError) as error:
                filled = False
                errors += 1
                print(f"{mcmod_id}：来源数据无法读取（{error}）", file=sys.stderr)
            if not args.from_sitemap or any(field in row for field in FIELDS):
                completed[mcmod_id] = row
            if cache.gateway_failures and mcmod_url(mcmod_id) in cache.gateway_failures:
                retry_pages.add(mcmod_id)
            if args.from_sitemap and (cache.deferred or cache.stop_reason):
                break
            if filled:
                retry_pages.discard(mcmod_id)
            progress = mcmod_id
            if len(modrinth_rows) >= MODRINTH_BATCH_SIZE:
                if not resolve_modrinth(modrinth_rows, cache):
                    break
                modrinth_rows.clear()
            if not modrinth_rows:
                saved_progress = progress
        if modrinth_rows and resolve_modrinth(modrinth_rows, cache):
            saved_progress = progress
        for name, (future, rows) in curseforge_jobs.items():
            try:
                project_id = future.result()
            except (ValueError, OSError, AttributeError, KeyError, TypeError) as error:
                errors += 1
                print(f"{name}：CurseForge 响应无法读取（{error}）", file=sys.stderr)
                continue
            if project_id:
                for row in rows:
                    row["curseforge_id"] = project_id
            elif project_id == 0:
                for row in rows:
                    print(f"{row['mcmod_id']}：待核对 CurseForge 项目 ID（{name}）", file=sys.stderr)
    except KeyboardInterrupt:
        cache.cancelled.set()
        if not args.from_sitemap:
            raise
        interrupted = True
    finally:
        pool.shutdown(wait=True, cancel_futures=True)
    if curseforge_jobs and (interrupted or cache.stop_reason):
        # 后台请求可能尚未完成。已经收到的响应会从各自的缓存恢复。
        saved_progress = initial_progress
    if args.resolve_pending:
        backfill_after = saved_progress
    else:
        cursor = saved_progress
    owners = {"curseforge_id": {}, "modrinth_id": {}}
    rows = [completed[key] for key in sorted(completed)]
    for row in rows:
        for field, projects in owners.items():
            if field in row:
                mcmod_id = row["mcmod_id"]
                project_id = row[field]
                owner = projects.setdefault(project_id, mcmod_id)
                if owner != mcmod_id:
                    errors += 1
                    conflict = (field, project_id, owner, mcmod_id)
                    if conflict not in notices:
                        notices.add(conflict)
                        print(f"{owner} 与 {mcmod_id} 对应同一 {field}（{project_id}），请核对", file=sys.stderr)
    ordered = [{field: row[field] for field in ("mcmod_id", *FIELDS) if field in row}
               for row in rows]
    result = {"format": 1, "entries": ordered}
    if args.from_sitemap:
        result["sitemap_cursor"] = cursor
        if args.reverse:
            result["sitemap_reverse"] = True
        if retry_pages:
            result["sitemap_retry"] = sorted(retry_pages)
    write_atomic(output, json.dumps(result, ensure_ascii=False, indent=2) + "\n")
    if cache.stop_reason:
        print(f"已停止联网：{cache.stop_reason}", file=sys.stderr)
    print(f"{len(rows)} 条记录，本轮发送 {cache.sent} 个请求。输出 {output}", flush=True)
    pending = 0
    if args.from_sitemap:
        if args.reverse and not args.resolve_pending:
            pending = sum(cursor is None or row["mcmod_id"] < cursor for row in entries)
        else:
            pending = sum(row["mcmod_id"] > saved_progress for row in entries)
        if args.resolve_pending:
            print(f"补查已检查到编号 {backfill_after}，剩余 {pending} 条已采集记录待检查。", flush=True)
        else:
            position = cursor or "尚未处理"
            print(f"百科进度 {position}，本段剩余 {pending} 个编号。", flush=True)
    if interrupted:
        print("已停止，当前进度已保存。", file=sys.stderr)
        return 130, False, backfill_after
    next_batch = args.online and not cache.remaining and not cache.stop_reason and pending > 0
    return int(bool(cache.stop_reason or errors)), next_batch, backfill_after


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--input", type=Path, default=WORK_DIR / "seed.json",
                        help="JSON 清单或上一份生成结果，默认 %(default)s")
    source.add_argument("--ids", type=int, nargs="+", metavar="编号", help="直接填写一个或多个 MC 百科编号")
    source.add_argument("--from-sitemap", action="store_true", help="从站点地图读取编号，按编号续跑")
    source.add_argument("--merge", type=Path, nargs=2, metavar=("映射表一", "映射表二"), help="离线合并两份映射表")
    source.add_argument("--audit-platform-ids", type=Path, metavar="映射表", help="统计缺失项目 ID，从缓存列出候选链接")
    parser.add_argument("--audit-zip", type=Path, help="核对时读取倒序采集的缓存压缩包")
    parser.add_argument("--audit-modrinth", action="store_true", help="发起 Modrinth 官方批量核对请求")
    parser.add_argument("--export-project-urls", type=Path, metavar="网址表", help="从百科相关链接导出平台项目网址")
    parser.add_argument("--output", type=Path, help="生成路径，可覆盖当前输入方式的默认路径")
    parser.add_argument("--cache-dir", type=Path, help="缓存目录，倒序采集默认使用独立目录")
    parser.add_argument("--reverse", action="store_true", help="从站点地图最大编号开始倒序采集")
    parser.add_argument("--stop-at", type=int, metavar="编号", help="采到该编号就停，包含该编号")
    parser.add_argument("--online", action="store_true", help="允许请求清单中尚未缓存的条目或平台项目")
    parser.add_argument("--continuous", action="store_true", help="站点地图模式每轮保存，休息后自动续跑")
    parser.add_argument("--resolve-pending", action="store_true", help="只从已缓存的百科条目补查平台 ID")
    parser.add_argument("--curseforge-mirror", action="store_true", help="没有 CurseForge 密钥时允许使用 MCIM 镜像")
    parser.add_argument("--max-requests", type=int, choices=range(1, 31), metavar="1-30",
                        help="每轮所有网站合计的请求上限，单轮默认 12，连续模式默认 30")
    args = parser.parse_args()
    if (args.audit_zip or args.audit_modrinth or args.export_project_urls) and not args.audit_platform_ids:
        parser.error("核对与网址导出选项需要同时使用 --audit-platform-ids")
    if args.max_requests is None:
        args.max_requests = 30 if args.continuous else 12
    if args.continuous and (not args.from_sitemap or not args.online or args.max_requests < 2):
        parser.error("--continuous 需要同时使用 --from-sitemap、--online，且每轮至少允许 2 个请求")
    if args.resolve_pending and not args.from_sitemap:
        parser.error("--resolve-pending 需要同时使用 --from-sitemap")
    if (args.reverse or args.stop_at is not None) and not args.from_sitemap:
        parser.error("--reverse 和 --stop-at 需要同时使用 --from-sitemap")
    if args.stop_at is not None and (args.stop_at < 1 or args.resolve_pending):
        parser.error("--stop-at 需要正整数，适用于新条目采集")
    if args.from_sitemap and args.output is None:
        args.output = REVERSE_SITEMAP_OUTPUT if args.reverse else SITEMAP_OUTPUT
    if args.cache_dir is None:
        args.cache_dir = REVERSE_SITEMAP_CACHE if args.reverse else SITEMAP_CACHE
    exit_status = 0
    notices = set()
    backfill_after = 0
    try:
        if args.audit_platform_ids:
            return audit_platform_ids(args)
        if args.merge:
            merge_maps(args.merge, args.output or MERGED_SITEMAP_OUTPUT)
            return 0
        with ExitStack() as locks:
            if args.from_sitemap:
                locks.enter_context(exclusive_sitemap_path(args.output))
                locks.enter_context(exclusive_sitemap_path(args.cache_dir / ".sitemap"))
            cache = SourceCache(args)
            while True:
                status, next_batch, backfill_after = run_batch(args, cache, notices, backfill_after)
                exit_status = max(exit_status, status)
                if not next_batch:
                    return exit_status
                if not args.continuous:
                    print("已用完本轮请求额度，运行同一条命令即可继续。", flush=True)
                    return exit_status
                pause = max(BATCH_PAUSE_SECONDS, cache.interval)
                print(f"本轮进度已保存，{pause:g} 秒后继续。按 Ctrl+C 可停止。", flush=True)
                time.sleep(pause)
                cache.start_next_batch(args.max_requests)
    except KeyboardInterrupt:
        print("已停止，下次运行会从已保存的进度继续。", file=sys.stderr)
        return 130
    except (OSError, ValueError, BadZipFile) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    sys.exit(main())
