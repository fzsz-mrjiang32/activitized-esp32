"""音乐搜索解析测试：精确复现 online.cpp 的范围式 JSON 解析与 searchNetease。

使用真实网易云 API 响应样本（tests/fixtures/），对比修复前后：
  - 修复前：在顶层找 songs/songCount -> 0 条（"搜不到东西"）
  - 修复后：在 result 子对象内找 -> 10 条、songCount=277、字段完整
同时验证专辑/歌手搜索与静态源码防回归。
"""
import os
import re

HERE = os.path.dirname(os.path.abspath(__file__))
FIX = os.path.join(HERE, "fixtures")
SRC = os.path.join(os.path.dirname(HERE), "src", "online.cpp")


# ---- 与 online.cpp 逐行对应的移植 ----
def skip_ws(s, p, end):
    while p < end and s[p] in (" ", "\t", "\r", "\n"):
        p += 1
    return p


def hex_val(c):
    if "0" <= c <= "9":
        return ord(c) - ord("0")
    if "a" <= c <= "f":
        return ord(c) - ord("a") + 10
    if "A" <= c <= "F":
        return ord(c) - ord("A") + 10
    return -1


def utf8_encode(cp):
    if cp < 0x80:
        return chr(cp)
    if cp < 0x800:
        return chr(0xC0 | (cp >> 6)) + chr(0x80 | (cp & 0x3F))
    if cp < 0x10000:
        return chr(0xE0 | (cp >> 12)) + chr(0x80 | ((cp >> 6) & 0x3F)) + chr(0x80 | (cp & 0x3F))
    return (chr(0xF0 | (cp >> 18)) + chr(0x80 | ((cp >> 12) & 0x3F)) +
            chr(0x80 | ((cp >> 6) & 0x3F)) + chr(0x80 | (cp & 0x3F)))


def parse_str(s, p, end):
    if p >= end or s[p] != '"':
        return False, p, ""
    p += 1
    out = []
    while p < end:
        c = s[p]
        p += 1
        if c == '"':
            return True, p, "".join(out)
        if c == "\\":
            if p >= end:
                break
            e = s[p]
            p += 1
            simple = {'"': '"', "\\": "\\", "/": "/", "b": "\b", "f": "\f",
                      "n": "\n", "r": "\r", "t": "\t"}
            if e in simple:
                out.append(simple[e])
            elif e == "u":
                ok = p + 4 <= end
                cp = 0
                for i in range(4):
                    if not ok:
                        break
                    h = hex_val(s[p + i])
                    if h < 0:
                        ok = False
                        break
                    cp = (cp << 4) | h
                if ok:
                    p += 4
                    if 0xD800 <= cp <= 0xDBFF and p + 6 <= end and s[p] == "\\" and s[p + 1] == "u":
                        lo = 0
                        ok2 = True
                        for i in range(4):
                            h = hex_val(s[p + 2 + i])
                            if h < 0:
                                ok2 = False
                                break
                            lo = (lo << 4) | h
                        if ok2 and 0xDC00 <= lo <= 0xDFFF:
                            p += 6
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00)
                    out.append(utf8_encode(cp))
            else:
                out.append(e)
        else:
            out.append(c)
    return False, p, "".join(out)


def skip_value(s, p, end):
    p = skip_ws(s, p, end)
    if p >= end:
        return p
    if s[p] == '"':
        _, p, _ = parse_str(s, p, end)
        return p
    if s[p] in "{[":
        depth = 0
        while p < end:
            c = s[p]
            if c == '"':
                ok, p, _ = parse_str(s, p, end)
                if not ok:
                    return p
                continue
            if c in "{[":
                depth += 1
            elif c in "}]":
                depth -= 1
                if depth <= 0:
                    return p + 1
            p += 1
        return p
    while p < end and s[p] not in ",}] \r\n\t":
        p += 1
    return p


def parse_number(s, p, end):
    p = skip_ws(s, p, end)
    start = p
    if p < end and s[p] in ("-", "+"):
        p += 1
    while p < end:
        c = s[p]
        if c.isdigit() or c in ".eE":
            p += 1
        elif c in "+-" and p > start and s[p - 1] in "eE":
            p += 1
        else:
            break
    return float(s[start:p]) if p > start else 0.0


def json_get(s, a, b, key):
    p = skip_ws(s, a, b)
    if p >= b or s[p] != "{":
        return None
    p += 1
    while p < b:
        p = skip_ws(s, p, b)
        if p >= b or s[p] == "}":
            return None
        ok, p, k = parse_str(s, p, b)
        if not ok:
            return None
        p = skip_ws(s, p, b)
        if p < b and s[p] == ":":
            p += 1
        p = skip_ws(s, p, b)
        vs = ve = p
        if p < b and s[p] in "{[":
            ve = skip_value(s, p, b)
            p = ve
        elif p < b and s[p] == '"':
            _, ve, _ = parse_str(s, p, b)
            p = ve
        else:
            while p < b and s[p] not in ",} \r\n\t":
                p += 1
            ve = p
        if k == key:
            return (vs, ve)
        p = skip_ws(s, p, b)
        if p < b and s[p] == ",":
            p += 1
    return None


def json_str(s, r):
    if not r:
        return ""
    _, _, d = parse_str(s, r[0], r[1])
    return d


def json_arr_item(s, a, b, idx):
    p = skip_ws(s, a, b)
    if p >= b or s[p] != "[":
        return None
    p += 1
    i = 0
    while p < b:
        p = skip_ws(s, p, b)
        if p >= b or s[p] == "]":
            return None
        if s[p] == ",":
            p += 1
            continue
        vs = p
        if s[p] in "{[":
            ve = skip_value(s, p, b)
            p = ve
        elif s[p] == '"':
            _, ve, _ = parse_str(s, p, b)
            p = ve
        else:
            while p < b and s[p] not in ",]} \r\n\t":
                p += 1
            ve = p
        if i == idx:
            return (vs, ve)
        i += 1
        p = skip_ws(s, p, b)
        if p < b and s[p] == ",":
            p += 1
    return None


def search_netease(body, max_items=10, fixed=True):
    """返回 (total, [(id, name, artist, album, duration), ...])"""
    total = 0
    if fixed:
        r = json_get(body, 0, len(body), "result")
        scope = r if r else (0, len(body))
    else:
        # 修复前：直接在顶层查找
        scope = (0, len(body))
    t = json_get(body, scope[0], scope[1], "songCount")
    if t:
        total = int(parse_number(body, t[0], t[1]))
    songs = json_get(body, scope[0], scope[1], "songs")
    out = []
    if not songs:
        return total, out
    for i in range(max_items):
        item = json_arr_item(body, songs[0], songs[1], i)
        if not item:
            break
        sid = int(parse_number(body, *json_get(body, item[0], item[1], "id"))) if json_get(body, item[0], item[1], "id") else 0
        name = json_str(body, json_get(body, item[0], item[1], "name"))
        duration = int(parse_number(body, *json_get(body, item[0], item[1], "duration"))) if json_get(body, item[0], item[1], "duration") else 0
        artists = json_get(body, item[0], item[1], "artists")
        artist = ""
        if artists:
            a0 = json_arr_item(body, artists[0], artists[1], 0)
            if a0:
                artist = json_str(body, json_get(body, a0[0], a0[1], "name"))
        album = ""
        album_id = ""
        alb = json_get(body, item[0], item[1], "album")
        if alb:
            album = json_str(body, json_get(body, alb[0], alb[1], "name"))
            aid = json_get(body, alb[0], alb[1], "id")
            if aid:
                album_id = str(int(parse_number(body, aid[0], aid[1])))
        if sid > 0:
            out.append((sid, name, artist, album, duration, album_id))
    return total, out


def load(name):
    with open(os.path.join(FIX, name), encoding="utf-8") as f:
        return f.read()


def test_broken_before_fix():
    body = load("netease_song.json")
    total, songs = search_netease(body, fixed=False)
    assert total == 0 and len(songs) == 0, "修复前应当复现出 0 条搜索结果"


def test_fixed_song():
    body = load("netease_song.json")
    total, songs = search_netease(body, fixed=True)
    assert total == 277, f"songCount 应为 277，实际 {total}"
    assert len(songs) == 10, f"应解析出 10 首歌，实际 {len(songs)}"
    sid, name, artist, album, duration, album_id = songs[0]
    assert sid == 5257138, sid
    assert name == "屋顶", name
    assert artist == "周杰伦", artist
    assert album == "男女情歌对唱冠军全记录", album
    assert duration == 319039, duration
    assert album_id == "512175", album_id
    # 所有条目都有有效 id 与歌名
    for it in songs:
        assert it[0] > 0 and it[1]


def test_album_artist():
    for fname, key, count_key in (("netease_album.json", "albums", "albumCount"),
                                  ("netease_artist.json", "artists", "artistCount")):
        body = load(fname)
        res = json_get(body, 0, len(body), "result")
        assert res, f"{fname} 缺少 result"
        arr = json_get(body, res[0], res[1], key)
        assert arr, f"{fname} 缺少 {key}"
        cnt = json_get(body, res[0], res[1], count_key)
        assert int(parse_number(body, cnt[0], cnt[1])) > 0
        first = json_arr_item(body, arr[0], arr[1], 0)
        assert first and json_str(body, json_get(body, first[0], first[1], "name"))


def test_source_guard():
    with open(SRC, encoding="utf-8") as f:
        src = f.read()
    fn = src[src.index("static int searchNetease("):src.index("static int parseDeezerList(")]
    assert 'jsonGet(body, res, ree, "songs"' in fn, "searchNetease 必须在 result 子对象内查找 songs"
    assert 'jsonGet(body, res, ree, "songCount"' in fn
    assert 'jsonGet(body, 0, body.length(), "result"' in fn


if __name__ == "__main__":
    test_broken_before_fix()
    test_fixed_song()
    test_album_artist()
    test_source_guard()
    print("PASS: 音乐搜索解析测试（网易云真实响应 / 修复前后对比 / 专辑歌手 / 源码守卫）")
